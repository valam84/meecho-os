//! A program's side of the display protocol: the connection, and buffers to
//! draw into.  What is drawn, and with what, is the program's own business.

pub use meecho_display_proto::{button, mods, Event, Fault, NOTCH, SUBPIXEL};
pub use meecho_sys::now;

use meecho_display_proto::{self as proto, Request, SIZE};
use meecho_sys::mem::Shared;
use meecho_sys::{socket, wait, PollFd};
use std::io;
use std::os::fd::{AsFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::time::Duration;

/// The screen, as the server told of it.
#[derive(Clone, Copy, Debug)]
pub struct Screen {
    pub width: u32,
    pub height: u32,
    /// Thousandths of a hertz, 0 if nobody knows.
    pub refresh: u32,
}

pub struct Display {
    stream: UnixStream,
    screen: Screen,
    buf: [u8; SIZE * 64],
    at: usize,
    have: usize,
}

impl Display {
    pub fn connect() -> io::Result<Display> {
        let path = std::env::var_os(proto::SOCKET_ENV).unwrap_or(proto::SOCKET.into());
        let stream = UnixStream::connect(path)?;
        let screen = Screen { width: 0, height: 0, refresh: 0 };
        let mut d = Display { stream, screen, buf: [0; SIZE * 64], at: 0, have: 0 };
        d.send(Request::Hello { magic: proto::MAGIC, major: proto::MAJOR, minor: proto::MINOR })?;
        match d.next(None)? {
            Some(Event::Welcome { width, height, refresh, .. }) => {
                d.screen = Screen { width, height, refresh };
                Ok(d)
            }
            _ => Err(io::Error::other("the display server speaks another version")),
        }
    }

    pub fn screen(&self) -> Screen {
        self.screen
    }

    fn send(&mut self, r: Request) -> io::Result<()> {
        self.send_with(r, None)
    }

    fn send_with(&mut self, r: Request, fd: Option<BorrowedFd>) -> io::Result<()> {
        let w = r.encode();
        let mut sent = socket::send(&self.stream, &w, fd)?;
        while sent < w.len() {
            sent += socket::send(&self.stream, &w[sent..], None)?;
        }
        Ok(())
    }

    pub fn create_surface(&mut self, surface: u32, width: u32, height: u32) -> io::Result<()> {
        self.send(Request::CreateSurface { surface, width, height })
    }

    pub fn destroy_surface(&mut self, surface: u32) -> io::Result<()> {
        self.send(Request::DestroySurface { surface })
    }

    /// Zeroed: black, or clear if it has alpha.
    pub fn create_buffer(
        &mut self,
        id: u32,
        width: u32,
        height: u32,
        alpha: bool,
    ) -> io::Result<Buffer> {
        let stride = width.checked_mul(4).ok_or(io::ErrorKind::InvalidInput)?;
        let memory = Shared::new(stride as usize * height as usize)?;
        let format = if alpha { proto::FORMAT_ARGB8888 } else { proto::FORMAT_XRGB8888 };
        let r = Request::CreateBuffer { buffer: id, width, height, stride, format };
        self.send_with(r, Some(memory.as_fd()))?;
        Ok(Buffer { id, width, height, busy: false, memory })
    }

    pub fn destroy_buffer(&mut self, b: Buffer) -> io::Result<()> {
        self.send(Request::DestroyBuffer { buffer: b.id })
    }

    pub fn damage(&mut self, surface: u32, x: i32, y: i32, w: i32, h: i32) -> io::Result<()> {
        self.send(Request::Damage { surface, x, y, width: w, height: h })
    }

    /// Show the buffer on the surface.  It is the server's until `Released`
    /// names it, which is to be told to `Buffer::release`.
    pub fn commit(&mut self, surface: u32, b: &mut Buffer, seq: u64) -> io::Result<()> {
        b.busy = true;
        self.send(Request::Commit { surface, buffer: b.id, seq })
    }

    /// The next event; None if none has come within `limit`.
    pub fn next(&mut self, limit: Option<Duration>) -> io::Result<Option<Event>> {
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
    memory: Shared,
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
