//! The input server's devices, <minix/input.h>: every keyboard as one and
//! every mouse as one.  One reader each.

use crate::{check, ioc, ioctl};
use std::ffi::c_ulong;
use std::fs::{File, OpenOptions};
use std::io::{self, Read};
use std::os::fd::{AsFd, AsRawFd, BorrowedFd};
use std::path::Path;

pub const PAGE_DESKTOP: u16 = 0x01;
pub const PAGE_KEY: u16 = 0x07;
pub const PAGE_BUTTON: u16 = 0x09;

pub const DESKTOP_X: u16 = 0x30;
pub const DESKTOP_Y: u16 = 0x31;
pub const DESKTOP_WHEEL: u16 = 0x38;

pub const FLAG_RELATIVE: u16 = 0x04;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RawEvent {
    /// Microseconds of CLOCK_MONOTONIC.
    pub time: u64,
    pub page: u16,
    pub code: u16,
    pub value: i32,
    pub flags: u16,
    pub device: u16,
}

/// Bytes of a struct input_event.
const EVENT: usize = 20;
/// As many as are taken at once.
pub const BATCH: usize = 64;

pub struct Device {
    file: File,
    buf: [u8; EVENT * BATCH],
}

pub const LED_NUM: u32 = 1;
pub const LED_CAPS: u32 = 2;

const SET_LEDS: c_ulong = ioc(false, true, b'k', 2, 4);

impl Device {
    pub fn open(path: &Path) -> io::Result<Device> {
        let file = OpenOptions::new().read(true).open(path)?;
        Ok(Device { file, buf: [0; EVENT * BATCH] })
    }

    /// What has come, at least one event: it waits if there is none.  An
    /// error means the device has gone.
    pub fn read(&mut self) -> io::Result<impl Iterator<Item = RawEvent> + '_> {
        let n = self.file.read(&mut self.buf)?;
        if n < EVENT {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        Ok(self.buf[..n].chunks_exact(EVENT).map(parse))
    }

    pub fn set_leds(&self, leds: u32) -> io::Result<()> {
        // SAFETY: the request reads one word.
        check(unsafe { ioctl(self.file.as_raw_fd(), SET_LEDS, &leds) }).map(|_| ())
    }
}

fn parse(b: &[u8]) -> RawEvent {
    let half = |i: usize| u16::from_ne_bytes([b[i], b[i + 1]]);
    let word = |i: usize| u32::from_ne_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
    RawEvent {
        page: half(0),
        code: half(2),
        value: word(4) as i32,
        flags: half(8),
        device: half(10),
        time: word(12) as u64 | (word(16) as u64) << 32,
    }
}

impl AsFd for Device {
    fn as_fd(&self) -> BorrowedFd<'_> {
        self.file.as_fd()
    }
}
