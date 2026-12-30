//! The display server of MEECHO: owns the screen and the input devices,
//! shows the surfaces of its clients and gives each its part of the input.
//!
//! One process, one thread, one loop.  It waits for whatever comes first,
//! takes everything there is, and then draws once: what came together is
//! shown together, and a burst of input costs one frame.

use displayd::desk::{ClientId, Command, Desk, Memory};
use displayd::pointer::Mouse;
use meecho_display_proto::{self as proto, mods, Request, SIZE};
use meecho_raster::Canvas;
use meecho_sys::fb::{self, Screen};
use meecho_sys::input::{self, Device, RawEvent};
use meecho_sys::mem::Shared;
use meecho_sys::{now, socket, wait, PollFd};
use std::collections::VecDeque;
use std::io;
use std::os::fd::{AsFd, OwnedFd};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Duration;

const USAGE: &str = "usage: displayd [-d screen] [-s socket] [-t seconds] [-v]
	-d	the screen's device, /dev/fb0
	-s	where to listen, /var/run/display
	-t	stop after so many seconds
	-v	tell of clients coming and going, and what the frames cost";

/// What a frame lasts, in microseconds, where the driver does not know when
/// the screen changes.  Two clock ticks: a wait ends at a tick, and frames at
/// an even pace look smoother than more frames at an uneven one.
const PACE: u64 = 20_000;
/// The least between two frames that no input asks for.
const GAP: u64 = 8_000;
/// How soon a device that is not there is looked for again.
const RETRY: u64 = 1_000_000;

struct Options {
    screen: PathBuf,
    socket: PathBuf,
    seconds: Option<u64>,
    verbose: bool,
}

fn options() -> Option<Options> {
    let socket = std::env::var_os(proto::SOCKET_ENV).unwrap_or(proto::SOCKET.into());
    let mut o = Options {
        screen: "/dev/fb0".into(),
        socket: socket.into(),
        seconds: None,
        verbose: false,
    };
    let mut args = std::env::args_os().skip(1);
    while let Some(a) = args.next() {
        match a.to_str()? {
            "-d" => o.screen = args.next()?.into(),
            "-s" => o.socket = args.next()?.into(),
            "-t" => o.seconds = Some(args.next()?.to_str()?.parse().ok()?),
            "-v" => o.verbose = true,
            _ => return None,
        }
    }
    Some(o)
}

/// A client's buffer, mapped.
struct Mapped(Shared);

impl Memory for Mapped {
    fn pixels(&self) -> *const u32 {
        self.0.as_ptr().cast()
    }
}

