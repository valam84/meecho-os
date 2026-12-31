//! The time of day where the user is.

use std::ffi::{c_char, c_int, c_long};
use std::time::{SystemTime, UNIX_EPOCH};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Time {
    pub year: i32,
    /// From 1.
    pub month: u32,
    pub day: u32,
    /// From Sunday, 0.
    pub weekday: u32,
    pub hour: u32,
    pub minute: u32,
}

/// `struct tm`.
#[repr(C)]
struct Tm {
    sec: c_int,
    min: c_int,
    hour: c_int,
    mday: c_int,
    mon: c_int,
    year: c_int,
    wday: c_int,
    yday: c_int,
    isdst: c_int,
    gmtoff: c_long,
    zone: *const c_char,
}

extern "C" {
    #[cfg_attr(target_os = "netbsd", link_name = "__localtime_r50")]
    fn localtime_r(t: *const i64, tm: *mut Tm) -> *mut Tm;
}

pub fn local_time() -> Time {
    let t = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64);
    let mut tm = Tm {
        sec: 0,
        min: 0,
        hour: 0,
        mday: 1,
        mon: 0,
        year: 70,
        wday: 4,
        yday: 0,
        isdst: 0,
        gmtoff: 0,
        zone: std::ptr::null(),
    };
    // SAFETY: both are of the types the function wants; on failure tm stays
    // what it is.
    unsafe { localtime_r(&t, &mut tm) };
    Time {
        year: tm.year + 1900,
        month: tm.mon as u32 + 1,
        day: tm.mday as u32,
        weekday: tm.wday as u32,
        hour: tm.hour as u32,
        minute: tm.min as u32,
    }
}
