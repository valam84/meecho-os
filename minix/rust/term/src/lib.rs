//! `term`: a terminal in a window.

pub mod vt;

use meecho_palette as p;
use meecho_sys::pty::Pty;
use meecho_toolkit::{key, keymap, mods, now, theme, Align, Answer, Icon, Item, Key, Rect, Scroll, Style, Ui};
use std::io::{ErrorKind, Read, Write};
use std::os::fd::{AsFd, BorrowedFd};
use std::os::unix::process::CommandExt;
use std::process::{Child, Command};
use vt::{Cell, Color, Look, Vt};

/// Around the text.
const PAD: i32 = 8;
/// What a program says between two looks at the window; one that talks
/// without end is not to keep it from being drawn.
const GULP: usize = 1 << 16;
/// How long to wait before a program that does not read is tried again.
const AGAIN: u64 = 20_000;

/// A place in the text: a line counted from the first that ever was, and a
/// column, or the one past the last.
type Spot = (u64, usize);

pub struct Term {
    vt: Vt,
    pty: Option<Pty>,
    child: Option<Child>,
    /// What is typed and not yet taken.
    typed: Vec<u8>,
    /// Why nothing more will come.
    over: Option<String>,
    /// Stay when the program ends, so that what it said can be read.
    stay: bool,
    quit: bool,
    scroll: Scroll,
    /// The text is followed as it grows.
    follow: bool,
    chosen: Option<(Spot, Spot)>,
    /// Where the button went down, and how much a step is: letters, words,
    /// lines.
    from: (Spot, u32),
    menu: Option<(i32, i32)>,
}

impl Term {
    /// A shell, or a command in one.
    pub fn new(command: Option<&str>) -> Term {
        let shell = std::env::var("SHELL").ok().filter(|s| s.starts_with('/')).unwrap_or("/bin/sh".into());
        let mut c = Command::new(&shell);
        match command {
            // As if after a login: /etc/profile is read.
            None => _ = c.arg0(format!("-{}", shell.rsplit('/').next().unwrap_or("sh"))),
            Some(text) => _ = c.arg("-c").arg(text),
        }
        c.env("TERM", "xterm");
        if let Some(home) = std::env::var_os("HOME") {
            c.current_dir(home);
        }
        let mut t = Term::silent();
        t.stay = command.is_some();
        match Pty::spawn(c, t.vt.columns as u16, t.vt.rows as u16) {
            Ok((pty, child)) => (t.pty, t.child) = (Some(pty), Some(child)),
            Err(e) => t.over = Some(format!("{shell}: {e}")),
        }
        t
    }

    /// Without a program: `vt` is all there is.
    pub fn silent() -> Term {
        Term {
            vt: Vt::new(80, 24),
            pty: None,
            child: None,
            typed: Vec::new(),
            over: None,
            stay: true,
            quit: false,
            scroll: Scroll::default(),
            follow: true,
            chosen: None,
            from: ((0, 0), 1),
            menu: None,
        }
    }

    pub fn vt(&mut self) -> &mut Vt {
        &mut self.vt
    }

