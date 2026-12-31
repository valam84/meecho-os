//! What stands behind the server.  `displayd` starts itself once more, as its
//! child, and the child is the server.  If that falls there is another, which
//! finds in the memory they share where the windows were and what was in the
//! clipboard; their programs come
//! back by themselves.  The keeper does nothing else, so that there is little
//! it could fall over; and if somebody ends it, the server ends too.

use displayd::layout::{self, Saved};
use meecho_display_proto::CLIP_MAX;
use meecho_sys::mem::Shared;
use meecho_sys::{now, socket, wait, warn, PollFd};
use std::cell::Cell;
use std::io::{self, Read, Write};
use std::os::fd::{AsFd, BorrowedFd, FromRawFd, OwnedFd};
use std::os::unix::net::UnixStream;
use std::path::Path;
use std::process::{Child, Command, ExitCode, ExitStatus};
use std::sync::atomic::{fence, Ordering};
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

/// The windows' places, then two words: the scale, in percent, and after how
/// many seconds the screen goes dark; then the length of the text in the clipboard, another, and the text.
const SCALE: usize = layout::SIZE * 4;
const REST: usize = SCALE + 4;
const CLIP: usize = REST + 4;
const TEXT: usize = CLIP + 4;
const BYTES: usize = TEXT + CLIP_MAX;

// On the private socketpair only. The server asks after bind, and again
// if there is no registered shell. A question can cross a watchdog ping.
const PING: u8 = 1;
const SHELL: u8 = 2;

/// The keeper, which survives a server crash, is also the shell's parent.
/// Only reap (and thus release its pid) when asked for a fresh identity.
struct Shell<'a> {
    socket: &'a Path,
    child: Option<Child>,
    falls: Vec<u64>,
}

impl Shell<'_> {
    fn ensure(&mut self) -> io::Result<u32> {
        if let Some(child) = &mut self.child {
            if child.try_wait()?.is_none() {
                return Ok(child.id());
            }
            self.child = None;
            let t = now();
            self.falls.retain(|f| t - f < WITHIN);
            self.falls.push(t);
        }
        if self.falls.len() >= FALLS {
            return Ok(0);
        }
        // Never resolve a privileged program through a client's PATH.
        let child = Command::new("/usr/bin/shell")
            .arg(KEPT)
            .env(meecho_display_proto::SOCKET_ENV, self.socket)
            .spawn()?;
        let pid = child.id();
        self.child = Some(child);
        Ok(pid)
    }
}

impl Drop for Shell<'_> {
    fn drop(&mut self) {
        if let Some(child) = &mut self.child {
            let _ = child.kill();
            let _ = child.wait();
        }
    }
}

pub fn keep(verbose: bool, desktop: Option<&Path>) -> ExitCode {
    let mut shell = desktop.map(|socket| Shell { socket, child: None, falls: Vec::new() });
    let mut falls: Vec<u64> = Vec::new();
    let memory = match Shared::new(BYTES) {
        Ok(m) => m,
        Err(e) => {
            warn!("displayd: {e}");
            return ExitCode::FAILURE;
        }
    };
    loop {
        let status = match serve(&memory, &mut shell) {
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
fn serve(memory: &Shared, shell: &mut Option<Shell>) -> io::Result<ExitStatus> {
    let (ours, theirs) = UnixStream::pair()?;
    let mut args = std::env::args_os();
    let name = args.next().unwrap_or("displayd".into());
    let mut child =
        Command::new(name).arg(KEPT).args(args).stdin(OwnedFd::from(theirs)).spawn()?;
    let r = watch(&ours, memory, &mut child, shell);
    if r.is_err() {
        let _ = child.kill();
    }
    let status = child.wait()?;
    r.map(|()| status)
}

/// Until the other end is closed, which only the end of the server does.
fn watch(
    mut line: &UnixStream,
    memory: &Shared,
    child: &mut Child,
    shell: &mut Option<Shell>,
) -> io::Result<()> {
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
            let mut byte = [0];
            match line.read(&mut byte) {
                Ok(0) => return Ok(()),
                Err(e) if e.kind() == io::ErrorKind::ConnectionReset => return Ok(()),
                r => r?,
            };
            if byte[0] == SHELL {
                let pid = match shell.as_mut().map(Shell::ensure) {
                    Some(Ok(pid)) => pid,
                    Some(Err(e)) => {
                        warn!("displayd: cannot start the shell: {e}");
                        0
                    }
                    None => 0,
                };
                line.write_all(&[SHELL])?;
                line.write_all(&pid.to_le_bytes())?;
            }
            open = 0;
        } else if now() - since < ASK.as_micros() as u64 {
            // A signal, or the clock's tick came a little early.
        } else if open >= PATIENCE {
            warn!("displayd: the server hangs");
            child.kill()?;
            return Ok(());
        } else {
            open += 1;
            let _ = line.write(&[PING]);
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

    /// The user's choice; 0 until there is one.
    pub fn scale(&self) -> u32 {
        self.word(SCALE).get()
    }

    pub fn save_scale(&mut self, percent: u32) {
        self.word(SCALE).set(percent);
    }

    pub fn rest(&self) -> u32 {
        self.word(REST).get()
    }

    pub fn save_rest(&mut self, seconds: u32) {
        self.word(REST).set(seconds);
    }

    fn word(&self, at: usize) -> &Cell<u32> {
        assert!(at % 4 == 0 && at < CLIP);
        // SAFETY: the mapping has BYTES bytes for as long as we have it, and
        // only one server, of one thread, uses it at a time.
        unsafe { &*self.memory.as_ptr().add(at).cast() }
    }

    /// There is no text while it is being written.
    pub fn save_clip(&mut self, text: &[u8]) {
        let len = text.len().min(CLIP_MAX);
        let at = self.memory.as_ptr();
        // SAFETY: the mapping has BYTES bytes, CLIP is a multiple of 4, and
        // nobody else uses it.
        unsafe {
            let n: *mut u32 = at.add(CLIP).cast();
            n.write_volatile(0);
            fence(Ordering::SeqCst);
            at.add(TEXT).copy_from_nonoverlapping(text.as_ptr(), len);
            fence(Ordering::SeqCst);
            n.write_volatile(len as u32);
        }
    }

    pub fn clip(&self) -> Vec<u8> {
        let at = self.memory.as_ptr();
        // SAFETY: as above.
        unsafe {
            let len = at.add(CLIP).cast::<u32>().read() as usize;
            std::slice::from_raw_parts(at.add(TEXT), len.min(CLIP_MAX)).to_vec()
        }
    }

    /// No client can write to this line. A zero pid means no shell.
    pub fn shell(&mut self) -> io::Result<Option<socket::Peer>> {
        self.line.write_all(&[SHELL])?;
        loop {
            let mut byte = [0];
            self.line.read_exact(&mut byte)?;
            match byte[0] {
                PING => self.line.write_all(&[PING])?,
                SHELL => {
                    let mut bytes = [0; 4];
                    self.line.read_exact(&mut bytes)?;
                    let pid = i32::from_le_bytes(bytes);
                    return Ok((pid > 1).then(|| socket::Peer { pid, uid: socket::effective_uid() }));
                }
                _ => return Err(io::ErrorKind::InvalidData.into()),
            }
        }
    }

    /// "Are you there?"  False if it is the end of the line.
    pub fn answer(&mut self) -> bool {
        match self.line.read(&mut [0; 16]) {
            Ok(0) => false,
            Ok(_) => {
                let _ = self.line.write(&[PING]);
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
