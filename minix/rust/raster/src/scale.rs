//! The grid shared by a window and its frame. Coordinates are in points at
//! 100%, buffers and input events in whole pixels.

use crate::Rect;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Scale {
    #[default]
    Normal = 4,
    Large = 5,
    Larger = 6,
    Double = 8,
}

impl Scale {
    pub const ALL: [Self; 4] = [Self::Normal, Self::Large, Self::Larger, Self::Double];

    /// Value of MEECHO_SCALE. Only the four supported percentages are valid.
    pub fn parse(value: &str) -> Self {
        match value {
            "125" => Self::Large,
            "150" => Self::Larger,
            "200" => Self::Double,
            _ => Self::Normal,
        }
    }

    pub fn percent(self) -> u32 {
        self as u32 * 25
    }

    pub fn from_percent(percent: u32) -> Option<Self> {
        Self::ALL.into_iter().find(|s| s.percent() == percent)
    }

    pub fn factor(self) -> f32 {
        self as u8 as f32 / 4.0
    }

    /// Snap an edge, rounding halves up even left of the origin.
    pub fn px(self, point: i32) -> i32 {
        let n = (point as i64 * self as i64 + 2).div_euclid(4);
        n.clamp(i32::MIN as i64, i32::MAX as i64) as i32
    }

    /// Inverse of the snapped grid: the last point whose left edge is
    /// at or before this pixel. This also works during a drag outside.
    pub fn point(self, pixel: i32) -> i32 {
        (4 * pixel as i64 + 1).div_euclid(self as i64) as i32
    }

    /// Count the last, possibly partial point of a resized surface.
    pub fn points(self, pixels: i32) -> i32 {
        self.point(pixels.max(0) - 1) + 1
    }

    /// Snap both edges. Adjacent rectangles remain adjacent at any scale.
    pub fn rect(self, r: Rect) -> Rect {
        let (x, y) = (self.px(r.x), self.px(r.y));
        Rect::new(
            x,
            y,
            self.px(r.right()).saturating_sub(x),
            self.px(r.bottom()).saturating_sub(y),
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn snapped_edges_and_hits_agree() {
        for scale in [Scale::Normal, Scale::Large, Scale::Larger, Scale::Double] {
            for p in -2000..2000 {
                let r = scale.rect(Rect::new(p, 0, 1, 1));
                assert_eq!(r.right(), scale.px(p + 1));
                for pixel in r.x..r.right() {
                    assert_eq!(scale.point(pixel), p);
                }
            }
            for w in 0..1920 {
                assert!(scale.px(scale.points(w)) >= w);
                assert!(scale.px(scale.points(w) - 1) < w);
            }
        }
    }

    #[test]
    fn percentages() {
        for s in ["", "100", "124", "-150", "2", "1.5", "125%", "200 ", "abc"] {
            assert_eq!(Scale::parse(s), Scale::Normal);
        }
        for (s, n) in [("125", 125), ("150", 150), ("200", 200)] {
            assert_eq!(Scale::parse(s).px(100), n);
            assert_eq!(Scale::from_percent(n as u32), Some(Scale::parse(s)));
        }
    }
}
