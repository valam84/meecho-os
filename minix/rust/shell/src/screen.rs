//! The shell's surfaces, and what it does to the system.

use crate::apps::{self, Children};
use crate::power::Power;
use crate::services::{News, Services};
use crate::{notes, panel, size, Order, Part, Shell};
use meecho_display::{now, warn, Display, Event, Role};
use meecho_sys::net::interfaces;
use meecho_sys::time::local_time;
use meecho_toolkit::{scale_of, theme, Icon, Pane, Scale, Ui};
use std::io;
use std::process::Command;
use std::time::Duration;

/// How often the clock, the network, the battery, the services and our children are looked at.
const LOOK: u64 = 1_000_000;
/// Between notes.
const GAP: i32 = 8;

struct Shown {
    part: Part,
    /// Of its upper edge.
    y: i32,
    pane: Pane,
}

pub struct Screen {
    d: Display,
    size: (i32, i32),
    shell: Shell,
    children: Children,
    services: Services,
    shown: Vec<Shown>,
    /// Of the scale before, until the new ones are there.
    old: Vec<Shown>,
    next: u32,
    /// Knows how wide text is before there is a picture for it.
    ruler: Ui,
}

/// Be the shell until the display server ends or tells us to.
pub fn run() -> io::Result<()> {
    let mut d = Display::connect()?;
    d.be_shell()?;
    let s = d.screen();
    let size = (s.width as i32, s.height as i32);
    let scale = scale_of(&d);
    let shell = Shell { apps: apps::installed(), time: local_time(), screen: size, scale, rest: kept(REST).unwrap_or(size::REST), ..Shell::default() };
    d.set_rest(shell.rest)?;
    // What was chosen for a larger screen; it is kept for that one.
    let least = size::at_most(scale, size);
    if least != scale {
        d.set_scale(least.percent())?;
    }
    let mut s = Screen {
        d,
        size,
        shell,
        children: Children::default(),
        services: Services::default(),
        shown: Vec::new(),
        old: Vec::new(),
        next: 0,
        ruler: Ui::at_scale(Scale::Normal),
    };
    s.services.look();
    s.shell.network(interfaces());
    s.shell.power(Power::read(), now());
    let mut look = now() + LOOK;
    loop {
        s.arrange()?;
        let due = s.shown.iter().filter_map(|p| p.pane.due()).chain(s.shell.notes.due()).chain([look]).min();
        let mut limit = Duration::from_micros(due.unwrap_or(0).saturating_sub(now()));
        while let Some(e) = s.d.next(Some(limit))? {
            s.take(e)?;
            limit = Duration::ZERO;
        }
        let t = now();
        if t >= look {
            look = t + LOOK;
            s.look(t);
        }
        s.shell.changed |= s.shell.notes.expire(t);
        s.arrange()?;
        for p in &mut s.shown {
            let shell = &mut s.shell;
            p.pane.turn(&mut s.d, &mut |ui: &mut Ui| shell.ui(p.part, ui))?;
        }
        // The new panel has come: the windows' room does not change twice.
        for p in s.old.drain(..) {
            p.pane.close(&mut s.d)?;
        }
        s.obey()?;
    }
}

impl Screen {
    fn take(&mut self, e: Event) -> io::Result<()> {
        let t = now();
        let popup = self.shown.iter().find(|p| matches!(p.part, Part::Popup(_))).map(|p| p.pane.surface());
        match e {
            Event::Focus { surface, gained: false, .. } | Event::Close { surface } if Some(surface) == popup => {
                self.shell.left(t);
            }
            Event::Scale { .. } => {
                self.shell.scale = scale_of(&self.d);
                self.shell.changed = true;
                self.old.append(&mut self.shown);
            }
            Event::Window { pid, .. } => {
                self.shell.signs.entry(pid).or_insert_with(|| apps::sign_of(pid));
            }
            Event::WindowGone { .. } => {
                let windows = &self.shell.desk.windows;
                self.shell.signs.retain(|pid, _| windows.iter().any(|w| w.pid == *pid));
            }
            _ => {}
        }
        self.shell.hear(&e, t);
        for p in &mut self.shown {
            let shell = &mut self.shell;
            p.pane.take(&mut self.d, e, &mut |ui: &mut Ui| shell.ui(p.part, ui))?;
            if let (Part::Note(id), true) = (p.part, p.pane.is_hot()) {
                self.shell.notes.hold(id, t);
            }
        }
        self.obey()
    }

    /// What is seen once a second.
    fn look(&mut self, t: u64) {
        let time = local_time();
        self.shell.changed |= time != self.shell.time;
        self.shell.time = time;
        self.shell.changed |= self.shell.network(interfaces());
        self.shell.changed |= self.shell.power(Power::read(), t);
        for n in self.services.look() {
            let (icon, color, about, more) = match n {
                News::Restarted { name, pid, times } => {
                    let more = format!("Процесс {pid}, перезапусков: {times}");
                    (Icon::Refresh, theme::GOOD, format!("Служба {name} запущена заново"), more)
                }
                News::Stopped { name } => {
                    (Icon::Warning, theme::WARN, format!("Служба {name} остановлена"), String::new())
                }
            };
            self.shell.note(icon, color, &about, &more, 0, t);
        }
        for (name, how) in self.children.fallen() {
            let about = format!("{name}: программа закрылась с ошибкой");
            self.shell.note(Icon::Warning, theme::DANGER, &about, &how, 0, t);
        }
        for p in &self.shown {
            if let (Part::Note(id), true) = (p.part, p.pane.is_hot()) {
                self.shell.notes.hold(id, t);
            }
        }
    }