/// The client's side of a connection that is not the desk's business.
struct Peer {
    stream: UnixStream,
    buf: [u8; SIZE * 64],
    have: usize,
    /// Descriptors that came and no request has used yet.
    fds: VecDeque<OwnedFd>,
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
                Err(e) if now < RETRY * 60 => eprintln!("displayd: {}: {e}", self.path),
                Err(_) => {}
            }
        }
    }

    /// Take what there is; it is in the order it came in.
    fn read(&mut self, into: &mut Vec<RawEvent>) {
        let Some(d) = &mut self.device else { return };
        let r = d.read().map(|events| into.extend(events));
        if let Err(e) = r {
            eprintln!("displayd: {}: {e}", self.path);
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
    /// A frame that was shown, and clients are to be told at the next beat.
    shown: Option<fb::Shown>,
    beat: u64,

    pixels: u64,
    composing: Cost,
    presenting: Cost,
    latency: Cost,
}

impl Server {
    fn new(o: &Options) -> io::Result<Server> {
        let named = |p: &Path, e: io::Error| io::Error::new(e.kind(), format!("{}: {e}", p.display()));
        // The screen first: whoever has it is the server, and its socket is
        // not to be taken away.
        let screen = Screen::open(&o.screen).map_err(|e| named(&o.screen, e))?;
        let _ = std::fs::remove_file(&o.socket);
        let listener = UnixListener::bind(&o.socket).map_err(|e| named(&o.socket, e))?;
        std::fs::set_permissions(&o.socket, PermissionsExt::from_mode(0o600))?;
        listener.set_nonblocking(true)?;
        let desk = Desk::new(screen.width as i32, screen.height as i32, screen.refresh);
        Ok(Server {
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
            shown: None,
            beat: 0,
            pixels: 0,
            composing: Cost::default(),
            presenting: Cost::default(),
            latency: Cost::default(),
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
            self.keyboard.look(t);
            self.mouse.look(t);
            self.desk.show_cursor(self.mouse.device.is_some());
            self.tell_shown(t);
            let frame_at = self.draw(t)?;
            self.flush();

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

            let lost = |s: &Source| s.device.is_none().then_some(s.retry);
            let due = [
                until,
                frame_at,
                self.shown.as_ref().map(|_| self.beat),
                lost(&self.keyboard),
                lost(&self.mouse),
            ];
            let due = due.into_iter().flatten().min();
            wait(&mut fds, due.map(|d| Duration::from_micros(d.saturating_sub(now()))))?;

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
        loop {
            let stream = match self.listener.accept() {
                Ok((stream, _)) => stream,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => return,
                Err(e) => return eprintln!("displayd: accept: {e}"),
            };
            if !socket::peer_is_trusted(&stream).unwrap_or(false)
                || stream.set_nonblocking(true).is_err()
            {
                continue;
            }
            let id = self.desk.connect();
            if id >= self.peers.len() {
                self.peers.resize_with(id + 1, || None);
            }
            self.peers[id] =
                Some(Peer { stream, buf: [0; SIZE * 64], have: 0, fds: VecDeque::new() });
            if self.verbose {
                eprintln!("displayd: client {id} has come");
            }
        }
    }

    fn hang_up(&mut self, id: ClientId, why: &str) {
        self.desk.disconnect(id, now());
        self.peers[id] = None;
        if self.verbose {
            eprintln!("displayd: client {id} has gone: {why}");
        }
    }

    /// One read's worth, so that no client keeps the others waiting.
    fn read_client(&mut self, id: ClientId) {
        let Some(p) = &mut self.peers[id] else { return };
        match socket::receive(&p.stream, &mut p.buf[p.have..], &mut p.fds) {
            Ok(0) => return self.hang_up(id, "closed"),
            Ok(n) => p.have += n,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return,
            Err(e) => return self.hang_up(id, &e.to_string()),
        }
        let (whole, rest) = p.buf[..p.have].as_chunks::<SIZE>();
        let t = now();
        for w in whole {
            let r = Request::decode(w);
            let fds = &mut p.fds;
            let import = |len| Shared::import(fds.pop_front()?, len).ok().map(Mapped);
            if let Err(fault) = self.desk.request(id, r, t, import) {
                // The reason goes out if it can without waiting.
                self.flush_client(id);
                return self.hang_up(id, &format!("{fault:?} fault"));
            }
        }
        let (rest, done) = (rest.len(), p.have - rest.len());
        p.buf.copy_within(done.., 0);
        p.have = rest;
        if p.fds.len() > 64 {
            self.hang_up(id, "descriptors without a use");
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
        if !self.desk.wants_frame() {
            // What has come changed nothing.
            self.input_since = None;
            return Ok(None);
        }
        if !self.free {
            return Ok(None);
        }
        let next = self.presented + GAP;
        if self.input_since.is_none() && t < next {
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
        if !damage.is_empty() {
            self.presenting.add(self.presented - drawn);
        }
        if let Some(since) = self.input_since.take() {
            self.latency.add(self.presented.saturating_sub(since));
        }
        Ok(None)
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
        eprintln!(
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
        eprintln!("{USAGE}");
        return ExitCode::from(2);
    };
    let mut server = match Server::new(&o) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("displayd: {e}");
            return ExitCode::FAILURE;
        }
    };
    let until = o.seconds.map(|s| now() + s * 1_000_000);
    let r = server.run(until);
    let _ = std::fs::remove_file(&o.socket);
    if o.verbose {
        server.report();
    }
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("displayd: {e}");
            ExitCode::FAILURE
        }
    }
}
