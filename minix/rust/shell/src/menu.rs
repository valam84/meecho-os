//! The start menu, and the menu of a window's button.

use crate::{apps, look, Order, Shell};
use meecho_display::{state, Action};
use meecho_toolkit::{key, theme, Align, Field, Icon, Rect, Style, Ui, Weight};

pub const WIDTH: i32 = 400;
const ROW: i32 = 54;
const HEAD: i32 = 64;
const FOOT: i32 = 56;
/// Room for so many programs even if there are fewer.
const ROWS: i32 = 5;

/// What cannot be undone asks once more.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum End {
    PowerOff,
    Reboot,
    Console,
}

#[derive(Default)]
pub struct Menu {
    text: Field,
    marked: usize,
    /// The first line that is seen, if not all are.
    first: usize,
    pointer: Option<(i32, i32)>,
    sure: Option<End>,
}

pub fn height(apps: usize) -> i32 {
    HEAD + ROWS.max(apps as i32) * ROW + 8 + FOOT
}

/// The lines of a menu: arrows and the pointer mark one, Enter and a click
/// choose it.
struct Marks<'a> {
    marked: &'a mut usize,
    moved: bool,
    enter: bool,
}

impl<'a> Marks<'a> {
    fn new(ui: &mut Ui, marked: &'a mut usize, pointer: &mut Option<(i32, i32)>, n: usize) -> Marks<'a> {
        let arrow = |k: &meecho_toolkit::Key| k.is(key::UP, 0) || k.is(key::DOWN, 0);
        if let (Some(k), true) = (ui.key(arrow), n > 0) {
            *marked = (*marked + if k.key == key::UP { n - 1 } else { 1 }) % n;
        }
        *marked = (*marked).min(n.saturating_sub(1));
        // At first the pointer lies where it lies; it marks when it moves.
        let moved = pointer.is_some() && *pointer != ui.pointer();
        *pointer = ui.pointer().or(*pointer).or(Some((-1, -1)));
        let enter = n > 0 && ui.shortcut(key::ENTER, 0);
        Marks { marked, moved, enter }
    }

    /// True if this one is chosen.
    fn line(&mut self, ui: &mut Ui, i: usize, r: Rect) -> bool {
        let t = ui.touch(ui.id(("line", i)), r);
        if self.moved && t.hot {
            *self.marked = i;
        }
        if *self.marked == i {
            ui.round(r, 8, look::warm(if t.held { 0.08 } else { 0.13 }));
        }
        t.clicked || self.enter && *self.marked == i
    }
}

impl Shell {
    pub fn start_ui(&mut self, ui: &mut Ui) {
        ui.set_ground(look::ground());
        let mut r = ui.area();
        let mut head = r.cut_top(HEAD).inset(14);
        let foot = r.cut_bottom(FOOT);
        let list = Rect::new(r.x + 8, r.y, r.w - 16, r.h);
        if ui.is_unfocused() {
            ui.set_focus(ui.id("text"));
        }
        if ui.shortcut(key::ESCAPE, 0) {
            match self.menu.sure.take() {
                Some(_) => {}
                None => self.open = None,
            }
            self.changed = true;
            return;
        }

        let can = |a: &apps::App| a.answers_to(self.menu.text.text());
        let found: Vec<apps::App> = self.apps.iter().filter(|a| can(a)).cloned().collect();
        let command = self.menu.text.text().trim().to_owned();
        let terminal = self.apps.iter().any(|a| a.path == apps::TERMINAL);
        // What is no program of ours may be a command.
        let run = !command.is_empty() && terminal;
        let n = found.len() + run as usize;
        let m = &mut self.menu;
        let before = m.text.text().to_owned();
        let mut marks = Marks::new(ui, &mut m.marked, &mut m.pointer, if m.sure.is_some() { 0 } else { n });

        head.x -= 2;
        head.w += 4;
        ui.field("text", head, &mut m.text, "Найти программу или команду");

        let mut chosen = None;
        let mut rows = list;
        let fit = (list.h / ROW).max(1) as usize;
        m.first = m.first.min(n.saturating_sub(fit)).clamp((*marks.marked + 1).saturating_sub(fit), *marks.marked);
        for i in m.first..n.min(m.first + fit) {
            let row = rows.cut_top(ROW);
            if marks.line(ui, i, row) {
                chosen = Some(i);
            }
            let (icon, name, about) = match found.get(i) {
                Some(a) => (a.icon, a.name.to_owned(), a.about),
                None => (Icon::ChevronRight, command.clone(), "Выполнить в терминале"),
            };
            let mut inner = row.inset(8);
            let tile = inner.cut_left(38);
            ui.round(tile, 9, theme::sheer(theme::ACCENT, 34));
            ui.icon(tile, 20, icon, theme::ACCENT);
            inner.cut_left(12);
            let top = inner.cut_top(20);
            ui.label(top, Style::Bold, theme::TEXT, Align::Left, &name);
            ui.label(inner, Style::Small, theme::QUIET, Align::Left, about);
        }
        if n == 0 {
            let line = Rect::new(list.x, list.y + 20, list.w, 24);
            ui.label(line, Style::Body, theme::QUIET, Align::Middle, "Ничего не нашлось");
        }
        if m.text.text() != before {
            m.marked = 0;
            ui.wake_at(ui.now());
        }
        match chosen {
            Some(i) => {
                self.orders.push(match found.into_iter().nth(i) {
                    Some(a) => Order::Start(a),
                    None => Order::Run(command),
                });
                self.open = None;
                self.changed = true;
            }
            None => self.foot(ui, foot),
        }
    }