    /// Make the surfaces those that the shell wants now.
    fn arrange(&mut self) -> io::Result<()> {
        if !std::mem::take(&mut self.shell.changed) && !self.shown.is_empty() {
            return Ok(());
        }
        let (scale, screen) = (self.shell.scale, self.size);
        let points = size::points(scale, screen);
        let mut wanted = vec![(Part::Panel, self.shell.place(Part::Panel, points))];
        if let Some(o) = self.shell.open {
            wanted.push((Part::Popup(o), self.shell.place(Part::Popup(o), points)));
        }
        if self.shell.switch.as_ref().is_some_and(|s| s.windows.len() > 1) {
            wanted.push((Part::Switcher, self.shell.place(Part::Switcher, points)));
        }
        // The newest note is the lowest.
        let mut floor = points.1 - panel::HEIGHT - 12;
        let notes: Vec<notes::Note> = self.shell.notes.shown().cloned().collect();
        for n in notes.iter().rev() {
            let mut r = self.shell.place(Part::Note(n.id), points);
            r.h = Shell::note_height(&self.ruler, n);
            r.y = floor - r.h;
            floor = r.y - GAP;
            wanted.push((Part::Note(n.id), r));
        }

        let mut i = 0;
        while i < self.shown.len() {
            if wanted.iter().any(|w| w.0 == self.shown[i].part) {
                i += 1;
            } else {
                self.shown.remove(i).pane.close(&mut self.d)?;
            }
        }
        for (part, r) in wanted {
            let r = size::pixels(scale, r, points, screen);
            if let Some(p) = self.shown.iter_mut().find(|p| p.part == part) {
                p.pane.stir();
                if p.y != r.y {
                    p.y = r.y;
                    self.d.place(p.pane.surface(), role(part), r.x, r.y)?;
                }
                continue;
            }
            self.next += 1;
            self.d.create_surface(self.next, r.w as u32, r.h as u32)?;
            self.d.place(self.next, role(part), r.x, r.y)?;
            let pane = Pane::at_scale(self.next, (r.w, r.h), true, scale);
            self.shown.push(Shown { part, y: r.y, pane });
        }
        Ok(())
    }

    fn obey(&mut self) -> io::Result<()> {
        if self.shell.orders.is_empty() {
            return Ok(());
        }
        // The menu goes first: to start a program takes its time.
        self.arrange()?;
        for o in std::mem::take(&mut self.shell.orders) {
            let (name, r) = match o {
                Order::Act(window, action) => {
                    self.d.act(window, action)?;
                    continue;
                }
                Order::Layout => {
                    self.d.next_layout()?;
                    continue;
                }
                Order::Scale(s) => {
                    self.d.set_scale(s.percent())?;
                    keep(SCALE, s.percent());
                    continue;
                }
                Order::Rest(seconds) => {
                    self.d.set_rest(seconds)?;
                    keep(REST, seconds);
                    (self.shell.rest, self.shell.changed) = (seconds, true);
                    continue;
                }
                Order::Quit => {
                    self.d.quit_desktop()?;
                    continue;
                }
                Order::Start(a) => (a.name.to_owned(), self.children.start_app(&a)),
                Order::Run(c) => {
                    let r = self.children.start("Терминал", apps::TERMINAL, &["-e", &c]);
                    ("Терминал".to_owned(), r)
                }
                Order::PowerOff => ("Выключение".to_owned(), system("/sbin/poweroff")),
                Order::Reboot => ("Перезагрузка".to_owned(), system("/sbin/reboot")),
            };
            if let Err(e) = r {
                warn!("shell: {name}: {e}");
                let about = format!("{name}: не запускается");
                self.shell.note(Icon::Warning, theme::DANGER, &about, &e.to_string(), 0, now());
            }
        }
        Ok(())
    }
}

/// What was chosen, a number each, for the next time.  `desktop` reads the
/// first and we the other.
const SCALE: &str = ".desktop-scale";
const REST: &str = ".desktop-rest";

fn keep(name: &str, value: u32) {
    let Some(home) = std::env::var_os("HOME") else { return };
    let path = std::path::Path::new(&home).join(name);
    if let Err(e) = std::fs::write(&path, format!("{value}\n")) {
        warn!("shell: {}: {e}", path.display());
    }
}

fn kept(name: &str) -> Option<u32> {
    let path = std::path::Path::new(&std::env::var_os("HOME")?).join(name);
    // More than a day is no choice of ours, and the server would hang up.
    std::fs::read_to_string(path).ok()?.trim().parse().ok().filter(|v| *v <= 86400)
}

fn system(program: &str) -> io::Result<()> {
    Command::new(program).spawn().map(|_| ())
}

fn role(p: Part) -> Role {
    match p {
        Part::Panel => Role::Panel,
        Part::Popup(_) => Role::Menu,
        Part::Switcher | Part::Note(_) => Role::Note,
    }
}
