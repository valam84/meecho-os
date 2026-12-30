//! Drawing with the processor: rectangles, damage, copying and blending of
//! 32-bit pixels.  No allocation and no clock in here; everything is clipped,
//! so no argument makes it touch memory outside of what it was given.
#![no_std]

mod damage;
pub mod shape;

pub use damage::Damage;

/// A rectangle of pixels; empty if a side is not positive.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

impl Rect {
    pub const fn new(x: i32, y: i32, w: i32, h: i32) -> Rect {
        Rect { x, y, w, h }
    }

    pub fn is_empty(&self) -> bool {
        self.w <= 0 || self.h <= 0
    }

    pub fn right(&self) -> i32 {
        self.x.saturating_add(self.w)
    }

    pub fn bottom(&self) -> i32 {
        self.y.saturating_add(self.h)
    }

    pub fn area(&self) -> i64 {
        if self.is_empty() { 0 } else { self.w as i64 * self.h as i64 }
    }

    pub fn intersect(&self, o: &Rect) -> Rect {
        let (x, y) = (self.x.max(o.x), self.y.max(o.y));
        let r = Rect {
            x,
            y,
            w: self.right().min(o.right()).saturating_sub(x),
            h: self.bottom().min(o.bottom()).saturating_sub(y),
        };
        if self.is_empty() || o.is_empty() || r.is_empty() { Rect::default() } else { r }
    }

    /// The smallest rectangle around both.
    pub fn union(&self, o: &Rect) -> Rect {
        if self.is_empty() {
            return *o;
        }
        if o.is_empty() {
            return *self;
        }
        let (x, y) = (self.x.min(o.x), self.y.min(o.y));
        Rect {
            x,
            y,
            w: self.right().max(o.right()).saturating_sub(x),
            h: self.bottom().max(o.bottom()).saturating_sub(y),
        }
    }

    pub fn contains(&self, o: &Rect) -> bool {
        o.is_empty()
            || (self.x <= o.x
                && self.y <= o.y
                && self.right() >= o.right()
                && self.bottom() >= o.bottom())
    }

    pub fn has(&self, x: i32, y: i32) -> bool {
        x >= self.x && y >= self.y && x < self.right() && y < self.bottom()
    }

    pub fn moved(&self, dx: i32, dy: i32) -> Rect {
        Rect { x: self.x.saturating_add(dx), y: self.y.saturating_add(dy), ..*self }
    }
}

/// Pixels to read.  They may be another process's, which can write to them at
/// any moment: they are only ever read through the pointer, a value at a
/// time, and no reference to them is made.
#[derive(Clone, Copy)]
pub struct Image {
    ptr: *const u32,
    width: i32,
    height: i32,
    stride: usize,
    alpha: bool,
}

impl Image {
    /// # Safety
    /// `ptr` must stay readable for `stride * height` pixels while the image
    /// is used, and `stride` must not be less than `width`.
    pub unsafe fn from_raw(
        ptr: *const u32,
        width: i32,
        height: i32,
        stride: usize,
        alpha: bool,
    ) -> Image {
        Image { ptr, width, height, stride, alpha }
    }

    /// `None` if the pixels are too few.
    pub fn new(pixels: &[u32], width: i32, height: i32, alpha: bool) -> Option<Image> {
        let need = usize::try_from(width).ok()?.checked_mul(usize::try_from(height).ok()?)?;
        (pixels.len() >= need).then_some(Image {
            ptr: pixels.as_ptr(),
            width,
            height,
            stride: width as usize,
            alpha,
        })
    }

    pub fn width(&self) -> i32 {
        self.width
    }

    pub fn height(&self) -> i32 {
        self.height
    }

    pub fn is_opaque(&self) -> bool {
        !self.alpha
    }

    pub fn bounds(&self) -> Rect {
        Rect::new(0, 0, self.width, self.height)
    }
}

/// Pixels to draw into.
pub struct Canvas<'a> {
    pixels: &'a mut [u32],
    width: i32,
    height: i32,
    stride: usize,
}

impl<'a> Canvas<'a> {
    /// `stride` is in pixels.  `None` if they do not fit.
    pub fn new(pixels: &'a mut [u32], width: i32, height: i32, stride: usize) -> Option<Self> {
        let (w, h) = (usize::try_from(width).ok()?, usize::try_from(height).ok()?);
        (stride >= w && pixels.len() >= stride.checked_mul(h)?).then_some(Canvas {
            pixels,
            width,
            height,
            stride,
        })
    }

    pub fn bounds(&self) -> Rect {
        Rect::new(0, 0, self.width, self.height)
    }

    /// The pixels x0..x1 of a row; they must be inside.
    fn row(&mut self, y: i32, x0: i32, x1: i32) -> &mut [u32] {
        let at = y as usize * self.stride;
        &mut self.pixels[at + x0 as usize..at + x1 as usize]
    }

    pub fn fill(&mut self, r: Rect, color: u32) {
        let r = r.intersect(&self.bounds());
        for y in r.y..r.bottom() {
            self.row(y, r.x, r.right()).fill(color);
        }
    }

    /// Give every pixel of `r` a new value from its place and the old one.
    pub fn shade(&mut self, r: Rect, mut f: impl FnMut(i32, i32, u32) -> u32) {
        let r = r.intersect(&self.bounds());
        for y in r.y..r.bottom() {
            for (x, p) in (r.x..).zip(self.row(y, r.x, r.right())) {
                *p = f(x, y, *p);
            }
        }
    }

