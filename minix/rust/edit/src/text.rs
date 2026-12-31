//! Lines of text being edited, and the way back: no drawing here.

use std::ops::Range;

/// A tab goes on to the next multiple of this.
pub const TAB: usize = 8;
/// Of changes that can be taken back.
const KEPT: usize = 10_000;
/// And how many bytes they may hold.
const HELD: usize = 64 << 20;

/// A line, and a byte in it, between two characters.
pub type Spot = (usize, usize);

/// `gone` was where `new` is now.
#[derive(Clone, Debug)]
struct Change {
    at: Spot,
    gone: String,
    new: String,
    /// Cursor and anchor before it.
    before: (Spot, Spot),
    /// Goes and comes back with the one before it.
    joined: bool,
    number: u64,
}

pub struct Text {
    /// Never none.
    lines: Vec<String>,
    cursor: Spot,
    /// The other end of the selection.
    anchor: Spot,
    /// The column that up and down keep to.
    want: Option<usize>,
    done: Vec<Change>,
    undone: Vec<Change>,
    held: usize,
    number: u64,
    /// The number of the last change when it was written to the disk.
    saved: u64,
    /// Typing goes on: it is taken back in one piece.
    typing: bool,
}

impl Default for Text {
    fn default() -> Text {
        Text::new("")
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
    Char,
    Word,
    Line,
    /// So many lines.
    Lines(usize),
    /// To the first letter of the line or the very start; to its end.
    Edge,
    All,
}

fn is_word(c: char) -> bool {
    c.is_alphanumeric() || c == '_'
}

/// Where `new` ends if it begins at `at`.
fn end_of(at: Spot, new: &str) -> Spot {
    match new.rfind('\n') {
        Some(i) => (at.0 + new.matches('\n').count(), new.len() - i - 1),
        None => (at.0, at.1 + new.len()),
    }
}

/// How wide the text is before the byte `to`.
pub fn columns(line: &str, to: usize) -> usize {
    line[..to].chars().fold(0, |n, c| if c == '\t' { (n / TAB + 1) * TAB } else { n + 1 })
}

/// The byte nearest to the column `x`, a tab's middle counted in halves.
pub fn byte_at(line: &str, x: usize) -> usize {
    let mut n = 0;
    for (i, c) in line.char_indices() {
        let next = if c == '\t' { (n / TAB + 1) * TAB } else { n + 1 };
        if x < next {
            return if 2 * (x - n) >= next - n && next - n > 1 { i + 1 } else { i };
        }
        n = next;
    }
    line.len()
}

impl Text {
    pub fn new(text: &str) -> Text {
        Text {
            lines: text.split('\n').map(String::from).collect(),
            cursor: (0, 0),
            anchor: (0, 0),
            want: None,
            done: Vec::new(),
            undone: Vec::new(),
            held: 0,
            number: 0,
            saved: 0,
            typing: false,
        }
    }

    pub fn lines(&self) -> &[String] {
        &self.lines
    }

    pub fn cursor(&self) -> Spot {
        self.cursor
    }

    pub fn selection(&self) -> Range<Spot> {
        self.cursor.min(self.anchor)..self.cursor.max(self.anchor)
    }

    pub fn part(&self, r: Range<Spot>) -> String {
        let (a, b) = (r.start, r.end);
        if a.0 == b.0 {
            return self.lines[a.0][a.1..b.1].into();
        }
        let mut s = self.lines[a.0][a.1..].to_owned();
        for l in &self.lines[a.0 + 1..b.0] {
            s.push('\n');
            s.push_str(l);
        }
        s.push('\n');
        s.push_str(&self.lines[b.0][..b.1]);
        s
    }

    pub fn selected(&self) -> String {
        self.part(self.selection())
    }

    pub fn is_changed(&self) -> bool {
        self.done.last().map_or(0, |c| c.number) != self.saved
    }

    pub fn set_saved(&mut self) {
        self.saved = self.done.last().map_or(0, |c| c.number);
        self.typing = false;
    }

