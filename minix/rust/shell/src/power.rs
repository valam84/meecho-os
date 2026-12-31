//! The battery: the sign on the panel, what a click on it shows, and the
//! word in time before it is empty.  What is known comes from /proc/power
//! (minix/drivers/power/acpi/power.c); a PC without a battery has no sign.

use crate::{look, Open, Shell};
use meecho_toolkit::{key, theme, Align, Icon, Rect, Style, Ui};

const FILE: &str = "/proc/power";
/// Told at so many percent, and again at so many; at 3 the system goes off.
const LOW: u8 = 15;
const LAST: u8 = 7;

/// The sign's width on the panel.
pub const SIGN: i32 = 76;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Discharging,
    Charging,
    Full,
    Idle,
}

/// What the system knows; None: not known.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Power {
    pub mains: Option<bool>,
    /// Percent; None: there is no battery.
    pub battery: Option<u8>,
    pub state: Option<State>,
    /// Until it is empty, or full.
    pub minutes: Option<u32>,
    /// The warmest place in the machine.
    pub degrees: Option<i32>,
}

impl Power {
    pub fn read() -> Power {
        std::fs::read_to_string(FILE).map(|t| Power::of(&t)).unwrap_or_default()
    }

    /// Lines of a key and a value; there may be more of them one day.
    pub fn of(text: &str) -> Power {
        let mut p = Power::default();
        for (key, value) in text.lines().filter_map(|l| l.split_once(' ')) {
            let value = value.trim();
            match key {
                "ac" => p.mains = [("online", true), ("offline", false)].iter().find(|v| v.0 == value).map(|v| v.1),
                "battery" => p.battery = value.parse().ok().filter(|v| *v <= 100),
                "state" => {
                    p.state = match value {
                        "discharging" => Some(State::Discharging),
                        "charging" => Some(State::Charging),
                        "full" => Some(State::Full),
                        "idle" => Some(State::Idle),
                        _ => None,
                    }
                }
                "minutes" => p.minutes = value.parse().ok(),
                "temperature" => p.degrees = value.parse().ok(),
                _ => {}
            }
        }
        p
    }

    /// Nothing but the battery feeds it.
    fn alone(&self) -> bool {
        !self.mains.unwrap_or(self.state != Some(State::Discharging))
    }

    /// 0: enough, 1: low, 2: nearly nothing.
    fn need(&self) -> u8 {
        match self.battery {
            Some(b) if self.alone() => (b <= LOW) as u8 + (b <= LAST) as u8,
            _ => 0,
        }
    }

    fn color(&self) -> u32 {
        [theme::TEXT, theme::WARN, theme::DANGER][self.need() as usize]
    }
}

fn span(minutes: u32) -> String {
    match (minutes / 60, minutes % 60) {
        (0, m) => format!("{m} мин"),
        (h, 0) => format!("{h} ч"),
        (h, m) => format!("{h} ч {m} мин"),
    }
}

impl Shell {
    pub const POWER: (i32, i32) = (300, 212);

    /// What the system says now; whether anything that is seen is new.
    pub fn power(&mut self, new: Power, now: u64) -> bool {
        let old = std::mem::replace(&mut self.power, new);
        let need = new.need();
        if need > self.told_low {
            let b = new.battery.unwrap_or(0);
            let (about, more) = if need == 2 {
                let more = "Подключите питание. При 3 % компьютер выключится сам.";
                (format!("Батарея почти разряжена: {b} %"), more.to_owned())
            } else {
                let left = new.minutes.map(|m| format!("Хватит примерно на {}. ", span(m)));
                (format!("Батарея разряжается: {b} %"), left.unwrap_or_default() + "Подключите питание.")
            };
            self.note(Icon::Battery, new.color(), &about, &more, 0, now);
        }
        // Not anew when a percent comes back and goes: only after the mains.
        self.told_low = if new.alone() { need.max(self.told_low) } else { 0 };
        if new.battery.is_none() && self.open == Some(Open::Power) {
            self.open = None;
        }
        // The rest is seen only in the list.
        let sign = |p: &Power| (p.battery, p.state, p.need());
        sign(&old) != sign(&new) || self.open == Some(Open::Power) && old != new
    }

    /// The sign on the panel, in the middle of `r`: how full, and percent.
    pub(crate) fn power_sign(&self, ui: &mut Ui, r: Rect) {
        let b = self.power.battery.unwrap_or(0);
        let text = format!("{b} %");
        let charging = self.power.state == Some(State::Charging);
        let bolt = if charging { 11 } else { 0 };
        let mut r = r.middle(22 + bolt + 5 + ui.width(Style::Small, &text), 22);
        let color = self.power.color();
        Self::cell(ui, r.cut_left(22), b, color);
        if charging {
            ui.icon(r.cut_left(bolt), 12, Icon::Bolt, theme::GOOD);
        }
        r.cut_left(5);
        ui.label(r, Style::Small, color, Align::Left, &text);
    }

