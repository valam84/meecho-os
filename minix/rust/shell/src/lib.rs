//! The shell of MEECHO's desktop: the panel, the start menu, the list of
//! windows of Alt-Tab and the notes.  To the display server it is a client
//! like others, but for the requests that only a shell may make.
//!
//! What is here knows nothing of surfaces: it hears what happens, says what
//! is in each of the pictures, and leaves behind what is to be done.
//! `screen` does the rest.

pub mod apps;
mod look;
pub mod menu;
pub mod notes;
pub mod panel;
pub mod screen;
pub mod services;
pub mod switcher;

use meecho_display::{state, Action, Desk, Event};
use meecho_sys::time::Time;
use meecho_toolkit::{key, theme, Icon, Rect, Ui};
use std::collections::HashMap;

/// What is open above the panel: one thing at a time.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Open {
    Start,
    Notes,
    /// The menu of a window's button, which begins at `x`.
    Window { number: u32, x: i32 },
}

/// The pictures there are.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Part {
    Panel,
    Popup(Open),
    Switcher,
    Note(u64),
}

/// To be done by the one who has the connection.
#[derive(Clone, Debug, PartialEq)]
pub enum Order {
    Act(u32, Action),
    Layout,
    Start(apps::App),
    /// A command, in a terminal.
    Run(String),
    Quit,
    PowerOff,
    Reboot,
}

/// A press on the button of what is open takes the keyboard from it, which
/// closes it, before the button hears of the press.
const SAME_PRESS: u64 = 400_000;

#[derive(Default)]
pub struct Shell {
    pub desk: Desk,
    pub apps: Vec<apps::App>,
    /// What a program is known by, by its process.
    pub signs: HashMap<i32, Icon>,
    pub time: Time,
    pub open: Option<Open>,
    shut: Option<(Open, u64)>,
    menu: menu::Menu,
    pub notes: notes::Notes,
    pub switch: Option<switcher::Switch>,
    pub orders: Vec<Order>,
    /// All pictures may be out of date.
    pub changed: bool,
}

impl Shell {
    pub fn ui(&mut self, part: Part, ui: &mut Ui) {
        match part {
            Part::Panel => self.panel_ui(ui),
            Part::Popup(Open::Start) => self.start_ui(ui),
            Part::Popup(Open::Notes) => self.notes_ui(ui),
            Part::Popup(Open::Window { number, .. }) => self.window_ui(number, ui),
            Part::Switcher => self.switch_ui(ui),
            Part::Note(id) => self.note_ui(id, ui),
        }
    }

    /// Where it is on a screen of this size; notes have places of their own.
    pub fn place(&self, part: Part, (w, h): (i32, i32)) -> Rect {
        let floor = h - panel::HEIGHT - 8;
        let above = |x: i32, (pw, ph): (i32, i32)| {
            let (pw, ph) = (pw.min(w), ph.min(floor));
            Rect::new(x.min(w - pw - 8).max(0), floor - ph, pw, ph)
        };
        match part {
            Part::Panel => Rect::new(0, h - panel::HEIGHT, w, panel::HEIGHT),
            Part::Popup(Open::Start) => above(8, (menu::WIDTH, menu::height(self.apps.len()))),
            Part::Popup(Open::Notes) => above(w, (notes::WIDTH + 16, 480)),
            Part::Popup(Open::Window { x, .. }) => above(x, menu::WINDOW),
            Part::Switcher => {
                let (sw, sh) = self.switch.as_ref().map_or((0, 0), |s| s.size());
                Rect::new(0, 0, w, h - panel::HEIGHT).middle(sw.min(w), sh)
            }
            Part::Note(_) => Rect::new(w - notes::WIDTH - 12, 0, notes::WIDTH, 0),
        }
    }

    /// Open it, or close it if it is that.
    pub fn toggle(&mut self, o: Open, now: u64) {
        self.changed = true;
        let same = |p: Open| p == o || matches!((p, o), (Open::Window { number: a, .. }, Open::Window { number: b, .. }) if a == b);
        if self.open.is_some_and(same) {
            self.open = None;
            return;
        }
        if self.shut.take().is_some_and(|(p, t)| same(p) && now < t + SAME_PRESS) {
            return;
        }
        self.open = Some(o);
        self.menu = menu::Menu::default();
        if o == Open::Notes {
            self.notes.dismiss_all();
            self.notes.fresh = 0;
        }
    }

    /// The keyboard has gone to something else.
    pub fn left(&mut self, now: u64) {
        if let Some(o) = self.open.take() {
            self.shut = Some((o, now));
            self.changed = true;
        }
    }

    /// Take in what is not for one of the surfaces.
    pub fn hear(&mut self, e: &Event, now: u64) {
        match *e {
            Event::Switch { window } => self.switching(window),
            Event::ShellKey { key, time, .. } => self.key(key, time.max(now)),
            _ => self.changed |= self.desk.take(e),
        }
        for t in std::mem::take(&mut self.desk.told) {
            self.note(Icon::Bell, theme::ACCENT, &t.about, &t.more, t.pid, now);
        }
        if let Some(Open::Window { number, .. }) = self.open {
            if self.desk.window(number).is_none() {
                self.open = None;
            }
        }
    }

    /// A key with Super, or Super alone.
    fn key(&mut self, k: u32, now: u64) {
        let app = |path: &str| self.apps.iter().find(|a| a.path == path).cloned();
        match k {
            key::SUPER => self.toggle(Open::Start, now),
            key::N => self.toggle(Open::Notes, now),
            key::ENTER | key::T => self.orders.extend(app(apps::TERMINAL).map(Order::Start)),
            key::E => self.orders.extend(app(apps::FILES).map(Order::Start)),
            _ if (key::ONE..key::ONE + 9).contains(&k) => {
                if let Some(w) = self.desk.windows.get((k - key::ONE) as usize) {
                    let act = if w.is(state::ACTIVE) { Action::Minimise } else { Action::Activate };
                    self.orders.push(Order::Act(w.number, act));
                }
            }
            _ => {}
        }
    }
}