    /// It is on no disk, whatever is taken back.
    pub fn set_unsaved(&mut self) {
        self.saved = u64::MAX;
    }

    /// The nearest place that there is.
    fn valid(&self, (line, byte): Spot) -> Spot {
        let line = line.min(self.lines.len() - 1);
        let mut byte = byte.min(self.lines[line].len());
        while !self.lines[line].is_char_boundary(byte) {
            byte -= 1;
        }
        (line, byte)
    }

    /// Put the cursor there; the selection stays where it began if `keep`.
    pub fn go(&mut self, to: Spot, keep: bool) {
        self.cursor = self.valid(to);
        if !keep {
            self.anchor = self.cursor;
        }
        (self.want, self.typing) = (None, false);
    }

    pub fn select(&mut self, from: Spot, to: Spot) {
        self.go(from, false);
        self.go(to, true);
    }

    pub fn select_all(&mut self) {
        self.select((0, 0), (usize::MAX, usize::MAX));
    }

    /// The word there, or what else is between two words.
    pub fn word(&self, at: Spot) -> Range<Spot> {
        let (l, at) = self.valid(at);
        let line = &self.lines[l];
        let kind = |c: char| (is_word(c), c.is_whitespace());
        let Some(k) = line[at..].chars().next().or(line[..at].chars().next_back()).map(kind) else {
            return (l, at)..(l, at);
        };
        let from = line[..at].trim_end_matches(|c| kind(c) == k).len();
        let to = line.len() - line[at..].trim_start_matches(|c| kind(c) == k).len();
        (l, from)..(l, to)
    }

    fn target(&mut self, step: Step, back: bool) -> Spot {
        let (l, at) = self.cursor;
        let line = &self.lines[l];
        let last = self.lines.len() - 1;
        let lines = |n: usize| if back { l.saturating_sub(n) } else { (l + n).min(last) };
        match step {
            Step::Char | Step::Word if back && at == 0 => {
                if l == 0 { (0, 0) } else { (l - 1, self.lines[l - 1].len()) }
            }
            Step::Char | Step::Word if !back && at == line.len() => {
                if l == last { (l, at) } else { (l + 1, 0) }
            }
            Step::Char if back => (l, at - line[..at].chars().next_back().map_or(0, char::len_utf8)),
            Step::Char => (l, at + line[at..].chars().next().map_or(0, char::len_utf8)),
            Step::Word if back => {
                let s = line[..at].trim_end_matches(|c| !is_word(c));
                (l, s.trim_end_matches(is_word).len())
            }
            Step::Word => {
                let s = line[at..].trim_start_matches(|c| !is_word(c));
                (l, line.len() - s.trim_start_matches(is_word).len())
            }
            Step::Line | Step::Lines(_) => {
                let n = if let Step::Lines(n) = step { n } else { 1 };
                let x = *self.want.get_or_insert_with(|| columns(line, at));
                match lines(n) {
                    to if to != l => (to, byte_at(&self.lines[to], x)),
                    // There is no line there: the end of this one.
                    _ => (l, if back { 0 } else { line.len() }),
                }
            }
            Step::Edge if back => {
                let first = line.len() - line.trim_start().len();
                (l, if at == first { 0 } else { first })
            }
            Step::Edge => (l, line.len()),
            Step::All if back => (0, 0),
            Step::All => (last, self.lines[last].len()),
        }
    }

    pub fn step(&mut self, step: Step, back: bool, keep: bool) {
        let s = self.selection();
        // Without Shift an arrow leaves the selection at its end.
        if !keep && step == Step::Char && !s.is_empty() {
            return self.go(if back { s.start } else { s.end }, false);
        }
        let to = self.target(step, back);
        let want = self.want;
        self.go(to, keep);
        if matches!(step, Step::Line | Step::Lines(_)) {
            self.want = want;
        }
    }

