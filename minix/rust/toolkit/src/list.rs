//! A long list: only the lines that can be seen are ever asked for.

use crate::icon::Icon;
use crate::keymap::key;
use crate::scene::Style;
use crate::theme::{self, sheer, solid};
use crate::ui::{Align, Key, Ui};
use crate::widgets::{Scroll, BAR};
use meecho_raster::Rect;
use std::collections::BTreeSet;
use std::hash::Hash;

/// Of a list with a head; the width is in pixels, 0 takes what is left.
#[derive(Clone, Copy, Debug)]
pub struct Column<'a> {
    pub title: &'a str,
    pub width: i32,
    pub align: Align,
}

impl<'a> Column<'a> {
    pub fn new(title: &'a str, width: i32) -> Column<'a> {
        Column { title, width, align: Align::Left }
    }

    pub fn right(self) -> Column<'a> {
        Column { align: Align::Right, ..self }
    }
}

/// What stands in one column of one line.
#[derive(Clone, Debug, Default)]
pub struct Cell {
    pub icon: Option<(Icon, u32)>,
    pub text: String,
    /// None: the first column loud, the others quiet.
    pub color: Option<u32>,
}

impl From<String> for Cell {
    fn from(text: String) -> Cell {
        Cell { text, ..Cell::default() }
    }
}

impl From<&str> for Cell {
    fn from(text: &str) -> Cell {
        String::from(text).into()
    }
}

/// What a list keeps: what is selected, by number, and how far it is moved.
/// When the lines change places the program says so with `clear` or `select`.
#[derive(Clone, Debug, Default)]
pub struct List {
    selected: BTreeSet<usize>,
    /// The line the keys go on from, and the other end of a range.
    cursor: usize,
    anchor: usize,
    pub scroll: Scroll,
    reveal: bool,
    typed: String,
    typed_at: u64,
    body: Rect,
    up: i32,
}

/// What the user has done to a list.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Listed {
    /// Something else is selected.
    pub changed: bool,
    /// A double click, or Enter.
    pub opened: Option<usize>,
    /// The right button or the menu key, and where; what is meant is what is
    /// selected, which may be nothing.
    pub menu: Option<(i32, i32)>,
    /// A click on the head of a column.
    pub sort: Option<usize>,
}

impl List {
    pub fn selected(&self) -> impl Iterator<Item = usize> + '_ {
        self.selected.iter().copied()
    }

    pub fn is_selected(&self, i: usize) -> bool {
        self.selected.contains(&i)
    }

    pub fn count(&self) -> usize {
        self.selected.len()
    }

    pub fn cursor(&self) -> usize {
        self.cursor
    }

    pub fn clear(&mut self) {
        self.selected.clear();
    }

    /// Select this one alone and bring it into sight.
    pub fn select(&mut self, i: usize) {
        self.selected = BTreeSet::from([i]);
        (self.cursor, self.anchor, self.reveal) = (i, i, true);
    }

    pub fn select_all(&mut self, n: usize) {
        self.selected = (0..n).collect();
    }

    /// Select one more or one less.
    pub fn toggle(&mut self, i: usize) {
        if !self.selected.remove(&i) {
            self.selected.insert(i);
        }
        (self.cursor, self.anchor) = (i, i);
    }

    fn range_to(&mut self, i: usize) {
        self.cursor = i;
        self.selected = (self.anchor.min(i)..=self.anchor.max(i)).collect();
    }

    /// Where line `i` was drawn last, to put a field over a name; it may be
    /// out of sight.
    pub fn place(&self, i: usize) -> Rect {
        Rect::new(self.body.x, self.body.y + i as i32 * theme::ROW - self.up, self.body.w, theme::ROW)
    }
}

/// The widths of columns that share `w`.
fn widths(columns: &[Column], w: i32) -> Vec<i32> {
    let fixed: i32 = columns.iter().map(|c| c.width).sum();
    let free = columns.iter().filter(|c| c.width == 0).count().max(1) as i32;
    let each = ((w - fixed) / free).max(0);
    columns.iter().map(|c| if c.width == 0 { each } else { c.width }).collect()
}

/// Between the edge of a line and what is in it, and between two columns.
const PAD: i32 = 12;

