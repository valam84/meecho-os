//! Movement: a value that goes to where it is wanted like a weight on a
//! spring that never swings over.  It can be sent elsewhere at any moment and
//! goes on from where it is, at the speed it has: nothing ever jumps.

/// How stiff: about 5 / STIFF seconds until it is as good as there.
const STIFF: f32 = 24.0;

#[derive(Clone, Copy, Debug)]
pub struct Spring {
    target: f32,
    /// Where it was at `since`, from the target, and its speed.
    offset: f32,
    speed: f32,
    since: u64,
}

impl Spring {
    pub fn new(from: f32, target: f32, now: u64) -> Spring {
        Spring { target, offset: from - target, speed: 0.0, since: now }
    }

    /// The distance left and the speed.
    fn state(&self, now: u64) -> (f32, f32) {
        let t = now.saturating_sub(self.since) as f32 / 1e6;
        let b = self.speed + STIFF * self.offset;
        let e = (-STIFF * t).exp();
        ((self.offset + b * t) * e, (b - STIFF * (self.offset + b * t)) * e)
    }

    pub fn target(&self) -> f32 {
        self.target
    }

    pub fn at(&self, now: u64) -> f32 {
        self.target + self.state(now).0
    }

    pub fn aim(&mut self, target: f32, now: u64) {
        let (left, speed) = self.state(now);
        *self = Spring { target, offset: left + self.target - target, speed, since: now };
    }

    /// Nearer than `near`, and too slow to leave again.
    pub fn rests(&self, near: f32, now: u64) -> bool {
        let (left, speed) = self.state(now);
        left.abs() < near && speed.abs() < near * STIFF
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn it_arrives_without_swinging_over() {
        let s = Spring::new(100.0, 0.0, 1000);
        let mut last = 100.0;
        for t in (1000..600_000).step_by(10_000) {
            let v = s.at(t);
            assert!((0.0..=last).contains(&v), "{v} after {last}");
            last = v;
        }
        assert!(s.at(200_000) < 10.0 && s.rests(0.5, 400_000) && !s.rests(0.5, 100_000));
    }

    #[test]
    fn a_new_aim_changes_neither_place_nor_speed() {
        let mut s = Spring::new(0.0, 100.0, 0);
        let (at, speed) = (s.at(50_000), s.state(50_000).1);
        s.aim(-50.0, 50_000);
        assert!((s.at(50_000) - at).abs() < 0.001 && (s.state(50_000).1 - speed).abs() < 0.1);
        assert!((s.at(2_000_000) + 50.0).abs() < 0.001);
    }
}
