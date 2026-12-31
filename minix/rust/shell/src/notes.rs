//! What the user is told: for a while in the corner of the screen, and after
//! that in the list behind the bell.

use crate::{look, Order, Shell};
use meecho_toolkit::{theme, Align, Icon, Rect, Scroll, Style, Ui};
use std::collections::VecDeque;

/// How long a note is on the screen, and how much longer after the pointer
/// was on it.
const STAY: u64 = 6_000_000;
const LINGER: u64 = 2_000_000;
/// So many at once on the screen, and in the list.
const SHOWN: usize = 4;
const KEPT: usize = 50;

pub const WIDTH: i32 = 360;
const LINES: usize = 4;

#[derive(Clone, Debug, PartialEq)]
pub struct Note {
    pub id: u64,
    pub icon: Icon,
    pub color: u32,
    pub about: String,
    pub more: String,
    /// The program that it is from.
    pub pid: i32,
    /// "12:34"
    at: String,
    /// When it goes from the screen; None: it has gone.
    until: Option<u64>,
}

#[derive(Default)]
pub struct Notes {
    pub all: VecDeque<Note>,
    /// How many have come since the list was looked at.
    pub fresh: usize,
    next: u64,
    scroll: Scroll,
}

impl Notes {
    /// Those on the screen, the oldest first.
    pub fn shown(&self) -> impl Iterator<Item = &Note> {
        self.all.iter().filter(|n| n.until.is_some())
    }

    fn get(&mut self, id: u64) -> Option<&mut Note> {
        self.all.iter_mut().find(|n| n.id == id)
    }

    /// The pointer is on it: it stays.
    pub fn hold(&mut self, id: u64, now: u64) {
        if let Some(u) = self.get(id).and_then(|n| n.until.as_mut()) {
            *u = (*u).max(now + LINGER);
        }
    }

    pub fn dismiss(&mut self, id: u64) {
        if let Some(n) = self.get(id) {
            n.until = None;
        }
    }

    pub fn dismiss_all(&mut self) {
        self.all.iter_mut().for_each(|n| n.until = None);
    }

    /// True if one goes.
    pub fn expire(&mut self, now: u64) -> bool {
        let mut any = false;
        for n in self.all.iter_mut().filter(|n| n.until.is_some_and(|u| u <= now)) {
            (n.until, any) = (None, true);
        }
        any
    }

    pub fn due(&self) -> Option<u64> {
        self.shown().filter_map(|n| n.until).min()
    }
}

impl Shell {
    /// Tell the user.
    pub fn note(&mut self, icon: Icon, color: u32, about: &str, more: &str, pid: i32, now: u64) {
        let quiet = self.open == Some(crate::Open::Notes);
        let n = &mut self.notes;
        n.next += 1;
        n.all.push_back(Note {
            id: n.next,
            icon,
            color,
            about: about.into(),
            more: more.trim().into(),
            pid,
            at: format!("{:02}:{:02}", self.time.hour, self.time.minute),
            until: (!quiet).then_some(now + STAY),
        });
        if n.all.len() > KEPT {
            n.all.pop_front();
        }
        while n.shown().count() > SHOWN {
            let first = n.shown().next().map(|n| n.id).unwrap_or(0);
            n.dismiss(first);
        }
        if !quiet {
            n.fresh += 1;
        }
        self.changed = true;
    }

    /// How high a note is.
    pub fn note_height(ui: &Ui, n: &Note) -> i32 {
        let lines = Self::note_lines(ui, n).0.len() as i32;
        24 + ui.line_height(Style::Bold) + lines * (ui.line_height(Style::Body) + 3)
    }

