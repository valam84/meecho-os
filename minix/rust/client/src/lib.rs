//! A program's side of the display protocol: the connection, and buffers to
//! draw into.  What is drawn, and with what, is the program's own business.

mod clip;
mod shell;

pub use meecho_display_proto::{button, mods, state, Action, Cursor, Event, Fault, Role, NOTCH, SUBPIXEL};
pub use meecho_sys::{now, say, warn};
pub use shell::{Desk, Told, Window};

use meecho_display_proto::{self as proto, Request, SIZE};
use meecho_sys::mem::Shared;
use meecho_sys::{socket, wait, PollFd};
use std::collections::VecDeque;
use std::io;
use std::os::fd::{AsFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::rc::Rc;
use std::time::Duration;

/// The screen, as the server told of it.
#[derive(Clone, Copy, Debug)]
pub struct Screen {
    pub width: u32,
    pub height: u32,
    /// Thousandths of a hertz, 0 if nobody knows.
    pub refresh: u32,
    /// Of the whole desktop, in percent; 0 if the server has none.
    pub scale: u32,
}

/// How long a server that has fallen may take to come back.
const PATIENCE: u64 = 10_000_000;

/// What the server knows of us, to be told again to the one after it.
struct Surface {
    id: u32,
    size: (u32, u32),
    title: String,
    limits: Option<Request>,
    place: Option<Request>,
    cursor: Option<Request>,
    /// The last commit: the buffer and the number.
    shown: Option<(u32, u64)>,
    /// The serial of the last Resize the program has been given.
    resize: u32,
    focused: bool,
    entered: bool,
}

/// The connection.  If the server falls it is made again, with everything the
/// program had on the screen: the program is told what has changed with
/// ordinary events and needs not know why.
pub struct Display {
    stream: UnixStream,
    screen: Screen,
    minor: u32,
    buf: [u8; SIZE * 64],
    at: usize,
    have: usize,
    surfaces: Vec<Surface>,
    buffers: Vec<(Request, Rc<Shared>)>,
    /// Events of our own making, given before those that come.
    made: VecDeque<Event>,
    /// We are the shell, and these are the windows it has been told of.
    shell: bool,
    windows: Vec<u32>,
    next_buffer: u32,
    clip: clip::Clip,
}

fn dial() -> io::Result<UnixStream> {
    UnixStream::connect(std::env::var_os(proto::SOCKET_ENV).unwrap_or(proto::SOCKET.into()))
}

/// As much of it as one message can say.
fn cut(text: &str) -> &str {
    let mut end = text.len().min(proto::TITLE_MAX);
    while !text.is_char_boundary(end) {
        end -= 1;
    }
    &text[..end]
}

fn pieces(text: &str) -> impl Iterator<Item = (u32, u32, [u8; proto::TITLE_PIECE])> + '_ {
    text.as_bytes().chunks(proto::TITLE_PIECE).enumerate().map(|(i, piece)| {
        let mut bytes = [0; proto::TITLE_PIECE];
        bytes[..piece.len()].copy_from_slice(piece);
        ((i * proto::TITLE_PIECE) as u32, text.len() as u32, bytes)
    })
}

/// Whether the error says that nobody is there any more.
fn is_gone(e: &io::Error) -> bool {
    use io::ErrorKind::*;
    matches!(e.kind(), BrokenPipe | ConnectionReset | ConnectionAborted | NotConnected | UnexpectedEof)
}

impl Display {
    pub fn connect() -> io::Result<Display> {
        Self::from_stream(dial()?)
    }

    fn from_stream(stream: UnixStream) -> io::Result<Display> {
        let mut d = Display {
            stream,
            screen: Screen { width: 0, height: 0, refresh: 0, scale: 0 },
            minor: 0,
            buf: [0; SIZE * 64],
            at: 0,
            have: 0,
            surfaces: Vec::new(),
            buffers: Vec::new(),
            made: VecDeque::new(),
            shell: false,
            windows: Vec::new(),
            next_buffer: 0,
            clip: clip::Clip::default(),
        };
        d.greet()?;
        Ok(d)
    }

