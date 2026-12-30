//! The screen: FBIOC_ATTACH and what goes with it, minix/drivers/video/fb/
//! fb_ioc.h, where the rules are written.

use crate::{check, ioc, ioctl};
use std::ffi::c_ulong;
use std::fs::{File, OpenOptions};
use std::io;
use std::os::fd::{AsFd, AsRawFd, BorrowedFd};
use std::path::Path;

pub const MAX_RECTS: usize = 32;

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Attach {
    addr: u64,
    width: u32,
    height: u32,
    stride: u32,
    format: u32,
    refresh: u32,
    caps: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Rect {
    pub x: i32,
    pub y: i32,
    pub w: u32,
    pub h: u32,
}

#[repr(C)]
struct Present {
    seq: u64,
    n: u32,
    flags: u32,
    rect: [Rect; MAX_RECTS],
}

/// The last frame that has reached the screen; microseconds.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Shown {
    pub seq: u64,
    pub time: u64,
    pub now: u64,
    pub period: u32,
    _pad: u32,
}

const FORMAT_XRGB8888: u32 = 0x3432_5258;
const ATTACH: c_ulong = ioc(true, false, b'V', 0x48, size_of::<Attach>());
const PRESENT: c_ulong = ioc(false, true, b'V', 0x49, size_of::<Present>());
const SHOWN: c_ulong = ioc(true, false, b'V', 0x4a, size_of::<Shown>());

pub struct Screen {
    device: File,
    pixels: *mut u32,
    pub width: u32,
    pub height: u32,
    /// In pixels.
    pub stride: usize,
    /// Thousandths of a hertz, 0 if the driver does not know.
    pub refresh: u32,
    /// Frames change between two refreshes, and `shown` tells when.
    pub vsync: bool,
}

impl Screen {
    pub fn open(path: &Path) -> io::Result<Screen> {
        let device = OpenOptions::new().read(true).write(true).open(path)?;
        let mut a = Attach::default();
        // SAFETY: the request writes a struct of this size.
        check(unsafe { ioctl(device.as_raw_fd(), ATTACH, &mut a) })?;
        if a.format != FORMAT_XRGB8888
            || a.addr == 0
            || a.stride % 4 != 0
            || a.stride / 4 < a.width
            || a.width.max(a.height) > 1 << 15
        {
            return Err(io::Error::other("the driver gives no frame that can be used"));
        }
        Ok(Screen {
            device,
            pixels: a.addr as *mut u32,
            width: a.width,
            height: a.height,
            stride: a.stride as usize / 4,
            refresh: a.refresh,
            vsync: a.caps & 1 != 0,
        })
    }

    /// The frame.  Not to be touched between `present` and `writable`.
    pub fn pixels(&mut self) -> &mut [u32] {
        // SAFETY: the driver has mapped stride * height for as long as the
        // device is open, and only reads it, inside PRESENT and until the
        // device is writable; &mut self keeps us from having it twice.
        unsafe { std::slice::from_raw_parts_mut(self.pixels, self.stride * self.height as usize) }
    }

    /// Show what has been drawn: these rectangles, or everything if there are
    /// none or too many.  False if the driver still has the frame.
    pub fn present(&mut self, seq: u64, rects: impl ExactSizeIterator<Item = Rect>) -> io::Result<bool> {
        let mut p = Present { seq, n: 0, flags: 0, rect: [Rect::default(); MAX_RECTS] };
        if rects.len() <= MAX_RECTS {
            for r in rects {
                p.rect[p.n as usize] = r;
                p.n += 1;
            }
        }
        // SAFETY: the request reads a struct of this size.
        match check(unsafe { ioctl(self.device.as_raw_fd(), PRESENT, &p) }) {
            Ok(_) => Ok(true),
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => Ok(false),
            Err(e) => Err(e),
        }
    }

    pub fn shown(&self) -> io::Result<Shown> {
        let mut s = Shown::default();
        // SAFETY: the request writes a struct of this size.
        check(unsafe { ioctl(self.device.as_raw_fd(), SHOWN, &mut s) })?;
        Ok(s)
    }
}

impl AsFd for Screen {
    fn as_fd(&self) -> BorrowedFd<'_> {
        self.device.as_fd()
    }
}