    /// Take what the program says.
    fn hear(&mut self) {
        let Some(pty) = &mut self.pty else { return };
        let mut buf = [0; GULP];
        match pty.file.read(&mut buf) {
            Ok(n) if n > 0 => {
                self.vt.write(&buf[..n]);
                self.typed.append(&mut self.vt.reply);
            }
            Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::Interrupted) => {}
            _ => self.end(),
        }
    }

    /// The other end is closed: the program is over, or about to be.
    fn end(&mut self) {
        self.pty = None;
        let status = self.child.take().and_then(|mut c| c.wait().ok());
        self.quit = !self.stay;
        self.over = Some(match status {
            Some(s) if !s.success() => format!("Программа закончилась: {s}"),
            _ => "Программа закончилась".into(),
        });
    }

    fn send(&mut self) {
        let Some(pty) = &mut self.pty else { return self.typed.clear() };
        while !self.typed.is_empty() {
            match pty.file.write(&self.typed) {
                Ok(n) if n > 0 => _ = self.typed.drain(..n),
                Err(e) if e.kind() == ErrorKind::Interrupted => {}
                Err(e) if e.kind() == ErrorKind::WouldBlock => return,
                // Reading will tell.
                _ => return self.typed.clear(),
            }
        }
    }

    fn paste(&mut self, text: &str) {
        let text = text.replace('\n', "\r");
        if self.vt.modes.paste {
            // It cannot end the marks itself.
            let text = text.replace('\x1b', "");
            self.typed.extend(format!("\x1b[200~{text}\x1b[201~").bytes());
        } else {
            self.typed.extend(text.bytes());
        }
    }

    fn cell(&self, line: u64, x: usize) -> char {
        let i = line.saturating_sub(self.vt.lost) as usize;
        self.vt.line(i).and_then(|l| l.cells.get(x)).map_or(' ', |c| c.c)
    }

    /// `a` and `b` in their order, widened to whole words or lines.
    fn widen(&self, a: Spot, b: Spot, step: u32) -> (Spot, Spot) {
        let (mut a, mut b) = (a.min(b), a.max(b));
        match step {
            1 => {}
            2 => {
                let word = |c: char| c.is_alphanumeric() || "_-./~:@%+=".contains(c);
                while a.1 > 0 && word(self.cell(a.0, a.1 - 1)) {
                    a.1 -= 1;
                }
                while b.1 < self.vt.columns && word(self.cell(b.0, b.1)) {
                    b.1 += 1;
                }
            }
            _ => (a.1, b.1) = (0, self.vt.columns),
        }
        (a, b)
    }

    fn chosen_text(&self) -> String {
        let Some((a, b)) = self.chosen else { return String::new() };
        let mut out = String::new();
        for n in a.0.max(self.vt.lost)..=b.0 {
            let Some(line) = self.vt.line((n - self.vt.lost) as usize) else { break };
            let from = if n == a.0 { a.1 } else { 0 };
            let to = if n == b.0 { b.1 } else { self.vt.columns }.min(line.cells.len());
            let part: String = line.cells.get(from..to).unwrap_or(&[]).iter().map(|c| c.c).collect();
            if line.wrapped && n < b.0 {
                out.push_str(&part);
            } else {
                out.push_str(part.trim_end());
                out.push_str(if n < b.0 { "\n" } else { "" });
            }
        }
        out
    }

    fn keys(&mut self, ui: &mut Ui) {
        const BOTH: u32 = mods::CTRL | mods::SHIFT;
        let Some(k) = ui.key(|_| true) else { return };
        if let (Some(_), key::ENTER | key::ESCAPE) = (&self.over, k.key) {
            self.quit = true;
        } else if k.is(key::C, BOTH) || k.is(key::INSERT, mods::CTRL) {
            self.copy(ui);
        } else if k.is(key::V, BOTH) || k.is(key::INSERT, mods::SHIFT) {
            ui.ask_paste(ui.id("text"));
        } else if k.is(key::PAGE_UP, mods::SHIFT) || k.is(key::PAGE_DOWN, mods::SHIFT) {
            let page = (self.vt.rows as i32 - 1) * ui.line_height(Style::Code);
            let to = self.scroll.target() + if k.key == key::PAGE_UP { -page } else { page };
            self.scroll.go(to, ui.now());
            self.follow = false;
        } else {
            let bytes = typed(&k, self.vt.modes.arrows);
            if !bytes.is_empty() {
                self.typed.extend(bytes);
                self.follow = true;
                self.chosen = None;
            }
        }
    }

    fn copy(&mut self, ui: &mut Ui) {
        let text = self.chosen_text();
        if !text.is_empty() {
            ui.set_clipboard(&text);
        }
    }

    fn mouse(&mut self, ui: &mut Ui, r: Rect, up: i32, (w, h): (i32, i32)) {
        let id = ui.id("text");
        let t = ui.touch(id, r);
        if t.right {
            self.menu = ui.pointer();
        }
        let (true, Some((x, y))) = (t.held, ui.pointer()) else { return };
        let line = (y - r.y + up).max(0) / h;
        let line = (line as usize).min(self.vt.above() + self.vt.rows - 1);
        let column = ((x - r.x + w / 2).max(0) / w) as usize;
        let spot = (self.vt.lost + line as u64, column.min(self.vt.columns));
        if let Some(clicks) = t.pressed {
            self.from = (spot, (clicks - 1) % 3 + 1);
        }
        let (from, step) = self.from;
        let (a, b) = self.widen(from, spot, step);
        self.chosen = (a != b).then_some((a, b));
        // Beyond an edge the text comes to the pointer.
        if y < r.y || y >= r.bottom() {
            self.scroll.jump(self.scroll.target() + if y < r.y { -h } else { h });
            self.follow = false;
            ui.wake_at(ui.now() + 30_000);
        }
    }

    fn line(&self, ui: &mut Ui, i: usize, x: i32, y: i32, (w, h): (i32, i32)) {
        let Some(line) = self.vt.line(i) else { return };
        let n = self.vt.lost + i as u64;
        let chosen = self.chosen.filter(|(a, b)| (a.0..=b.0).contains(&n)).map(|(a, b)| {
            let from = if n == a.0 { a.1 } else { 0 };
            from..if n == b.0 { b.1 } else { self.vt.columns }
        });
        let cells = &line.cells[..line.cells.len().min(self.vt.columns)];
        let mut at = 0;
        while at < cells.len() {
            let look = cells[at].look;
            let len = cells[at..].iter().take_while(|c| c.look == look).count();
            self.run(ui, &cells[at..at + len], look, Rect::new(x + at as i32 * w, y, len as i32 * w, h));
            at += len;
        }
        if let Some(c) = chosen.filter(|c| !c.is_empty()) {
            let r = Rect::new(x + c.start as i32 * w, y, c.len() as i32 * w, h);
            ui.fill(r, theme::sheer(theme::ACCENT, 80));
        }
    }

    /// Letters of one look.
    fn run(&self, ui: &mut Ui, cells: &[Cell], look: Look, r: Rect) {
        let (fg, bg) = colors(&look);
        if bg != p::INK {
            ui.fill(r, theme::solid(bg));
        }
        let text: String = cells.iter().map(|c| c.c).collect();
        // Blanks have nothing to draw; long lines have many.
        let (body, first) = (text.trim(), text.chars().take_while(|c| *c == ' ').count() as i32);
        if look.flags & vt::HIDDEN == 0 && !body.is_empty() {
            let w = r.w / cells.len() as i32;
            ui.text(r.x + first * w, r.y, Style::Code, fg, body);
        }
        if look.flags & vt::UNDERLINE != 0 {
            ui.fill(Rect::new(r.x, r.bottom() - 2, r.w, 1), theme::solid(fg));
        }
        if look.flags & vt::STRUCK != 0 {
            ui.fill(Rect::new(r.x, r.y + r.h / 2, r.w, 1), theme::solid(fg));
        }
    }

    fn cursor(&self, ui: &mut Ui, r: Rect) {
        let (x, y) = self.vt.cursor();
        if !ui.is_live() {
            return ui.ring(r, 1, theme::solid(theme::ACCENT));
        }
        ui.fill(r, theme::solid(theme::ACCENT));
        let c = self.cell(self.vt.lost + (self.vt.above() + y) as u64, x);
        if c != ' ' {
            ui.text(r.x, r.y, Style::Code, p::INK, c.encode_utf8(&mut [0; 4]));
        }
    }
}