    /// The ways out, or whether it is meant.
    fn foot(&mut self, ui: &mut Ui, mut r: Rect) {
        ui.fill(r, theme::sheer(0, 40));
        ui.fill(r.cut_top(1), look::warm(0.06));
        let mut r = r.inset(12);
        r.x -= 2;
        r.w += 4;
        let Some(end) = self.menu.sure else {
            let ends = [
                (Icon::Power, "Выключить", End::PowerOff),
                (Icon::Refresh, "Перезагрузить", End::Reboot),
                (Icon::Program, "В консоль", End::Console),
            ];
            let free = r.w - ends.iter().map(|e| ui.width(Style::Body, e.1) + 44).sum::<i32>();
            for (icon, text, end) in ends {
                let b = r.cut_left(ui.width(Style::Body, text) + 44);
                r.cut_left(free / 2);
                if ui.push_button(text, b, Some(icon), text, Weight::Flat, true) {
                    self.menu.sure = Some(end);
                    ui.set_focus(ui.id("no"));
                }
            }
            return;
        };
        let (ask, yes, order) = match end {
            End::PowerOff => ("Выключить компьютер?", "Выключить", Order::PowerOff),
            End::Reboot => ("Перезагрузить?", "Перезагрузить", Order::Reboot),
            End::Console => ("Закрыть все окна?", "Закрыть", Order::Quit),
        };
        let b = r.cut_right(ui.width(Style::Body, yes) + 28);
        if ui.push_button("yes", b, None, yes, Weight::Danger, true) {
            self.orders.push(order);
            self.open = None;
            self.changed = true;
        }
        r.cut_right(8);
        let b = r.cut_right(ui.width(Style::Body, "Отмена") + 28);
        if ui.push_button("no", b, None, "Отмена", Weight::Plain, true) {
            self.menu.sure = None;
            ui.set_focus(ui.id("text"));
        }
        ui.label(r, Style::Body, theme::TEXT, Align::Left, ask);
    }

    /// What can be done with a window.
    pub fn window_ui(&mut self, number: u32, ui: &mut Ui) {
        ui.set_ground(look::ground());
        let Some(w) = self.desk.window(number) else {
            self.open = None;
            self.changed = true;
            return;
        };
        let away = w.is(state::MINIMISED);
        let items = [
            match (away, w.is(state::MAXIMISED)) {
                (true, _) => (Icon::Window, "Показать", Action::Activate),
                (_, true) => (Icon::Window, "Вернуть размер", Action::Maximise),
                _ => (Icon::Window, "На весь экран", Action::Maximise),
            },
            (Icon::ArrowDown, "Свернуть", Action::Minimise),
            (Icon::Close, "Закрыть", Action::Close),
        ];
        let m = &mut self.menu;
        let mut marks = Marks::new(ui, &mut m.marked, &mut m.pointer, items.len());
        let mut r = ui.area().inset(6);
        for (i, (icon, text, action)) in items.into_iter().enumerate() {
            let row = r.cut_top(WINDOW_ROW);
            let on = !(away && action == Action::Minimise);
            let chosen = marks.line(ui, i, row);
            let color = if on { theme::TEXT } else { theme::FAINT };
            let mut inner = row;
            inner.cut_left(10);
            let sign = inner.cut_left(16);
            ui.icon(sign, 16, icon, color);
            inner.cut_left(12);
            ui.label(inner, Style::Body, color, Align::Left, text);
            if chosen && on {
                self.orders.push(Order::Act(number, action));
                self.open = None;
                self.changed = true;
            }
        }
        if ui.shortcut(key::ESCAPE, 0) {
            self.open = None;
            self.changed = true;
        }
    }
}

const WINDOW_ROW: i32 = 34;
pub const WINDOW: (i32, i32) = (210, 12 + 3 * WINDOW_ROW);