    /// The image with its corner at (x, y), only the part inside `clip`:
    /// copied if it is opaque, else blended over what is there.
    pub fn draw(&mut self, image: &Image, x: i32, y: i32, clip: Rect) {
        let r = image.bounds().moved(x, y).intersect(&clip).intersect(&self.bounds());
        for row in r.y..r.bottom() {
            let from = (row - y) as usize * image.stride + (r.x - x) as usize;
            let to = self.row(row, r.x, r.right());
            // SAFETY: r is inside the image, so the row is inside the memory
            // from_raw() or new() vouched for; `to` is ours alone.
            unsafe {
                let src = image.ptr.add(from);
                if image.alpha {
                    for (i, d) in to.iter_mut().enumerate() {
                        *d = over(src.add(i).read(), *d);
                    }
                } else {
                    core::ptr::copy_nonoverlapping(src, to.as_mut_ptr(), to.len());
                }
            }
        }
    }
}

/// `src`, premultiplied, over `dst`.
#[inline(always)]
pub fn over(src: u32, dst: u32) -> u32 {
    let keep = 255 - (src >> 24);
    // Two channels at a time; x * keep / 255, rounded.
    let scale = |two: u32| {
        let t = two * keep + 0x0080_0080;
        ((t + ((t >> 8) & 0x00ff_00ff)) >> 8) & 0x00ff_00ff
    };
    let rb = scale(dst & 0x00ff_00ff);
    let ag = scale((dst >> 8) & 0x00ff_00ff);
    // A client may lie about being premultiplied: a sum that does not fit
    // spoils its own colour and nothing else.
    src.wrapping_add(rb | ag << 8)
}

/// A straight colour 0xRRGGBB with coverage 0 to 255, premultiplied.
pub fn premultiply(rgb: u32, alpha: u32) -> u32 {
    let c = |shift: u32| ((rgb >> shift & 0xff) * alpha + 127) / 255;
    alpha << 24 | c(16) << 16 | c(8) << 8 | c(0)
}

/// From `a` to `b`, `t` of 256.
pub fn mix(a: u32, b: u32, t: u32) -> u32 {
    let c = |shift: u32| ((a >> shift & 0xff) * (256 - t) + (b >> shift & 0xff) * t + 128) >> 8;
    c(16) << 16 | c(8) << 8 | c(0)
}

#[cfg(test)]
mod tests {
    use super::*;
    extern crate std;
    use std::vec;

    #[test]
    fn blending_ends() {
        for d in [0u32, 0x0012_3456, 0x00ff_ffff, 0xff80_4020] {
            assert_eq!(over(0, d), d);
            assert_eq!(over(0xff11_2233, d), 0xff11_2233);
        }
        // Half white over black, half black over white.
        assert_eq!(over(0x8080_8080, 0xff00_0000), 0xff80_8080);
        assert_eq!(over(0x8000_0000, 0xffff_ffff), 0xff7f_7f7f);
    }

    /// Against the same thing said slowly, for every alpha and value.
    #[test]
    fn blending_is_exact() {
        for a in 0..=255u32 {
            for v in 0..=255u32 {
                let d = v * 0x0101_0101;
                let want = (v * (255 - a) * 2 + 255) / 510;
                assert_eq!(over(a << 24, d) & 0xff, want, "alpha {a} value {v}");
            }
        }
    }

    #[test]
    fn drawing_is_clipped() {
        let src = vec![7u32; 100];
        let image = Image::new(&src, 10, 10, false).unwrap();
        let mut mem = vec![0u32; 8 * 6];
        let mut c = Canvas::new(&mut mem, 6, 6, 8).unwrap();
        for (x, y) in [(-5, -5), (4, 4), (100, 0), (i32::MAX, i32::MIN), (-10, 0)] {
            c.draw(&image, x, y, Rect::new(0, 0, i32::MAX, i32::MAX));
        }
        // -5..5 and 4..6; the two columns past the width are not touched.
        for y in 0..6 {
            for x in 0..8 {
                let hit = (x < 5 && y < 5) || ((4..6).contains(&x) && y >= 4);
                assert_eq!(mem[y * 8 + x], if hit { 7 } else { 0 }, "{x},{y}");
            }
        }
        assert!(Image::new(&src, 11, 10, false).is_none());
        assert!(Canvas::new(&mut mem, 9, 5, 8).is_none());
        assert!(Canvas::new(&mut mem, 8, 7, 8).is_none());
    }

    #[test]
    fn rectangles() {
        let a = Rect::new(0, 0, 10, 10);
        assert_eq!(a.intersect(&Rect::new(5, 5, 10, 10)), Rect::new(5, 5, 5, 5));
        assert!(a.intersect(&Rect::new(10, 0, 5, 5)).is_empty());
        assert!(a.intersect(&Rect::new(i32::MIN, 0, i32::MAX, 5)).is_empty());
        assert_eq!(a.union(&Rect::new(20, 0, 1, 1)), Rect::new(0, 0, 21, 10));
        assert!(a.contains(&Rect::new(1, 1, 9, 9)) && !a.contains(&Rect::new(1, 1, 10, 9)));
    }
}