impl meecho_toolkit::App for Term {
    fn title(&self) -> String {
        match self.vt.title.as_str() {
            "" => "Терминал".into(),
            t => t.into(),
        }
    }

    fn ui(&mut self, ui: &mut Ui) {
        let cell = (ui.width(Style::Code, "M"), ui.line_height(Style::Code));
        let (w, h) = cell;
        let mut all = ui.area();
        if let Some(why) = &self.over {
            let bar = all.cut_bottom(28);
            ui.fill(bar, theme::PANEL);
            let text = format!("{why}. Enter закроет окно.");
            ui.label(bar.inset(4).moved(6, 0), Style::Small, theme::QUIET, Align::Left, &text);
        }
        let r = Rect::new(all.x + PAD, all.y + PAD, all.w - 2 * PAD, all.h - 2 * PAD);
        let (columns, rows) = (((r.w - 4) / w).max(2) as usize, (r.h / h).max(1) as usize);
        if (columns, rows) != (self.vt.columns, self.vt.rows) {
            self.vt.resize(columns, rows);
            if let Some(p) = &self.pty {
                let _ = p.resize(columns as u16, rows as u16);
            }
        }
        if self.menu.is_none() {
            self.keys(ui);
        }
        if let Some(text) = ui.pasted(ui.id("text")) {
            self.paste(&text);
            self.follow = true;
        }

        // As high as whole lines are.
        let view = Rect::new(r.x, r.y, r.w + PAD - 2, rows as i32 * h);
        if self.vt.is_second() {
            // The wheel is for the program, which has nothing but keys.
            let lines = ui.wheel(view) / h;
            let k = Key { key: if lines < 0 { key::UP } else { key::DOWN }, mods: 0, char: None };
            for _ in 0..lines.unsigned_abs().min(20) {
                self.typed.extend(typed(&k, self.vt.modes.arrows));
            }
        }
        let above = if self.vt.is_second() { 0 } else { self.vt.above() };
        let most = above as i32 * h;
        if self.follow {
            self.scroll.jump(most);
        }
        let before = self.scroll.target();
        let up = ui.scroll("scroll", view, &mut self.scroll, most + view.h);
        let to = self.scroll.target();
        self.follow = to >= most && (self.follow || to >= before);

        // Those of the first screen while the second is seen.
        let hidden = self.vt.above() - above;
        let text = Rect::new(r.x, r.y, columns as i32 * w, view.h);
        self.mouse(ui, text, up + hidden as i32 * h, cell);
        ui.clipped(view, |ui| {
            for i in up / h..=(up + view.h - 1) / h {
                self.line(ui, hidden + i as usize, r.x, r.y + i * h - up, cell);
            }
            if self.vt.modes.cursor && self.over.is_none() {
                let (x, y) = self.vt.cursor();
                let y = (above + y) as i32 * h - up;
                self.cursor(ui, Rect::new(r.x + x as i32 * w, r.y + y, w, h));
            }
        });

        if let Some(at) = self.menu {
            let some = self.chosen.is_some();
            let items = [
                Item::new("Копировать").icon(Icon::Copy).hint("Ctrl+Shift+C").on(some),
                Item::new("Вставить").hint("Ctrl+Shift+V").on(ui.can_paste()),
                Item::Line,
                Item::new("Забыть прокрученное").on(self.vt.above() > 0),
            ];
            if let Some(a) = ui.menu("menu", at, &items) {
                self.menu = None;
                match a {
                    Answer::Chosen(0) => self.copy(ui),
                    Answer::Chosen(1) => ui.ask_paste(ui.id("text")),
                    Answer::Chosen(_) => self.vt.clear_back(),
                    Answer::Left => {}
                }
            }
        }
        self.send();
        if !self.typed.is_empty() {
            ui.wake_at(now() + AGAIN);
        }
        if self.quit {
            ui.quit();
        }
    }

