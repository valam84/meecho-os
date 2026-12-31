//! The panel along the lower edge of the screen: the start button, the
//! windows, the keyboard's layout, the size of things, the network,
//! the battery, the bell and the clock.

use crate::{look, Open, Order, Shell};
use meecho_display::{state, Action};
use meecho_toolkit::{mods, theme, Align, Icon, Rect, Style, Ui};

pub const HEIGHT: i32 = 44;
const PAD: i32 = 4;
const WIDEST: i32 = 210;
const DAYS: [&str; 7] = ["вс", "пн", "вт", "ср", "чт", "пт", "сб"];
const MONTHS: [&str; 12] =
    ["янв", "фев", "мар", "апр", "мая", "июн", "июл", "авг", "сен", "окт", "ноя", "дек"];

impl Shell {
    /// The face of a button of the panel; what the mouse does to it.
    fn key_face(ui: &mut Ui, name: impl std::hash::Hash, r: Rect, on: f32) -> meecho_toolkit::Touch {
        let id = ui.id(name);
        let t = ui.touch(id, r);
        let hot = ui.moving(ui.id(("hot", id)), if t.held && t.hot { 0.4 } else if t.hot { 1.0 } else { 0.0 });
        let on = ui.moving(ui.id(("on", id)), on);
        ui.round(r, 7, look::warm(on * 0.13 + hot * 0.08));
        t
    }

    pub fn panel_ui(&mut self, ui: &mut Ui) {
        ui.set_ground(look::ground());
        let mut r = ui.area();
        ui.fill(r.cut_top(1), look::warm(0.08));
        let mut r = Rect::new(r.x + PAD, r.y + PAD, r.w - 2 * PAD, r.h - 2 * PAD + 1);

        // A click beyond the button, in the corner of the screen, is for it
        // too: the corner is easy to hit.
        let start = r.cut_left(44);
        let on = if self.open == Some(Open::Start) { 1.0 } else { 0.0 };
        let t = Self::key_face(ui, "start", start, on);
        let corner = ui.touch(ui.id("corner"), Rect::new(0, 0, start.right(), HEIGHT));
        let mark = start.middle(20, 20);
        ui.round(mark, 10, theme::solid(theme::ACCENT));
        ui.round(mark.inset(3), 7, theme::solid(theme::BACK & 0xff_ffff));
        ui.round(mark.inset(7), 3, theme::solid(theme::ACCENT));
        if t.pressed.is_some() || corner.pressed.is_some() {
            self.toggle(Open::Start, ui.now());
        }
        r.cut_left(PAD * 2);

        let clock = r.cut_right(92);
        let t = Self::key_face(ui, "clock", clock, 0.0);
        let (hour, minute) = (self.time.hour, self.time.minute);
        let mut text = clock.inset(2);
        text.cut_right(8);
        let line = text.cut_top(text.h / 2);
        ui.label(line, Style::Bold, theme::TEXT, Align::Right, &format!("{hour:02}:{minute:02}"));
        let day = DAYS[self.time.weekday as usize % 7];
        let month = MONTHS[(self.time.month as usize + 11) % 12];
        let date = format!("{day}, {} {month}", self.time.day);
        ui.label(text, Style::Small, theme::QUIET, Align::Right, &date);
        r.cut_right(PAD);

        let bell = r.cut_right(38);
        let on = if self.open == Some(Open::Notes) { 1.0 } else { 0.0 };
        let b = Self::key_face(ui, "bell", bell, on);
        let fresh = self.notes.fresh > 0;
        ui.icon(bell, 18, Icon::Bell, if fresh { theme::STRONG } else { theme::QUIET });
        if fresh {
            let dot = Rect::new(bell.x + 21, bell.y + 6, 9, 9);
            ui.round(dot, 4, theme::solid(theme::ACCENT));
        }
        if t.pressed.is_some() || b.pressed.is_some() {
            self.toggle(Open::Notes, ui.now());
        }

        if self.power.battery.is_some() {
            let power = r.cut_right(crate::power::SIGN);
            let on = if self.open == Some(Open::Power) { 1.0 } else { 0.0 };
            let t = Self::key_face(ui, "power", power, on);
            self.power_sign(ui, power);
            if t.pressed.is_some() {
                self.toggle(Open::Power, ui.now());
            }
        }

        let net = r.cut_right(38);
        let on = if self.open == Some(Open::Network) { 1.0 } else { 0.0 };
        let t = Self::key_face(ui, "net", net, on);
        self.net_sign(ui, net);
        if t.pressed.is_some() {
            self.toggle(Open::Network, ui.now());
        }

        let size = r.cut_right(38);
        let on = if self.open == Some(Open::Size) { 1.0 } else { 0.0 };
        let t = Self::key_face(ui, "size", size, on);
        self.size_sign(ui, size);
        if t.pressed.is_some() {
            self.toggle(Open::Size, ui.now());
        }

        let layout = r.cut_right(38);
        let second = self.desk.locks & mods::SECOND_LAYOUT != 0;
        if Self::key_face(ui, "layout", layout, 0.0).clicked {
            self.orders.push(Order::Layout);
        }
        ui.label(layout, Style::Bold, theme::TEXT, Align::Middle, if second { "РУ" } else { "EN" });
        if self.desk.locks & mods::CAPS_LOCK != 0 {
            let line = Rect::new(layout.x + 9, layout.bottom() - 6, layout.w - 18, 2);
            ui.fill(line, theme::solid(theme::WARN));
        }
        r.cut_right(PAD * 2);
        self.buttons(ui, r);
    }

