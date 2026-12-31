//! The display server of MEECHO: owns the screen and the input devices,
//! shows the surfaces of its clients and gives each its part of the input.
//!
//! One process, one thread, one loop.  It waits for whatever comes first,
//! takes everything there is, and then draws once: what came together is
//! shown together, and a burst of input costs one frame.
//!
//! What was started is a keeper, keeper.rs; this is its child, and if it
//! falls there is another.

mod keeper;

use displayd::desk::{ClientId, Command, Desk, Memory};
use displayd::paint;
use displayd::pointer::Mouse;
use displayd::rest::Nap;
use meecho_display_proto::{self as proto, mods, Request, SIZE};
use meecho_raster::{Canvas, Scale};
use meecho_sys::fb::{self, Screen};
use meecho_sys::input::{self, Device, RawEvent};
use meecho_sys::mem::{Mapping, Shared};
use keeper::Leash;
use meecho_sys::{kill_process, now, socket, wait, warn, PollFd};
use std::collections::VecDeque;
use std::io;
use std::os::fd::{AsFd, OwnedFd};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Duration;

const USAGE: &str = "usage: displayd [--desktop] [-d screen] [-s socket] [-t seconds] [-v]
	--desktop	start and supervise /usr/bin/shell
	-d	the screen's device, /dev/fb0
	-s	where to listen, /var/run/display
	-t	stop after so many seconds
	-v	tell of clients coming and going, and what the frames cost
Alt-Tab, Alt-F4 and Super with the arrows are for windows, and so is dragging
with Super held.  Ctrl-Alt-Backspace stops the server.";

/// What a frame lasts, in microseconds, where the driver does not know when
/// the screen changes.  Two clock ticks: a wait ends at a tick, and frames at
/// an even pace look smoother than more frames at an uneven one.
const PACE: u64 = 20_000;
/// The least between two frames that no input asks for.
const GAP: u64 = 8_000;
/// Windows that move by themselves are drawn at this pace: the same as the
/// clients' own.
const BEAT: u64 = PACE;
/// How soon a device that is not there is looked for again.
const RETRY: u64 = 1_000_000;
/// How often a dark screen looks at the clock.
const LOOK: u64 = 2_000_000;

struct Options {
    screen: PathBuf,
    socket: PathBuf,
    seconds: Option<u64>,
    verbose: bool,
    desktop: bool,
    /// Started by the keeper, not by a person.
    kept: bool,
}

fn options() -> Option<Options> {
    let socket = std::env::var_os(proto::SOCKET_ENV).unwrap_or(proto::SOCKET.into());
    let mut o = Options {
        screen: "/dev/fb0".into(),
        socket: socket.into(),
        seconds: None,
        verbose: false,
        desktop: false,
        kept: false,
    };
    let mut args = std::env::args_os().skip(1);
    while let Some(a) = args.next() {
        match a.to_str()? {
            "-d" => o.screen = args.next()?.into(),
            "-s" => o.socket = args.next()?.into(),
            "-t" => o.seconds = Some(args.next()?.to_str()?.parse().ok()?),
            "-v" => o.verbose = true,
            "--desktop" => o.desktop = true,
            keeper::KEPT => o.kept = true,
            _ => return None,
        }
    }
    Some(o)
}

/// A client's buffer, mapped.
struct Mapped(Mapping);

impl Memory for Mapped {
    fn pixels(&self) -> *const u32 {
        self.0.as_ptr().cast()
    }
}

/// The client's side of a connection that is not the desk's business.
struct Peer {
    pid: i32,
    stream: UnixStream,
    input: Incoming,
}

struct Incoming {
    buf: [u8; SIZE * 64],
    have: usize,
    /// At most one descriptor can survive a read: a partial request's.
    fds: VecDeque<OwnedFd>,
}

impl Incoming {
    fn new() -> Self {
        Self { buf: [0; SIZE * 64], have: 0, fds: VecDeque::new() }
    }