    /// The text below the head, and whether that is not all of it.
    fn note_lines<'a>(ui: &Ui, n: &'a Note) -> (Vec<&'a str>, bool) {
        let mut l = if n.more.is_empty() { Vec::new() } else { ui.wrap(Style::Body, &n.more, WIDTH - 66) };
        let cut = l.len() > LINES;
        l.truncate(LINES);
        (l, cut)
    }

    /// One note, by itself or in the list.
    fn note_face(ui: &mut Ui, r: Rect, n: &Note, end: i32) {
        let mut r = Rect::new(r.x + 14, r.y + 11, r.w - 28, r.h);
        let sign = r.cut_left(20);
        let line = ui.line_height(Style::Bold);
        ui.icon(Rect::new(sign.x, sign.y, 18, line + 2), 18, n.icon, n.color);
        r.cut_left(10);
        let mut head = r.cut_top(line);
        head.cut_right(end);
        ui.label(head, Style::Bold, theme::STRONG, Align::Left, &n.about);
        r.cut_top(3);
        let (lines, cut) = Self::note_lines(ui, n);
        for (i, l) in lines.iter().enumerate() {
            let row = r.cut_top(ui.line_height(Style::Body) + 3);
            let last = cut && i + 1 == lines.len();
            let more = if last { format!("{l}…") } else { String::new() };
            ui.label(row, Style::Body, look::SOFT, Align::Left, if last { &more } else { l });
        }
    }

    /// A note on the screen.
    pub fn note_ui(&mut self, id: u64, ui: &mut Ui) {
        ui.set_ground(look::ground());
        let Some(n) = self.notes.get(id).cloned() else { return };
        let r = ui.area();
        let t = ui.touch(ui.id("note"), r);
        let warm = ui.moving(ui.id("hot"), if t.hot { 1.0 } else { 0.0 });
        ui.fill(r, theme::sheer(theme::STRONG, (warm * 14.0) as u32));
        Self::note_face(ui, r, &n, if t.hot { 22 } else { 0 });
        if t.hot {
            ui.icon(Rect::new(r.right() - 32, r.y + 9, 20, 20), 14, Icon::Close, theme::QUIET);
        }
        if t.clicked || t.right {
            self.notes.dismiss(id);
            self.changed = true;
            if t.clicked && ui.pointer().is_some_and(|p| p.0 < r.w - 36) {
                self.go_to(n.pid);
            }
        }
    }

    /// Bring forward the window that a note is from.
    fn go_to(&mut self, pid: i32) {
        let window = self.desk.recent.iter().filter_map(|w| self.desk.window(*w)).find(|w| w.pid == pid);
        if let Some(w) = window {
            self.orders.push(Order::Act(w.number, meecho_display::Action::Activate));
        }
    }

    /// The list behind the bell.
    pub fn notes_ui(&mut self, ui: &mut Ui) {
        if ui.shortcut(meecho_toolkit::key::ESCAPE, 0) {
            self.open = None;
            self.changed = true;
        }
        ui.set_ground(look::ground());
        let mut r = ui.area();
        let mut head = r.cut_top(52);
        head.cut_left(16);
        head.cut_right(10);
        if !self.notes.all.is_empty() {
            let b = head.cut_right(96).middle(96, 30);
            if ui.push_button("clear", b, None, "Очистить", meecho_toolkit::Weight::Flat, true) {
                self.notes.all.clear();
                self.changed = true;
            }
        }
        ui.label(head, Style::Bold, theme::STRONG, Align::Left, "Уведомления");
        ui.rule(r.cut_top(1));
        if self.notes.all.is_empty() {
            ui.icon(Rect::new(r.x, r.y + r.h / 2 - 50, r.w, 40), 32, Icon::Bell, theme::FAINT);
            let line = Rect::new(r.x, r.y + r.h / 2, r.w, 24);
            ui.label(line, Style::Body, theme::QUIET, Align::Middle, "Новостей нет");
            return;
        }
        let r = r.inset(4);
        let heights: Vec<i32> = self.notes.all.iter().rev().map(|n| Self::note_height(ui, n)).collect();
        let h = heights.iter().sum::<i32>();
        let mut scroll = self.notes.scroll;
        let notes: Vec<Note> = self.notes.all.iter().rev().cloned().collect();
        let gone = ui.scrolled("list", r, &mut scroll, h, |ui, mut place| {
            let mut chosen = None;
            for (n, h) in notes.iter().zip(heights) {
                let row = place.cut_top(h);
                if row.intersect(&ui.visible()).is_empty() {
                    continue;
                }
                let t = ui.touch(ui.id(n.id), row);
                if t.hot {
                    ui.round(row, 8, theme::sheer(theme::STRONG, 16));
                }
                Self::note_face(ui, row, n, 48);
                let at = Rect::new(row.right() - 62, row.y + 11, 48, ui.line_height(Style::Bold));
                ui.label(at, Style::Small, theme::QUIET, Align::Right, &n.at);
                if t.clicked {
                    chosen = Some(n.pid);
                }
            }
            chosen
        });
        self.notes.scroll = scroll;
        if let Some(pid) = gone {
            self.go_to(pid);
            self.open = None;
            self.changed = true;
        }
    }
}