    /// The battery itself in a square of 22, filled as it is charged.
    fn cell(ui: &mut Ui, r: Rect, percent: u8, color: u32) {
        ui.icon(r, 22, Icon::Battery, color);
        let full = (percent as i32 * 12 + 50) / 100;
        if full > 0 {
            ui.round(Rect::new(r.x + 4, r.y + 8, full, 6), 1, theme::solid(color));
        }
    }

    pub fn power_ui(&mut self, ui: &mut Ui) {
        if ui.shortcut(key::ESCAPE, 0) {
            self.open = None;
            self.changed = true;
        }
        ui.set_ground(look::ground());
        let mut r = ui.area();
        let mut head = r.cut_top(52);
        head.cut_left(16);
        ui.label(head, Style::Bold, theme::STRONG, Align::Left, "Батарея");
        ui.rule(r.cut_top(1));
        r.cut_left(16);
        r.cut_right(16);
        r.cut_top(14);
        let p = self.power;
        let b = p.battery.unwrap_or(0);
        let row = r.cut_top(24);
        ui.label(row, Style::Bold, theme::STRONG, Align::Left, &format!("{b} %"));
        let (color, text) = match p.state {
            Some(State::Charging) => (theme::GOOD, "Заряжается"),
            Some(State::Full) => (theme::GOOD, "Заряжена"),
            Some(State::Idle) => (theme::QUIET, "Не заряжается"),
            Some(State::Discharging) => (if p.need() > 0 { p.color() } else { theme::QUIET }, "Разряжается"),
            None => (theme::QUIET, ""),
        };
        ui.label(row, Style::Body, color, Align::Right, text);
        r.cut_top(6);
        let bar = r.cut_top(8);
        ui.round(bar, 4, look::warm(0.13));
        let color = if p.need() > 0 { p.color() } else { theme::ACCENT };
        if b > 0 {
            ui.round(Rect { w: (bar.w * b as i32 / 100).max(8), ..bar }, 4, theme::solid(color));
        }
        r.cut_top(14);
        let mut line = |name: &str, value: Option<String>| {
            let row = r.cut_top(24);
            ui.label(row, Style::Small, theme::QUIET, Align::Left, name);
            let value = value.as_deref().unwrap_or("неизвестно");
            ui.label(row, Style::Small, look::SOFT, Align::Right, value);
        };
        match p.state {
            Some(State::Full) => line("До полного заряда", Some("0 мин".into())),
            Some(State::Charging) => line("До полного заряда", p.minutes.map(span)),
            _ => line("Осталось", p.minutes.map(span)),
        }
        line("Питание от сети", p.mains.map(|m| if m { "есть" } else { "нет" }.into()));
        line("Температура компьютера", p.degrees.map(|d| format!("{d} °C")));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn at(battery: u8, mains: bool) -> Power {
        let state = Some(if mains { State::Charging } else { State::Discharging });
        Power { mains: Some(mains), battery: Some(battery), state, ..Power::default() }
    }

    #[test]
    fn what_is_said_is_read() {
        let p = Power::of("ac offline\nbattery 87\nstate discharging\nminutes 95\ntemperature 54\nlid open\nnew thing\n");
        let want = Power { minutes: Some(95), degrees: Some(54), ..at(87, false) };
        assert_eq!(p, want);
        assert_eq!(Power::of(""), Power::default());
        assert_eq!(Power::of("battery\nbattery 101\nstate odd\nac maybe\nminutes -1\n"), Power::default());
        assert_eq!([5, 60, 95].map(span), ["5 мин", "1 ч", "1 ч 35 мин"]);
    }

    #[test]
    fn it_is_told_twice_and_again_after_the_mains() {
        let mut s = Shell::default();
        let mut told = |b, mains| {
            let before = s.notes.all.len();
            s.power(at(b, mains), 1);
            s.notes.all.len() - before
        };
        let way = [16, 15, 16, 15, 8, 7, 4].map(|b| told(b, false));
        assert_eq!(way, [0, 1, 0, 0, 0, 1, 0]);
        assert_eq!([told(4, true), told(5, true), told(5, false), told(4, false)], [0, 0, 1, 0]);
        // Without a word about the mains, the battery's own is taken.
        let mut s = Shell::default();
        s.power(Power { mains: None, ..at(10, false) }, 1);
        s.power(Power { mains: None, ..at(10, true) }, 1);
        assert_eq!(s.notes.all.len(), 1);
    }

    #[test]
    fn only_what_is_seen_is_news() {
        let mut s = Shell::default();
        assert!(!s.power(Power::default(), 1));
        assert!(!s.power(Power { degrees: Some(50), ..Power::default() }, 1));
        assert!(s.power(at(50, false), 1));
        assert!(!s.power(Power { minutes: Some(9), ..at(50, false) }, 1));
        s.open = Some(Open::Power);
        assert!(s.power(at(50, false), 1));
        assert!(s.power(Power::default(), 1));
        assert_eq!(s.open, None);
    }
}
