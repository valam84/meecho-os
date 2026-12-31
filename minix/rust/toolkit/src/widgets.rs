//! Buttons, fields, menus, dialogs: what windows are made of.

use crate::edit::{Field, Step};
use crate::icon::Icon;
use crate::keymap::key;
use crate::scene::Style;
use crate::theme::{self, sheer, solid};
use crate::ui::{Align, Id, Key, Touch, Ui};
use meecho_motion::Spring;
use meecho_raster::Rect;
use std::hash::Hash;

/// How much a button wants to be pressed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Weight {
    /// The one that most people will want.
    Main,
    Plain,
    /// Without a face until the pointer is on it: toolbars.
    Flat,
    /// What cannot be taken back.
    Danger,
}

/// How far the text of a field is from its edges.
const PAD: i32 = 10;
/// A cursor is there for so long and then away for as long.
const BLINK: u64 = 530_000;

impl Ui {
    fn focus_ring(&mut self, r: Rect) {
        if self.is_live() {
            self.ring(r.inset(-2), theme::RADIUS + 2, sheer(theme::ACCENT, 190));
        }
    }

    /// Enter and Space do what a click does.
    fn pushed(&mut self, id: Id) -> bool {
        let focused = self.takes_focus(id);
        let enter = |k: &Key| k.is(key::ENTER, 0) || k.is(key::SPACE, 0);
        focused && self.key(enter).is_some()
    }

    /// The face of something that can be pressed.
    fn face(&mut self, id: Id, r: Rect, t: &Touch, weight: Weight, on: bool) {
        let hot = self.moving(self.id(("hot", id)), if t.hot || t.held { 1.0 } else { 0.0 });
        let (rest, lit) = match weight {
            Weight::Main => (theme::ACCENT_DEEP, 0x3b6f9f),
            Weight::Danger => (0x6b3440, 0x8a4350),
            _ => (0x323d52, 0x3f4c65),
        };
        let mut color = Ui::between(rest, lit, hot);
        if t.held && t.hot {
            color = Ui::between(color, theme::SUNKEN & 0xff_ffff, 0.35);
        }
        let color = match (on, weight) {
            (false, Weight::Flat) => return,
            (false, _) => sheer(rest, 90),
            (true, Weight::Flat) => sheer(color, (hot * 255.0) as u32),
            _ => solid(color),
        };
        self.round(r, theme::RADIUS, color);
    }

    pub fn button(&mut self, name: impl Hash, r: Rect, text: &str) -> bool {
        self.push_button(name, r, None, text, Weight::Plain, true)
    }

    /// A sign without words.
    pub fn icon_button(&mut self, name: impl Hash, r: Rect, icon: Icon, on: bool) -> bool {
        self.push_button(name, r, Some(icon), "", Weight::Flat, on)
    }

    /// A button in full; one that is not `on` cannot be pressed.
    pub fn push_button(
        &mut self,
        name: impl Hash,
        r: Rect,
        icon: Option<Icon>,
        text: &str,
        weight: Weight,
        on: bool,
    ) -> bool {
        let id = self.id(name);
        let t = if on { self.touch(id, r) } else { Touch::default() };
        self.face(id, r, &t, weight, on);
        let color = match weight {
            _ if !on => theme::FAINT,
            Weight::Plain | Weight::Flat => theme::TEXT,
            _ => theme::STRONG,
        };
        let style = if weight == Weight::Main { Style::Bold } else { Style::Body };
        let (sign, gap) = (if icon.is_some() { 16 } else { 0 }, if icon.is_some() && !text.is_empty() { 8 } else { 0 });
        let mut inner = r.middle((sign + gap + self.width(style, text)).min(r.w - 8), r.h);
        if let Some(i) = icon {
            let place = inner.cut_left(sign);
            self.icon(place, 16, i, color);
            inner.cut_left(gap);
        }
        self.label(inner, style, color, Align::Left, text);
        if !on {
            return false;
        }
        let pushed = self.pushed(id);
        if self.has_focus(id) {
            self.focus_ring(r);
        }
        pushed || t.clicked
    }