impl Ui {
    /// `n` lines; `line` says what is in column `c` of line `i`.  `sorted` is
    /// the column that they are sorted by and whether from the end.  Without
    /// titles there is no head.
    #[allow(clippy::too_many_arguments)]
    pub fn list(
        &mut self,
        name: impl Hash,
        r: Rect,
        l: &mut List,
        columns: &[Column],
        sorted: Option<(usize, bool)>,
        n: usize,
        mut line: impl FnMut(usize, usize) -> Cell,
    ) -> Listed {
        let id = self.id(name);
        let mut out = Listed::default();
        let mut body = r;
        let head = columns.iter().any(|c| !c.title.is_empty());
        let high = r.h - if head { theme::ROW } else { 0 };
        let bar = if n as i64 * theme::ROW as i64 > high as i64 { BAR } else { 0 };
        let widths = widths(columns, r.w - bar - 2 * PAD);

        if head {
            let head = body.cut_top(theme::ROW);
            let mut rest = head;
            rest.cut_left(PAD);
            for (i, (c, w)) in columns.iter().zip(&widths).enumerate() {
                let place = rest.cut_left(*w);
                let t = self.touch(self.id(("head", id, i)), place);
                if t.clicked {
                    out.sort = Some(i);
                }
                let mut place = Rect::new(place.x, place.y, place.w - PAD, place.h);
                let color = if t.hot { theme::TEXT } else { theme::QUIET };
                if let Some((_, back)) = sorted.filter(|s| s.0 == i) {
                    let w = self.width(Style::Small, c.title);
                    let sign = match c.align {
                        Align::Right => place.cut_right(14),
                        _ => Rect::new(place.x + (w + 4).min(place.w - 14), place.y, 14, place.h),
                    };
                    let icon = if back { Icon::ArrowDown } else { Icon::ArrowUp };
                    self.icon(sign, 12, icon, color);
                }
                self.label(place, Style::Small, color, c.align, c.title);
            }
            self.rule(Rect::new(head.x, head.bottom() - 1, head.w, 1));
        }
        l.body = Rect::new(body.x, body.y, body.w - bar, body.h);

        // Lines that are gone are not selected.
        if l.selected.last().is_some_and(|i| *i >= n) {
            l.selected.retain(|i| *i < n);
            out.changed = true;
        }
        (l.cursor, l.anchor) = (l.cursor.min(n.saturating_sub(1)), l.anchor.min(n.saturating_sub(1)));

        let focused = self.takes_focus(id);
        if focused && n > 0 {
            self.list_keys(l, n, &mut line, &mut out);
        }
        if std::mem::take(&mut l.reveal) {
            let y = l.cursor as i32 * theme::ROW;
            l.scroll.reveal(y, y + theme::ROW, body.h, self.now());
        }
        let all = (n as i64 * theme::ROW as i64).min(i32::MAX as i64 / 2) as i32;
        let up = self.scroll(("scroll", id), body, &mut l.scroll, all);
        l.up = up;

        let t = self.touch(id, l.body);
        let at = self.input.pointer.filter(|_| t.hot).map(|(_, y)| (y - body.y + up).max(0) / theme::ROW);
        let at = at.map(|i| i as usize).filter(|i| *i < n);
        let (shift, ctrl) = {
            let m = self.input.mods;
            (m & meecho_display::mods::SHIFT != 0, m & meecho_display::mods::CTRL != 0)
        };
        if t.pressed.is_some() || t.right {
            self.set_focus(id);
            let before = l.selected.clone();
            match at {
                Some(i) if t.right => {
                    if !l.is_selected(i) {
                        l.select(i);
                    }
                    l.cursor = i;
                }
                Some(i) if shift => l.range_to(i),
                Some(i) if ctrl => l.toggle(i),
                Some(i) => {
                    l.select(i);
                    if t.pressed == Some(2) {
                        out.opened = Some(i);
                    }
                }
                None if !ctrl && !shift => l.clear(),
                None => {}
            }
            if t.right {
                out.menu = self.input.pointer;
            }
            out.changed |= before != l.selected;
        }

        let focused = self.has_focus(id) && self.is_live();
        self.clipped(l.body, |ui| {
            let first = (up / theme::ROW).max(0) as usize;
            let last = ((up + body.h) / theme::ROW + 1).clamp(0, n as i32) as usize;
            for i in first..last {
                let row = l.place(i);
                let face = Rect::new(row.x + 4, row.y + 1, row.w - 8, row.h - 2);
                let chosen = l.is_selected(i);
                if chosen {
                    let color = if focused { theme::ACCENT_DEEP } else { theme::LINE & 0xff_ffff };
                    ui.round(face, 5, solid(color));
                } else if at == Some(i) && !t.held {
                    ui.round(face, 5, sheer(theme::LINE, 110));
                }
                if focused && i == l.cursor && (!chosen || l.count() > 1) {
                    ui.ring(face, 5, sheer(theme::ACCENT, 150));
                }
                let mut rest = row;
                rest.cut_left(PAD);
                for (c, w) in (0..columns.len()).zip(&widths) {
                    let cell = line(i, c);
                    let place = rest.cut_left(*w);
                    let mut place = Rect::new(place.x, place.y, place.w - PAD, place.h);
                    if let Some((icon, color)) = cell.icon {
                        let sign = place.cut_left(16);
                        ui.icon(sign, 16, icon, color);
                        place.cut_left(10);
                    }
                    let usual = if c == 0 || chosen { theme::TEXT } else { theme::QUIET };
                    ui.label(place, Style::Body, cell.color.unwrap_or(usual), columns[c].align, &cell.text);
                }
            }
        });
        out
    }