    /// Put `new` where `r` is; what was there.
    fn put(&mut self, r: Range<Spot>, new: &str) -> String {
        let gone = self.part(r.clone());
        let (a, b) = (r.start, r.end);
        let tail = self.lines[b.0].split_off(b.1);
        self.lines[a.0].truncate(a.1);
        let mut parts = new.split('\n');
        self.lines[a.0].push_str(parts.next().unwrap_or(""));
        let more: Vec<String> = parts.map(String::from).collect();
        let last = a.0 + more.len();
        // In one go: a file may have a million lines.
        self.lines.splice(a.0 + 1..b.0 + 1, more);
        self.lines[last].push_str(&tail);
        gone
    }

    fn change(&mut self, r: Range<Spot>, new: &str, joined: bool) {
        if r.is_empty() && new.is_empty() {
            return;
        }
        let before = (self.cursor, self.anchor);
        let gone = self.put(r.clone(), new);
        self.number += 1;
        let c = Change { at: r.start, gone, new: new.into(), before, joined, number: self.number };
        self.held += c.gone.len() + c.new.len();
        self.done.push(c);
        self.held -= self.undone.drain(..).map(|c| c.gone.len() + c.new.len()).sum::<usize>();
        self.forget();
        self.go(end_of(r.start, new), false);
    }

    /// The oldest go first, and never the last.
    fn forget(&mut self) {
        let mut n = 0;
        while n + 1 < self.done.len() && (self.done.len() - n > KEPT || self.held > HELD) {
            // One and all that belong to it.
            loop {
                self.held -= self.done[n].gone.len() + self.done[n].new.len();
                n += 1;
                if n >= self.done.len() || !self.done[n].joined {
                    break;
                }
            }
        }
        if n > 0 {
            if self.saved == 0 {
                self.saved = u64::MAX;
            }
            self.done.drain(..n);
        }
    }

    /// In place of what is selected.
    pub fn insert(&mut self, text: &str) {
        self.change(self.selection(), text, false);
    }

    /// A character typed: those of a word are taken back together.
    pub fn type_char(&mut self, c: char) {
        let go_on = self.typing && self.selection().is_empty() && !c.is_whitespace();
        self.change(self.selection(), c.encode_utf8(&mut [0; 4]), go_on);
        self.typing = true;
    }

    /// Another line that begins as far in as this one.
    pub fn new_line(&mut self) {
        let at = self.selection().start;
        let line = &self.lines[at.0];
        let blank = &line[..line.len() - line.trim_start().len()];
        let new = format!("\n{}", &blank[..blank.len().min(at.1)]);
        self.insert(&new);
    }

    /// The selection, or what a step from the cursor covers.
    pub fn erase(&mut self, step: Step, back: bool) {
        let mut r = self.selection();
        if r.is_empty() {
            let to = self.target(step, back);
            r = self.cursor.min(to)..self.cursor.max(to);
        }
        self.change(r, "", false);
    }

    /// The lines of the selection a tab further in, or out.
    pub fn shift(&mut self, back: bool) {
        let r = self.selection();
        // A line of which nothing is selected is not meant.
        let last = r.end.0 - (r.end.1 == 0 && r.end.0 > r.start.0) as usize;
        let mut joined = false;
        for l in r.start.0..=last {
            let line = &self.lines[l];
            let blanks = line.len() - line.trim_start_matches(' ').len();
            let out = if line.starts_with('\t') { 1 } else { blanks.min(TAB) };
            match back {
                true if out > 0 => self.change((l, 0)..(l, out), "", joined),
                false if !line.is_empty() => self.change((l, 0)..(l, 0), "\t", joined),
                _ => continue,
            }
            joined = true;
        }
        if joined {
            // The first of them knows where the cursor was.
            self.select((r.start.0, 0), (last, usize::MAX));
        }
    }

    pub fn can_undo(&self) -> bool {
        !self.done.is_empty()
    }

    pub fn can_redo(&self) -> bool {
        !self.undone.is_empty()
    }