    fn greet(&mut self) -> io::Result<()> {
        let (magic, major, minor) = (proto::MAGIC, proto::MAJOR, proto::MINOR);
        self.put(Request::Hello { magic, major, minor }, None)?;
        match self.take(None)? {
            Some(Event::Welcome { width, height, refresh, minor, scale, .. }) => {
                if self.screen.width != 0 && scale != self.screen.scale {
                    self.made.push_back(Event::Scale { percent: scale });
                }
                self.screen = Screen { width, height, refresh, scale };
                self.minor = minor;
                Ok(())
            }
            _ => Err(io::Error::other("the display server speaks another version")),
        }
    }

    pub fn screen(&self) -> Screen {
        self.screen
    }

    /// Send, to this server and no other.
    fn put(&self, r: Request, fd: Option<BorrowedFd>) -> io::Result<()> {
        // A smaller server does not know what came later.
        let since = match r {
            Request::Title { .. } | Request::Limits { .. } | Request::Pong { .. } => 1,
            Request::Shell
            | Request::Place { .. }
            | Request::Act { .. }
            | Request::NextLayout
            | Request::Quit
            | Request::Tell { .. } => 2,
            Request::Copy { .. } | Request::Paste { .. } => 4,
            Request::SetScale { .. } => 5,
            Request::SetRest { .. } => 6,
            Request::SetCursor { .. } => 7,
            _ => 0,
        };
        if self.minor < since {
            return Ok(());
        }
        let w = r.encode();
        let mut sent = socket::send(&self.stream, &w, fd)?;
        while sent < w.len() {
            sent += socket::send(&self.stream, &w[sent..], None)?;
        }
        Ok(())
    }

    /// Send what is remembered already: if the server has fallen, making the
    /// connection again says it too.
    fn send(&mut self, r: Request, fd: Option<BorrowedFd>) -> io::Result<()> {
        match self.put(r, fd) {
            // What it said last tells whether it will be back.
            Err(e) if is_gone(&e) => match self.drain() {
                Some(e) => Err(e),
                None => self.recover(),
            },
            r => r,
        }
    }

    /// Read what was sent before the end; an error if it was a farewell.
    fn drain(&mut self) -> Option<io::Error> {
        loop {
            match self.take(Some(Duration::ZERO)) {
                Ok(Some(e)) => self.made.push_back(e),
                Ok(None) => return None,
                Err(e) if is_gone(&e) => return None,
                Err(e) => return Some(e),
            }
        }
    }

    /// Connect again and make everything anew.
    fn recover(&mut self) -> io::Result<()> {
        let until = now() + PATIENCE;
        loop {
            match self.renew() {
                Ok(()) => return Ok(()),
                Err(e) if now() >= until => return Err(e),
                Err(_) => wait(&mut [], Some(Duration::from_millis(100)))?,
            }
        }
    }

    fn renew(&mut self) -> io::Result<()> {
        self.stream = dial()?;
        (self.at, self.have) = (0, 0);
        self.clip.renew();
        self.greet()?;
        if self.shell {
            self.put(Request::Shell, None)?;
            let gone = self.windows.drain(..).map(|window| Event::WindowGone { window });
            self.made.extend(gone);
        }
        for (r, memory) in &self.buffers {
            self.put(*r, Some(memory.as_fd()))?;
        }
        for s in &mut self.surfaces {
            s.resize = 0;
        }
        for s in &self.surfaces {
            self.put(Request::CreateSurface { surface: s.id, width: s.size.0, height: s.size.1 }, None)?;
            if let Some(p) = s.place {
                self.put(p, None)?;
            }
            if let Some(cursor) = s.cursor {
                self.put(cursor, None)?;
            }
            self.put_title(s.id, &s.title)?;
            if let Some(l) = s.limits {
                self.put(l, None)?;
            }
            if let Some((buffer, seq)) = s.shown {
                self.put(Request::Commit { surface: s.id, buffer, seq, resize: 0 }, None)?;
            }
        }
        // What the old server would still have said.
        let time = now();
        for (r, _) in &self.buffers {
            let Request::CreateBuffer { buffer, .. } = *r else { continue };
            if !self.surfaces.iter().any(|s| s.shown.is_some_and(|s| s.0 == buffer)) {
                self.made.push_back(Event::Released { buffer });
            }
        }
        for s in &mut self.surfaces {
            let surface = s.id;
            if std::mem::take(&mut s.entered) {
                self.made.push_back(Event::PointerLeave { surface, time });
            }
            if std::mem::take(&mut s.focused) {
                self.made.push_back(Event::Focus { surface, time, gained: false, mods: 0 });
            }
        }
        Ok(())
    }

