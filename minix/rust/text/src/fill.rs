//! From an outline to coverage.  Each edge leaves in the pixels it crosses
//! how much of them is to the right of it; the sum along a row is then what
//! the shape covers, exactly.

use crate::font::{Outline, Point};
use crate::Glyph;

/// No glyph is drawn larger than this; a broken file may ask for it.
const MAX_SIDE: f32 = 1024.0;

struct Fill {
    width: usize,
    height: usize,
    sum: Vec<f32>,
}

impl Fill {
    /// An edge between two points inside the picture.
    fn line(&mut self, a: (f32, f32), b: (f32, f32)) {
        if a.1 == b.1 {
            return;
        }
        let (sign, top, bottom) = if a.1 < b.1 { (1.0, a, b) } else { (-1.0, b, a) };
        let slope = (bottom.0 - top.0) / (bottom.1 - top.1);
        let mut x = top.0;
        for y in top.1 as usize..(bottom.1.ceil() as usize).min(self.height) {
            let from = top.1.max(y as f32);
            let to = bottom.1.min(y as f32 + 1.0);
            let next = x + slope * (to - from);
            self.span(y, x.min(next), x.max(next), sign * (to - from));
            x = next;
        }
    }

    /// Part of an edge inside one row, from x0 to x1, `d` high.
    fn span(&mut self, y: usize, x0: f32, x1: f32, d: f32) {
        let row = &mut self.sum[y * self.width..][..self.width];
        let (first, last) = (x0 as usize, (x1.ceil() as usize).max(x0 as usize + 1));
        let mut put = |x: usize, v: f32| {
            if let Some(p) = row.get_mut(x) {
                *p += v;
            }
        };
        if last == first + 1 {
            // In one pixel: its part to the right of the middle of the edge.
            let mid = (x0 + x1) / 2.0 - first as f32;
            put(first, d * (1.0 - mid));
            put(last, d * mid);
            return;
        }
        // The area to the right of the edge grows along the pixels it goes
        // through; each gets by how much more than its neighbour it has.
        let per = d / (x1 - x0);
        let mut before = 0.0;
        for x in first..last {
            let (l, r) = (x0.max(x as f32), x1.min(x as f32 + 1.0));
            // The height gained up to l, and inside of this pixel.
            let covered = per * (l - x0) + per * (r - l) * (x as f32 + 1.0 - (l + r) / 2.0);
            put(x, covered - before);
            before = covered;
        }
        put(last, d - before);
    }

    fn curve(&mut self, a: (f32, f32), pull: (f32, f32), b: (f32, f32)) {
        // Its distance from a straight line tells how many of them it takes.
        let bend = ((a.0 - 2.0 * pull.0 + b.0).powi(2) + (a.1 - 2.0 * pull.1 + b.1).powi(2)).sqrt();
        let n = ((bend * 2.5).sqrt().ceil() as u32).clamp(1, 32);
        let mut prev = a;
        for i in 1..=n {
            let t = i as f32 / n as f32;
            let at = |a: f32, p: f32, b: f32| {
                (1.0 - t) * (1.0 - t) * a + 2.0 * t * (1.0 - t) * p + t * t * b
            };
            let next = if i == n { b } else { (at(a.0, pull.0, b.0), at(a.1, pull.1, b.1)) };
            self.line(prev, next);
            prev = next;
        }
    }

    /// Between two points that only pull there is one on the curve, unsaid.
    fn contour(&mut self, points: &[Point], place: impl Fn(&Point) -> (f32, f32)) {
        let n = points.len();
        if n < 2 {
            return;
        }
        let half = |a: (f32, f32), b: (f32, f32)| ((a.0 + b.0) / 2.0, (a.1 + b.1) / 2.0);
        let first = points.iter().position(|p| p.on);
        let start = match first {
            Some(i) => place(&points[i]),
            None => half(place(&points[n - 1]), place(&points[0])),
        };
        let skip = first.map_or(0, |i| i + 1);
        let (mut at, mut pull) = (start, None);
        for i in 0..n - first.is_some() as usize {
            let p = &points[(skip + i) % n];
            let here = place(p);
            match (pull, p.on) {
                (None, true) => {
                    self.line(at, here);
                    at = here;
                }
                (None, false) => pull = Some(here),
                (Some(c), true) => {
                    self.curve(at, c, here);
                    (at, pull) = (here, None);
                }
                (Some(c), false) => {
                    let mid = half(c, here);
                    self.curve(at, c, mid);
                    (at, pull) = (mid, Some(here));
                }
            }
        }
        match pull {
            Some(c) => self.curve(at, c, start),
            None => self.line(at, start),
        }
    }
}

/// The glyph at `scale` pixels a unit, moved right by `shift` of a pixel.
pub(crate) fn glyph(outline: &Outline, scale: f32, shift: f32) -> Glyph {
    let all = || outline.iter().flatten();
    let bound = |f: fn(f32, f32) -> f32, v: fn(&Point) -> f32| all().map(v).reduce(f);
    let bounds = (
        bound(f32::min, |p| p.x),
        bound(f32::max, |p| p.x),
        bound(f32::min, |p| -p.y),
        bound(f32::max, |p| -p.y),
    );
    let blank = Glyph { coverage: Vec::new(), x: 0, y: 0, width: 0 };
    let (Some(x0), Some(x1), Some(y0), Some(y1)) = bounds else { return blank };
    let (left, top) = ((x0 * scale + shift).floor(), (y0 * scale).floor());
    let (w, h) = ((x1 * scale + shift).ceil() - left + 1.0, (y1 * scale).ceil() - top);
    if !(1.0..=MAX_SIDE).contains(&w) || !(1.0..=MAX_SIDE).contains(&h) {
        return blank;
    }
    let (width, height) = (w as usize, h as usize);
    let mut f = Fill { width, height, sum: vec![0.0; width * height] };
    for c in outline {
        f.contour(c, |p| {
            let (x, y) = (p.x * scale + shift - left, -p.y * scale - top);
            (x.clamp(0.0, w), y.clamp(0.0, h))
        });
    }
    let mut coverage = Vec::with_capacity(width * height);
    for row in f.sum.chunks_exact(width) {
        let mut covered = 0.0;
        coverage.extend(row.iter().map(|d| {
            covered += d;
            (f32::abs(covered).min(1.0) * 255.0 + 0.5) as u8
        }));
    }
    Glyph { coverage, x: left as i32, y: top as i32, width: width as i32 }
}