    fn min_size(&self) -> (i32, i32) {
        (320, 160)
    }

    fn watch(&self) -> Vec<BorrowedFd<'_>> {
        self.pty.iter().map(|p| p.file.as_fd()).collect()
    }

    fn ready(&mut self, _i: usize) {
        self.hear();
    }
}

/// What a terminal sends for a key.
fn typed(k: &Key, arrows: bool) -> Vec<u8> {
    let alt = k.mods & mods::ALT != 0;
    let plain = k.mods & !(mods::ALT | mods::CTRL);
    if k.mods & mods::SUPER != 0 {
        return Vec::new();
    }
    let with_alt = |mut v: Vec<u8>| {
        if alt && !v.is_empty() {
            v.insert(0, 0x1b);
        }
        v
    };
    // 1, and one, two, four for Shift, Alt, Ctrl.
    let held = 1 + k.shift() as u32 + 2 * alt as u32 + 4 * k.ctrl() as u32;
    let sign = |c: char| match (held, arrows) {
        (1, true) => format!("\x1bO{c}"),
        (1, false) => format!("\x1b[{c}"),
        _ => format!("\x1b[1;{held}{c}"),
    };
    let number = |n: u32| if held == 1 { format!("\x1b[{n}~") } else { format!("\x1b[{n};{held}~") };
    let function = |i: u32| match i {
        0..=3 if held == 1 => format!("\x1bO{}", (b'P' + i as u8) as char),
        0..=3 => format!("\x1b[1;{held}{}", (b'P' + i as u8) as char),
        _ => number([15, 17, 18, 19, 20, 21, 23, 24][i as usize - 4]),
    };
    match k.key {
        key::ENTER | 0x7_0058 => return with_alt(vec![b'\r']),
        key::BACKSPACE => return with_alt(vec![if k.ctrl() { 0x17 } else { 0x7f }]),
        key::ESCAPE => return with_alt(vec![0x1b]),
        key::TAB if k.shift() => return b"\x1b[Z".to_vec(),
        key::TAB => return with_alt(vec![b'\t']),
        key::UP => return sign('A').into(),
        key::DOWN => return sign('B').into(),
        key::RIGHT => return sign('C').into(),
        key::LEFT => return sign('D').into(),
        key::HOME => return sign('H').into(),
        key::END => return sign('F').into(),
        key::INSERT => return number(2).into(),
        key::DELETE => return number(3).into(),
        key::PAGE_UP => return number(5).into(),
        key::PAGE_DOWN => return number(6).into(),
        key::F1..=0x7_0045 => return function(k.key - key::F1).into(),
        _ => {}
    }
    if k.ctrl() {
        // By the key, whatever the layout: Ctrl+C is Ctrl+C.
        let c = keymap::char_of(k.key, plain & !mods::SECOND_LAYOUT);
        return with_alt(match c {
            Some(c @ ('a'..='z' | 'A'..='Z')) => vec![c as u8 & 0x1f],
            Some(' ' | '2' | '@') => vec![0],
            Some(c @ ('[' | '\\' | ']' | '^' | '_')) => vec![c as u8 & 0x1f],
            Some('/' | '-') => vec![0x1f],
            Some('6') => vec![0x1e],
            _ => Vec::new(),
        });
    }
    let c = keymap::char_of(k.key, plain);
    with_alt(c.map_or(Vec::new(), |c| c.encode_utf8(&mut [0; 4]).as_bytes().to_vec()))
}

