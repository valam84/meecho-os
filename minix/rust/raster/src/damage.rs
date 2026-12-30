use crate::Rect;

/// How many rectangles there may be; the driver takes 32 (FB_MAX_RECTS).
const MAX: usize = 16;

/// What has changed: a few rectangles, joined where that costs little.
#[derive(Clone, Copy, Debug, Default)]
pub struct Damage {
    rects: [Rect; MAX],
    n: usize,
}

impl Damage {
    pub fn is_empty(&self) -> bool {
        self.n == 0
    }

    pub fn rects(&self) -> &[Rect] {
        &self.rects[..self.n]
    }

    pub fn clear(&mut self) {
        self.n = 0;
    }

    /// Two rectangles become one when what they cover together is no more
    /// than an eighth above what they are, or overlaps would be drawn twice.
    fn worth_joining(a: &Rect, b: &Rect) -> bool {
        let both = a.area() + b.area();
        a.union(b).area() <= both + both / 8
    }

    pub fn add(&mut self, r: Rect) {
        if r.is_empty() {
            return;
        }
        let mut r = r;
        // A joined rectangle may be worth joining with one passed already.
        let mut i = 0;
        while i < self.n {
            if self.rects[i].contains(&r) {
                return;
            }
            if Self::worth_joining(&self.rects[i], &r) {
                r = r.union(&self.rects[i]);
                self.remove(i);
                i = 0;
            } else {
                i += 1;
            }
        }
        if self.n == MAX {
            // With the one that grows the least by it.
            let best = (0..self.n)
                .min_by_key(|&i| self.rects[i].union(&r).area() - self.rects[i].area())
                .unwrap_or(0);
            r = r.union(&self.rects[best]);
            self.remove(best);
            return self.add(r);
        }
        self.rects[self.n] = r;
        self.n += 1;
    }

    fn remove(&mut self, i: usize) {
        self.n -= 1;
        self.rects[i] = self.rects[self.n];
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nothing_is_lost() {
        // A cheap generator is enough: positions, not secrets.
        let mut seed = 1u32;
        let mut next = |n: u32| {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            ((seed >> 16) % n) as i32
        };
        for _ in 0..200 {
            let mut d = Damage::default();
            let mut all = [Rect::default(); 60];
            for r in &mut all {
                *r = Rect::new(next(1000), next(1000), next(90), next(90));
                d.add(*r);
            }
            for r in &all {
                for (x, y) in [(r.x, r.y), (r.right() - 1, r.bottom() - 1)] {
                    let there = d.rects().iter().any(|q| q.has(x, y));
                    assert!(r.is_empty() || there, "{r:?}");
                }
            }
        }
    }

    #[test]
    fn far_ones_stay_apart_and_near_ones_join() {
        let mut d = Damage::default();
        d.add(Rect::new(0, 0, 32, 32));
        d.add(Rect::new(900, 900, 32, 32));
        assert_eq!(d.rects().len(), 2);
        d.add(Rect::new(2, 1, 32, 32));
        assert_eq!(d.rects().len(), 2);
        d.add(Rect::new(0, 0, 1000, 1000));
        assert_eq!(d.rects(), [Rect::new(0, 0, 1000, 1000)]);
    }
}
