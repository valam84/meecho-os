//! The colours that are the shell's own way with the system's.

use meecho_toolkit::theme::{self, sheer};

/// What the server's glass is seen through.
pub fn ground() -> u32 {
    sheer(theme::BACK & 0xff_ffff, 120)
}

/// Text that explains.
pub const SOFT: u32 = 0xb4bed0;

/// Under what the pointer is on, and what is in use.
pub fn warm(alpha: f32) -> u32 {
    sheer(theme::STRONG, (alpha * 255.0) as u32)
}