    fn process<M: Memory>(
        &mut self,
        n: usize,
        desk: &mut Desk<M>,
        id: ClientId,
        t: u64,
        import: impl Fn(OwnedFd, usize, bool) -> Option<M>,
    ) -> Result<(), proto::Fault> {
        let mut refuse = |fault| {
            if let Some(out) = desk.queue(id) {
                out.push(proto::Event::Error { fault: fault as u32, object: 0 });
            }
            Err(fault)
        };
        if n == 0 {
            return refuse(proto::Fault::Request);
        }
        self.have += n;
        let (whole, rest) = self.buf[..self.have].as_chunks::<SIZE>();
        // SCM_RIGHTS travels with the first byte. A read may group several
        // messages, but no descriptor belongs to a later batch.
        let needed = self.buf[..self.have].chunks(SIZE).filter(|w| Request::carries_fd(w)).count();
        if self.fds.len() > needed {
            return refuse(proto::Fault::Limit);
        }
        if self.fds.len() < needed {
            return refuse(proto::Fault::Buffer);
        }
        for w in whole {
            desk.request(id, Request::decode(w), t, |len, write| import(self.fds.pop_front()?, len, write))?;
        }
        let (rest, done) = (rest.len(), self.have - rest.len());
        self.buf.copy_within(done.., 0);
        self.have = rest;
        Ok(())
    }
}

/// An input device that may be busy, or go away and come back.
struct Source {
    path: &'static str,
    device: Option<Device>,
    retry: u64,
}

impl Source {
    fn new(path: &'static str) -> Source {
        Source { path, device: None, retry: 0 }
    }

    fn look(&mut self, now: u64) {
        if self.device.is_none() && now >= self.retry {
            self.retry = now + RETRY;
            match Device::open(Path::new(self.path)) {
                Ok(d) => self.device = Some(d),
                Err(e) if now < RETRY * 60 => warn!("displayd: {}: {e}", self.path),
                Err(_) => {}
            }
        }
    }

    /// Take what there is; it is in the order it came in.
    fn read(&mut self, into: &mut Vec<RawEvent>) {
        let Some(d) = &mut self.device else { return };
        let r = d.read().map(|events| into.extend(events));
        if let Err(e) = r {
            warn!("displayd: {}: {e}", self.path);
            self.device = None;
        }
    }
}

/// The sum and the worst of something, in microseconds.
#[derive(Default)]
struct Cost {
    n: u64,
    sum: u64,
    worst: u64,
}

impl Cost {
    fn add(&mut self, v: u64) {
        self.n += 1;
        self.sum += v;
        self.worst = self.worst.max(v);
    }
}

impl std::fmt::Display for Cost {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "{} us, worst {}", self.sum / self.n.max(1), self.worst)
    }
}

struct Server {
    leash: Leash,
    check_shell: Option<u64>,
    screen: Screen,
    listener: UnixListener,
    desk: Desk<Mapped>,
    peers: Vec<Option<Peer>>,
    keyboard: Source,
    mouse: Source,
    reports: Mouse,
    /// What was read of each of the two; kept for its memory.
    keys: Vec<RawEvent>,
    motions: Vec<RawEvent>,
    leds: u32,
    verbose: bool,

    /// The number of the last frame given to the driver.
    frame: u64,
    presented: u64,
    /// The frame's memory is ours to draw into.
    free: bool,
    /// When the oldest input that is not on the screen yet has come.
    input_since: Option<u64>,
    /// The last frame of windows that move by themselves, and what the last
    /// frame has cost.
    moved: u64,
    cost: u64,
    /// A frame that was shown, and clients are to be told at the next beat.
    shown: Option<fb::Shown>,
    beat: u64,

    pixels: u64,
    composing: Cost,
    presenting: Cost,
    latency: Cost,
    nap: Nap,
}

impl Server {
    fn new(o: &Options, leash: Leash) -> io::Result<Server> {
        let named = |p: &Path, e: io::Error| io::Error::new(e.kind(), format!("{}: {e}", p.display()));
        // The screen first: whoever has it is the server, and its socket is
        // not to be taken away.
        let screen = Screen::open(&o.screen).map_err(|e| named(&o.screen, e))?;
        let _ = std::fs::remove_file(&o.socket);
        let listener = UnixListener::bind(&o.socket).map_err(|e| named(&o.socket, e))?;
        std::fs::set_permissions(&o.socket, PermissionsExt::from_mode(0o600))?;
        listener.set_nonblocking(true)?;
        // Before the windows' places, which it is a part of.
        if let Some(s) = Scale::from_percent(leash.scale()) {
            paint::set_scale(s);
        }
        let mut desk = Desk::new(screen.width as i32, screen.height as i32, screen.refresh);
        desk.expect(leash.windows(), now());
        desk.expect_clip(leash.clip());
        desk.set_rest(leash.rest(), now());
        Ok(Server {
            leash,
            check_shell: o.desktop.then_some(0),
            screen,
            listener,
            desk,
            peers: Vec::new(),
            keyboard: Source::new("/dev/kbdmux"),
            mouse: Source::new("/dev/mousemux"),
            reports: Mouse::default(),
            keys: Vec::with_capacity(input::BATCH),
            motions: Vec::with_capacity(input::BATCH),
            leds: 0,
            verbose: o.verbose,
            frame: 0,
            presented: 0,
            free: true,
            input_since: None,
            moved: 0,
            cost: 0,
            shown: None,
            beat: 0,
            pixels: 0,
            composing: Cost::default(),
            presenting: Cost::default(),
            latency: Cost::default(),
            nap: Nap::new(),
        })
    }