    /// As wide as a button with this text should be.
    pub fn button_width(&self, text: &str) -> i32 {
        (self.width(Style::Body, text) + 32).max(88)
    }

    /// True when it has changed.
    pub fn checkbox(&mut self, name: impl Hash, r: Rect, text: &str, on: &mut bool) -> bool {
        let id = self.id(name);
        let t = self.touch(id, r);
        let changed = self.pushed(id) || t.clicked;
        *on ^= changed;
        let mut rest = r;
        let square = rest.cut_left(18).middle(18, 18);
        let full = self.moving(self.id(("on", id)), if *on { 1.0 } else { 0.0 });
        let empty = if t.hot { 0x323d52 } else { theme::SUNKEN & 0xff_ffff };
        self.round(square, 5, solid(Ui::between(empty, theme::ACCENT, full)));
        if *on {
            self.icon(square, 14, Icon::Check, theme::BACK);
        } else {
            self.ring(square, 5, solid(theme::FAINT));
        }
        rest.cut_left(10);
        self.label(rest, Style::Body, theme::TEXT, Align::Left, text);
        if self.has_focus(id) {
            self.focus_ring(square);
        }
        changed
    }

    /// How far something has come, 0 to 1.
    pub fn progress(&mut self, r: Rect, part: f32) {
        let r = r.middle(r.w, 6);
        self.round(r, 3, solid(0x323d52));
        let done = Rect::new(r.x, r.y, (r.w as f32 * part.clamp(0.0, 1.0)) as i32, r.h);
        self.clipped(done, |ui| ui.round(r, 3, solid(theme::ACCENT)));
    }

    /// A line between two parts of a window.
    pub fn rule(&mut self, r: Rect) {
        self.fill(r, theme::LINE);
    }
}

/// What has come of a field.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Edited {
    pub changed: bool,
    /// Enter.
    pub done: bool,
    /// Escape.
    pub left: bool,
}

impl Ui {
    /// A line of text to write in; `hint` is there while it is empty.
    pub fn field(&mut self, name: impl Hash, r: Rect, f: &mut Field, hint: &str) -> Edited {
        let id = self.id(name);
        let t = self.touch(id, r);
        let inner = Rect::new(r.x + PAD, r.y, r.w - 2 * PAD, r.h);
        let line = self.line_height(Style::Body);
        let y = r.y + (r.h - line) / 2;
        let mut out = Edited::default();
        let had = self.takes_focus(id);

        if let (true, Some((x, _))) = (t.held, self.input.pointer) {
            let at = self.hit(Style::Body, f.text(), x - inner.x + f.scroll);
            match t.pressed {
                Some(1) => {
                    let keep = self.input.mods & meecho_display::mods::SHIFT != 0;
                    f.go(at, keep);
                    self.set_focus(id);
                }
                Some(2) => f.select_word(at),
                Some(_) => f.select_all(),
                // After a double click the word stays; one click drags.
                None if self.number(self.id(("drag", id)), 1) == 1 => f.go(at, true),
                None => {}
            }
            if let Some(clicks) = t.pressed {
                self.set_number(self.id(("drag", id)), (clicks == 1) as i32);
            } else {
                self.number(self.id(("drag", id)), 1);
            }
        }
        let before = f.clone();
        if had {
            let mut clip = None;
            if let Some(k) = self.key(wanted) {
                let paste = k.key == key::V && k.ctrl() || k.key == key::INSERT && k.shift();
                if paste {
                    self.ask_paste(id);
                } else {
                    out = edit(f, &k, &mut clip);
                }
            }
            if let Some(c) = clip {
                self.set_clipboard(&c);
            }
        }
        if let Some(text) = self.pasted(id) {
            f.insert(&text);
        }
        let focused = self.has_focus(id);
        out.changed = before.text() != f.text();

        // Keep the cursor in sight, and no empty space at the end.
        let pen = self.width(Style::Body, &f.text()[..f.cursor()]);
        let whole = self.width(Style::Body, f.text());
        f.scroll = f.scroll.min(pen).max(pen + 2 - inner.w).min((whole + 2 - inner.w).max(0)).max(0);
        if !focused {
            f.scroll = 0;
        }

        self.round(r, theme::RADIUS, theme::SUNKEN);
        let edge = if focused { solid(theme::ACCENT) } else { theme::LINE };
        self.ring(r, theme::RADIUS, edge);
        let x = inner.x - f.scroll;
        // The cursor is whole again after everything that is done.
        let stirred = self.id(("stirred", id));
        let phase = if before != *f || t.pressed.is_some() || !had {
            self.set_number(stirred, (self.now() / 1000) as i32);
            0
        } else {
            let since = self.number(stirred, 0);
            ((self.now() / 1000) as i32).wrapping_sub(since) as u64 * 1000
        };
        self.clipped(inner.inset(-2), |ui| {
            if focused && !f.selection().is_empty() {
                let s = f.selection();
                let (a, b) = (ui.width(Style::Body, &f.text()[..s.start]), ui.width(Style::Body, &f.text()[..s.end]));
                let color = if ui.is_live() { theme::ACCENT_DEEP } else { theme::LINE };
                ui.fill(Rect::new(x + a, y - 1, b - a, line + 2), solid(color));
            }
            if f.is_empty() {
                ui.label(inner, Style::Body, theme::FAINT, Align::Left, hint);
            } else {
                ui.text(x, y, Style::Body, theme::TEXT, f.text());
            }
            if focused && ui.is_live() {
                if (phase / BLINK).is_multiple_of(2) {
                    ui.fill(Rect::new(x + pen, y - 1, 2, line + 2), solid(theme::ACCENT));
                }
                ui.wake_at(ui.now() + BLINK - phase % BLINK);
            }
        });
        out
    }
}

