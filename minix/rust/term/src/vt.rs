//! The terminal as programs know it: bytes in, a grid of letters out.  It
//! understands what xterm's description in terminfo says and what programs
//! use besides that; what it does not know it passes over.

use std::collections::VecDeque;

/// Lines kept above the screen.
const BACK: usize = 5000;
const MOST: usize = 1000;
/// Numbers of one sequence, and bytes of a title.
const PARAMS: usize = 32;
const TITLE: usize = 512;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Color {
    #[default]
    Default,
    Index(u8),
    Rgb(u32),
}

pub const BOLD: u8 = 1;
pub const DIM: u8 = 2;
pub const UNDERLINE: u8 = 4;
pub const INVERSE: u8 = 8;
pub const HIDDEN: u8 = 16;
pub const STRUCK: u8 = 32;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Look {
    pub fg: Color,
    pub bg: Color,
    pub flags: u8,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Cell {
    pub c: char,
    pub look: Look,
}

pub const BLANK: Cell = Cell { c: ' ', look: Look { fg: Color::Default, bg: Color::Default, flags: 0 } };

/// A line may be shorter than the screen, the rest of it is blank; or longer,
/// if the screen was wider once.
#[derive(Clone, Debug, Default)]
pub struct Line {
    pub cells: Vec<Cell>,
    /// It goes on in the next one.
    pub wrapped: bool,
}

#[derive(Clone, Copy, Debug, Default)]
struct Cursor {
    x: usize,
    y: usize,
    look: Look,
    /// Lines and corners instead of letters, for G0 and G1, and which it is.
    drawing: [bool; 2],
    set: usize,
    origin: bool,
}

/// What programs have switched on.
#[derive(Clone, Copy, Debug)]
pub struct Modes {
    pub cursor: bool,
    /// Arrows say ESC O, not ESC [.
    pub arrows: bool,
    /// What is pasted has marks around it.
    pub paste: bool,
    wrap: bool,
    insert: bool,
    feed: bool,
}

const MODES: Modes = Modes { cursor: true, arrows: false, paste: false, wrap: true, insert: false, feed: false };

#[derive(Clone, Debug, Default)]
enum State {
    #[default]
    Ground,
    Escape,
    /// ESC and one of these signs: one more byte.
    Sign(u8),
    Csi,
    /// A string for the terminal itself; the last byte was ESC.
    Osc(bool),
    /// A string of a kind that means nothing here.
    Other(bool),
}

pub struct Vt {
    pub columns: usize,
    pub rows: usize,
    lines: Vec<Line>,
    back: VecDeque<Line>,
    /// How many lines there have been before those of `back`.
    pub lost: u64,
    /// The first screen while the second is in use, with its cursor.
    first: Option<(Vec<Line>, Cursor)>,
    at: Cursor,
    saved: Cursor,
    /// The last column is written, and the next letter goes to a new line.
    full: bool,
    /// The lines that scroll: from, and one past the last.
    top: usize,
    bottom: usize,
    tabs: Vec<bool>,
    pub modes: Modes,
    last: char,

    state: State,
    params: Vec<Option<u16>>,
    /// '?', '>' and the like, and what comes before the final byte.
    private: u8,
    sign: u8,
    string: Vec<u8>,
    utf8: (u32, u8),

    /// What the program is to be told: the caller writes it there.
    pub reply: Vec<u8>,
    pub title: String,
}

impl Vt {
    pub fn new(columns: usize, rows: usize) -> Vt {
        let (columns, rows) = (columns.clamp(2, MOST), rows.clamp(1, MOST));
        Vt {
            columns,
            rows,
            lines: vec![Line::default(); rows],
            back: VecDeque::new(),
            lost: 0,
            first: None,
            at: Cursor::default(),
            saved: Cursor::default(),
            full: false,
            top: 0,
            bottom: rows,
            tabs: (0..MOST).map(|i| i % 8 == 0).collect(),
            modes: MODES,
            last: ' ',
            state: State::Ground,
            params: Vec::new(),
            private: 0,
            sign: 0,
            string: Vec::new(),
            utf8: (0, 0),
            reply: Vec::new(),
            title: String::new(),
        }
    }

    /// Lines above the screen.
    pub fn above(&self) -> usize {
        self.back.len()
    }

    /// Line `i` counted from the oldest that is kept.
    pub fn line(&self, i: usize) -> Option<&Line> {
        self.back.get(i).or_else(|| self.lines.get(i.checked_sub(self.back.len())?))
    }

    /// Column and row on the screen.
    pub fn cursor(&self) -> (usize, usize) {
        (self.at.x, self.at.y)
    }

    /// A program with the screen for itself.
    pub fn is_second(&self) -> bool {
        self.first.is_some()
    }

    pub fn clear_back(&mut self) {
        self.lost += self.back.len() as u64;
        self.back.clear();
    }

    pub fn resize(&mut self, columns: usize, rows: usize) {
        let (columns, rows) = (columns.clamp(2, MOST), rows.clamp(1, MOST));
        if (columns, rows) == (self.columns, self.rows) {
            return;
        }
        let first = self.first.is_none();
        fit(&mut self.lines, &mut self.at, rows, if first { Some(&mut self.back) } else { None });
        if let Some((lines, at)) = &mut self.first {
            fit(lines, at, rows, Some(&mut self.back));
        }
        (self.columns, self.rows) = (columns, rows);
        (self.top, self.bottom, self.full) = (0, rows, false);
        for c in [&mut self.at, &mut self.saved].into_iter().chain(self.first.as_mut().map(|f| &mut f.1)) {
            (c.x, c.y) = (c.x.min(columns - 1), c.y.min(rows - 1));
        }
        self.trim();
    }

    fn trim(&mut self) {
        while self.back.len() > BACK {
            self.back.pop_front();
            self.lost += 1;
        }
    }

    pub fn write(&mut self, bytes: &[u8]) {
        bytes.iter().for_each(|b| self.byte(*b));
    }

    fn byte(&mut self, b: u8) {
        match self.state {
            State::Osc(esc) | State::Other(esc) => {
                let osc = matches!(self.state, State::Osc(_));
                match b {
                    7 | 0x18 | 0x1a => {}
                    b'\\' if esc => {}
                    0x1b => {
                        self.state = if osc { State::Osc(true) } else { State::Other(true) };
                        return;
                    }
                    _ if esc => {
                        // Not the end of the string but something new.
                        self.state = State::Escape;
                        return self.escape(b);
                    }
                    _ => {
                        if osc && self.string.len() < TITLE {
                            self.string.push(b);
                        }
                        return;
                    }
                }
                self.state = State::Ground;
                if osc {
                    self.told();
                }
            }
            // Controls work in the middle of a sequence.
            _ if b < 0x20 => self.control(b),
            State::Ground => self.text(b),
            State::Escape => self.escape(b),
            State::Sign(s) => {
                self.state = State::Ground;
                match (s, b) {
                    (b'(' | b')', _) => self.at.drawing[(s == b')') as usize] = b == b'0',
                    (b'#', b'8') => {
                        let look = Look::default();
                        let line = Line { cells: vec![Cell { c: 'E', look }; self.columns], wrapped: false };
                        self.lines.fill(line);
                    }
                    _ => {}
                }
            }
            State::Csi => match b {
                b'0'..=b'9' => {
                    if self.params.is_empty() {
                        self.params.push(None);
                    }
                    if let Some(p) = self.params.last_mut() {
                        *p = Some(p.unwrap_or(0).saturating_mul(10).saturating_add((b - b'0') as u16));
                    }
                }
                b';' | b':' => {
                    if self.params.is_empty() {
                        self.params.push(None);
                    }
                    if self.params.len() < PARAMS {
                        self.params.push(None);
                    }
                }
                b'<'..=b'?' => self.private = b,
                0x20..=0x2f => self.sign = b,
                0x40..=0x7e => {
                    self.state = State::Ground;
                    self.csi(b);
                }
                _ => {}
            },
        }
    }

    fn control(&mut self, b: u8) {
        match b {
            8 => {
                self.at.x = self.at.x.saturating_sub(1);
                self.full = false;
            }
            9 => self.tab(1),
            10..=12 => {
                self.feed();
                if self.modes.feed {
                    self.at.x = 0;
                }
            }
            13 => (self.at.x, self.full) = (0, false),
            14 => self.at.set = 1,
            15 => self.at.set = 0,
            0x18 | 0x1a => self.state = State::Ground,
            0x1b => {
                self.state = State::Escape;
                self.utf8 = (0, 0);
            }
            _ => {}
        }
    }

    fn escape(&mut self, b: u8) {
        self.state = State::Ground;
        match b {
            b'[' => {
                self.params.clear();
                (self.private, self.sign) = (0, 0);
                self.state = State::Csi;
            }
            b']' => {
                self.string.clear();
                self.state = State::Osc(false);
            }
            b'P' | b'X' | b'^' | b'_' => self.state = State::Other(false),
            b'(' | b')' | b'*' | b'+' | b'#' | b'%' | b' ' => self.state = State::Sign(b),
            b'7' => self.saved = self.at,
            b'8' => self.restore(),
            b'D' => self.feed(),
            b'E' => {
                self.at.x = 0;
                self.feed();
            }
            b'M' => {
                self.full = false;
                if self.at.y == self.top {
                    self.scroll(self.top, -1);
                } else {
                    self.at.y = self.at.y.saturating_sub(1);
                }
            }
            b'H' => self.tabs[self.at.x] = true,
            b'c' => {
                let (back, lost, title) = (std::mem::take(&mut self.back), self.lost, std::mem::take(&mut self.title));
                *self = Vt { back, lost, title, ..Vt::new(self.columns, self.rows) };
            }
            _ => {}
        }
    }

    fn restore(&mut self) {
        self.at = self.saved;
        self.full = false;
    }

    /// An OSC string: the title is all that is taken from it.
    fn told(&mut self) {
        let s = String::from_utf8_lossy(&self.string);
        if let Some((b"0" | b"2", title)) = s.split_once(';').map(|(a, b)| (a.as_bytes(), b)) {
            self.title = title.chars().filter(|c| !c.is_control()).collect();
        }
    }

    fn text(&mut self, b: u8) {
        if b < 0x80 {
            if self.utf8.1 > 0 {
                self.utf8 = (0, 0);
                self.put('\u{fffd}');
            }
            if b == 0x7f {
                return;
            }
            let c = b as char;
            return self.put(if self.at.drawing[self.at.set] { drawing(c) } else { c });
        }
        let (value, left) = self.utf8;
        if b & 0xc0 == 0x80 {
            if left == 0 {
                return self.put('\u{fffd}');
            }
            let value = value << 6 | (b & 0x3f) as u32;
            self.utf8 = (value, left - 1);
            if left == 1 {
                self.put(char::from_u32(value).unwrap_or('\u{fffd}'));
            }
            return;
        }
        if left > 0 {
            self.put('\u{fffd}');
        }
        self.utf8 = match b {
            0xc2..=0xdf => ((b & 0x1f) as u32, 1),
            0xe0..=0xef => ((b & 0x0f) as u32, 2),
            0xf0..=0xf4 => ((b & 0x07) as u32, 3),
            _ => {
                self.put('\u{fffd}');
                (0, 0)
            }
        };
    }

    fn put(&mut self, c: char) {
        // Marks that belong to the letter before have no place of their own.
        if matches!(c as u32, 0x300..=0x36f | 0x200b..=0x200f | 0xfe00..=0xfe0f | 0xfeff | 0x80..=0x9f) {
            return;
        }
        if self.full && self.modes.wrap {
            self.lines[self.at.y].wrapped = true;
            self.at.x = 0;
            self.feed();
        }
        self.full = false;
        self.last = c;
        let (x, columns, look) = (self.at.x, self.columns, self.at.look);
        let line = &mut self.lines[self.at.y].cells;
        if line.len() <= x {
            line.resize(x + 1, BLANK);
        } else if self.modes.insert {
            line.insert(x, BLANK);
            line.truncate(columns);
        }
        line[x] = Cell { c, look };
        if x + 1 < columns {
            self.at.x += 1;
        } else {
            self.full = true;
        }
    }

    fn tab(&mut self, n: usize) {
        self.full = false;
        for _ in 0..n.min(self.columns) {
            let next = (self.at.x + 1..self.columns).find(|x| self.tabs[*x]);
            self.at.x = next.unwrap_or(self.columns - 1);
        }
    }

    /// One line down.
    fn feed(&mut self) {
        self.full = false;
        if self.at.y + 1 == self.bottom {
            self.scroll(self.top, 1);
        } else if self.at.y + 1 < self.rows {
            self.at.y += 1;
        }
    }

    /// A blank of the present background, as it is left by erasing.
    fn blank(&self) -> Cell {
        Cell { c: ' ', look: Look { bg: self.at.look.bg, ..Look::default() } }
    }

    fn blank_line(&self) -> Line {
        let b = self.blank();
        Line { cells: if b == BLANK { Vec::new() } else { vec![b; self.columns] }, wrapped: false }
    }

    /// The lines from `top` to the end of those that scroll go up by `n`, or
    /// down.
    fn scroll(&mut self, top: usize, n: isize) {
        let len = self.bottom - top;
        let blank = self.blank_line();
        if n > 0 {
            let n = (n as usize).min(len);
            // What leaves the whole of the first screen is kept.
            if top == 0 && self.first.is_none() {
                self.back.extend(self.lines[..n].iter().cloned());
                self.trim();
            }
            self.lines[top..self.bottom].rotate_left(n);
            self.lines[self.bottom - n..self.bottom].fill(blank);
        } else {
            let n = n.unsigned_abs().min(len);
            self.lines[top..self.bottom].rotate_right(n);
            self.lines[top..top + n].fill(blank);
        }
    }

    /// Blanks from column `a` to before `b`.
    fn erase(&mut self, y: usize, a: usize, b: usize) {
        let (blank, columns) = (self.blank(), self.columns);
        let line = &mut self.lines[y];
        if b >= columns {
            line.wrapped = false;
            line.cells.truncate(a);
            if blank != BLANK {
                line.cells.resize(a, BLANK);
                line.cells.resize(columns, blank);
            }
            return;
        }
        if line.cells.len() < b {
            line.cells.resize(b, BLANK);
        }
        line.cells[a.min(b)..b].fill(blank);
    }

    /// Number `i`, or `or` if it is not there or nothing.
    fn arg(&self, i: usize, or: usize) -> usize {
        self.params.get(i).copied().flatten().filter(|v| *v > 0).map_or(or, |v| v as usize)
    }

    fn go(&mut self, x: usize, y: usize) {
        self.full = false;
        self.at.x = x.min(self.columns - 1);
        self.at.y = if self.at.origin { (self.top + y).min(self.bottom - 1) } else { y.min(self.rows - 1) };
    }

    fn csi(&mut self, b: u8) {
        let n = self.arg(0, 1);
        let (x, y) = (self.at.x, self.at.y);
        match (self.private, self.sign, b) {
            (0, 0, b'A') => {
                let floor = if y >= self.top { self.top } else { 0 };
                (self.at.y, self.full) = (y.saturating_sub(n).max(floor), false);
            }
            (0, 0, b'B' | b'e') => {
                let end = if y < self.bottom { self.bottom } else { self.rows };
                (self.at.y, self.full) = ((y + n).min(end - 1), false);
            }
            (0, 0, b'C' | b'a') => (self.at.x, self.full) = ((x + n).min(self.columns - 1), false),
            (0, 0, b'D') => (self.at.x, self.full) = (x.saturating_sub(n), false),
            (0, 0, b'E' | b'F') => {
                self.at.x = 0;
                self.csi(if b == b'E' { b'B' } else { b'A' });
            }
            (0, 0, b'G' | b'`') => (self.at.x, self.full) = ((n - 1).min(self.columns - 1), false),
            (0, 0, b'd') => {
                self.go(x, n - 1);
            }
            (0, 0, b'H' | b'f') => {
                let column = self.arg(1, 1);
                self.go(column - 1, n - 1);
            }
            (0, 0, b'I') => self.tab(n),
            (0, 0, b'Z') => {
                for _ in 0..n.min(self.columns) {
                    self.at.x = (0..self.at.x).rev().find(|x| self.tabs[*x]).unwrap_or(0);
                }
                self.full = false;
            }
            (_, 0, b'J') if self.private == 0 || self.private == b'?' => match self.arg(0, 0) {
                0 => {
                    self.erase(y, x, self.columns);
                    (y + 1..self.rows).for_each(|l| self.erase(l, 0, self.columns));
                }
                1 => {
                    (0..y).for_each(|l| self.erase(l, 0, self.columns));
                    self.erase(y, 0, x + 1);
                }
                2 => (0..self.rows).for_each(|l| self.erase(l, 0, self.columns)),
                3 => self.clear_back(),
                _ => {}
            },
            (_, 0, b'K') if self.private == 0 || self.private == b'?' => match self.arg(0, 0) {
                0 => self.erase(y, x, self.columns),
                1 => self.erase(y, 0, x + 1),
                2 => self.erase(y, 0, self.columns),
                _ => {}
            },
            (0, 0, b'L' | b'M') if (self.top..self.bottom).contains(&y) => {
                let n = n.min(self.rows) as isize;
                // A part of the screen: nothing is kept of it.
                let first = self.first.take();
                self.first = Some((Vec::new(), Cursor::default()));
                self.scroll(y, if b == b'M' { n } else { -n });
                self.first = first;
                (self.at.x, self.full) = (0, false);
            }
            (0, 0, b'S') => self.scroll(self.top, n.min(self.rows) as isize),
            (0, 0, b'T') => self.scroll(self.top, -(n.min(self.rows) as isize)),
            (0, 0, b'X') => self.erase(y, x, (x + n).min(self.columns)),
            (0, 0, b'P') => {
                let (blank, columns) = (self.blank(), self.columns);
                let line = &mut self.lines[y].cells;
                line.truncate(columns);
                if x < line.len() {
                    let end = (x + n).min(line.len());
                    line.drain(x..end);
                    if blank != BLANK {
                        line.resize(columns, blank);
                    }
                }
                self.full = false;
            }
            (0, 0, b'@') => {
                let (blank, columns) = (self.blank(), self.columns);
                let line = &mut self.lines[y].cells;
                if x < line.len() {
                    let n = n.min(columns - x);
                    line.splice(x..x, std::iter::repeat_n(blank, n));
                    line.truncate(columns);
                }
                self.full = false;
            }
            (0, 0, b'b') => (0..n.min(self.columns * self.rows)).for_each(|_| self.put(self.last)),
            (0, 0, b'm') => self.sgr(),
            (0, 0, b'r') => {
                let (top, bottom) = (n - 1, self.arg(1, self.rows).min(self.rows));
                if top + 1 < bottom {
                    (self.top, self.bottom) = (top, bottom);
                    self.go(0, 0);
                }
            }
            (0, 0, b's') => self.saved = self.at,
            (0, 0, b'u') => self.restore(),
            (0, 0, b'g') => match self.arg(0, 0) {
                0 => self.tabs[x] = false,
                3 => self.tabs.fill(false),
                _ => {}
            },
            (0, 0, b'h' | b'l') => {
                let on = b == b'h';
                for p in self.params.clone().into_iter().flatten() {
                    match p {
                        4 => self.modes.insert = on,
                        20 => self.modes.feed = on,
                        _ => {}
                    }
                }
            }
            (b'?', 0, b'h' | b'l') => {
                for p in self.params.clone().into_iter().flatten() {
                    self.mode(p, b == b'h');
                }
            }
            (0, 0, b'c') => self.reply.extend(b"\x1b[?62;22c"),
            (b'>', 0, b'c') => self.reply.extend(b"\x1b[>1;1;0c"),
            (0, 0, b'n') => match n {
                5 => self.reply.extend(b"\x1b[0n"),
                6 => {
                    let y = if self.at.origin { y.saturating_sub(self.top) } else { y };
                    self.reply.extend(format!("\x1b[{};{}R", y + 1, x + 1).bytes());
                }
                _ => {}
            },
            (0, 0, b't') if n == 18 => {
                self.reply.extend(format!("\x1b[8;{};{}t", self.rows, self.columns).bytes());
            }
            (0, b'!', b'p') => {
                (self.top, self.bottom, self.modes) = (0, self.rows, MODES);
                self.at = Cursor { x, y, ..Cursor::default() };
            }
            _ => {}
        }
    }

    fn mode(&mut self, p: u16, on: bool) {
        match p {
            1 => self.modes.arrows = on,
            6 => {
                self.at.origin = on;
                self.go(0, 0);
            }
            7 => self.modes.wrap = on,
            25 => self.modes.cursor = on,
            47 | 1047 | 1049 => {
                if on && self.first.is_none() {
                    let blank = vec![Line::default(); self.rows];
                    self.first = Some((std::mem::replace(&mut self.lines, blank), self.at));
                } else if let (false, Some((lines, at))) = (on, self.first.take()) {
                    self.lines = lines;
                    if p == 1049 {
                        self.at = at;
                    }
                }
                (self.full, self.top, self.bottom) = (false, 0, self.rows);
            }
            1048 if on => self.saved = self.at,
            1048 => self.restore(),
            2004 => self.modes.paste = on,
            _ => {}
        }
    }

    fn sgr(&mut self) {
        let p: Vec<u16> = self.params.iter().map(|p| p.unwrap_or(0)).collect();
        let p = if p.is_empty() { vec![0] } else { p };
        let look = &mut self.at.look;
        let mut i = 0;
        while i < p.len() {
            match p[i] {
                0 => *look = Look::default(),
                1 => look.flags |= BOLD,
                2 => look.flags |= DIM,
                4 => look.flags |= UNDERLINE,
                7 => look.flags |= INVERSE,
                8 => look.flags |= HIDDEN,
                9 => look.flags |= STRUCK,
                22 => look.flags &= !(BOLD | DIM),
                24 => look.flags &= !UNDERLINE,
                27 => look.flags &= !INVERSE,
                28 => look.flags &= !HIDDEN,
                29 => look.flags &= !STRUCK,
                n @ 30..=37 => look.fg = Color::Index(n as u8 - 30),
                n @ 40..=47 => look.bg = Color::Index(n as u8 - 40),
                n @ 90..=97 => look.fg = Color::Index(n as u8 - 82),
                n @ 100..=107 => look.bg = Color::Index(n as u8 - 92),
                39 => look.fg = Color::Default,
                49 => look.bg = Color::Default,
                n @ (38 | 48) => {
                    let color = match p[i + 1..] {
                        [5, c, ..] => {
                            i += 2;
                            Color::Index(c as u8)
                        }
                        [2, r, g, b, ..] => {
                            i += 4;
                            let part = |v: u16| v.min(255) as u32;
                            Color::Rgb(part(r) << 16 | part(g) << 8 | part(b))
                        }
                        _ => return,
                    };
                    *(if n == 38 { &mut look.fg } else { &mut look.bg }) = color;
                }
                _ => {}
            }
            i += 1;
        }
    }
}

/// Give a screen `rows` lines: what is too much goes from below the cursor
/// and then, to where it is kept, from the top.
fn fit(lines: &mut Vec<Line>, at: &mut Cursor, rows: usize, mut back: Option<&mut VecDeque<Line>>) {
    while lines.len() > rows {
        if at.y + 1 < lines.len() {
            lines.pop();
        } else {
            let l = lines.remove(0);
            at.y = at.y.saturating_sub(1);
            if let Some(b) = &mut back {
                b.push_back(l);
            }
        }
    }
    while lines.len() < rows {
        match back.as_mut().and_then(|b| b.pop_back()) {
            Some(l) => {
                lines.insert(0, l);
                at.y += 1;
            }
            None => lines.push(Line::default()),
        }
    }
}

/// The VT100's set for lines and corners.
fn drawing(c: char) -> char {
    const SET: &str = "◆▒␉␌␍␊°±␤␋┘┐┌└┼⎺⎻─⎼⎽├┤┴┬│≤≥π≠£·";
    match c {
        '`'..='~' => SET.chars().nth(c as usize - '`' as usize).unwrap_or(c),
        _ => c,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    impl Vt {
        fn row(&self, y: usize) -> String {
            let s: String = self.lines[y].cells.iter().take(self.columns).map(|c| c.c).collect();
            s.trim_end().into()
        }

        fn screen(&self) -> Vec<String> {
            (0..self.rows).map(|y| self.row(y)).collect()
        }
    }

    fn after(columns: usize, rows: usize, text: &str) -> Vt {
        let mut v = Vt::new(columns, rows);
        v.write(text.as_bytes());
        v
    }

    #[test]
    fn letters_and_lines() {
        let v = after(8, 3, "привет\r\nmeecho os\r\n1\t2");
        assert_eq!(v.screen(), ["meecho o", "s", "1      2"]);
        assert_eq!(v.line(0).unwrap().cells.len(), 6);
        assert!(v.lines[0].wrapped && !v.lines[1].wrapped);
        // The last column does not wrap until there is more.
        let v = after(4, 2, "abcd\r\nx");
        assert_eq!(v.screen(), ["abcd", "x"]);
        let v = after(4, 2, "abcd\x1b[D\x1b[Kx");
        assert_eq!(v.screen(), ["abx", ""]);
    }

    #[test]
    fn the_cursor_goes_where_it_is_told() {
        let v = after(10, 4, "\x1b[2;3Hx\x1b[Ay\x1b[4dz\x1b[1Gq\x1b[99;99Hw\x1b[6n");
        assert_eq!(v.screen(), ["   y", "  x", "", "q   z    w"]);
        assert_eq!(v.reply, b"\x1b[4;10R");
        let v = after(10, 3, "one\r\ntwo\r\nthree\x1b[2;1H\x1b[L new\x1b[1;2H\x1b[P\x1b[2@");
        assert_eq!(v.screen(), ["o  e", " new", "two"]);
        assert_eq!(v.above(), 0);
    }

    #[test]
    fn a_part_scrolls() {
        let v = after(5, 5, "1\r\n2\r\n3\r\n4\r\n5\x1b[2;4r\x1b[4;1H\nx\x1b[2;1H\x1bMy");
        assert_eq!(v.screen(), ["1", "y", "3", "4", "5"]);
        let v = after(5, 3, "1\r\n2\r\n3\r\n4\r\n5");
        assert_eq!((v.above(), v.line(0).unwrap().cells[0].c), (2, '1'));
    }

    #[test]
    fn colours() {
        let v = after(20, 1, "\x1b[1;31ma\x1b[38;5;200;44mb\x1b[38;2;1;2;3;7mc\x1b[m\x1b[92md");
        let looks: Vec<Look> = v.lines[0].cells.iter().map(|c| c.look).collect();
        let (blue, bold) = (Color::Index(4), BOLD);
        assert_eq!(looks[0], Look { fg: Color::Index(1), bg: Color::Default, flags: bold });
        assert_eq!(looks[1], Look { fg: Color::Index(200), bg: blue, flags: bold });
        assert_eq!(looks[2], Look { fg: Color::Rgb(0x010203), bg: blue, flags: bold | INVERSE });
        assert_eq!(looks[3], Look { fg: Color::Index(10), ..Look::default() });
    }

    #[test]
    fn the_second_screen_leaves_no_trace() {
        let mut v = after(10, 3, "a\r\nb\x1b[?1049h\x1b[H\x1b[2Jvi\n\n\n\n\n");
        assert!(v.is_second() && v.above() == 0);
        v.write(b"\x1b[?1049lc");
        assert_eq!(v.screen(), ["a", "bc", ""]);
        assert!(!v.is_second());
    }

    #[test]
    fn lines_are_drawn_and_titles_set() {
        let v = after(10, 1, "\x1b(0lqk\x1b(Bq\x1b]0;имя\x07!\x1b]2;два\x1b\\?\x1bPtrash\x1b\\.");
        assert_eq!((v.row(0).as_str(), v.title.as_str()), ("┌─┐q!?.", "два"));
    }

    #[test]
    fn a_new_size_keeps_the_text() {
        let mut v = after(10, 4, "1\r\n2\r\n3\r\n4");
        v.resize(10, 2);
        assert_eq!((v.screen(), v.above(), v.cursor()), (vec!["3".into(), "4".into()], 2, (1, 1)));
        v.resize(4, 5);
        assert_eq!(v.screen(), ["1", "2", "3", "4", ""]);
        assert_eq!(v.cursor(), (1, 3));
        let mut v = after(10, 1, "longer one");
        v.resize(4, 1);
        assert_eq!(v.row(0), "long");
        v.resize(10, 1);
        assert_eq!(v.row(0), "longer one");
    }

    #[test]
    fn whatever_comes() {
        let mut seed = 99u32;
        let mut random = |n: usize| {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            (seed >> 8) as usize % n
        };
        let pieces: Vec<&[u8]> = vec![
            b"\x1b[", b";", b"0", b"1", b"7", b"25", b"999", b"65535", b"?", b"h", b"l", b"1049", b"r", b"m",
            b"38", b"5", b"2", b"\n", b"\r", b"\t", b"\x08", b"\x1b", b"M", b"D", b"c", b"\x1b]0;", b"\x07",
            "жё".as_bytes(), "─".as_bytes(), b"abc def", b"\xff", b"\xe2\x94", b"\x1b7", b"\x1b8", b"\x1b#8",
        ];
        for _ in 0..300 {
            let mut v = Vt::new(1 + random(30), 1 + random(12));
            for _ in 0..600 {
                match random(30) {
                    0 => v.resize(random(40), random(16)),
                    1..=4 => v.write(&[random(256) as u8]),
                    5..=9 => {
                        v.write(b"\x1b[");
                        for _ in 0..random(3) {
                            v.write(format!("{};", random(20)).as_bytes());
                        }
                        v.write(&[0x40 + random(0x3f) as u8]);
                    }
                    _ => v.write(pieces[random(pieces.len())]),
                }
                assert_eq!(v.lines.len(), v.rows);
                assert!(v.at.x < v.columns && v.at.y < v.rows);
                assert!(v.top < v.bottom && v.bottom <= v.rows);
                assert!(v.lines.iter().all(|l| l.cells.len() <= MOST));
            }
        }
    }
}