    /// One for each window, in the order they came in.
    fn buttons(&mut self, ui: &mut Ui, mut r: Rect) {
        let n = self.desk.windows.len() as i32;
        if n == 0 {
            return;
        }
        let w = ((r.w + PAD) / n - PAD).clamp(36, WIDEST);
        let mut wanted = None;
        for win in &self.desk.windows {
            if r.w < w {
                break;
            }
            let place = r.cut_left(w);
            r.cut_left(PAD);
            let (active, away) = (win.is(state::ACTIVE), win.is(state::MINIMISED));
            let menu = matches!(self.open, Some(Open::Window { number, .. }) if number == win.number);
            let on = if active || menu { 1.0 } else if away { 0.0 } else { 0.4 };
            let t = Self::key_face(ui, win.number, place, on);

            // The line under it is long for the active one.
            let long = ui.moving(ui.id(("line", win.number)), if active { 1.0 } else if away { 0.0 } else { 0.35 });
            let len = (6.0 + long * (place.w.min(120) - 30) as f32) as i32;
            let color = if active { theme::ACCENT } else { theme::FAINT };
            if !away || long > 0.0 {
                let line = Rect::new(place.x + (place.w - len) / 2, place.bottom() - 3, len, 3);
                ui.round(line, 1, theme::solid(color));
            }

            let color = match () {
                _ if active => theme::STRONG,
                _ if away => theme::QUIET,
                _ => theme::TEXT,
            };
            let mut inner = place;
            inner.cut_right(8);
            let sign = inner.cut_left(36.min(place.w));
            let hung = win.is(state::HUNG);
            let icon = if hung { Icon::Warning } else { self.signs.get(&win.pid).copied().unwrap_or(Icon::Window) };
            let tint = match () {
                _ if hung => theme::WARN,
                _ if away => theme::QUIET,
                _ => theme::ACCENT,
            };
            ui.icon(sign, 18, icon, tint);
            if place.w > 60 {
                ui.label(inner, Style::Body, color, Align::Left, &win.title);
            }
            if t.clicked {
                let act = if active { Action::Minimise } else { Action::Activate };
                self.orders.push(Order::Act(win.number, act));
            }
            if t.right {
                wanted = Some(Open::Window { number: win.number, x: place.x });
            }
        }
        if let Some(o) = wanted {
            self.toggle(o, ui.now());
        }
    }
}
