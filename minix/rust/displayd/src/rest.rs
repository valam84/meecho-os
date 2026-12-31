//! The screen while nobody is there: it darkens, and until somebody comes
//! nothing is drawn at all.

/// How long it takes to go dark, in microseconds: enough to see it and to
/// touch the mouse.
const FADE: u64 = 1_500_000;

/// Behind a closed lid the clock goes on and no program does.  A look at the
/// clock that comes so much later than it was meant to had that in between.
const NAP: u64 = 5_000_000;

/// Finds out that the machine has slept.
pub struct Nap {
    /// When the next look was to be at the latest.
    due: Option<u64>,
}

impl Nap {
    pub const fn new() -> Nap {
        Nap { due: None }
    }

    /// The clock will be looked at again by `due`, or whenever.
    pub fn expect(&mut self, now: u64, due: Option<u64>) {
        self.due = due.map(|d| d.max(now));
    }

    /// The machine has slept since `expect`.
    pub fn is_over(&mut self, now: u64) -> bool {
        self.due.take().is_some_and(|d| now >= d + NAP)
    }
}

#[derive(Default)]
pub struct Rest {
    /// After so long without input, in microseconds; 0: never.
    limit: u64,
    /// The last input, or when the waiting began.
    since: Option<u64>,
    /// Of the picture, 255: none.
    shade: u32,
    /// The black frame has been drawn.
    drawn: bool,
}

impl Rest {
    pub fn set(&mut self, seconds: u32, now: u64) {
        self.limit = seconds as u64 * 1_000_000;
        self.since = Some(self.since.unwrap_or(0).max(now));
    }

    pub fn seconds(&self) -> u32 {
        (self.limit / 1_000_000) as u32
    }

    /// Somebody is there.  What the shade was until now.
    pub fn stir(&mut self, time: u64) -> u32 {
        self.since = Some(self.since.unwrap_or(0).max(time));
        self.drawn = false;
        std::mem::take(&mut self.shade)
    }

    /// True if the picture is to be drawn anew.
    pub fn tick(&mut self, now: u64) -> bool {
        let since = *self.since.get_or_insert(now);
        if self.limit == 0 || self.is_dark() {
            return false;
        }
        let over = now.saturating_sub(since).saturating_sub(self.limit);
        let shade = (over.min(FADE) * 255 / FADE) as u32;
        std::mem::replace(&mut self.shade, shade) != shade
    }

    pub fn moves(&self) -> bool {
        self.shade > 0 && !self.is_dark()
    }

    /// When it begins to darken.  A little later, or there would be nothing
    /// to see yet and no reason to come back.
    pub fn deadline(&self) -> Option<u64> {
        let waits = self.limit > 0 && self.shade == 0;
        self.since.filter(|_| waits).map(|t| t + self.limit + FADE / 200)
    }

    pub fn shade(&self) -> u32 {
        self.shade
    }

    pub fn is_dark(&self) -> bool {
        self.shade == 255
    }

    /// Dark, and the screen shows it: there is nothing to draw.
    pub fn sleeps(&self) -> bool {
        self.drawn
    }

    pub fn has_drawn(&mut self) {
        self.drawn = self.is_dark();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_nap_is_what_nobody_asked_for() {
        let mut nap = Nap::new();
        assert!(!nap.is_over(1 << 40));
        nap.expect(1_000, Some(60_000_000));
        assert!(!nap.is_over(64_999_999));
        nap.expect(1_000, Some(60_000_000));
        assert!(nap.is_over(65_000_000));
        // Told once.
        assert!(!nap.is_over(99_000_000));
        // What was due long ago is due now.
        nap.expect(50_000_000, Some(1));
        assert!(!nap.is_over(50_000_100));
        // Whoever waits for nothing in particular may wait long.
        nap.expect(1_000, None);
        assert!(!nap.is_over(1 << 40));
    }
}