    fn surface(&mut self, id: u32) -> Option<&mut Surface> {
        self.surfaces.iter_mut().find(|s| s.id == id)
    }

    /// The size is the one it would like to have.
    pub fn create_surface(&mut self, surface: u32, width: u32, height: u32) -> io::Result<()> {
        self.surfaces.push(Surface {
            id: surface,
            size: (width, height),
            title: String::new(),
            limits: None,
            place: None,
            cursor: None,
            shown: None,
            resize: 0,
            focused: false,
            entered: false,
        });
        self.send(Request::CreateSurface { surface, width, height }, None)
    }

    pub fn destroy_surface(&mut self, surface: u32) -> io::Result<()> {
        self.surfaces.retain(|s| s.id != surface);
        self.send(Request::DestroySurface { surface }, None)
    }

    /// Older servers keep their usual arrow.
    pub fn set_cursor(&mut self, surface: u32, shape: Cursor) -> io::Result<()> {
        let r = Request::SetCursor { surface, shape };
        if let Some(s) = self.surface(surface) {
            s.cursor = Some(r);
        }
        self.send(r, None)
    }

    pub fn set_title(&mut self, surface: u32, title: &str) -> io::Result<()> {
        let title = cut(title);
        if let Some(s) = self.surface(surface) {
            s.title = title.into();
        }
        match self.put_title(surface, title) {
            Err(e) if is_gone(&e) => self.recover(),
            r => r,
        }
    }

    fn put_title(&self, surface: u32, title: &str) -> io::Result<()> {
        for (at, len, text) in pieces(title) {
            self.put(Request::Title { surface, at, len, text }, None)?;
        }
        Ok(())
    }

    /// Tell the user something, by the shell if there is one: what it is about
    /// and more of it.  Together they are cut at `TITLE_MAX` bytes.
    pub fn tell(&mut self, about: &str, more: &str) -> io::Result<()> {
        let text = format!("{}\n{more}", about.replace('\n', " "));
        for (at, len, text) in pieces(cut(&text)) {
            self.send(Request::Tell { at, len, text }, None)?;
        }
        Ok(())
    }

    /// The sizes that make sense; a maximum of 0 is none, and a surface whose
    /// two sizes are the same keeps its size.
    pub fn set_limits(&mut self, surface: u32, min: (u32, u32), max: (u32, u32)) -> io::Result<()> {
        let r = Request::Limits {
            surface,
            min_width: min.0,
            min_height: min.1,
            max_width: max.0,
            max_height: max.1,
        };
        if let Some(s) = self.surface(surface) {
            s.limits = Some(r);
        }
        self.send(r, None)
    }

    /// Zeroed: black, or clear if it has alpha.
    pub fn new_buffer(&mut self, width: u32, height: u32, alpha: bool) -> io::Result<Buffer> {
        self.next_buffer = self.next_buffer.checked_add(1).ok_or(io::ErrorKind::InvalidInput)?;
        self.create_buffer(self.next_buffer, width, height, alpha)
    }