    fn run(&mut self, until: Option<u64>) -> io::Result<()> {
        let mut fds: Vec<PollFd> = Vec::new();
        let mut polled: Vec<ClientId> = Vec::new();
        loop {
            let t = now();
            if until.is_some_and(|u| t >= u) {
                return Ok(());
            }
            if !self.desk.has_shell() && self.check_shell.is_some_and(|at| t >= at) {
                self.desk.expect_shell(self.leash.shell()?);
                self.check_shell = Some(t + RETRY);
            }
            if self.nap.is_over(t) {
                self.desk.wake(t);
            }
            self.keyboard.look(t);
            self.mouse.look(t);
            self.desk.show_cursor(self.mouse.device.is_some());
            self.tell_shown(t);
            let frame_at = self.draw(t)?;
            if let Some(windows) = self.desk.layout() {
                self.leash.save(&windows);
            }
            if let Some(s) = self.desk.new_scale() {
                self.leash.save_scale(s.percent());
            }
            if self.desk.rest() != self.leash.rest() {
                self.leash.save_rest(self.desk.rest());
            }
            if let Some(text) = self.desk.new_clip() {
                self.leash.save_clip(text);
            }
            while let Some(id) = self.desk.take_doomed() {
                self.kill(id);
            }
            self.desk.brief();
            self.flush();
            if self.desk.quits() {
                return Ok(());
            }

            // What to wait for: the devices and the listener, then clients.
            fds.clear();
            polled.clear();
            fds.push(PollFd::new(self.screen.as_fd(), true, !self.free));
            fds.push(PollFd::new(self.listener.as_fd(), true, false));
            for s in [&self.keyboard, &self.mouse] {
                // A device that is not there leaves its place to the listener.
                let fd = s.device.as_ref().map_or(self.listener.as_fd(), |d| d.as_fd());
                fds.push(PollFd::new(fd, true, false));
            }
            for (id, p) in self.peers.iter().enumerate() {
                let Some(p) = p else { continue };
                let more = self.desk.queue(id).is_some_and(|q| !q.is_empty());
                fds.push(PollFd::new(p.stream.as_fd(), true, more));
                polled.push(id);
            }
            fds.push(PollFd::new(self.leash.as_fd(), true, false));

            let lost = |s: &Source| s.device.is_none().then_some(s.retry);
            let due = [
                until,
                frame_at,
                self.shown.as_ref().map(|_| self.beat),
                self.desk.deadline(),
                // Or a sleep would go by unseen, and the lid open on nothing.
                self.desk.is_dark().then_some(t + LOOK),
                self.check_shell.filter(|_| !self.desk.has_shell()),
                lost(&self.keyboard),
                lost(&self.mouse),
            ];
            let due = due.into_iter().flatten().min();
            self.nap.expect(t, due);
            wait(&mut fds, due.map(|d| Duration::from_micros(d.saturating_sub(now()))))?;

            if fds.last().is_some_and(PollFd::readable) && !self.leash.answer() {
                // Nobody is left to bring us back or to wait for us.
                return Ok(());
            }
            if fds[0].writable() {
                self.free = true;
            }
            if fds[0].readable() {
                self.note_shown(self.screen.shown()?);
            }
            if fds[2].readable() {
                self.keyboard.read(&mut self.keys);
            }
            if fds[3].readable() {
                self.mouse.read(&mut self.motions);
            }
            if self.take_input() {
                return Ok(());
            }
            for (f, id) in fds[4..].iter().zip(&polled) {
                if f.readable() {
                    self.read_client(*id);
                }
            }
            if fds[1].readable() {
                self.accept();
            }
        }
    }

