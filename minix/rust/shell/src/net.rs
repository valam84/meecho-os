//! The network: the sign on the panel and what a click on it shows.

use crate::{look, Shell};
use meecho_sys::net::{Carrier, Interface};
use meecho_toolkit::{key, theme, Align, Icon, Rect, Style, Ui};

pub const WIDTH: i32 = 340;
const HEAD: i32 = 52;
const CARD: i32 = 116;

/// How one interface does, the best last.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum How {
    Off,
    NoCable,
    /// Nobody has given it an address yet.
    NoAddress,
    Ready,
}

pub fn how(i: &Interface) -> How {
    match () {
        // Without a cable it keeps the address it had, for a while.
        _ if i.carrier == Carrier::No => How::NoCable,
        _ if !i.up => How::Off,
        _ if i.addresses.iter().all(|a| a.0.is_unspecified()) => How::NoAddress,
        _ => How::Ready,
    }
}

/// Bytes, for people.
fn amount(n: u64) -> String {
    let (mut n, mut unit) = (n as f64, 0);
    const UNITS: [&str; 5] = ["Б", "КБ", "МБ", "ГБ", "ТБ"];
    while n >= 999.5 && unit + 1 < UNITS.len() {
        n /= 1024.0;
        unit += 1;
    }
    let digits = if unit > 0 && n < 9.95 { 1 } else { 0 };
    format!("{n:.digits$} {}", UNITS[unit]).replace('.', ",")
}

impl Shell {
    /// What the system says now; whether anything that is seen is new.
    pub fn network(&mut self, all: Option<Vec<Interface>>) -> bool {
        let new: Vec<_> = all.unwrap_or_default().into_iter().filter(|i| !i.loopback).collect();
        // The counters are seen only in the list.
        let same = |a: &Interface, b: &Interface| a.name == b.name && how(a) == how(b);
        let seen = if self.open == Some(crate::Open::Network) {
            new != self.net
        } else {
            new.len() != self.net.len() || !new.iter().zip(&self.net).all(|(a, b)| same(a, b))
        };
        // The list is as high as it was when it was opened.
        if self.open == Some(crate::Open::Network) && new.len().max(1) != self.net.len().max(1) {
            self.open = None;
        }
        self.net = new;
        seen
    }

    pub fn net_size(&self) -> (i32, i32) {
        (WIDTH, HEAD + 1 + 12 + self.net.len().max(1) as i32 * CARD)
    }

    /// The sign on the panel, in the middle of `r`.
    pub(crate) fn net_sign(&self, ui: &mut Ui, r: Rect) {
        let best = self.net.iter().map(how).max();
        let color = match best {
            Some(How::Ready) => theme::TEXT,
            _ => theme::QUIET,
        };
        ui.icon(r, 18, Icon::Network, color);
        let corner = Rect::new(r.x + r.w / 2 + 2, r.y + r.h / 2 + 1, 10, 10);
        match best {
            Some(How::Ready) => {}
            Some(How::NoAddress) => ui.round(corner.inset(1), 4, theme::solid(theme::WARN)),
            _ => ui.icon(corner, 10, Icon::Close, theme::WARN),
        }
    }

    pub fn net_ui(&mut self, ui: &mut Ui) {
        if ui.shortcut(key::ESCAPE, 0) {
            self.open = None;
            self.changed = true;
        }
        ui.set_ground(look::ground());
        let mut r = ui.area();
        let mut head = r.cut_top(HEAD);
        head.cut_left(16);
        ui.label(head, Style::Bold, theme::STRONG, Align::Left, "Сеть");
        ui.rule(r.cut_top(1));
        if self.net.is_empty() {
            ui.icon(Rect::new(r.x, r.y + 22, r.w, 36), 30, Icon::Network, theme::FAINT);
            let line = Rect::new(r.x, r.y + 68, r.w, 24);
            ui.label(line, Style::Body, theme::QUIET, Align::Middle, "Сетевая карта не найдена");
            return;
        }
        r.cut_top(6);
        for i in &self.net {
            let mut card = r.cut_top(CARD);
            card.cut_left(16);
            card.cut_right(16);
            card.cut_top(8);
            let sign = card.cut_left(34);
            let how = how(i);
            let color = if how == How::Ready { theme::ACCENT } else { theme::QUIET };
            ui.icon(Rect::new(sign.x, sign.y, 22, 22), 20, Icon::Network, color);
            let title = card.cut_top(22);
            ui.label(title, Style::Bold, theme::STRONG, Align::Left, "Проводная сеть");
            ui.label(title, Style::Small, theme::QUIET, Align::Right, &i.name);
            let (color, text) = match how {
                How::Ready => (theme::GOOD, "Подключена"),
                How::NoAddress => (theme::WARN, "Ожидание адреса"),
                How::NoCable => (theme::QUIET, "Кабель не подключён"),
                How::Off => (theme::QUIET, "Выключена"),
            };
            ui.label(card.cut_top(24), Style::Body, color, Align::Left, text);
            let mut line = |name: &str, value: &str| {
                let row = card.cut_top(22);
                ui.label(row, Style::Small, theme::QUIET, Align::Left, name);
                ui.label(row, Style::Small, look::SOFT, Align::Right, value);
            };
            if let (How::Ready, Some((a, bits))) = (how, i.addresses.iter().find(|a| !a.0.is_unspecified())) {
                line("Адрес", &format!("{a}/{bits}"));
                line("Принято и отправлено", &format!("{} и {}", amount(i.received), amount(i.sent)));
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::Open;

    fn card(up: bool, carrier: Carrier, address: &str) -> Interface {
        let addresses = address.parse().map(|a| (a, 24)).into_iter().collect();
        Interface { name: "em0".into(), up, carrier, addresses, ..Interface::default() }
    }

    #[test]
    fn how_a_card_does() {
        assert_eq!(how(&card(false, Carrier::Unknown, "")), How::Off);
        assert_eq!(how(&card(true, Carrier::No, "10.0.2.15")), How::NoCable);
        assert_eq!(how(&card(true, Carrier::Yes, "")), How::NoAddress);
        assert_eq!(how(&card(true, Carrier::Yes, "0.0.0.0")), How::NoAddress);
        assert_eq!(how(&card(true, Carrier::Unknown, "10.0.2.15")), How::Ready);
    }

    #[test]
    fn amounts() {
        let told = [0, 999, 1000, 1536, 10 << 20, u64::MAX].map(amount);
        assert_eq!(told, ["0 Б", "999 Б", "1,0 КБ", "1,5 КБ", "10 МБ", "16777216 ТБ"]);
    }

    #[test]
    fn only_what_is_seen_is_news() {
        let mut s = Shell::default();
        let mut i = card(true, Carrier::Yes, "10.0.2.15");
        let lo = Interface { loopback: true, ..i.clone() };
        assert!(!s.network(None));
        assert!(!s.network(Some(vec![lo.clone()])));
        assert!(s.network(Some(vec![lo, i.clone()])));
        i.received = 7;
        assert!(!s.network(Some(vec![i.clone()])));
        s.open = Some(Open::Network);
        i.received = 8;
        assert!(s.network(Some(vec![i.clone()])));
        assert!(!s.network(Some(vec![i])));
        assert!(s.network(None));
    }
}
