//! What stands behind the server.  `displayd` starts itself once more, as its
//! child, and the child is the server.  If that falls there is another, which
//! finds in the memory they share where the windows were; their programs come
//! back by themselves.  The keeper does nothing else, so that there is little
//! it could fall over; and if somebody ends it, the server ends too.

use displayd::layout::{self, Saved};
use meecho_sys::mem::Shared;
use meecho_sys::{now, socket, wait, warn, PollFd};
use std::io::{self, Read, Write};
use std::os::fd::{AsFd, BorrowedFd, FromRawFd, OwnedFd};
use std::os::unix::net::UnixStream;
use std::process::{Child, Command, ExitCode, ExitStatus};
use std::time::Duration;

/// The argument that makes a server of us.
pub const KEPT: &str = "--kept";

/// So many falls within so many microseconds, and it is given up: the console
/// is of more use than a screen that flickers.
const FALLS: usize = 5;
const WITHIN: u64 = 30_000_000;
/// How often the server is asked whether it is there, and how many questions
/// in a row it may leave open.
const ASK: Duration = Duration::from_secs(5);
const PATIENCE: u32 = 3;

const BYTES: usize = layout::SIZE * 4;

pub fn keep(verbose: bool) -> ExitCode {
    let mut falls: Vec<u64> = Vec::new();
    let memory = match Shared::new(BYTES) {
        Ok(m) => m,
        Err(e) => {
            warn!("displayd: {e}");
            return ExitCode::FAILURE;
        }
    };
    loop {
        let status = match serve(&memory) {
            Ok(s) => s,
            Err(e) => {
                warn!("displayd: cannot start the server: {e}");
                return ExitCode::FAILURE;
            }
        };
        // A server that ends with a code has said why, and would again.
        if let Some(code) = status.code() {
            return ExitCode::from(code as u8);
        }
        let t = now();
        falls.retain(|f| t - f < WITHIN);
        falls.push(t);
        if falls.len() >= FALLS {
            warn!("displayd: the server has fallen {FALLS} times ({status}), that is enough");
            return ExitCode::FAILURE;
        }
        if verbose {
            warn!("displayd: the server has fallen ({status}), here is another");
        }
    }
}

/// Start a server and wait for its end.
fn serve(memory: &Shared) -> io::Result<ExitStatus> {
    let (ours, theirs) = UnixStream::pair()?;
    let mut args = std::env::args_os();
    let name = args.next().unwrap_or("displayd".into());
    let mut child =
        Command::new(name).arg(KEPT).args(args).stdin(OwnedFd::from(theirs)).spawn()?;
    let r = watch(&ours, memory, &mut child);
    if r.is_err() {
        let _ = child.kill();
    }
    let status = child.wait()?;
    r.map(|()| status)
}

/// Until the other end is closed, which only the end of the server does.
fn watch(mut line: &UnixStream, memory: &Shared, child: &mut Child) -> io::Result<()> {
    if let Err(e) = socket::send(line, &[1], Some(memory.as_fd())) {
        // It has ended already; its status tells more.
        return if child.try_wait()?.is_some() { Ok(()) } else { Err(e) };
    }
    let mut open = 0;
    loop {
        let mut fds = [PollFd::new(line.as_fd(), true, false)];
        let since = now();
        wait(&mut fds, Some(ASK))?;
        if fds[0].readable() {
            match line.read(&mut [0; 16]) {
                Ok(0) => return Ok(()),
                Err(e) if e.kind() == io::ErrorKind::ConnectionReset => return Ok(()),
                r => r?,
            };
            open = 0;
        } else if now() - since < ASK.as_micros() as u64 {
            // A signal, or the clock's tick came a little early.
        } else if open >= PATIENCE {
            warn!("displayd: the server hangs");
            child.kill()?;
            return Ok(());
        } else {
            open += 1;
            let _ = line.write(&[1]);
        }
    }
}

/// The server's end of the line to its keeper.
pub struct Leash {
    line: UnixStream,
    memory: Shared,
    /// The number of the last copy of the windows' places.
    copy: u32,
}

impl Leash {
    /// It is our standard input.
    pub fn take() -> io::Result<Leash> {
        // SAFETY: descriptor 0 was made for us by the keeper, and nothing
        // else in this program reads the standard input.
        let line = UnixStream::from(unsafe { OwnedFd::from_raw_fd(0) });
        let mut fds = Vec::new();
        socket::receive(&line, &mut [0], &mut fds)?;
        let fd = fds.pop().ok_or_else(|| io::Error::other("the keeper sent no memory"))?;
        let memory = Shared::reopen(fd, BYTES)?;
        line.set_nonblocking(true)?;
        let mut l = Leash { line, memory, copy: 0 };
        l.copy = l.read().0;
        Ok(l)
    }

    fn read(&self) -> (u32, Vec<Saved>) {
        let at: *const u32 = self.memory.as_ptr().cast();
        // SAFETY: the mapping is of this size and only one server has it at a
        // time; the keeper does not write to it.
        let words = (0..layout::SIZE).map(|i| unsafe { at.add(i).read() });
        layout::read(&words.collect::<Vec<_>>())
    }

    pub fn windows(&self) -> Vec<Saved> {
        self.read().1
    }

    pub fn save(&mut self, windows: &[Saved]) {
        self.copy = self.copy.wrapping_add(1).max(1);
        let (from, words) = layout::write(self.copy, windows);
        let at: *mut u32 = self.memory.as_ptr().cast();
        for (i, w) in words.iter().enumerate() {
            // SAFETY: write() gives no more than half of SIZE at 0 or in the
            // middle.
            unsafe { at.add(from + i).write_volatile(*w) };
        }
    }

    /// "Are you there?"  False if it is the end of the line.
    pub fn answer(&mut self) -> bool {
        match self.line.read(&mut [0; 16]) {
            Ok(0) => false,
            Ok(_) => {
                let _ = self.line.write(&[1]);
                true
            }
            Err(e) => matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted),
        }
    }
}

impl AsFd for Leash {
    fn as_fd(&self) -> BorrowedFd<'_> {
        self.line.as_fd()
    }
}
