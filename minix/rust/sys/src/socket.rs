//! Unix sockets that carry descriptors, and who is at the other end.

use crate::check;
use std::ffi::{c_int, c_uint, c_void};
use std::io;
use std::os::fd::{AsRawFd, BorrowedFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::net::UnixStream;

#[repr(C)]
struct IoVec {
    base: *mut c_void,
    len: usize,
}

#[repr(C)]
struct MsgHdr {
    name: *mut c_void,
    name_len: c_uint,
    iov: *mut IoVec,
    iov_len: c_int,
    control: *mut c_void,
    control_len: c_uint,
    flags: c_int,
}

#[repr(C)]
struct PeerId {
    pid: c_int,
    uid: u32,
    gid: u32,
}

extern "C" {
    fn sendmsg(fd: c_int, m: *const MsgHdr, flags: c_int) -> isize;
    fn recvmsg(fd: c_int, m: *mut MsgHdr, flags: c_int) -> isize;
    fn getsockopt(fd: c_int, level: c_int, name: c_int, v: *mut c_void, len: *mut c_uint) -> c_int;
    fn geteuid() -> u32;
}

const SOL_SOCKET: c_int = 0xffff;
const SCM_RIGHTS: c_int = 1;
const MSG_CTRUNC: c_int = 0x20;
const MSG_NOSIGNAL: c_int = 0x400;
const MSG_CMSG_CLOEXEC: c_int = 0x800;
const LOCAL_PEEREID: c_int = 3;

/// The header of control data, aligned: length, level, type.
const HEAD: usize = 16;
/// The most descriptors taken with one read.
const MAX_FDS: usize = 16;

#[repr(C, align(8))]
struct Control([u8; HEAD + MAX_FDS * 4]);

fn word(b: &[u8], at: usize) -> u32 {
    u32::from_ne_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

/// Send, with a descriptor if there is one: it goes with the first byte.
pub fn send(s: &UnixStream, bytes: &[u8], fd: Option<BorrowedFd>) -> io::Result<usize> {
    let mut control = Control([0; HEAD + MAX_FDS * 4]);
    let mut iov = IoVec { base: bytes.as_ptr() as *mut c_void, len: bytes.len() };
    let mut m = MsgHdr {
        name: std::ptr::null_mut(),
        name_len: 0,
        iov: &mut iov,
        iov_len: 1,
        control: std::ptr::null_mut(),
        control_len: 0,
        flags: 0,
    };
    if let Some(fd) = fd {
        let c = &mut control.0;
        c[0..4].copy_from_slice(&(HEAD as u32 + 4).to_ne_bytes());
        c[4..8].copy_from_slice(&SOL_SOCKET.to_ne_bytes());
        c[8..12].copy_from_slice(&SCM_RIGHTS.to_ne_bytes());
        c[HEAD..HEAD + 4].copy_from_slice(&fd.as_raw_fd().to_ne_bytes());
        m.control = c.as_mut_ptr().cast();
        m.control_len = HEAD as c_uint + 8;
    }
    // SAFETY: m describes `bytes` and `control`, both alive, only read.
    let n = unsafe { sendmsg(s.as_raw_fd(), &m, MSG_NOSIGNAL) };
    if n < 0 { Err(io::Error::last_os_error()) } else { Ok(n as usize) }
}

/// Receive; descriptors that came along go to `fds`, in the order they were
/// sent.  Ok(0) is the end.
pub fn receive(s: &UnixStream, buf: &mut [u8], fds: &mut impl Extend<OwnedFd>) -> io::Result<usize> {
    let mut control = Control([0; HEAD + MAX_FDS * 4]);
    let mut iov = IoVec { base: buf.as_mut_ptr().cast(), len: buf.len() };
    let mut m = MsgHdr {
        name: std::ptr::null_mut(),
        name_len: 0,
        iov: &mut iov,
        iov_len: 1,
        control: control.0.as_mut_ptr().cast(),
        control_len: control.0.len() as c_uint,
        flags: 0,
    };
    // SAFETY: m describes `buf` and `control`, both alive and ours to write.
    let n = unsafe { recvmsg(s.as_raw_fd(), &mut m, MSG_CMSG_CLOEXEC) };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }

    let got = &control.0[..(m.control_len as usize).min(control.0.len())];
    let mut at = 0;
    while at + HEAD <= got.len() {
        let len = word(got, at) as usize;
        if len < HEAD || at + len > got.len() {
            break;
        }
        if word(got, at + 4) as c_int == SOL_SOCKET && word(got, at + 8) as c_int == SCM_RIGHTS {
            fds.extend((at + HEAD..at + len - 3).step_by(4).map(|i| {
                // SAFETY: the kernel has just made this descriptor for us.
                unsafe { OwnedFd::from_raw_fd(word(got, i) as RawFd) }
            }));
        }
        at += (len + 7) & !7;
    }
    if m.flags & MSG_CTRUNC != 0 {
        return Err(io::Error::other("more descriptors than are taken at once"));
    }
    Ok(n as usize)
}

/// Credentials recorded by the local socket service at connect time.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Peer {
    pub pid: i32,
    pub uid: u32,
}

pub fn effective_uid() -> u32 {
    // SAFETY: geteuid only answers.
    unsafe { geteuid() }
}

/// The process at the other end, if it is our own user's or root's.
pub fn trusted_peer(s: &UnixStream) -> io::Result<Option<Peer>> {
    let mut id = PeerId { pid: 0, uid: u32::MAX, gid: 0 };
    let mut len = size_of::<PeerId>() as c_uint;
    // SAFETY: the option writes a struct of this size.
    unsafe {
        let v = (&mut id as *mut PeerId).cast();
        check(getsockopt(s.as_raw_fd(), 0, LOCAL_PEEREID, v, &mut len))?;
    }
    if len as usize != size_of::<PeerId>() || id.pid <= 1 || id.uid == u32::MAX {
        return Ok(None);
    }
    Ok((id.uid == 0 || id.uid == effective_uid()).then_some(Peer { pid: id.pid, uid: id.uid }))
}