    /// Both devices make one stream, in the order of time: a click with Ctrl
    /// held is one only if Ctrl comes first.  True if the server is asked to
    /// stop.
    fn take_input(&mut self) -> bool {
        let (desk, reports) = (&mut self.desk, &mut self.reports);
        let mut quit = false;
        let (mut keys, mut motions) = (self.keys.iter().peekable(), self.motions.iter().peekable());
        loop {
            let key = match (keys.peek(), motions.peek()) {
                (None, None) => break,
                (k, m) => m.is_none_or(|m| k.is_some_and(|k| k.time <= m.time)),
            };
            let Some(e) = (if key { keys.next() } else { motions.next() }) else { break };
            self.input_since.get_or_insert(e.time);
            if !key {
                reports.take(e, |t, a| desk.pointer_action(t, a));
            } else if e.page == input::PAGE_KEY {
                reports.end(&mut |t, a| desk.pointer_action(t, a));
                quit |= desk.key(e.time, e.code, e.value != 0) == Command::Quit;
            }
        }
        reports.end(&mut |t, a| desk.pointer_action(t, a));
        self.keys.clear();
        self.motions.clear();

        let m = desk.mods();
        let leds = if m & mods::CAPS_LOCK != 0 { input::LED_CAPS } else { 0 }
            | if m & mods::NUM_LOCK != 0 { input::LED_NUM } else { 0 };
        if leds != self.leds {
            self.leds = leds;
            // A keyboard without lamps is no reason to stop.
            let _ = self.keyboard.device.as_ref().map(|d| d.set_leds(leds));
        }
        quit
    }

    fn accept(&mut self) {
        // Bound even a stream of rejected connections per turn.
        for _ in 0..16 {
            let stream = match self.listener.accept() {
                Ok((stream, _)) => stream,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => return,
                Err(e) => {
                    warn!("displayd: accept: {e}");
                    return;
                }
            };
            let Ok(Some(peer)) = socket::trusted_peer(&stream) else { continue };
            let pid = peer.pid;
            if stream.set_nonblocking(true).is_err() {
                continue;
            }
            let Some(id) = self.desk.connect(peer) else { continue };
            if id >= self.peers.len() {
                self.peers.resize_with(id + 1, || None);
            }
            self.peers[id] = Some(Peer { pid, stream, input: Incoming::new() });
            if self.verbose {
                warn!("displayd: client {id} has come, process {pid}");
            }
        }
    }

    fn hang_up(&mut self, id: ClientId, why: &str) {
        self.desk.disconnect(id, now());
        self.peers[id] = None;
        if self.verbose {
            warn!("displayd: client {id} has gone: {why}");
        }
    }

    /// The user has asked for its end and it does not listen.
    fn kill(&mut self, id: ClientId) {
        let Some(Some(p)) = self.peers.get(id) else { return };
        if let Err(e) = kill_process(p.pid) {
            warn!("displayd: process {}: {e}", p.pid);
        }
        self.hang_up(id, "killed");
    }

    /// One read's worth, so that no client keeps the others waiting.
    fn read_client(&mut self, id: ClientId) {
        let Some(p) = &mut self.peers[id] else { return };
        let input = &mut p.input;
        let n = match socket::receive(&p.stream, &mut input.buf[input.have..], &mut input.fds) {
            Ok(0) if input.have == 0 => return self.hang_up(id, "closed"),
            Ok(n) => n,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return,
            Err(e) => return self.hang_up(id, &e.to_string()),
        };
        let import = |fd, len, write| {
            let memory = if write { Shared::import_writable(fd, len) } else { Shared::import(fd, len) };
            memory.ok().map(Mapped)
        };
        if let Err(fault) = input.process(n, &mut self.desk, id, now(), import) {
            // The reason goes out if it can without waiting.
            self.flush_client(id);
            self.hang_up(id, &format!("{fault:?} fault"));
        }
    }

    fn flush(&mut self) {
        for id in 0..self.peers.len() {
            if self.peers[id].is_some() {
                self.flush_client(id);
            }
        }
    }

    fn flush_client(&mut self, id: ClientId) {
        let (Some(p), Some(q)) = (&self.peers[id], self.desk.queue(id)) else { return };
        while !q.is_empty() {
            match socket::send(&p.stream, q.bytes(), None) {
                Ok(0) => break,
                Ok(n) => q.advance(n),
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => break,
                // The read that follows tells of the end.
                Err(_) => break,
            }
        }
        if q.is_overrun() {
            self.hang_up(id, "does not read");
        }
    }