/// The keys that mean something to a field.
fn wanted(k: &Key) -> bool {
    use key::*;
    k.char.is_some()
        || k.ctrl() && matches!(k.key, A | C | X | V | INSERT | LEFT | RIGHT | BACKSPACE | DELETE)
        || k.mods & 0xc == 0 && matches!(k.key, LEFT | RIGHT | HOME | END | BACKSPACE | DELETE | ENTER | ESCAPE | INSERT)
}

fn edit(f: &mut Field, k: &Key, clip: &mut Option<String>) -> Edited {
    let step = if k.ctrl() { Step::Word } else { Step::Char };
    let (shift, ctrl) = (k.shift(), k.ctrl());
    let mut out = Edited::default();
    match k.key {
        key::LEFT | key::RIGHT => f.step(step, k.key == key::LEFT, shift),
        key::HOME | key::END => f.step(Step::End, k.key == key::HOME, shift),
        key::BACKSPACE => f.erase(step, true),
        key::DELETE if !shift => f.erase(step, false),
        key::ENTER => out.done = true,
        key::ESCAPE => out.left = true,
        key::A if ctrl => f.select_all(),
        key::C | key::X | key::INSERT if ctrl && !f.selected().is_empty() => {
            *clip = Some(f.selected().into());
            if k.key == key::X {
                f.erase(Step::Char, false);
            }
        }
        _ => {
            if let Some(c) = k.char {
                f.insert(c.encode_utf8(&mut [0; 4]));
            }
        }
    }
    out
}

/// How far something long has been moved up.
#[derive(Clone, Copy, Debug)]
pub struct Scroll(Spring);

impl Default for Scroll {
    fn default() -> Scroll {
        Scroll(Spring::new(0.0, 0.0, 0))
    }
}

/// The width of a scroll bar.
pub(crate) const BAR: i32 = 12;

impl Scroll {
    /// Go there softly.
    pub fn go(&mut self, to: i32, now: u64) {
        self.0.aim(to as f32, now);
    }

    pub fn jump(&mut self, to: i32) {
        self.0 = Spring::new(to as f32, to as f32, 0);
    }

    /// Where it is going.
    pub fn target(&self) -> i32 {
        self.0.target() as i32
    }

    /// So that `from` to `to` can be seen in a view `h` high.
    pub fn reveal(&mut self, from: i32, to: i32, h: i32, now: u64) {
        let t = self.target();
        let new = t.max(to - h).min(from);
        if new != t {
            self.go(new, now);
        }
    }
}

