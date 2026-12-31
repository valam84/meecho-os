//! A terminal for a program: its two ends, and the program at one of them.

use crate::{check, ioc};
use std::ffi::{c_char, c_int, c_ulong, CStr};
use std::fs::File;
use std::io;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::process::CommandExt;
use std::process::{Child, Command};

extern "C" {
    fn posix_openpt(flags: c_int) -> c_int;
    fn grantpt(fd: c_int) -> c_int;
    fn unlockpt(fd: c_int) -> c_int;
    fn ptsname(fd: c_int) -> *const c_char;
    fn open(path: *const c_char, flags: c_int, ...) -> c_int;
    fn setsid() -> c_int;
}

/// `struct winsize`: rows, columns, and pixels, which nobody asks for.
type Size = [u16; 4];

const NETBSD: bool = cfg!(target_os = "netbsd");
const RDWR: c_int = 2;
const NOCTTY: c_int = if NETBSD { 0x8000 } else { 0x100 };
const TIOCSCTTY: c_ulong = if NETBSD { 0x2000_7461 } else { 0x540e };
const TIOCSWINSZ: c_ulong = if NETBSD { ioc(false, true, b't', 103, 8) } else { 0x5414 };

/// Our end: what is written here has been typed, what is read here is to be
/// shown.
pub struct Pty {
    pub file: File,
}

impl Pty {
    /// Start a program at the other end, which is the terminal it is
    /// controlled by.
    pub fn spawn(mut c: Command, columns: u16, rows: u16) -> io::Result<(Pty, Child)> {
        // SAFETY: a new descriptor is ours, and nobody else's.
        let master = unsafe { OwnedFd::from_raw_fd(check(posix_openpt(RDWR | NOCTTY))?) };
        let fd = master.as_raw_fd();
        // SAFETY: these take a descriptor; the name is valid until the next
        // ptsname, and no other thread is there to ask for one.
        let slave = unsafe {
            check(grantpt(fd))?;
            check(unlockpt(fd))?;
            let name = ptsname(fd);
            if name.is_null() {
                return Err(io::Error::last_os_error());
            }
            OwnedFd::from_raw_fd(check(open(CStr::from_ptr(name).as_ptr(), RDWR | NOCTTY))?)
        };
        let pty = Pty { file: File::from(master) };
        crate::set_nonblocking(fd)?;
        crate::close_on_exec(fd)?;
        crate::close_on_exec(slave.as_raw_fd())?;
        // The size is there before the program can ask.
        set_size(slave.as_raw_fd(), columns, rows)?;
        c.stdin(slave.try_clone()?).stdout(slave.try_clone()?).stderr(slave);
        let own = || {
            // SAFETY: system calls and nothing else, as it must be between
            // fork and exec.
            unsafe {
                check(setsid())?;
                check(crate::ioctl(0, TIOCSCTTY, 0))?;
            }
            Ok(())
        };
        // SAFETY: see above.
        let child = unsafe { c.pre_exec(own) }.spawn()?;
        Ok((pty, child))
    }

    pub fn resize(&self, columns: u16, rows: u16) -> io::Result<()> {
        set_size(self.file.as_raw_fd(), columns, rows)
    }
}

fn set_size(fd: c_int, columns: u16, rows: u16) -> io::Result<()> {
    let size: Size = [rows, columns, 0, 0];
    // SAFETY: the request reads a winsize.
    check(unsafe { crate::ioctl(fd, TIOCSWINSZ, &size) }).map(|_| ())
}