    /// Draw and show a frame if there is a reason to and it may be done now;
    /// if it may only later, say when.
    fn draw(&mut self, t: u64) -> io::Result<Option<u64>> {
        // Movement keeps its own time: its frames are as far apart as the
        // ticks are, whatever else is drawn between them.
        let moves = self.desk.moves();
        if !moves || t >= self.moved + BEAT {
            self.desk.tick(t);
            self.moved = if t < self.moved + 2 * BEAT { self.moved + BEAT } else { t };
        }
        let beat = moves.then_some(self.moved + BEAT);
        if !self.desk.wants_frame() {
            // What has come changed nothing.
            self.input_since = None;
            return Ok(beat);
        }
        if !self.free {
            return Ok(None);
        }
        // What a hand moves is drawn at once, but not so often that nothing
        // is left for the programs whose windows they are.
        let gap = if self.input_since.is_some() { self.cost.min(PACE) } else { GAP };
        let next = self.presented + gap;
        if t < next {
            return Ok(Some(next));
        }
        let (w, h, stride) = (self.desk.width(), self.desk.height(), self.screen.stride);
        let mut canvas = Canvas::new(self.screen.pixels(), w, h, stride)
            .ok_or_else(|| io::Error::other("the frame is smaller than it says"))?;
        self.frame += 1;
        let damage = self.desk.compose(&mut canvas, self.frame);
        let drawn = now();
        if damage.is_empty() {
            // Nothing for the screen, but somebody waits to hear of it.
            let mut s = fb::Shown::default();
            (s.seq, s.time) = (self.frame, drawn);
            self.note_shown(s);
        } else {
            let rects = damage.rects().iter().map(|r| {
                self.pixels += r.area() as u64;
                fb::Rect { x: r.x, y: r.y, w: r.w as u32, h: r.h as u32 }
            });
            if !self.screen.present(self.frame, rects)? {
                return Err(io::Error::other("the driver took the frame back"));
            }
            self.free = false;
            self.composing.add(drawn - t);
        }
        self.presented = now();
        self.cost = self.presented - t;
        if !damage.is_empty() {
            self.presenting.add(self.presented - drawn);
        }
        if let Some(since) = self.input_since.take() {
            self.latency.add(self.presented.saturating_sub(since));
        }
        Ok(beat)
    }

    /// The later of two is the one to tell of: it has the other in it.
    fn note_shown(&mut self, s: fb::Shown) {
        if self.shown.is_none_or(|old| old.seq < s.seq) {
            self.shown = Some(s);
        }
    }

    /// Tell the clients whose frame has been shown.  A driver that knows when
    /// the screen changes sets the pace; else it is ours.
    fn tell_shown(&mut self, t: u64) {
        if self.shown.is_none() || (!self.screen.vsync && t < self.beat) {
            return;
        }
        if let Some(s) = self.shown.take() {
            let period = if s.period != 0 { s.period } else { PACE as u32 };
            self.desk.shown(s.seq, s.time, period);
            self.beat = if t < self.beat + PACE { self.beat + PACE } else { t + PACE };
        }
    }

    fn report(&self) {
        let n = self.presenting.n.max(1);
        warn!(
            "displayd: {}x{}, {} frames, {} pixels each\n\
             displayd: drawing {}\ndisplayd: to the screen {}\n\
             displayd: from input to the screen {}, {} times",
            self.screen.width,
            self.screen.height,
            self.presenting.n,
            self.pixels / n,
            self.composing,
            self.presenting,
            self.latency,
            self.latency.n
        );
    }
}

