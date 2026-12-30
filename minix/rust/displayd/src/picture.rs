//! The two pictures the server draws itself: the background and the pointer.
//! Both are made once, when the size of the screen is known, and copied from
//! then on.

use crate::palette;
use meecho_raster::shape::{coverage, polygon, segment};
use meecho_raster::{mix, over, premultiply, Image, Rect};

/// Pixels and their size.
pub struct Picture {
    pixels: Vec<u32>,
    width: i32,
    height: i32,
    alpha: bool,
}

impl Picture {
    fn make(width: i32, height: i32, alpha: bool, mut f: impl FnMut(i32, i32) -> u32) -> Picture {
        let pixels = (0..height).flat_map(|y| (0..width).map(move |x| (x, y)));
        Picture { pixels: pixels.map(|(x, y)| f(x, y)).collect(), width, height, alpha }
    }

    pub fn image(&self) -> Image {
        Image::new(&self.pixels, self.width, self.height, self.alpha)
            .expect("a picture has its pixels")
    }
}

/// The threshold of a pixel, 0 to 1: a gradient this slow has steps of one
/// level that are tens of pixels wide, and the eye finds their edges unless
/// they are broken up.  (Interleaved gradient noise, by J. Jimenez.)
fn dither(x: i32, y: i32) -> f32 {
    let v = 0.067_110_56 * x as f32 + 0.005_837_15 * y as f32;
    (52.982_918 * v.fract()).fract()
}

/// Red, green and blue, 0 to 255, not rounded yet.
type Tone = [f32; 3];

fn tone(rgb: u32) -> Tone {
    [16, 8, 0].map(|s| (rgb >> s & 0xff) as f32)
}

fn blend(a: Tone, b: Tone, t: f32) -> Tone {
    std::array::from_fn(|i| a[i] + (b[i] - a[i]) * t)
}

/// 1 in the middle, 0 from `radius` on, smooth at both ends.
fn glow(x: f32, y: f32, at: (f32, f32), radius: f32) -> f32 {
    let d = ((x - at.0).powi(2) + (y - at.1).powi(2)) / (radius * radius);
    (1.0 - d.min(1.0)).powi(3)
}

/// Night, with a blue light above and a violet one below, and the name.
pub fn background(width: i32, height: i32) -> Picture {
    let (w, h) = (width as f32, height as f32);
    let (ink, deep) = (tone(palette::INK), tone(palette::INK_DEEP));
    let (blue, violet) = (tone(palette::ACCENT_DEEP), tone(palette::MAGENTA));
    let mut p = Picture::make(width, height, false, |px, py| {
        let (x, y) = (px as f32 / w, py as f32 / h);
        let wide = x * w / h;
        let mut c = blend(ink, deep, (0.35 * x + 0.65 * y).clamp(0.0, 1.0));
        c = blend(c, blue, 0.85 * glow(wide, y, (0.74 * w / h, -0.05), 1.05));
        c = blend(c, violet, 0.16 * glow(wide, y, (0.12 * w / h, 1.1), 0.95));
        let d = dither(px, py);
        c.iter().fold(0, |rgb, v| rgb << 8 | (v + d).clamp(0.0, 255.0) as u32)
    });
    name(&mut p);
    p
}

