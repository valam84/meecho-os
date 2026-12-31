//! What everything looks like, in one place.  Colours are the system's.

use meecho_palette as p;
use meecho_raster::premultiply;

/// Opaque.
pub const fn solid(rgb: u32) -> u32 {
    0xff00_0000 | rgb
}

/// `rgb`, `alpha` of 255 of it.
pub fn sheer(rgb: u32, alpha: u32) -> u32 {
    premultiply(rgb, alpha)
}

pub const BACK: u32 = solid(p::INK);
pub const PANEL: u32 = solid(p::SURFACE);
pub const SUNKEN: u32 = solid(p::INK_DEEP);
pub const LINE: u32 = solid(p::LINE);
pub const TEXT: u32 = p::TEXT;
pub const STRONG: u32 = p::BRIGHT;
pub const QUIET: u32 = p::MUTED;
pub const FAINT: u32 = p::DIM;
pub const ACCENT: u32 = p::ACCENT;
pub const ACCENT_DEEP: u32 = p::ACCENT_DEEP;
pub const DANGER: u32 = p::RED;
pub const GOOD: u32 = p::GREEN;
pub const WARN: u32 = p::YELLOW;

/// Of buttons and fields.
pub const RADIUS: i32 = 6;
/// The height of a button, a field, a line of a menu.
pub const CONTROL: i32 = 32;
/// The height of a line of a list.
pub const ROW: i32 = 28;
/// Between things that belong together, and around groups.
pub const GAP: i32 = 8;
pub const MARGIN: i32 = 16;

/// Read once when a window opens. All theme dimensions stay in points.
///
/// Only for what is drawn without a server, and with one that has no scale.
pub fn scale() -> crate::Scale {
    crate::Scale::parse(&std::env::var("MEECHO_SCALE").unwrap_or_default())
}
