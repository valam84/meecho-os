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
pub mod net;
pub mod notes;
pub mod panel;
pub mod power;
pub mod screen;
pub mod services;
pub mod size;
pub mod switcher;

use meecho_display::{state, Action, Desk, Event};
use meecho_sys::net::Interface;
use meecho_sys::time::Time;
use meecho_toolkit::{key, theme, Icon, Rect, Scale, Ui};
use std::collections::HashMap;

/// What is open above the panel: one thing at a time.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Open {
    Start,
    Notes,
    Network,
    Power,
    Size,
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
    Scale(Scale),
    /// Seconds.
    Rest(u32),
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
    /// The network's interfaces, but the one inside.
    pub net: Vec<Interface>,
    pub power: power::Power,
    /// The user knows that it is low (1), or nearly empty (2).
    told_low: u8,
    /// The screen in pixels, and what it is drawn in.
    pub screen: (i32, i32),
    pub scale: Scale,
    /// Dark after so many seconds, 0: never.
    pub rest: u32,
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
            Part::Popup(Open::Network) => self.net_ui(ui),
            Part::Popup(Open::Power) => self.power_ui(ui),
            Part::Popup(Open::Size) => self.size_ui(ui),
            Part::Popup(Open::Window { number, .. }) => self.window_ui(number, ui),
            Part::Switcher => self.switch_ui(ui),
            Part::Note(id) => self.note_ui(id, ui),
        }
    }

    /// Where it is on a screen of this size, in points; notes have places of their own.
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
            Part::Popup(Open::Network) => above(w, self.net_size()),
            Part::Popup(Open::Power) => above(w, Self::POWER),
            Part::Popup(Open::Size) => above(w, Self::SIZE),
            Part::Popup(Open::Window { x, .. }) => above(x, menu::WINDOW),
            Part::Switcher => {
                let (sw, sh) = self.switch.as_ref().map_or((0, 0), |s| s.size(h - panel::HEIGHT - 16));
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
            key::PLUS | key::PAD_PLUS => self.step_size(true),
            key::MINUS | key::PAD_MINUS => self.step_size(false),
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

#[cfg(test)]
mod tests {
    use super::*;
    use meecho_toolkit::{keymap, mods, Input, Key};

    const SCREEN: (i32, i32) = (1920, 1080);
    const NOW: u64 = 1_000_000_000;

    fn shell() -> Shell {
        Shell { apps: apps::all(), screen: SCREEN, ..Shell::default() }
    }

    fn window(s: &mut Shell, window: u32, state: u32) {
        s.hear(&Event::Window { window, pid: 100 + window as i32, state }, NOW);
    }

    fn pass(s: &mut Shell, part: Part, ui: &mut Ui, i: Input) {
        let r = s.place(part, SCREEN);
        let i = Input { now: i.now.max(NOW), focused: true, ..i };
        ui.pass(i, (r.w, r.h), |ui| s.ui(part, ui));
    }

    fn click(s: &mut Shell, part: Part, ui: &mut Ui, x: i32, y: i32, button: u32) {
        let i = Input { pointer: Some((x, y)), ..Input::default() };
        pass(s, part, ui, i);
        pass(s, part, ui, Input { pressed: Some((button, 1)), ..i });
        pass(s, part, ui, Input { released: Some(button), ..i });
    }

    fn press(s: &mut Shell, part: Part, ui: &mut Ui, key: u32, mods: u32) {
        let key = Key { key, mods, char: keymap::char_of(key, mods) };
        pass(s, part, ui, Input { key: Some(key), ..Input::default() });
    }

    #[test]
    fn a_program_is_found_by_its_letters() {
        let (mut s, mut ui, part) = (shell(), Ui::default(), Part::Popup(Open::Start));
        s.hear(&Event::ShellKey { time: NOW, key: key::SUPER, mods: 0 }, NOW);
        assert_eq!(s.open, Some(Open::Start));
        pass(&mut s, part, &mut ui, Input::default());
        // "ре" with the Russian letters.
        for k in [key::H, 0x7_0017] {
            press(&mut s, part, &mut ui, k, mods::SECOND_LAYOUT);
        }
        press(&mut s, part, &mut ui, key::ENTER, 0);
        assert!(matches!(&s.orders[..], [Order::Start(a)] if a.name == "Редактор"), "{:?}", s.orders);
        assert_eq!(s.open, None);
        // What is no program is a command; arrows go around.
        s.orders.clear();
        s.toggle(Open::Start, NOW);
        let mut ui = Ui::default();
        pass(&mut s, part, &mut ui, Input::default());
        for k in [key::L, key::S, key::UP, key::ENTER] {
            press(&mut s, part, &mut ui, k, 0);
        }
        assert_eq!(s.orders, [Order::Run("ls".into())]);
    }

    #[test]
    fn the_way_out_asks_once() {
        let (mut s, mut ui, part) = (shell(), Ui::default(), Part::Popup(Open::Start));
        s.toggle(Open::Start, NOW);
        let foot = menu::height(s.apps.len()) - 28;
        click(&mut s, part, &mut ui, 60, foot, 1);
        assert_eq!((s.orders.len(), s.open), (0, Some(Open::Start)));
        // Enter is for "no".
        press(&mut s, part, &mut ui, key::ENTER, 0);
        assert_eq!((s.orders.len(), s.open), (0, Some(Open::Start)));
        click(&mut s, part, &mut ui, 60, foot, 1);
        click(&mut s, part, &mut ui, 340, foot, 1);
        assert_eq!((&s.orders[..], s.open), (&[Order::PowerOff][..], None));
    }

    #[test]
    fn a_button_shows_and_puts_away() {
        let (mut s, mut ui) = (shell(), Ui::default());
        window(&mut s, 7, 0);
        window(&mut s, 9, state::ACTIVE);
        assert_eq!(s.desk.recent, [9, 7]);
        click(&mut s, Part::Panel, &mut ui, 100, 20, 1);
        click(&mut s, Part::Panel, &mut ui, 300, 20, 1);
        assert_eq!(s.orders, [Order::Act(7, Action::Activate), Order::Act(9, Action::Minimise)]);
        click(&mut s, Part::Panel, &mut ui, 300, 20, 2);
        let Some(open @ Open::Window { number: 9, .. }) = s.open else { panic!("{:?}", s.open) };
        s.orders.clear();
        click(&mut s, Part::Popup(open), &mut Ui::default(), 60, menu::WINDOW.1 - 20, 1);
        assert_eq!((&s.orders[..], s.open), (&[Order::Act(9, Action::Close)][..], None));
        s.toggle(open, NOW + SAME_PRESS);
        s.hear(&Event::WindowGone { window: 9 }, NOW);
        assert_eq!(s.open, None);
    }

    #[test]
    fn the_press_that_closes_does_not_open() {
        let (mut s, mut ui) = (shell(), Ui::default());
        s.toggle(Open::Start, NOW);
        s.left(NOW);
        click(&mut s, Part::Panel, &mut ui, 10, 40, 1);
        assert_eq!(s.open, None);
        click(&mut s, Part::Panel, &mut ui, 10, 40, 1);
        assert_eq!(s.open, Some(Open::Start));
        click(&mut s, Part::Panel, &mut ui, SCREEN.0 - 1, 40, 1);
        s.left(NOW);
        s.toggle(Open::Notes, NOW + SAME_PRESS);
        assert_eq!(s.open, Some(Open::Notes));
    }

    #[test]
    fn notes_come_and_go() {
        let mut s = shell();
        for i in 0..6 {
            s.note(Icon::Bell, 0, &format!("Новость {i}"), "и ещё", 107, NOW);
        }
        assert_eq!((s.notes.shown().count(), s.notes.fresh), (4, 6));
        let (first, second) = (s.notes.shown().next().unwrap().id, s.notes.shown().nth(1).unwrap().id);
        s.notes.hold(first, NOW + 5_000_000);
        assert!(!s.notes.expire(NOW + 5_000_000));
        assert!(s.notes.expire(NOW + 6_500_000));
        assert_eq!(s.notes.shown().map(|n| n.id).collect::<Vec<_>>(), [first]);
        assert_ne!(first, second);
        // A click brings the window it is from.
        window(&mut s, 7, state::MINIMISED);
        let n = s.notes.shown().next().unwrap().clone();
        let mut ui = Ui::default();
        let size = (notes::WIDTH, Shell::note_height(&ui, &n));
        for i in [Input::default(), Input { pressed: Some((1, 1)), ..Input::default() }, Input { released: Some(1), ..Input::default() }] {
            let i = Input { pointer: Some((50, 20)), now: NOW, ..i };
            ui.pass(i, size, |ui| s.ui(Part::Note(n.id), ui));
        }
        assert_eq!((s.notes.shown().count(), &s.orders[..]), (0, &[Order::Act(7, Action::Activate)][..]));
        s.toggle(Open::Notes, NOW);
        assert_eq!((s.notes.fresh, s.notes.all.len()), (0, 6));
        s.note(Icon::Bell, 0, "В списке", "", 0, NOW);
        assert_eq!((s.notes.fresh, s.notes.shown().count()), (0, 0));
    }

    #[test]
    fn the_list_of_alt_tab_stays_in_its_order() {
        let mut s = shell();
        (1..=3).for_each(|w| window(&mut s, w, state::ACTIVE));
        s.hear(&Event::Switch { window: 2 }, NOW);
        window(&mut s, 2, state::ACTIVE);
        s.hear(&Event::Switch { window: 1 }, NOW);
        let at = s.switch.clone().unwrap();
        assert_eq!((at.windows, at.at), (vec![3, 2, 1], 1));
        s.hear(&Event::Switch { window: 0 }, NOW);
        assert_eq!(s.switch, None);
    }

    #[test]
    fn the_size_is_chosen_with_the_mouse_and_with_keys() {
        let (mut s, mut ui, part) = (shell(), Ui::default(), Part::Popup(Open::Size));
        s.toggle(Open::Size, NOW);
        click(&mut s, part, &mut ui, 210, 88, 1);
        click(&mut s, part, &mut ui, 60, 216, 1);
        click(&mut s, part, &mut ui, 300, 216, 1);  // as it is
        assert_eq!(s.orders, [Order::Scale(Scale::Larger), Order::Rest(300)]);
        // It stays open: the user looks and may choose again.
        assert_eq!(s.open, Some(Open::Size));
        s.orders.clear();
        s.scale = Scale::Larger;
        let steps = [key::PLUS, key::PAD_MINUS];
        let _ = steps.map(|key| s.hear(&Event::ShellKey { time: NOW, key, mods: 8 }, NOW));
        assert_eq!(s.orders, [Order::Scale(Scale::Double), Order::Scale(Scale::Large)]);
        // There is no more and no less than there is.
        s.orders.clear();
        for scale in [Scale::Normal, Scale::Double] {
            s.scale = scale;
            s.step_size(scale == Scale::Double);
        }
        // Nor what the screen has no room for.
        (s.screen, s.scale) = ((1024, 768), Scale::Larger);
        s.step_size(true);
        click(&mut s, part, &mut ui, 300, 88, 1);
        assert_eq!(s.orders, []);
    }

    #[test]
    fn a_long_menu_is_seen_piece_by_piece() {
        let (mut s, mut ui, part) = (shell(), Ui::default(), Part::Popup(Open::Start));
        s.toggle(Open::Start, NOW);
        let go = |s: &mut Shell, ui: &mut Ui, i: Input| ui.pass(Input { now: NOW, focused: true, ..i }, (400, 64 + 56 + 8 + 2 * 54), |ui| s.ui(part, ui));
        go(&mut s, &mut ui, Input::default());
        for _ in 0..s.apps.len() - 1 {
            go(&mut s, &mut ui, Input { key: Some(Key { key: key::DOWN, mods: 0, char: None }), ..Input::default() });
        }
        // The last is the second that is seen.
        let at = Input { pointer: Some((100, 64 + 54 + 20)), ..Input::default() };
        go(&mut s, &mut ui, at);
        go(&mut s, &mut ui, Input { pressed: Some((1, 1)), ..at });
        go(&mut s, &mut ui, Input { released: Some(1), ..at });
        assert_eq!(s.orders, [Order::Start(s.apps.last().unwrap().clone())]);
    }

    /// Whatever is done, and with however many windows.
    #[test]
    fn whatever_happens() {
        let mut seed = 5u32;
        let mut random = |n: u32| {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            (seed >> 8) % n
        };
        let mut s = shell();
        let mut uis: HashMap<String, Ui> = HashMap::new();
        for step in 0..20_000u64 {
            let now = NOW + step * 40_000;
            match random(13) {
                0 => window(&mut s, 1 + random(60), random(16)),
                1 => s.hear(&Event::WindowGone { window: 1 + random(60) }, now),
                2 => s.hear(&Event::ShellKey { time: now, key: [key::SUPER, key::N, key::ONE, key::E][random(4) as usize], mods: 8 }, now),
                3 => s.hear(&Event::Switch { window: random(60) }, now),
                4 => s.note(Icon::Bell, 0, "Слово", &"много слов ".repeat(random(40) as usize), 101, now),
                5 => s.left(now),
                6 => {
                    let net = Interface { name: "em0".into(), up: random(2) == 0, received: now, ..Interface::default() };
                    s.changed |= s.network(Some(vec![net; random(4) as usize]));
                }
                7 => {
                    let text = format!("ac {}\nbattery {}\nstate charging\n", ["online", "offline"][random(2) as usize], random(120));
                    s.changed |= s.power(power::Power::of(&text), now);
                }
                _ => {}
            }
            s.notes.expire(now);
            let mut parts = vec![Part::Panel];
            parts.extend(s.open.map(Part::Popup));
            parts.extend(s.switch.as_ref().map(|_| Part::Switcher));
            parts.extend(s.notes.shown().map(|n| Part::Note(n.id)));
            let part = parts[random(parts.len() as u32) as usize];
            let mut r = s.place(part, SCREEN);
            r.h = r.h.max(60);
            assert!(r.x >= 0 && r.right() <= SCREEN.0, "{part:?} {r:?}");
            let pointer = Some((random(r.w as u32) as i32, random(r.h as u32) as i32));
            let key = [key::UP, key::DOWN, key::ENTER, key::TAB, key::ESCAPE, key::A][random(6) as usize];
            let mut i = Input { now, pointer, focused: true, ..Input::default() };
            let ui = uis.entry(format!("{part:?}")).or_default();
            match random(4) {
                0 => i.key = Some(Key { key, mods: 0, char: keymap::char_of(key, 0) }),
                1 => i.pressed = Some((1 + random(2), 1)),
                2 => i.released = Some(1),
                _ => i.wheel = random(200) as i32 - 100,
            }
            ui.pass(i, (r.w, r.h), |ui| s.ui(part, ui));
            s.orders.clear();
        }
    }
}
