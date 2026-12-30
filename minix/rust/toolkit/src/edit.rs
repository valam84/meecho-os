//! A line of text being edited: no drawing here.

/// Where the cursor is and what is selected are byte offsets, always between
/// two characters.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Field {
    text: String,
    cursor: usize,
    /// The other end of the selection; the same as the cursor: none.
    anchor: usize,
    /// How far the text has been moved to the left, in pixels.
    pub(crate) scroll: i32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
    Char,
    Word,
    End,
}

impl Field {
    pub fn new(text: &str) -> Field {
        let mut f = Field::default();
        f.set(text);
        f
    }

    pub fn text(&self) -> &str {
        &self.text
    }

    pub fn is_empty(&self) -> bool {
        self.text.is_empty()
    }

    /// Another text, the cursor at its end.
    pub fn set(&mut self, text: &str) {
        self.text = text.chars().filter(|c| !c.is_control()).collect();
        (self.cursor, self.anchor) = (self.text.len(), self.text.len());
        self.scroll = 0;
    }

    pub fn cursor(&self) -> usize {
        self.cursor
    }

    pub fn selection(&self) -> std::ops::Range<usize> {
        self.cursor.min(self.anchor)..self.cursor.max(self.anchor)
    }

    pub fn selected(&self) -> &str {
        &self.text[self.selection()]
    }

    /// Put the cursor at `at`; the selection stays where it began if `keep`.
    pub fn go(&mut self, at: usize, keep: bool) {
        let mut at = at.min(self.text.len());
        while !self.text.is_char_boundary(at) {
            at -= 1;
        }
        self.cursor = at;
        if !keep {
            self.anchor = at;
        }
    }

    /// Select from `from` to `to`, the cursor at `to`.
    pub fn select(&mut self, from: usize, to: usize) {
        self.go(from, false);
        self.go(to, true);
    }

    pub fn select_all(&mut self) {
        self.select(0, self.text.len());
    }

    /// The word around `at`.
    pub fn select_word(&mut self, at: usize) {
        self.go(at, false);
        let at = self.cursor;
        let word = |c: char| c.is_alphanumeric() || c == '_';
        let from = self.text[..at].rfind(|c| !word(c)).map_or(0, |i| {
            i + self.text[i..].chars().next().map_or(0, char::len_utf8)
        });
        let to = self.text[at..].find(|c| !word(c)).map_or(self.text.len(), |i| at + i);
        self.select(from, to);
    }

    fn target(&self, step: Step, back: bool) -> usize {
        let at = self.cursor;
        let (before, after) = self.text.split_at(at);
        match (step, back) {
            (Step::Char, true) => at - before.chars().next_back().map_or(0, char::len_utf8),
            (Step::Char, false) => at + after.chars().next().map_or(0, char::len_utf8),
            (Step::Word, true) => {
                let word = before.trim_end_matches(|c: char| !c.is_alphanumeric());
                word.trim_end_matches(char::is_alphanumeric).len()
            }
            (Step::Word, false) => {
                let rest = after.trim_start_matches(|c: char| !c.is_alphanumeric());
                self.text.len() - rest.trim_start_matches(char::is_alphanumeric).len()
            }
            (Step::End, true) => 0,
            (Step::End, false) => self.text.len(),
        }
    }

    pub fn step(&mut self, step: Step, back: bool, keep: bool) {
        let chosen = self.selection();
        // Without Shift an arrow leaves the selection at its end.
        if !keep && step == Step::Char && !chosen.is_empty() {
            return self.go(if back { chosen.start } else { chosen.end }, false);
        }
        self.go(self.target(step, back), keep);
    }

    /// In place of what is selected.
    pub fn insert(&mut self, text: &str) {
        let r = self.selection();
        let clean: String = text.chars().filter(|c| !c.is_control()).collect();
        self.text.replace_range(r.clone(), &clean);
        self.go(r.start + clean.len(), false);
    }

    /// The selection, or what a step from the cursor covers.
    pub fn erase(&mut self, step: Step, back: bool) {
        if self.selection().is_empty() {
            self.go(self.target(step, back), true);
        }
        self.insert("");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn typing_and_erasing() {
        let mut f = Field::new("Мой файл.txt");
        f.step(Step::End, true, false);
        f.step(Step::Word, false, false);
        f.insert("\n!");
        assert_eq!(f.text(), "Мой! файл.txt");
        f.erase(Step::Char, true);
        f.erase(Step::Char, false);
        assert_eq!(f.text(), "Мойфайл.txt");
        f.select_word(3);
        assert_eq!(f.selected(), "Мойфайл");
        f.insert("ё");
        assert_eq!((f.text(), f.cursor()), ("ё.txt", 2));
        f.step(Step::Word, false, true);
        assert_eq!(f.selected(), ".txt");
        f.step(Step::Char, true, false);
        assert_eq!((f.cursor(), f.selected()), (2, ""));
        f.erase(Step::Word, true);
        assert_eq!(f.text(), ".txt");
        f.erase(Step::Word, true);
        f.select_all();
        f.erase(Step::Char, false);
        assert!(f.is_empty());
        f.erase(Step::Char, false);
        f.go(9, false);
        assert_eq!(f.cursor(), 0);
    }

    #[test]
    fn nothing_breaks_a_character() {
        let (mut f, mut seed) = (Field::new("жук £ 9"), 5u32);
        for _ in 0..20_000 {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            let r = seed >> 16;
            let step = [Step::Char, Step::Word, Step::End][r as usize % 3];
            match r / 3 % 6 {
                0 => f.go(r as usize / 64 % 40, r & 8 != 0),
                1 | 2 => f.step(step, r & 16 != 0, r & 32 != 0),
                3 if f.text().len() < 60 => f.insert("ы €\tz"),
                4 => f.select_word(r as usize / 64 % 40),
                _ => f.erase(step, r & 16 != 0),
            }
            assert!(f.text().is_char_boundary(f.cursor()) && f.selected().len() <= f.text().len());
        }
    }
}