/// The colours of letters and of what is behind them, 0xRRGGBB.
fn colors(l: &Look) -> (u32, u32) {
    let bold = l.flags & vt::BOLD != 0;
    let rgb = |c: Color, or: u32, light: bool| match c {
        Color::Default => or,
        Color::Index(i @ 0..=7) if light => p::ANSI[i as usize + 8],
        Color::Index(i @ 0..=15) => p::ANSI[i as usize],
        Color::Index(i @ 16..=231) => {
            let step = |v: u8| if v == 0 { 0 } else { 55 + 40 * v as u32 };
            let i = i - 16;
            step(i / 36) << 16 | step(i / 6 % 6) << 8 | step(i % 6)
        }
        Color::Index(i) => (8 + 10 * (i as u32 - 232)) * 0x10101,
        Color::Rgb(v) => v,
    };
    // Bold letters are brighter ones.
    let mut fg = rgb(l.fg, if bold { p::BRIGHT } else { p::TEXT }, bold);
    let mut bg = rgb(l.bg, p::INK, false);
    if l.flags & vt::INVERSE != 0 {
        std::mem::swap(&mut fg, &mut bg);
    }
    if l.flags & vt::DIM != 0 {
        fg = Ui::between(fg, bg, 0.4) & 0xff_ffff;
    }
    (fg, bg)
}