impl Ui {
    /// The wheel and the bar for `h` pixels of something seen through `r`:
    /// how far up it is to be drawn.  The bar takes the right edge of `r`.
    pub fn scroll(&mut self, name: impl Hash, r: Rect, s: &mut Scroll, h: i32) -> i32 {
        let id = self.id(name);
        let now = self.now();
        let most = (h - r.h).max(0);
        if self.listens() && self.input.wheel != 0 {
            let over = self.input.pointer.is_some_and(|(x, y)| r.intersect(&self.visible()).has(x, y));
            if over {
                s.go(s.target() + std::mem::take(&mut self.input.wheel), now);
            }
        }
        if s.target() > most || s.target() < 0 {
            s.go(s.target().clamp(0, most), now);
        }
        if most > 0 {
            let track = Rect::new(r.right() - BAR, r.y, BAR, r.h);
            let len = (r.h as i64 * r.h as i64 / h as i64).max(32).min(r.h as i64) as i32;
            let way = (r.h - len).max(1);
            let at = |v: f32| r.y + (v.clamp(0.0, most as f32) * way as f32 / most as f32) as i32;
            let t = self.touch(id, track);
            let grip = self.id(("grip", id));
            if let (true, Some((_, y))) = (t.held, self.input.pointer) {
                let top = at(s.0.at(now));
                if t.pressed.is_some() {
                    // On the thumb: hold it there; beside: bring it here.
                    let on = y >= top && y < top + len;
                    self.set_number(grip, if on { y - top } else { len / 2 });
                }
                let hold = self.number(grip, len / 2);
                let to = ((y - hold - r.y) as i64 * most as i64 / way as i64) as i32;
                s.jump(to.clamp(0, most));
            } else if t.held {
                self.number(grip, len / 2);
            }
            let hot = self.moving(self.id(("hot", id)), if t.hot || t.held { 1.0 } else { 0.0 });
            let w = 4 + (hot * 4.0) as i32;
            // At rest it is where it was sent, to the pixel.
            let top = at(if s.0.rests(0.4, now) { s.target() as f32 } else { s.0.at(now) });
            let thumb = Rect::new(track.right() - 2 - w, top + 2, w, len - 4);
            self.round(thumb, w / 2, solid(Ui::between(theme::LINE & 0xff_ffff, theme::FAINT, 0.5 + hot / 2.0)));
        }
        if !s.0.rests(0.4, now) {
            self.wake_at(now);
            s.0.at(now) as i32
        } else {
            s.target()
        }
    }

    /// Something `h` high seen through `r`: `f` draws it in the place it is
    /// given.
    pub fn scrolled<R>(
        &mut self,
        name: impl Hash,
        r: Rect,
        s: &mut Scroll,
        h: i32,
        f: impl FnOnce(&mut Ui, Rect) -> R,
    ) -> R {
        let up = self.scroll(name, r, s, h);
        let bar = if h > r.h { BAR } else { 0 };
        self.clipped(r, |ui| f(ui, Rect::new(r.x, r.y - up, r.w - bar, h)))
    }
}

/// A line of a menu.
#[derive(Clone, Debug, PartialEq)]
pub enum Item<'a> {
    Do { icon: Option<Icon>, text: &'a str, hint: &'a str, on: bool },
    Line,
}

impl<'a> Item<'a> {
    pub fn new(text: &'a str) -> Item<'a> {
        Item::Do { icon: None, text, hint: "", on: true }
    }

    pub fn icon(self, i: Icon) -> Item<'a> {
        match self {
            Item::Do { text, hint, on, .. } => Item::Do { icon: Some(i), text, hint, on },
            l => l,
        }
    }

    /// The key that does the same.
    pub fn hint(self, hint: &'a str) -> Item<'a> {
        match self {
            Item::Do { icon, text, on, .. } => Item::Do { icon, text, hint, on },
            l => l,
        }
    }

    pub fn on(self, on: bool) -> Item<'a> {
        match self {
            Item::Do { icon, text, hint, .. } => Item::Do { icon, text, hint, on },
            l => l,
        }
    }
}