    pub fn undo(&mut self) {
        while let Some(c) = self.done.pop() {
            self.put(c.at..end_of(c.at, &c.new), &c.gone);
            self.go(c.before.1, false);
            self.go(c.before.0, true);
            let more = c.joined;
            self.undone.push(c);
            if !more {
                break;
            }
        }
    }

    pub fn redo(&mut self) {
        while let Some(c) = self.undone.pop() {
            self.put(c.at..end_of(c.at, &c.gone), &c.new);
            self.go(end_of(c.at, &c.new), false);
            self.done.push(c);
            if !self.undone.last().is_some_and(|c| c.joined) {
                break;
            }
        }
    }

    /// The next place with `what`, whatever the case, and round the end;
    /// `what` is a part of a line.  It is selected.
    pub fn find(&mut self, what: &str, back: bool) -> bool {
        let what: Vec<char> = what.chars().flat_map(char::to_lowercase).collect();
        if what.is_empty() {
            return false;
        }
        let s = self.selection();
        let n = self.lines.len();
        for i in 0..=n {
            let l = if back { (s.start.0 + n - i % n) % n } else { (s.end.0 + i) % n };
            let line = &self.lines[l];
            let hit = match (i, back) {
                (0, false) => places(line, &what).find(|p| p.start >= s.end.1),
                (0, true) => places(line, &what).take_while(|p| p.end <= s.start.1).last(),
                (_, false) => places(line, &what).next(),
                (_, true) => places(line, &what).last(),
            };
            if let Some(p) = hit {
                self.select((l, p.start), (l, p.end));
                return true;
            }
        }
        false
    }
}

/// Where `what`, in small letters, is in a line.
pub fn places<'a>(line: &'a str, what: &'a [char]) -> impl Iterator<Item = Range<usize>> + 'a {
    let mut from = 0;
    std::iter::from_fn(move || {
        while !what.is_empty() && from < line.len() {
            let at = from;
            let rest = &line[at..];
            from += rest.chars().next().map_or(1, char::len_utf8);
            let mut want = what.iter();
            for (i, c) in rest.char_indices() {
                if !c.to_lowercase().all(|c| want.next() == Some(&c)) {
                    break;
                }
                if want.len() == 0 {
                    from = at + i + c.len_utf8();
                    return Some(at..from);
                }
            }
        }
        None
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn all(t: &Text) -> String {
        t.lines().join("\n")
    }

    #[test]
    fn typing_and_the_way_back() {
        let mut t = Text::new("\tодин\nдва\n");
        t.go((0, 100), false);
        t.new_line();
        "ab cd".chars().for_each(|c| t.type_char(c));
        assert_eq!(all(&t), "\tодин\n\tab cd\nдва\n");
        assert!(t.is_changed());
        t.undo();
        assert_eq!(all(&t), "\tодин\n\tab\nдва\n");
        t.undo();
        t.undo();
        assert_eq!((all(&t).as_str(), t.cursor()), ("\tодин\nдва\n", (0, 9)));
        assert!(!t.is_changed() && !t.can_undo());
        t.redo();
        t.redo();
        assert_eq!(all(&t), "\tодин\n\tab\nдва\n");
        t.set_saved();
        t.undo();
        assert!(t.is_changed());
        t.redo();
        assert!(!t.is_changed() && t.can_redo());
        t.select((0, 1), (2, 2));
        assert_eq!(t.selected(), "один\n\tab\nд");
        t.insert("x");
        assert_eq!(all(&t), "\txва\n");
        assert!(!t.can_redo());
        t.undo();
        assert_eq!(t.selected(), "один\n\tab\nд");
    }

    #[test]
    fn lines_in_and_out() {
        let mut t = Text::new("a\n\n    b\nc");
        t.select((0, 1), (3, 0));
        t.shift(false);
        assert_eq!(all(&t), "\ta\n\n\t    b\nc");
        t.shift(true);
        t.shift(true);
        assert_eq!(all(&t), "a\n\nb\nc");
        t.undo();
        t.undo();
        t.undo();
        assert_eq!(all(&t), "a\n\n    b\nc");
        assert_eq!(t.selection(), (0, 1)..(3, 0));
    }

    #[test]
    fn up_and_down_keep_the_column() {
        let mut t = Text::new("0123456789\n\tx\n\n0123456789");
        t.go((0, 9), false);
        for to in [(1, 2), (2, 0), (3, 9)] {
            t.step(Step::Line, false, false);
            assert_eq!(t.cursor(), to);
        }
        t.step(Step::Line, false, false);
        assert_eq!(t.cursor(), (3, 10));
        t.go((1, 2), false);
        t.step(Step::Edge, true, false);
        assert_eq!(t.cursor(), (1, 1));
        t.step(Step::Edge, true, false);
        assert_eq!(t.cursor(), (1, 0));
        assert_eq!((byte_at("\tx", 3), byte_at("\tx", 4), byte_at("\tx", 8), byte_at("\tx", 99)), (0, 1, 1, 2));
    }

    #[test]
    fn finding() {
        let mut t = Text::new("Файл и файл\nнет\nФАЙЛЫ");
        for to in [(0, 0), (0, 12), (2, 0), (0, 0)] {
            assert!(t.find("файл", false));
            assert_eq!(t.selection().start, to);
        }
        for to in [(2, 0), (0, 12), (0, 0)] {
            assert!(t.find("файл", true));
            assert_eq!(t.selection().start, to);
        }
        assert!(!t.find("нету", false) && !t.find("", false));
        t.go((1, 3), false);
        assert!(t.find("нет", false));
        // İ is one letter whose small form is two characters.
        let what: Vec<char> = "i\u{307}x".chars().collect();
        assert_eq!(places("aİx", &what).next(), Some(1..4));
    }

    #[test]
    fn whatever_is_done_can_be_undone() {
        let first = "жук £\n\tb c\n\n  конец";
        let (mut t, mut seed) = (Text::new(first), 7u32);
        let steps = [Step::Char, Step::Word, Step::Line, Step::Lines(2), Step::Edge, Step::All];
        for round in 0..40 {
            let mut seen = Vec::new();
            for _ in 0..200 {
                seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
                let r = (seed >> 16) as usize;
                let step = steps[r % 6];
                let n = t.done.len();
                let old = all(&t);
                match r / 6 % 9 {
                    0 => t.go((r / 64 % 7, r / 512 % 9), r & 32 != 0),
                    1 | 2 => t.step(step, r & 64 != 0, r & 128 != 0),
                    3 => t.insert(["ы €\n\t", "z", "\n\n", ""][r / 64 % 4]),
                    4 => t.erase(steps[r / 64 % 3], r & 512 != 0),
                    5 => t.new_line(),
                    6 => t.shift(r & 64 != 0),
                    7 => t.type_char(['a', ' ', 'ё'][r / 64 % 3]),
                    _ => _ = t.find("b", r & 64 != 0),
                }
                let (l, b) = t.cursor();
                assert!(t.lines[l].is_char_boundary(b));
                if t.done.len() > n && !t.done[n].joined {
                    seen.push(old);
                }
            }
            let last = all(&t);
            for s in seen.iter().rev() {
                t.undo();
                assert_eq!(&all(&t), s);
            }
            while t.can_redo() {
                t.redo();
            }
            assert_eq!(all(&t), last);
            assert_eq!(t.held, t.done.iter().map(|c| c.gone.len() + c.new.len()).sum::<usize>());
            if round % 8 == 7 {
                t = Text::new(first);
            }
        }
    }

    #[test]
    fn the_past_is_not_kept_for_ever() {
        let mut t = Text::default();
        for _ in 0..KEPT + 5 {
            t.insert("a");
        }
        assert_eq!(t.done.len(), KEPT);
        while t.can_undo() {
            t.undo();
        }
        assert!(all(&t) == "aaaaa" && t.is_changed());
    }
}