    fn list_keys(
        &mut self,
        l: &mut List,
        n: usize,
        line: &mut impl FnMut(usize, usize) -> Cell,
        out: &mut Listed,
    ) {
        use key::*;
        let now = self.now();
        if now.saturating_sub(l.typed_at) > 1_000_000 {
            l.typed.clear();
        }
        let typing = !l.typed.is_empty();
        let wants = |k: &Key| match k.key {
            UP | DOWN | PAGE_UP | PAGE_DOWN | HOME | END => k.mods & 0xc == 0,
            ENTER => k.is(ENTER, 0),
            A => k.is(A, meecho_display::mods::CTRL) || k.char.is_some(),
            SPACE => k.ctrl() || typing,
            MENU => true,
            F10 => k.is(F10, meecho_display::mods::SHIFT),
            _ => k.char.is_some(),
        };
        let Some(k) = self.key(wants) else { return };
        let before = l.selected.clone();
        let page = (l.body.h / theme::ROW - 1).max(1) as usize;
        // The first key only shows where one is.
        let fresh = l.selected.is_empty();
        let to = match k.key {
            UP if fresh => Some(l.cursor),
            DOWN if fresh => Some(l.cursor),
            UP => Some(l.cursor.saturating_sub(1)),
            DOWN => Some(l.cursor + 1),
            PAGE_UP => Some(l.cursor.saturating_sub(page)),
            PAGE_DOWN => Some(l.cursor + page),
            HOME => Some(0),
            END => Some(n),
            ENTER => {
                out.opened = l.is_selected(l.cursor).then_some(l.cursor);
                None
            }
            A if k.ctrl() => {
                l.select_all(n);
                None
            }
            SPACE if k.ctrl() => {
                l.toggle(l.cursor);
                None
            }
            MENU | F10 => {
                let p = l.place(l.cursor).intersect(&l.body);
                out.menu = Some(if p.is_empty() { (l.body.x + 24, l.body.y + 24) } else { (p.x + 40, p.bottom()) });
                None
            }
            _ => {
                l.typed.extend(k.char.iter().flat_map(|c| c.to_lowercase()));
                l.typed_at = now;
                // The same letter again: the next one with it.
                let same = l.typed.chars().all(|c| l.typed.starts_with(c));
                let (want, from) = if same {
                    (l.typed.chars().take(1).collect(), l.cursor + 1)
                } else {
                    (l.typed.clone(), l.cursor)
                };
                (0..n).map(|i| (from + i) % n).find(|i| line(*i, 0).text.to_lowercase().starts_with(&want))
            }
        };
        if let Some(i) = to {
            let i = i.min(n - 1);
            if k.shift() && k.char.is_none() {
                l.range_to(i);
            } else if k.ctrl() {
                l.cursor = i;
            } else {
                l.select(i);
            }
            l.reveal = true;
        }
        out.changed |= before != l.selected;
    }
}
