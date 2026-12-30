//! Shapes with smooth edges, from their distance functions: how far a point
//! is from the edge, negative inside.  Slow next to a copy, so what is drawn
//! this way is drawn once and kept.

/// Coverage of a pixel, 0 to 255, from the distance of its centre.
pub fn coverage(distance: f32) -> u32 {
    ((0.5 - distance).clamp(0.0, 1.0) * 255.0 + 0.5) as u32
}

fn hypot(x: f32, y: f32) -> f32 {
    sqrt(x * x + y * y)
}

/// core has no square root of its own on stable.
pub fn sqrt(v: f32) -> f32 {
    if v <= 0.0 {
        return 0.0;
    }
    // The exponent halved is within 4 %; three steps of Newton are exact.
    let mut r = f32::from_bits((v.to_bits() >> 1) + 0x1fbd_1df5);
    for _ in 0..3 {
        r = 0.5 * (r + v / r);
    }
    r
}

/// A rectangle around (cx, cy), half its sides hx and hy, corners of radius r.
pub fn round_rect(x: f32, y: f32, cx: f32, cy: f32, hx: f32, hy: f32, r: f32) -> f32 {
    let qx = (x - cx).abs() - hx + r;
    let qy = (y - cy).abs() - hy + r;
    hypot(qx.max(0.0), qy.max(0.0)) + qx.max(qy).min(0.0) - r
}

/// The distance to a line from a to b.
pub fn segment(x: f32, y: f32, a: (f32, f32), b: (f32, f32)) -> f32 {
    let (px, py) = (x - a.0, y - a.1);
    let (bx, by) = (b.0 - a.0, b.1 - a.1);
    let len = bx * bx + by * by;
    let t = if len > 0.0 { ((px * bx + py * by) / len).clamp(0.0, 1.0) } else { 0.0 };
    hypot(px - bx * t, py - by * t)
}

/// A polygon, its corners in order.
pub fn polygon(x: f32, y: f32, points: &[(f32, f32)]) -> f32 {
    let mut d = f32::MAX;
    let mut inside = false;
    let mut prev = match points.last() {
        Some(p) => *p,
        None => return d,
    };
    for &p in points {
        d = d.min(segment(x, y, prev, p));
        if (p.1 > y) != (prev.1 > y)
            && x < (prev.0 - p.0) * (y - p.1) / (prev.1 - p.1) + p.0
        {
            inside = !inside;
        }
        prev = p;
    }
    if inside { -d } else { d }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn distances() {
        for v in [0.0001f32, 0.5, 2.0, 144.0, 1e9] {
            assert!((sqrt(v) / v.sqrt_std() - 1.0).abs() < 1e-5, "{v}");
        }
        assert!((round_rect(0.0, 0.0, 0.0, 0.0, 10.0, 5.0, 2.0) + 5.0).abs() < 1e-4);
        assert!((round_rect(14.0, 0.0, 0.0, 0.0, 10.0, 5.0, 2.0) - 4.0).abs() < 1e-4);
        let square = [(0.0, 0.0), (4.0, 0.0), (4.0, 4.0), (0.0, 4.0)];
        assert!((polygon(2.0, 2.0, &square) + 2.0).abs() < 1e-4);
        assert!((polygon(7.0, 2.0, &square) - 3.0).abs() < 1e-4);
        assert_eq!((coverage(-1.0), coverage(0.0), coverage(1.0)), (255, 128, 0));
    }

    trait SqrtStd {
        fn sqrt_std(self) -> f32;
    }
    impl SqrtStd for f32 {
        fn sqrt_std(self) -> f32 {
            extern crate std;
            std::primitive::f32::sqrt(self)
        }
    }
}
