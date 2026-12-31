//! What the display programs need of the system and Rust's standard library
//! does not have: the frame buffer driver, the input devices, the network
//! interfaces, descriptors
//! over a socket, memory objects and poll(2).  All of the workspace's calls
//! into C are here.

pub mod fb;
pub mod input;
pub mod mem;
pub mod net;
pub mod pty;
pub mod socket;
pub mod time;

/// `eprintln!`, but a message that cannot be written is only lost:
/// `eprintln!` panics, and a full disk under a log would end the server.
#[macro_export]
macro_rules! warn {
    ($($a:tt)*) => {{
        use std::io::Write as _;
        let _ = writeln!(std::io::stderr(), $($a)*);
    }};
}

/// `println!` in the same way.
#[macro_export]
macro_rules! say {
    ($($a:tt)*) => {{
        use std::io::Write as _;
        let _ = writeln!(std::io::stdout(), $($a)*);
    }};
}

use std::ffi::{c_char, c_int, c_long, c_uint, c_ulong, c_void};
use std::io;
use std::os::fd::{AsRawFd, BorrowedFd, RawFd};
use std::time::Duration;

#[repr(C)]
struct TimeSpec {
    sec: i64,
    nsec: c_long,
}

extern "C" {
    #[cfg_attr(target_os = "netbsd", link_name = "__clock_gettime50")]
    fn clock_gettime(clock: c_int, t: *mut TimeSpec) -> c_int;
    fn poll(fds: *mut PollFd, n: c_uint, ms: c_int) -> c_int;
    fn ioctl(fd: c_int, request: c_ulong, ...) -> c_int;
    fn fcntl(fd: c_int, cmd: c_int, ...) -> c_int;
    fn mmap(at: *mut c_void, len: usize, prot: c_int, flags: c_int, fd: c_int, off: i64)
        -> *mut c_void;
    fn munmap(at: *mut c_void, len: usize) -> c_int;
    fn memfd_create(name: *const c_char, flags: c_uint) -> c_int;
    fn kill(pid: c_int, signal: c_int) -> c_int;
}

fn check(r: c_int) -> io::Result<c_int> {
    if r < 0 { Err(io::Error::last_os_error()) } else { Ok(r) }
}

const NONBLOCK: c_int = if cfg!(target_os = "netbsd") { 4 } else { 0x800 };

fn set_nonblocking(fd: RawFd) -> io::Result<()> {
    const F_SETFL: c_int = 4;
    // The access mode is no matter here: it cannot be changed.
    // SAFETY: takes numbers.
    check(unsafe { fcntl(fd, F_SETFL, NONBLOCK) }).map(|_| ())
}

fn close_on_exec(fd: RawFd) -> io::Result<()> {
    const F_SETFD: c_int = 2;
    // SAFETY: takes numbers.
    check(unsafe { fcntl(fd, F_SETFD, 1) }).map(|_| ())
}

/// The number of a request on `len` bytes: `_IOW` with `write`, `_IOR` with
/// `read` (<sys/ioccom.h>; the length has twelve bits).
const fn ioc(read: bool, write: bool, group: u8, nr: u8, len: usize) -> c_ulong {
    assert!(len < 0x1000);
    (if read { 0x4000_0000 } else { 0 })
        | (if write { 0x8000_0000 } else { 0 })
        | (len as c_ulong) << 16
        | (group as c_ulong) << 8
        | nr as c_ulong
}

/// Microseconds of CLOCK_MONOTONIC: the clock of every event and frame.
pub fn now() -> u64 {
    let mut t = TimeSpec { sec: 0, nsec: 0 };
    let clock = if cfg!(target_os = "netbsd") { 3 } else { 1 };
    // SAFETY: t is a timespec to be written.
    unsafe { clock_gettime(clock, &mut t) };
    t.sec as u64 * 1_000_000 + t.nsec as u64 / 1000
}

/// End a process that does not listen.  Only a single one, and never init.
pub fn kill_process(pid: c_int) -> io::Result<()> {
    if pid <= 1 {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    const SIGKILL: c_int = 9;
    // SAFETY: takes numbers.
    check(unsafe { kill(pid, SIGKILL) }).map(|_| ())
}

/// One descriptor to wait for.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct PollFd {
    fd: RawFd,
    events: i16,
    revents: i16,
}

const POLLIN: i16 = 0x1;
const POLLOUT: i16 = 0x4;

impl PollFd {
    pub fn new(fd: BorrowedFd, read: bool, write: bool) -> PollFd {
        PollFd {
            fd: fd.as_raw_fd(),
            events: if read { POLLIN } else { 0 } | if write { POLLOUT } else { 0 },
            revents: 0,
        }
    }

    /// Readable, or closed or broken: a read tells which.
    pub fn readable(&self) -> bool {
        self.revents & !POLLOUT != 0
    }

    pub fn writable(&self) -> bool {
        self.revents & POLLOUT != 0
    }
}

/// Wait until something is ready, no longer than `limit`.  A signal is not an
/// error, just an end to the waiting.
pub fn wait(fds: &mut [PollFd], limit: Option<Duration>) -> io::Result<()> {
    let ms = match limit {
        None => -1,
        // Up, or the last part of a millisecond would be spent spinning.
        Some(d) => d.as_micros().div_ceil(1000).min(1 << 30) as c_int,
    };
    // SAFETY: the kernel writes revents of the entries given, no more.
    let r = unsafe { poll(fds.as_mut_ptr(), fds.len() as c_uint, ms) };
    match check(r) {
        Err(e) if e.kind() == io::ErrorKind::Interrupted => {
            fds.iter_mut().for_each(|f| f.revents = 0);
            Ok(())
        }
        r => r.map(|_| ()),
    }
}
