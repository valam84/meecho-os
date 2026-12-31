//! Memory shared between two programs: a memfd_create(2) object, mapped.

use crate::{check, fcntl, memfd_create, mmap, munmap};
use std::ffi::c_int;
use std::fs::File;
use std::io;
use std::os::fd::{AsFd, AsRawFd, BorrowedFd, FromRawFd, OwnedFd};

const F_ADD_SEALS: c_int = 16;
const F_GET_SEALS: c_int = 17;
const SEAL_SHRINK: c_int = 0x2;
const CLOEXEC: u32 = 1;
const ALLOW_SEALING: u32 = 2;
const PROT_READ: c_int = 1;
const PROT_WRITE: c_int = 2;
const MAP_SHARED: c_int = 1;

/// A mapped object.  Another program may have it mapped too and write to it
/// at any moment, so it is given out as a pointer only.
pub struct Shared {
    mapping: Mapping,
    fd: OwnedFd,
}

/// A client mapping. The server keeps no descriptor that it could pass on.
/// VM holds its own reference until munmap.
pub struct Mapping {
    at: *mut u8,
    len: usize,
}

impl Mapping {
    pub fn as_ptr(&self) -> *mut u8 {
        self.at
    }
}

// SAFETY: the mapping belongs to the process, not to a thread, and nothing
// here reads or writes it.
unsafe impl Send for Shared {}

impl Shared {
    /// A new object, zeroed, writable, that will never shrink.
    pub fn new(len: usize) -> io::Result<Shared> {
        // SAFETY: a string with its zero; the descriptor is new and ours.
        let fd = unsafe {
            let fd = check(memfd_create(c"display".as_ptr(), CLOEXEC | ALLOW_SEALING))?;
            OwnedFd::from_raw_fd(fd)
        };
        let file = File::from(fd);
        file.set_len(len as u64)?;
        let fd = OwnedFd::from(file);
        // SAFETY: the request takes a number.
        check(unsafe { fcntl(fd.as_raw_fd(), F_ADD_SEALS, SEAL_SHRINK) })?;
        Self::map(fd, len, PROT_READ | PROT_WRITE)
    }

    /// Another program's object, to read the first `len` bytes of.  Refused
    /// if it is smaller, or could become so: touching pages that have gone
    /// would kill us.
    pub fn import(fd: OwnedFd, len: usize) -> io::Result<Mapping> {
        Self::import_as(fd, len, PROT_READ)
    }

    /// The same, to write to: `Mapping::as_ptr` may be written through.
    pub fn import_writable(fd: OwnedFd, len: usize) -> io::Result<Mapping> {
        Self::import_as(fd, len, PROT_READ | PROT_WRITE)
    }

    fn import_as(fd: OwnedFd, len: usize, prot: c_int) -> io::Result<Mapping> {
        // SAFETY: the request takes nothing.
        let seals = check(unsafe { fcntl(fd.as_raw_fd(), F_GET_SEALS, 0) })?;
        let file = File::from(fd);
        if seals & SEAL_SHRINK == 0 || len == 0 || file.metadata()?.len() < len as u64 {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        Ok(Self::map(OwnedFd::from(file), len, prot)?.mapping)
    }

    /// Our own object, come back from another of our processes.
    pub fn reopen(fd: OwnedFd, len: usize) -> io::Result<Shared> {
        let file = File::from(fd);
        if file.metadata()?.len() < len as u64 {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        Self::map(OwnedFd::from(file), len, PROT_READ | PROT_WRITE)
    }

    fn map(fd: OwnedFd, len: usize, prot: c_int) -> io::Result<Shared> {
        // SAFETY: a new mapping at a place the system chooses.
        let at = unsafe { mmap(std::ptr::null_mut(), len, prot, MAP_SHARED, fd.as_raw_fd(), 0) };
        if at as isize == -1 {
            return Err(io::Error::last_os_error());
        }
        Ok(Shared { mapping: Mapping { at: at.cast(), len }, fd })
    }

    pub fn as_ptr(&self) -> *mut u8 {
        self.mapping.at
    }

    pub fn len(&self) -> usize {
        self.mapping.len
    }

    pub fn is_empty(&self) -> bool {
        self.mapping.len == 0
    }
}

impl Drop for Mapping {
    fn drop(&mut self) {
        // SAFETY: our mapping, and whoever used the pointer borrowed us.
        unsafe { munmap(self.at.cast(), self.len) };
    }
}

impl AsFd for Shared {
    fn as_fd(&self) -> BorrowedFd<'_> {
        self.fd.as_fd()
    }
}