#[cfg(test)]
mod tests {
    use super::*;
    use meecho_toolkit::{App, Input};

    fn key(k: u32, m: u32) -> Vec<u8> {
        typed(&Key { key: k, mods: m, char: keymap::char_of(k, m) }, false)
    }

    #[test]
    fn keys_say_what_programs_expect() {
        assert_eq!(key(key::C, mods::CTRL), [3]);
        assert_eq!(key(key::C, mods::CTRL | mods::SECOND_LAYOUT), [3]);
        assert_eq!(key(key::C, mods::SECOND_LAYOUT), "с".as_bytes());
        assert_eq!(key(key::C, mods::ALT), b"\x1bc");
        assert_eq!(key(key::UP, 0), b"\x1b[A");
        assert_eq!(key(key::UP, mods::CTRL), b"\x1b[1;5A");
        assert_eq!(key(key::F5, 0), b"\x1b[15~");
        assert_eq!(key(key::BACKSPACE, 0), [0x7f]);
        assert_eq!(key(key::SUPER, mods::SUPER), []);
    }

    fn pass(t: &mut Term, ui: &mut Ui, i: Input) {
        ui.pass(Input { now: now(), focused: true, ..i }, (916, 616), |ui| t.ui(ui));
    }

    #[test]
    fn a_program_talks_and_ends() {
        let mut t = Term::new(Some("read a; echo you said $a; stty size; exit 3"));
        let mut ui = Ui::default();
        pass(&mut t, &mut ui, Input::default());
        t.paste("привет\n");
        let until = now() + 10_000_000;
        while t.over.is_none() {
            assert!(now() < until, "{:?}", t.vt.line(0));
            pass(&mut t, &mut ui, Input::default());
            t.hear();
            std::thread::sleep(std::time::Duration::from_millis(2));
        }
        t.chosen = Some(((0, 0), (3, 99)));
        let text = t.chosen_text();
        assert!(text.contains("you said привет\n30 9"), "{text}");
        assert!(t.over.as_ref().unwrap().contains('3') && !t.quit);
    }

    #[test]
    fn words_and_lines_are_chosen() {
        let mut t = Term::silent();
        let mut ui = Ui::default();
        pass(&mut t, &mut ui, Input::default());
        t.vt.write("one /usr/bin/two three\r\nfour".as_bytes());
        let at = |x: i32, y: i32| Some((PAD + x * 9 + 2, PAD + y * ui_line() + 3));
        for (clicks, text) in [(2, "/usr/bin/two"), (3, "one /usr/bin/two three")] {
            pass(&mut t, &mut ui, Input { pointer: at(7, 0), pressed: Some((1, clicks)), ..Input::default() });
            assert_eq!(t.chosen_text(), text);
            pass(&mut t, &mut ui, Input { pointer: at(7, 0), released: Some(1), ..Input::default() });
        }
        pass(&mut t, &mut ui, Input { pointer: at(17, 0), pressed: Some((1, 1)), ..Input::default() });
        pass(&mut t, &mut ui, Input { pointer: at(2, 1), ..Input::default() });
        assert_eq!(t.chosen_text(), "three\nfo");
    }

    fn ui_line() -> i32 {
        Ui::default().line_height(Style::Code)
    }
}