    /// The same, under a name of the caller's.
    pub fn create_buffer(
        &mut self,
        id: u32,
        width: u32,
        height: u32,
        alpha: bool,
    ) -> io::Result<Buffer> {
        let stride = width.checked_mul(4).ok_or(io::ErrorKind::InvalidInput)?;
        let len = (stride as usize).checked_mul(height as usize).ok_or(io::ErrorKind::InvalidInput)?;
        if len == 0 || id == 0 {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        let memory = Rc::new(Shared::new(len)?);
        let format = if alpha { proto::FORMAT_ARGB8888 } else { proto::FORMAT_XRGB8888 };
        let r = Request::CreateBuffer { buffer: id, width, height, stride, format };
        self.buffers.push((r, memory.clone()));
        self.send(r, Some(memory.as_fd()))?;
        Ok(Buffer { id, width, height, busy: false, memory })
    }

    pub fn destroy_buffer(&mut self, b: Buffer) -> io::Result<()> {
        let Some(i) = self.buffers.iter().position(|(_, m)| Rc::ptr_eq(m, &b.memory)) else {
            return Err(io::ErrorKind::InvalidInput.into());
        };
        self.buffers.remove(i);
        self.send(Request::DestroyBuffer { buffer: b.id }, None)
    }

    pub fn damage(&mut self, surface: u32, x: i32, y: i32, w: i32, h: i32) -> io::Result<()> {
        self.send(Request::Damage { surface, x, y, width: w, height: h }, None)
    }

    /// Show the buffer on the surface.  It is the server's until `Released`
    /// names it, which is to be told to `Buffer::release`.
    pub fn commit(&mut self, surface: u32, b: &mut Buffer, seq: u64) -> io::Result<()> {
        // A program may have more than one Display with the same buffer ids.
        if !self.buffers.iter().any(|(_, m)| Rc::ptr_eq(m, &b.memory)) {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        let s = self.surface(surface).ok_or(io::ErrorKind::InvalidInput)?;
        b.busy = true;
        s.shown = Some((b.id, seq));
        s.size = (b.width, b.height);
        let resize = s.resize;
        self.send(Request::Commit { surface, buffer: b.id, seq, resize }, None)
    }

    /// The next event; None if none has come within `limit`.  Pings are
    /// answered here: a program that asks for events is alive.
    pub fn next(&mut self, limit: Option<Duration>) -> io::Result<Option<Event>> {
        let until = limit.map(|l| now() + l.as_micros() as u64);
        loop {
            let left = until.map(|u| Duration::from_micros(u.saturating_sub(now())));
            let e = match self.made.pop_front() {
                Some(e) => e,
                None => match self.take(left) {
                    Ok(Some(e)) => e,
                    Ok(None) => return Ok(None),
                    Err(e) if is_gone(&e) => {
                        self.recover()?;
                        continue;
                    }
                    Err(e) => return Err(e),
                },
            };
            match e {
                Event::Ping { serial } => {
                    self.send(Request::Pong { serial }, None)?;
                    continue;
                }
                // Too late: nobody waits for it any more.
                Event::Pasted { .. } => continue,
                Event::Clip { version } => self.clip.news(version),
                Event::Scale { percent } => self.screen.scale = percent,
                Event::Resize { surface, serial, .. } => {
                    if let Some(s) = self.surface(surface) {
                        s.resize = serial;
                    }
                }
                Event::Focus { surface, gained, .. } => {
                    if let Some(s) = self.surface(surface) {
                        s.focused = gained;
                    }
                }
                Event::PointerMove { surface, .. } => {
                    if let Some(s) = self.surface(surface) {
                        s.entered = true;
                    }
                }
                Event::PointerLeave { surface, .. } => {
                    if let Some(s) = self.surface(surface) {
                        s.entered = false;
                    }
                }
                Event::Window { window, .. } if !self.windows.contains(&window) => {
                    self.windows.push(window);
                }
                Event::WindowGone { window } => self.windows.retain(|w| *w != window),
                _ => {}
            }
            return Ok(Some(e));
        }
    }

    /// The next event, or the numbers of those of `fds` that can be read,
    /// whichever comes first.  An event that has come is given before them.
    pub fn next_or(
        &mut self,
        fds: &[BorrowedFd],
        limit: Option<Duration>,
    ) -> io::Result<(Option<Event>, Vec<usize>)> {
        if fds.is_empty() {
            return Ok((self.next(limit)?, Vec::new()));
        }
        if let Some(e) = self.next(Some(Duration::ZERO))? {
            return Ok((Some(e), Vec::new()));
        }
        let mut all = vec![PollFd::new(self.stream.as_fd(), true, false)];
        all.extend(fds.iter().map(|f| PollFd::new(*f, true, false)));
        wait(&mut all, limit)?;
        let ready = (0..fds.len()).filter(|i| all[i + 1].readable()).collect();
        Ok((self.next(Some(Duration::ZERO))?, ready))
    }

    /// The next event of this connection.
    fn take(&mut self, limit: Option<Duration>) -> io::Result<Option<Event>> {
        let until = limit.map(|l| now() + l.as_micros() as u64);
        loop {
            while self.have - self.at >= SIZE {
                let mut w = [0; SIZE];
                w.copy_from_slice(&self.buf[self.at..self.at + SIZE]);
                self.at += SIZE;
                match Event::decode(&w) {
                    Some(Event::Error { fault, object }) => {
                        let what = Fault::from_code(fault);
                        return Err(io::Error::other(format!("refused: {what:?}, object {object}")));
                    }
                    Some(Event::Bye) => {
                        return Err(io::Error::other("the display server has been stopped"));
                    }
                    Some(e) => return Ok(Some(e)),
                    None => {} // of a later version
                }
            }
            self.buf.copy_within(self.at..self.have, 0);
            self.have -= self.at;
            self.at = 0;

            let left = until.map(|u| Duration::from_micros(u.saturating_sub(now())));
            let mut fds = [PollFd::new(self.stream.as_fd(), true, false)];
            wait(&mut fds, left)?;
            if !fds[0].readable() {
                if until.is_some_and(|u| now() >= u) {
                    return Ok(None);
                }
                continue;
            }
            let mut none = Vec::new();
            match socket::receive(&self.stream, &mut self.buf[self.have..], &mut none)? {
                0 => return Err(io::ErrorKind::UnexpectedEof.into()),
                n => self.have += n,
            }
        }
    }
}

/// Pixels that the server can show: words 0xAARRGGBB, row after row.
pub struct Buffer {
    id: u32,
    width: u32,
    height: u32,
    busy: bool,
    memory: Rc<Shared>,
}

impl Buffer {
    pub fn id(&self) -> u32 {
        self.id
    }

    pub fn width(&self) -> u32 {
        self.width
    }

    pub fn height(&self) -> u32 {
        self.height
    }

    /// The server may be reading it: to draw now would show half a picture.
    pub fn is_busy(&self) -> bool {
        self.busy
    }

    pub fn release(&mut self, id: u32) {
        if id == self.id {
            self.busy = false;
        }
    }

    pub fn pixels(&mut self) -> &mut [u32] {
        // SAFETY: our mapping, page-aligned, of width * height words; the
        // server has it for reading only, and &mut self keeps us from having
        // it twice.
        unsafe {
            std::slice::from_raw_parts_mut(self.memory.as_ptr().cast(), self.memory.len() / 4)
        }
    }
}

#[cfg(test)]
mod cursor_tests {
    use super::*;
    use std::io::{Read, Write};

    #[test]
    fn no_cursor_request_to_an_older_display() {
        for minor in [3, 6, 7] {
            let (stream, mut server) = UnixStream::pair().unwrap();
            let welcome = Event::Welcome {
                major: 1, minor, width: 800, height: 600, refresh: 0, scale: 100,
            };
            server.write_all(&welcome.encode()).unwrap();
            let mut d = Display::from_stream(stream).unwrap();
            d.create_surface(1, 80, 60).unwrap();
            d.set_cursor(1, Cursor::Text).unwrap();
            d.destroy_surface(1).unwrap();
            let mut next = || {
                let mut buf = [0; SIZE];
                server.read_exact(&mut buf).unwrap();
                Request::decode(&buf).unwrap()
            };
            assert!(matches!(next(), Request::Hello { .. }));
            assert!(matches!(next(), Request::CreateSurface { .. }));
            if minor >= 7 {
                assert_eq!(next(), Request::SetCursor { surface: 1, shape: Cursor::Text });
            }
            assert_eq!(next(), Request::DestroySurface { surface: 1 });
        }
    }
}