/// How a menu or a dialog has ended.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Answer {
    Chosen(usize),
    Left,
}

impl Ui {
    /// A menu with its corner at `at`, or where it fits.  The program calls
    /// this in every pass until there is an answer.
    pub fn menu(&mut self, name: impl Hash, at: (i32, i32), items: &[Item]) -> Option<Answer> {
        const LINE: i32 = 9;
        const ROW: i32 = 30;
        let height = |i: &Item| if *i == Item::Line { LINE } else { ROW };
        let mut w = 160;
        for i in items {
            if let Item::Do { text, hint, .. } = i {
                let hint = if hint.is_empty() { 0 } else { self.width(Style::Small, hint) + 24 };
                w = w.max(self.width(Style::Body, text) + hint + 60);
            }
        }
        let h = items.iter().map(height).sum::<i32>() + 12;
        let all = self.area();
        let place = |at: i32, len: i32, whole: i32| {
            (if at + len > whole - 4 && at - len >= 4 { at - len } else { at.min(whole - len - 4) }).max(4)
        };
        let r = Rect::new(place(at.0, w, all.w), place(at.1, h, all.h), w, h);

        self.layer(name, |ui, t| {
            let r = r.moved(0, ((1.0 - t) * -8.0) as i32);
            ui.panel(r, 8);
            let can = |i: usize| matches!(items.get(i), Some(Item::Do { on: true, .. }));
            let mark = ui.id("mark");
            let mut marked = ui.number(mark, -1);
            let mut answer = None;
            let n = items.len() as i32;
            if let Some(k) = ui.key(|k| matches!(k.key, key::UP | key::DOWN | key::ENTER | key::ESCAPE | key::SPACE)) {
                match k.key {
                    key::ESCAPE => answer = Some(Answer::Left),
                    key::UP | key::DOWN => {
                        let step = if k.key == key::UP { n - 1 } else { 1 };
                        let mut i = if marked < 0 && k.key == key::UP { 0 } else { marked };
                        for _ in 0..n {
                            i = (i + step).rem_euclid(n);
                            if can(i as usize) {
                                marked = i;
                                break;
                            }
                        }
                    }
                    _ if marked >= 0 => answer = Some(Answer::Chosen(marked as usize)),
                    _ => {}
                }
            }
            // The pointer marks when it moves, so that it does not fight the
            // arrows.
            let spot = ui.input.pointer.map_or(-1, |(x, y)| y << 14 | x);
            let old = ui.id("spot");
            let moved = ui.number(old, spot) != spot;
            ui.set_number(old, spot);

            let mut rows = r.inset(6);
            for (i, item) in items.iter().enumerate() {
                let row = rows.cut_top(height(item));
                let Item::Do { icon, text, hint, on } = item else {
                    ui.rule(Rect::new(row.x + 6, row.y + 4, row.w - 12, 1));
                    continue;
                };
                let t = ui.touch(ui.id(i), row);
                if moved && t.hot {
                    marked = if *on { i as i32 } else { -1 };
                }
                if t.clicked && *on {
                    answer = Some(Answer::Chosen(i));
                }
                if marked == i as i32 {
                    ui.round(row, 5, solid(theme::ACCENT_DEEP));
                }
                let color = if *on { theme::TEXT } else { theme::FAINT };
                let mut row = row;
                row.cut_left(8);
                let sign = row.cut_left(16);
                if let Some(i) = icon {
                    ui.icon(sign, 16, *i, color);
                }
                row.cut_left(10);
                row.cut_right(10);
                ui.label(row, Style::Small, theme::QUIET, Align::Right, hint);
                ui.label(row, Style::Body, color, Align::Left, text);
            }
            ui.set_number(mark, marked);
            // Before the first pass with this menu on top nothing is outside.
            let out = |ui: &Ui| ui.input.pointer.is_some_and(|(x, y)| !r.has(x, y));
            if ui.listens() && ui.input.pressed.is_some() && out(ui) {
                answer = Some(Answer::Left);
            }
            answer
        })
    }

