//! The pictures the server draws itself: the background and the pointers.
//! They are made once, when the size of the screen is known, and copied from
//! then on.

use meecho_palette as palette;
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
    pub fn make(width: i32, height: i32, alpha: bool, mut f: impl FnMut(i32, i32) -> u32) -> Picture {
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

/// The background seen through frosted glass: far out of focus, and the
/// surface colour over it.  Every pixel is that of the same place, so a bar
/// is a copy of a part of it.
pub fn glass(p: &Picture) -> Picture {
    /// The blur is worked out on a picture this much smaller.
    const CELL: i32 = 16;
    let (w, h) = (p.width / CELL + 2, p.height / CELL + 2);
    let at = |x: i32, y: i32| (y.clamp(0, h - 1) * w + x.clamp(0, w - 1)) as usize;
    let mut small: Vec<Tone> = (0..h)
        .flat_map(|y| (0..w).map(move |x| (x, y)))
        .map(|(x, y)| {
            let (x, y) = ((x * CELL).min(p.width - 1), (y * CELL).min(p.height - 1));
            // A few pixels stand for all of a cell.
            let mut sum = [0.0; 3];
            for (dx, dy) in [(0, 0), (5, 9), (9, 3), (13, 12)] {
                let (x, y) = ((x + dx).min(p.width - 1), (y + dy).min(p.height - 1));
                let t = tone(p.pixels[(y * p.width + x) as usize]);
                (0..3).for_each(|i| sum[i] += t[i] / 4.0);
            }
            sum
        })
        .collect();
    for (dx, dy) in [(1, 0), (0, 1)].repeat(3) {
        small = (0..h)
            .flat_map(|y| (0..w).map(move |x| (x, y)))
            .map(|(x, y)| {
                let near = [-2, -1, 0, 1, 2].map(|n| small[at(x + n * dx, y + n * dy)]);
                std::array::from_fn(|i| near.iter().map(|t| t[i]).sum::<f32>() / 5.0)
            })
            .collect();
    }
    let ground = tone(palette::SURFACE);
    Picture::make(p.width, p.height, false, |x, y| {
        let (cx, cy) = (x / CELL, y / CELL);
        let (u, v) = ((x % CELL) as f32 / CELL as f32, (y % CELL) as f32 / CELL as f32);
        let up = blend(small[at(cx, cy)], small[at(cx + 1, cy)], u);
        let down = blend(small[at(cx, cy + 1)], small[at(cx + 1, cy + 1)], u);
        // Light of its own colour comes through stronger than it went in.
        let c = blend(up, down, v).map(|v| v * 1.5);
        let d = dither(x, y);
        blend(c, ground, 0.5).iter().fold(0, |rgb, v| rgb << 8 | (v + d).clamp(0.0, 255.0) as u32)
    })
}

pub use meecho_display_proto::Cursor as Shape;

fn symbol(shape: Shape, scale: f32) -> (Picture, (i32, i32)) {
    let mid = (15.0 * scale).ceil() as i32;
    let side = 2 * mid + 1;
    let offset = match shape {
        Shape::Hand => (-3., -10.),
        Shape::Up => (0., -10.),
        Shape::Working | Shape::Help => (-9., -9.),
        _ => (0., 0.),
    };
    let picture = Picture::make(side, side, true, |x, y| {
        let (u, v) = ((x - mid) as f32 / scale, (y - mid) as f32 / scale);
        let line = |a, b| segment(u, v, a, b);
        let ring = |x: f32, y: f32, r: f32| ((u - x).hypot(v - y) - r).abs();
        let d = match shape {
            Shape::Text => u.abs().max(v.abs() - 9.).min((v.abs() - 9.).abs().max(u.abs() - 4.)),
            Shape::Cross => u.abs().min(v.abs()).max(u.abs().max(v.abs()) - 10.),
            Shape::Forbidden => ring(0., 0., 9.).min(line((-6., -6.), (6., 6.))),
            Shape::Wait => ring(0., 0., 9.).min(line((0., -6.), (0., 0.))).min(line((0., 0.), (4., 2.))),
            Shape::Move => {
                let (a, b) = (u.abs().max(v.abs()), u.abs().min(v.abs()));
                b.max(a - 11.).min(segment(a, b, (11., 0.), (7., 4.)))
            }
            Shape::Hand => polygon(u, v, &[(-5., 2.), (-5., -10.), (-2., -10.), (-2., -3.),
                (2., -3.), (8., 0.), (7., 7.), (5., 11.), (-3., 11.), (-10., 2.), (-9., 0.)]),
            Shape::Up => polygon(u, v, &[(0., -10.), (7., -2.), (2., -2.), (2., 9.),
                (-2., 9.), (-2., -2.), (-7., -2.)]),
            Shape::Working | Shape::Help => {
                let arrow = polygon(u, v, &[(-9., -9.), (-9., 8.), (-5., 4.), (-2., 10.),
                    (1., 9.), (-2., 2.), (3., 2.)]);
                let badge = if shape == Shape::Working {
                    ring(7., -5., 4.)
                } else {
                    ring(7., -6., 3.).max(v + 6.).min(line((10., -6.), (7., -2.)))
                        .min(line((7., 1.), (7., 1.)))
                };
                arrow.min(badge)
            }
            _ => unreachable!(),
        };
        let outline = premultiply(palette::BRIGHT, coverage((d - 1.9) * scale));
        over(premultiply(palette::INK, coverage((d - 0.9) * scale)), outline)
    });
    (picture, (mid + (offset.0 * scale) as i32, mid + (offset.1 * scale) as i32))
}

/// The arrow, or two of them with their backs to each other.
pub fn pointer(shape: Shape, screen_height: i32) -> (Picture, (i32, i32)) {
    // As large as it is on a screen of 1080 lines, and never too small to see.
    let scale = (screen_height as f32 / 1080.0).max(0.8) * 1.15 * crate::paint::scale().factor();
    let turn = match shape {
        Shape::Arrow => return arrow(scale),
        Shape::Wide => (1.0, 0.0),
        Shape::High => (0.0, 1.0),
        Shape::Falling => (0.707, 0.707),
        Shape::Rising => (0.707, -0.707),
        Shape::Hidden => return (Picture::make(1, 1, true, |_, _| 0), (0, 0)),
        _ => return symbol(shape, scale),
    };
    let points: Vec<(f32, f32)> = [(11.0, 0.0), (5.2, 5.2), (5.2, 1.3), (-5.2, 1.3), (-5.2, 5.2),
        (-11.0, 0.0), (-5.2, -5.2), (-5.2, -1.3), (5.2, -1.3), (5.2, -5.2)]
        .iter()
        .map(|(x, y)| ((x * turn.0 - y * turn.1) * scale, (x * turn.1 + y * turn.0) * scale))
        .collect();
    let middle = (14.0 * scale).ceil();
    let side = middle as i32 * 2 + 1;
    let p = Picture::make(side, side, true, |x, y| {
        body(x as f32 - middle, y as f32 - middle, &points, scale)
    });
    (p, (middle as i32, middle as i32))
}

/// A soft shadow below, a light edge, a dark body.
fn body(u: f32, v: f32, points: &[(f32, f32)], scale: f32) -> u32 {
    let d = polygon(u, v, points);
    let far = polygon(u - scale, v - 1.6 * scale, points) / (3.0 * scale);
    let shadow = premultiply(0, ((1.0 - far).clamp(0.0, 1.0).powi(2) * 90.0) as u32);
    let edge = over(premultiply(palette::BRIGHT, coverage(d - 0.8 * scale)), shadow);
    over(premultiply(mix(palette::INK, 0, 80), coverage(d + 0.7 * scale)), edge)
}

/// The pointer: its picture and the pixel of it that points.
fn arrow(scale: f32) -> (Picture, (i32, i32)) {
    const SHAPE: [(f32, f32); 7] =
        [(0., 0.), (0., 17.), (4.1, 13.2), (6.9, 19.6), (9.6, 18.4), (6.8, 12.2), (12.2, 12.2)];
    let points = SHAPE.map(|(x, y)| (x * scale, y * scale));
    let margin = (4.0 * scale).ceil();
    let (w, h) = ((12.2 * scale + 2.0 * margin) as i32 + 1, (19.6 * scale + 2.0 * margin) as i32 + 1);
    let p = Picture::make(w, h, true, |x, y| {
        body(x as f32 + 0.5 - margin, y as f32 + 0.5 - margin, &points, scale)
    });
    (p, (margin as i32, margin as i32))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_pointer_points() {
        let (p, (x, y)) = pointer(Shape::Arrow, 1080);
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