fn main() -> ExitCode {
    let Some(o) = options() else {
        warn!("{USAGE}");
        return ExitCode::from(2);
    };
    if !o.kept {
        return keeper::keep(o.verbose, o.desktop.then_some(o.socket.as_path()));
    }
    let r = Leash::take().and_then(|leash| Server::new(&o, leash));
    let mut server = match r {
        Ok(s) => s,
        Err(e) => {
            warn!("displayd: {e}");
            return ExitCode::FAILURE;
        }
    };
    // A core is written to the directory we are in, and ours is tens of
    // megabytes: it would fill a small disk, and hold up the next server.
    // Here it cannot be made; PM prints the stack all the same.
    let _ = std::env::set_current_dir("/proc");
    if o.verbose {
        warn!("displayd: the server is process {}", std::process::id());
    }
    let until = o.seconds.map(|s| now() + s * 1_000_000);
    let r = server.run(until);
    server.desk.say_bye();
    server.flush();
    let _ = std::fs::remove_file(&o.socket);
    if o.verbose {
        server.report();
    }
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("displayd: {e}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use proto::{Event, Fault};
    use std::io::Read;

    struct Pixel(u32);

    impl Memory for Pixel {
        fn pixels(&self) -> *const u32 {
            &self.0
        }
    }

    fn greet(desk: &mut Desk<Pixel>, pid: i32) -> ClientId {
        let id = desk.connect(socket::Peer { pid, uid: 100 }).unwrap();
        let hello = Request::Hello { magic: proto::MAGIC, major: 1, minor: 3 };
        desk.request(id, Some(hello), 0, |_, _| None).unwrap();
        desk.queue(id).unwrap().advance(SIZE);
        id
    }

    fn buffer() -> proto::Wire {
        Request::CreateBuffer {
            buffer: 1, width: 16, height: 16, stride: 64, format: proto::FORMAT_XRGB8888,
        }.encode()
    }

    #[test]
    fn surplus_descriptors_and_short_messages_die_with_their_sender() {
        let mut desk = Desk::<Pixel>::new(320, 240, 0);
        let good = greet(&mut desk, 10);
        let mut frame = vec![0; 320 * 240];
        let surface = Request::CreateSurface { surface: 1, width: 200, height: 100 };
        desk.request(good, Some(surface), 0, |_, _| None).unwrap();
        let pixel = Request::CreateBuffer {
            buffer: 1, width: 1, height: 1, stride: 4, format: proto::FORMAT_XRGB8888,
        };
        desk.request(good, Some(pixel), 0, |_, _| Some(Pixel(0xff123456))).unwrap();
        for (n, count, why) in [
            (SIZE, 2, Fault::Limit),
            (1, 16, Fault::Limit),
            (SIZE, 0, Fault::Buffer),
            (SIZE - 1, 1, Fault::Request),
        ] {
            let bad = greet(&mut desk, 20);
            let (mut reader, writer) = UnixStream::pair().unwrap();
            reader.set_nonblocking(true).unwrap();
            let mut input = Incoming::new();
            input.buf[..n].copy_from_slice(&buffer()[..n]);
            input.fds.extend((0..count).map(|_| OwnedFd::from(writer.try_clone().unwrap())));
            drop(writer);
            let never = |_, _, _| panic!("must not import");
            let mut result = input.process(n, &mut desk, bad, 0, never);
            if result.is_ok() {
                assert_eq!(input.have, SIZE - 1);
                result = input.process(0, &mut desk, bad, 0, never);
            }
            assert_eq!(result, Err(why));
            let event = Event::decode(desk.queue(bad).unwrap().bytes().try_into().unwrap());
            assert_eq!(event, Some(Event::Error { fault: why as u32, object: 0 }));
            desk.disconnect(bad, 0);
            drop(input);
            assert_eq!(reader.read(&mut [0]).unwrap(), 0, "all descriptors closed");
            let seq = n as u64;
            let commit = Request::Commit { surface: 1, buffer: 1, seq, resize: 0 };
            desk.request(good, Some(commit), 0, |_, _| None).unwrap();
            desk.compose(&mut Canvas::new(&mut frame, 320, 240, 320).unwrap(), seq);
            desk.shown(seq, 0, 16_667);
            let queue = desk.queue(good).unwrap();
            let (all, _) = queue.bytes().as_chunks::<SIZE>();
            assert!(all.iter().any(|w| matches!(Event::decode(w), Some(Event::Shown { seq: s, .. }) if seq == s)));
            queue.advance(queue.bytes().len());
        }
    }

    #[test]
    fn a_split_buffer_request_uses_its_descriptor_only_when_complete() {
        let mut desk = Desk::<Pixel>::new(320, 240, 0);
        let c = greet(&mut desk, 10);
        let mut input = Incoming::new();
        let (_, writer) = UnixStream::pair().unwrap();
        input.fds.push_back(writer.into());
        let wire = buffer();
        for (i, byte) in wire.into_iter().enumerate() {
            input.buf[i] = byte;
            let result = input.process(1, &mut desk, c, 0, |_, len, _| {
                assert_eq!(len, 1024);
                None // Simulate refusal of an unsealed or undersized mapping.
            });
            if i + 1 < SIZE {
                assert_eq!(result, Ok(()));
                assert_eq!(input.fds.len(), 1);
            } else {
                assert_eq!(result, Err(Fault::Buffer));
                assert!(input.fds.is_empty());
            }
        }
    }
}