    /// The ground of what lies above the window.
    fn panel(&mut self, r: Rect, radius: i32) {
        self.shadow(r);
        self.round(r, radius, theme::PANEL);
        self.ring(r, radius, theme::LINE);
    }

    /// A window in the window, `w` by `h`: what `f` draws in it is all that
    /// can be used until the program stops calling this.
    pub fn dialog<R>(
        &mut self,
        name: impl Hash,
        w: i32,
        h: i32,
        title: &str,
        f: impl FnOnce(&mut Ui, Rect) -> R,
    ) -> R {
        let all = self.area();
        self.layer(name, |ui, t| {
            ui.fill(all, sheer(0x0c1018, 130));
            let r = all.middle(w.min(all.w - 16), h.min(all.h - 16)).moved(0, ((1.0 - t) * -14.0) as i32);
            ui.panel(r, 10);
            let mut inner = r.inset(theme::MARGIN + 4);
            let head = inner.cut_top(26);
            ui.label(head, Style::Title, theme::STRONG, Align::Left, title);
            inner.cut_top(10);
            f(ui, inner)
        })
    }

    /// Buttons at the right end of the bottom of `r`, the first one leftmost;
    /// the one for Enter has the keyboard at first.
    pub fn answers(&mut self, r: &mut Rect, buttons: &[(&str, Weight)], enter: usize) -> Option<usize> {
        let mut row = r.cut_bottom(theme::CONTROL);
        r.cut_bottom(theme::MARGIN);
        let mut answer = None;
        let places: Vec<Rect> = buttons
            .iter()
            .rev()
            .map(|(text, _)| {
                let b = row.cut_right(self.button_width(text));
                row.cut_right(theme::GAP);
                b
            })
            .collect();
        for (i, (text, weight)) in buttons.iter().enumerate() {
            let name = ("answer", i);
            if self.push_button(name, places[buttons.len() - 1 - i], None, text, *weight, true) {
                answer = Some(i);
            }
            if i == enter && self.is_unfocused() {
                self.set_focus(self.id(name));
            }
        }
        answer
    }

    /// A question; Escape is `Left`.
    pub fn ask(
        &mut self,
        name: impl Hash,
        title: &str,
        text: &str,
        buttons: &[(&str, Weight)],
        enter: usize,
    ) -> Option<Answer> {
        const W: i32 = 440;
        let lines = self.wrap(Style::Body, text, W - 2 * (theme::MARGIN + 4)).len() as i32;
        let h = lines * (self.line_height(Style::Body) + 3) + 26 + 10 + 2 * (theme::MARGIN + 4) + theme::MARGIN + theme::CONTROL;
        self.dialog(name, W, h, title, |ui, mut r| {
            let answer = ui.answers(&mut r, buttons, enter).map(Answer::Chosen);
            ui.paragraph(r, Style::Body, theme::TEXT, text);
            if ui.shortcut(key::ESCAPE, 0) { Some(Answer::Left) } else { answer }
        })
    }

    /// A question that wants a line of text: `Chosen(0)` is yes.
    pub fn ask_text(&mut self, name: impl Hash, title: &str, f: &mut Field, hint: &str, yes: &str, no: &str) -> Option<Answer> {
        let h = 26 + 10 + 2 * (theme::MARGIN + 4) + theme::MARGIN + 2 * theme::CONTROL;
        self.dialog(name, 440, h, title, |ui, mut r| {
            if ui.is_unfocused() {
                ui.set_focus(ui.id("text"));
            }
            let place = r.cut_top(theme::CONTROL);
            let e = ui.field("text", place, f, hint);
            let mut rest = r;
            let answer = ui.answers(&mut rest, &[(no, Weight::Plain), (yes, Weight::Main)], 1);
            match answer {
                _ if e.left || ui.shortcut(key::ESCAPE, 0) => Some(Answer::Left),
                _ if e.done => Some(Answer::Chosen(0)),
                Some(1) => Some(Answer::Chosen(0)),
                Some(_) => Some(Answer::Left),
                None => None,
            }
        })
    }
}