/// MEECHO in strokes of one width, in the middle of the picture.
fn name(p: &mut Picture) {
    // Letters in a box one high, their advance after them; O and C are arcs.
    enum Part {
        Line(f32, f32, f32, f32),
        /// Around (0.5, 0.5), open to the right; the sine of half the opening.
        Arc(f32),
    }
    use Part::{Arc, Line};
    let m = [Line(0., 1., 0., 0.), Line(0., 0., 0.45, 0.62), Line(0.45, 0.62, 0.9, 0.), Line(0.9, 0., 0.9, 1.)];
    let e = [Line(0., 0., 0., 1.), Line(0., 0., 0.62, 0.), Line(0., 0.5, 0.54, 0.5), Line(0., 1., 0.62, 1.)];
    let h = [Line(0., 0., 0., 1.), Line(0.78, 0., 0.78, 1.), Line(0., 0.5, 0.78, 0.5)];
    let letters: [(&[Part], f32); 6] =
        [(&m, 0.9), (&e, 0.62), (&e, 0.62), (&[Arc(0.6)], 0.9), (&h, 0.78), (&[Arc(0.)], 1.)];

    const GAP: f32 = 0.42;
    let size = (p.height as f32 * 0.075).max(16.0);
    let stroke = size * 0.045;
    let long: f32 = letters.iter().map(|l| l.1 + GAP).sum::<f32>() - GAP;
    let mut left = (p.width as f32 - long * size) / 2.0;
    let top = (p.height as f32 - size) / 2.0;

    for (n, (parts, advance)) in letters.iter().enumerate() {
        let color = if n == 5 { palette::ACCENT } else { palette::BRIGHT };
        let margin = stroke + 2.0;
        let place = Rect::new(
            (left - margin) as i32,
            (top - margin) as i32,
            (size * 1.1 + 2.0 * margin) as i32,
            (size + 2.0 * margin) as i32,
        )
        .intersect(&Rect::new(0, 0, p.width, p.height));
        for y in place.y..place.bottom() {
            for x in place.x..place.right() {
                let (u, v) = (x as f32 + 0.5 - left, y as f32 + 0.5 - top);
                let d = parts.iter().map(|part| match *part {
                    Line(ax, ay, bx, by) => {
                        segment(u, v, (ax * size, ay * size), (bx * size, by * size))
                    }
                    Arc(open) => {
                        let (cu, cv) = (u - size / 2.0, v - size / 2.0);
                        let ring = ((cu * cu + cv * cv).sqrt() - size / 2.0).abs();
                        let end = (size / 2.0 * (1.0 - open * open).sqrt(), size / 2.0 * open);
                        if cu > 0.0 && cv.abs() * end.0 < cu * end.1 {
                            segment(cu, cv.abs(), end, end)
                        } else {
                            ring
                        }
                    }
                });
                let d = d.fold(f32::MAX, f32::min) - stroke;
                let at = (y * p.width + x) as usize;
                p.pixels[at] = over(premultiply(color, coverage(d)), p.pixels[at]) & 0xff_ffff;
            }
        }
        left += (advance + GAP) * size;
    }
}

/// The pointer: its picture and the pixel of it that points.
pub fn pointer(screen_height: i32) -> (Picture, (i32, i32)) {
    const SHAPE: [(f32, f32); 7] =
        [(0., 0.), (0., 17.), (4.1, 13.2), (6.9, 19.6), (9.6, 18.4), (6.8, 12.2), (12.2, 12.2)];
    // As large as it is on a screen of 1080 lines, and never too small to see.
    let scale = (screen_height as f32 / 1080.0).max(0.8) * 1.15;
    let points = SHAPE.map(|(x, y)| (x * scale, y * scale));
    let margin = (4.0 * scale).ceil();
    let (w, h) = ((12.2 * scale + 2.0 * margin) as i32 + 1, (19.6 * scale + 2.0 * margin) as i32 + 1);
    let p = Picture::make(w, h, true, |x, y| {
        let (u, v) = (x as f32 + 0.5 - margin, y as f32 + 0.5 - margin);
        let d = polygon(u, v, &points);
        // A soft shadow below, a light edge, a dark body.
        let far = polygon(u - scale, v - 1.6 * scale, &points) / (3.0 * scale);
        let shadow = premultiply(0, ((1.0 - far).clamp(0.0, 1.0).powi(2) * 90.0) as u32);
        let edge = over(premultiply(palette::BRIGHT, coverage(d - 0.8 * scale)), shadow);
        over(premultiply(mix(palette::INK, 0, 80), coverage(d + 0.7 * scale)), edge)
    });
    (p, (margin as i32, margin as i32))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_pointer_points() {
        let (p, (x, y)) = pointer(1080);
        let at = |x: i32, y: i32| p.pixels[(y * p.width + x) as usize];
        assert!(at(x, y + 1) >> 24 > 200, "the tip is there");
        assert_eq!(at(p.width - 1, 0) >> 24, 0, "the corner is empty");
        // Premultiplied: no colour is above its alpha.
        assert!(p.pixels.iter().all(|v| [0, 8, 16].iter().all(|s| v >> s & 0xff <= v >> 24)));
    }

    #[test]
    fn the_background_fits_any_screen() {
        for (w, h) in [(1920, 1080), (640, 480), (1, 1), (3, 2000)] {
            let p = background(w, h);
            assert_eq!(p.image().bounds(), Rect::new(0, 0, w, h));
        }
    }
}
