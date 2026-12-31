//! `edit`: a plain text editor in a window.

pub mod file;
pub mod text;

use file::{Loaded, Mark};
use meecho_toolkit::{key, mods, theme, warn, Align, Answer, Field, Icon, Item, Key, Rect, Scroll, Style, Ui, Weight};
use std::path::{Path, PathBuf};
use text::{byte_at, columns, places, Spot, Step, Text};

const BAR: i32 = 48;
const FOOT: i32 = 28;
/// Between the text and what is beside it.
const PAD: i32 = 10;
/// How long a word at the bottom stays.
const STAY: u64 = 5_000_000;
const BLINK: u64 = 530_000;
/// A scroll bar.
const SIDE: i32 = 14;

/// What is asked before anything else goes on.
#[derive(Clone, Debug, PartialEq)]
enum Asked {
    Open,
    SaveAs(Then),
    Line,
    /// Something is not saved: what was to be done.
    Leave(Then),
    /// Somebody else has written the file.
    Changed(Then),
    /// There is a file of this name.
    Exists(PathBuf, Then),
}

#[derive(Clone, Debug, PartialEq)]
enum Then {
    Nothing,
    Quit,
    New,
    AskPath,
}

#[derive(Default)]
pub struct Edit {
    text: Text,
    path: Option<PathBuf>,
    mark: Option<Mark>,
    crlf: bool,
    /// It may be read only.
    locked: bool,

    down: Scroll,
    /// How far the text is moved to the left.
    left: i32,
    /// The cursor is to be seen.
    follow: bool,
    /// What a step of the mouse is: letters, words, lines; and where it began.
    from: (Spot, u32),
    /// Since when the cursor stands still.
    still: u64,

    asked: Option<Asked>,
    /// What is written into the question.
    answer: Field,
    search: Option<Field>,
    /// The keyboard goes to it as soon as it is there.
    enter: bool,
    /// It is not in the text.
    missing: bool,
    menu: Option<(i32, i32)>,
    /// A word at the bottom, whether it is a bad one, and since when.
    word: Option<(String, bool, u64)>,
    quit: bool,
}

impl Edit {
    pub fn text(&mut self) -> &mut Text {
        &mut self.text
    }

    fn say(&mut self, word: impl Into<String>, bad: bool) {
        self.word = Some((word.into(), bad, 0));
    }

    /// Instead of what is there now.
    pub fn open(&mut self, path: &Path) {
        // `about` a path is the same after a change of directory.
        let path = plain(path);
        match file::load(&path) {
            Ok(Some(Loaded { text, crlf, mark, writable })) => {
                self.forget();
                self.text = Text::new(&text);
                (self.crlf, self.mark, self.locked) = (crlf, Some(mark), !writable);
                self.path = Some(path);
            }
            Ok(None) => {
                self.forget();
                self.path = Some(path);
                self.say("Новый файл: он появится, когда вы сохраните", false);
            }
            Err(e) => self.say(format!("{}: {}", path.display(), reason(&e)), true),
        }
    }

    /// An empty text without a name.
    fn forget(&mut self) {
        let search = self.search.take();
        *self = Edit { search, follow: true, ..Edit::default() };
    }

    fn name(&self) -> String {
        match self.path.as_ref().and_then(|p| p.file_name()) {
            Some(n) => n.to_string_lossy().into_owned(),
            None => "Без имени".into(),
        }
    }

    /// Go on with it, if nothing is lost by that.
    fn leave(&mut self, then: Then) {
        if self.text.is_changed() {
            self.asked = Some(Asked::Leave(then));
        } else {
            self.go_on(then);
        }
    }

    fn go_on(&mut self, then: Then) {
        match then {
            Then::Nothing => {}
            Then::Quit => self.quit = true,
            Then::New => self.forget(),
            Then::AskPath => {
                let mut dir = self.path.as_ref().and_then(|p| p.parent()).unwrap_or(Path::new("/root")).to_owned();
                dir.push("");
                self.answer = Field::new(&dir.to_string_lossy());
                self.asked = Some(Asked::Open);
            }
        }
    }

    fn save(&mut self, then: Then) {
        let Some(path) = self.path.clone() else { return self.save_as(then) };
        let now = file::look(&path);
        if now != self.mark {
            self.asked = Some(match self.mark {
                Some(_) if now.is_some() => Asked::Changed(then),
                None => Asked::Exists(path, then),
                // It has gone: it comes back.
                _ => return self.write(path, then),
            });
            return;
        }
        self.write(path, then);
    }

    fn save_as(&mut self, then: Then) {
        let path = self.path.clone().unwrap_or_else(|| {
            let home = std::env::var_os("HOME").map_or("/".into(), PathBuf::from);
            home.join("новый.txt")
        });
        self.answer = Field::new(&path.to_string_lossy());
        self.asked = Some(Asked::SaveAs(then));
    }

    fn write(&mut self, path: PathBuf, then: Then) {
        match file::save(&path, self.text.lines(), self.crlf) {
            Ok(mark) => {
                (self.path, self.mark, self.locked) = (Some(path), Some(mark), false);
                self.text.set_saved();
                self.say("Сохранено", false);
                self.go_on(then);
            }
            Err(e) => self.say(format!("Не сохранено: {}", reason(&e)), true),
        }
    }

    /// The window has gone for good: keep what is not saved in a file beside
    /// the other.
    pub fn rescue(&mut self) {
        if !self.text.is_changed() {
            return;
        }
        let mut name = self.path.clone().unwrap_or("/tmp/edit".into()).into_os_string();
        name.push(".спасено");
        match file::save(name.as_ref(), self.text.lines(), self.crlf) {
            Ok(_) => warn!("edit: what was not saved is in {}", Path::new(&name).display()),
            Err(e) => warn!("edit: what was not saved is lost: {e}"),
        }
    }

    fn find(&mut self, back: bool) {
        let Some(f) = &self.search else { return };
        if !f.is_empty() {
            self.missing = !self.text.find(f.text(), back);
            self.follow = true;
        }
    }

    fn begin_search(&mut self) {
        let chosen = self.text.selected();
        let mut f = self.search.take().unwrap_or_default();
        if !chosen.is_empty() && !chosen.contains('\n') {
            f.set(&chosen);
        }
        f.select_all();
        self.search = Some(f);
        (self.missing, self.enter) = (false, true);
    }

    fn end_search(&mut self, ui: &mut Ui) {
        self.search = None;
        ui.set_focus(ui.id("text"));
    }

    fn copy(&mut self, ui: &mut Ui, cut: bool) {
        let s = self.text.selected();
        if !s.is_empty() {
            ui.set_clipboard(&s);
            if cut {
                self.text.insert("");
                self.follow = true;
            }
        }
    }

    /// It comes in the next pass: see `text`.
    fn paste(&mut self, ui: &mut Ui) {
        ui.ask_paste(ui.id("text"));
    }

    /// What works wherever the keyboard is.
    fn shortcuts(&mut self, ui: &mut Ui) {
        let Some(k) = ui.key(|k| k.ctrl() || k.key == key::F3) else { return };
        match (k.key, k.shift()) {
            (key::S, false) => self.save(Then::Nothing),
            (key::S, true) => self.save_as(Then::Nothing),
            (key::O, _) => self.leave(Then::AskPath),
            (key::N, _) => self.leave(Then::New),
            (key::Q | key::W, _) => self.leave(Then::Quit),
            (key::F, _) => self.begin_search(),
            (key::L, _) => {
                self.answer = Field::new(&(self.text.cursor().0 + 1).to_string());
                self.answer.select_all();
                self.asked = Some(Asked::Line);
            }
            (key::F3, back) if self.search.is_some() => self.find(back),
            (key::F3, _) => self.begin_search(),
            _ => {}
        }
    }

    /// Keys of the text itself.
    fn keys(&mut self, ui: &mut Ui, page: usize) {
        let mine = |k: &Key| {
            use key::*;
            let letter = k.char.is_some() && k.mods & (mods::CTRL | mods::ALT | mods::SUPER) == 0;
            let moves = matches!(k.key, LEFT | RIGHT | UP | DOWN | HOME | END | PAGE_UP | PAGE_DOWN);
            letter
                || k.mods & (mods::ALT | mods::SUPER) == 0
                    && (moves || matches!(k.key, BACKSPACE | DELETE | ENTER | TAB | INSERT))
                || k.ctrl() && matches!(k.key, A | C | X | V | Y | Z)
        };
        let Some(k) = ui.key(mine) else { return };
        let (shift, ctrl) = (k.shift(), k.ctrl());
        let by = if ctrl { Step::Word } else { Step::Char };
        self.follow = true;
        let t = &mut self.text;
        match k.key {
            key::LEFT | key::RIGHT => t.step(by, k.key == key::LEFT, shift),
            // With Ctrl the text moves, and not the cursor.
            key::UP | key::DOWN if ctrl => {
                let h = ui.line_height(Style::Code);
                self.down.jump(self.down.target() + if k.key == key::UP { -h } else { h });
                self.follow = false;
            }
            key::UP | key::DOWN => t.step(Step::Line, k.key == key::UP, shift),
            key::PAGE_UP | key::PAGE_DOWN => t.step(Step::Lines(page), k.key == key::PAGE_UP, shift),
            key::HOME | key::END => t.step(if ctrl { Step::All } else { Step::Edge }, k.key == key::HOME, shift),
            key::A if ctrl => {
                t.select_all();
                self.follow = false;
            }
            key::C if ctrl => self.copy(ui, false),
            key::X if ctrl => self.copy(ui, true),
            key::V if ctrl => self.paste(ui),
            key::INSERT if shift => self.paste(ui),
            key::INSERT if ctrl => self.copy(ui, false),
            key::INSERT => {}
            key::Z if ctrl && !shift => t.undo(),
            key::Z | key::Y if ctrl => t.redo(),
            key::BACKSPACE => t.erase(by, true),
            key::DELETE if shift => self.copy(ui, true),
            key::DELETE => t.erase(by, false),
            key::ENTER => t.new_line(),
            key::TAB if shift || t.selection().start.0 != t.selection().end.0 => t.shift(shift),
            key::TAB => t.type_char('\t'),
            _ => {
                if let Some(c) = k.char {
                    t.type_char(c);
                }
            }
        }
        self.still = ui.now();
    }

    fn bar(&mut self, ui: &mut Ui, mut r: Rect) {
        ui.fill(r, theme::PANEL);
        ui.rule(r.cut_bottom(1));
        let mut r = r.inset(theme::GAP);
        r.h = theme::CONTROL;
        let button = |ui: &mut Ui, r: &mut Rect, name, icon, text, on| {
            let w = ui.button_width(text) + 14;
            let b = r.cut_left(w);
            r.cut_left(4);
            ui.push_button(name, b, Some(icon), text, Weight::Flat, on)
        };
        if button(ui, &mut r, "open", Icon::Folder, "Открыть", true) {
            self.leave(Then::AskPath);
        }
        if button(ui, &mut r, "save", Icon::Check, "Сохранить", self.text.is_changed() || self.path.is_none()) {
            self.save(Then::Nothing);
        }
        r.cut_left(theme::GAP);
        let undo = r.cut_left(theme::CONTROL);
        if ui.icon_button("undo", undo, Icon::Back, self.text.can_undo()) {
            self.text.undo();
            self.follow = true;
        }
        r.cut_left(4);
        let redo = r.cut_left(theme::CONTROL);
        if ui.icon_button("redo", redo, Icon::Forward, self.text.can_redo()) {
            self.text.redo();
            self.follow = true;
        }
        if self.search.is_none() {
            let b = r.cut_right(theme::CONTROL);
            if ui.icon_button("find", b, Icon::Search, true) {
                self.begin_search();
            }
            return;
        }
        for (name, icon) in [("shut", Icon::Close), ("next", Icon::ArrowDown), ("last", Icon::ArrowUp)] {
            let b = r.cut_right(theme::CONTROL);
            r.cut_right(4);
            if ui.icon_button(name, b, icon, true) {
                match name {
                    "shut" => return self.end_search(ui),
                    _ => self.find(name == "last"),
                }
            }
        }
        let place = r.cut_right(280.min(r.w));
        if self.missing {
            ui.label(r, Style::Small, theme::WARN, Align::Right, "Не найдено  ");
        }
        let id = ui.id("search");
        if std::mem::take(&mut self.enter) {
            ui.set_focus(id);
        }
        let back = ui.has_focus(id) && ui.shortcut(key::ENTER, mods::SHIFT);
        let Some(f) = &mut self.search else { return };
        let e = ui.field("search", place, f, "Найти");
        if e.changed {
            // Again from where the word that was found begins.
            let at = self.text.selection().start;
            self.text.go(at, false);
            self.missing = false;
        }
        if e.left {
            self.end_search(ui);
        } else if e.changed || e.done || back {
            self.find(back);
        }
    }

    fn foot(&mut self, ui: &mut Ui, mut r: Rect) {
        ui.fill(r, theme::PANEL);
        ui.rule(r.cut_top(1));
        let mut r = Rect::new(r.x + 12, r.y, r.w - 24, r.h);
        let (l, b) = self.text.cursor();
        let line = &self.text.lines()[l];
        let mut right = format!("Строка {}, столбец {}", l + 1, columns(line, b) + 1);
        if self.crlf {
            right = format!("CRLF   {right}");
        }
        if self.locked {
            right = format!("Только чтение   {right}");
        }
        let w = ui.width(Style::Small, &right);
        let place = r.cut_right(w + 2);
        ui.label(place, Style::Small, theme::QUIET, Align::Right, &right);
        r.cut_right(theme::MARGIN);

        let now = ui.now();
        if let Some(w) = &mut self.word {
            if w.2 == 0 {
                w.2 = now;
            }
            // A bad one is not to be missed.
            let until = w.2 + if w.1 { 3 * STAY } else { STAY };
            if now >= until {
                self.word = None;
            } else {
                ui.wake_at(until);
            }
        }
        let path = || self.path.as_ref().map_or(String::new(), |p| p.to_string_lossy().into_owned());
        let (text, color) = match &self.word {
            Some((w, true, _)) => (w.clone(), theme::DANGER),
            Some((w, false, _)) => (w.clone(), theme::GOOD),
            None => (path(), theme::QUIET),
        };
        ui.label(r, Style::Small, color, Align::Left, &text);
    }

    /// The place in the text that is under the pointer.
    fn spot(&self, (x, y): (i32, i32), (w, h): (i32, i32)) -> Spot {
        let l = ((y.max(0) / h) as usize).min(self.text.lines().len() - 1);
        let line = &self.text.lines()[l];
        (l, byte_at(line, ((x + w / 2).max(0) / w) as usize))
    }

    fn mouse(&mut self, ui: &mut Ui, all: Rect, view: Rect, up: i32, cell: (i32, i32)) {
        let id = ui.id("text");
        let t = ui.touch(id, all);
        let Some((x, y)) = ui.pointer() else { return };
        let at = self.spot((x - view.x + self.left, y - view.y + up), cell);
        if t.right {
            let s = self.text.selection();
            if s.is_empty() || !(s.start..=s.end).contains(&at) {
                self.text.go(at, false);
            }
            ui.set_focus(id);
            self.menu = Some((x, y));
        }
        if !t.held {
            return;
        }
        let shift = ui.mods() & mods::SHIFT != 0;
        let step = match t.pressed {
            Some(clicks) => {
                ui.set_focus(id);
                let step = if x < view.x { 3 } else { (clicks - 1) % 3 + 1 };
                let anchor = self.text.selection();
                self.from = if shift && step == 1 {
                    (if at < anchor.start { anchor.end } else { anchor.start }, 1)
                } else {
                    (at, step)
                };
                self.from.1
            }
            None => self.from.1,
        };
        let from = self.from.0;
        let wide = |s: Spot| match step {
            1 => s..s,
            2 => self.text.word(s),
            _ => (s.0, 0)..(s.0 + 1, 0),
        };
        let (a, b) = (wide(from), wide(at));
        let last = self.text.lines().len();
        // The last line has no other after it.
        let end = |s: Spot| if s.0 >= last { (last - 1, usize::MAX) } else { s };
        if at < from {
            self.text.select(end(a.end), b.start);
        } else {
            self.text.select(a.start, end(b.end));
        }
        self.still = ui.now();
        if t.pressed.is_none() && (y < view.y || y >= view.bottom() || x >= view.right()) {
            self.follow = true;
            ui.wake_at(ui.now() + 30_000);
        }
    }

    fn body(&mut self, ui: &mut Ui, all: Rect) {
        let (w, h) = (ui.width(Style::Code, "0"), ui.line_height(Style::Code));
        let count = self.text.lines().len();
        let digits = count.to_string().len().max(3) as i32;
        let side = digits * w + 2 * PAD;
        let view = Rect::new(all.x + side + PAD, all.y + 6, (all.w - side - PAD - SIDE).max(w), (all.h - 12).max(h));

        let id = ui.id("text");
        if ui.is_unfocused() {
            ui.set_focus(id);
        }
        // The search, if it is open, has had its turn at the keys.
        if ui.takes_focus(id) {
            self.keys(ui, (view.h / h - 1).max(1) as usize);
        }
        if let Some(s) = ui.pasted(id) {
            self.text.insert(&s.replace("\r\n", "\n"));
            self.follow = true;
        }
        let count = self.text.lines().len().max(count.min(1));
        let whole = count as i32 * h;

        if self.follow {
            let (l, b) = self.text.cursor();
            let x = columns(&self.text.lines()[l], b) as i32 * w;
            let y = l as i32 * h;
            // Softly when near, at once when far.
            let (t, room) = (self.down.target(), (whole - view.h).max(0));
            if y < t - view.h || y > t + 2 * view.h {
                self.down.jump((y - view.h / 3).clamp(0, room));
            } else {
                let to = t.max(y + h - view.h).min(y).clamp(0, room.max(y + h - view.h));
                if to != t {
                    self.down.jump(to);
                }
            }
            self.left = self.left.min((x - 4 * w).max(0)).max(x + 2 * w - view.w);
        }
        let bar = Rect::new(all.x, view.y, all.w, view.h);
        let up = ui.scroll("down", bar, &mut self.down, whole);
        let area = Rect::new(all.x, all.y, all.w - SIDE, all.h);
        // After the bar: what follows is where the pointer pulls it.
        self.follow = false;
        self.mouse(ui, area, view, up, (w, h));

        ui.fill(Rect::new(all.x + side, all.y, 1, all.h), theme::LINE);
        let s = self.text.selection();
        let cursor = self.text.cursor();
        let focused = ui.has_focus(id);
        let what: Vec<char> = match &self.search {
            Some(f) => f.text().chars().flat_map(char::to_lowercase).collect(),
            None => Vec::new(),
        };
        let clip = Rect::new(all.x, view.y, all.w - SIDE, view.h);
        let from = (up / h).max(0) as usize;
        let to = (((up + view.h - 1) / h).max(0) as usize).min(count - 1);
        ui.clipped(clip, |ui| {
            for l in from..=to {
                let y = view.y + l as i32 * h - up;
                let here = l == cursor.0;
                if here && s.is_empty() {
                    ui.fill(Rect::new(all.x + side + 1, y, all.w, h), theme::sheer(theme::ACCENT, 14));
                }
                let color = if here { theme::TEXT } else { theme::FAINT };
                let number = (l + 1).to_string();
                let x = all.x + side - PAD - number.len() as i32 * w;
                ui.text(x, y, Style::Code, color, &number);
            }
        });
        let body = Rect::new(all.x + side + 1, view.y, all.right() - SIDE - all.x - side - 1, view.h);
        ui.clipped(body, |ui| {
            for l in from..=to {
                let line = &self.text.lines()[l];
                let y = view.y + l as i32 * h - up;
                let at = |b: usize| view.x + columns(line, b) as i32 * w - self.left;
                for p in places(line, &what).take(200) {
                    let (a, b) = (at(p.start), at(p.end));
                    ui.round(Rect::new(a, y, b - a, h), 3, theme::sheer(theme::WARN, 60));
                }
                if !s.is_empty() && (s.start.0..=s.end.0).contains(&l) {
                    let a = if l == s.start.0 { at(s.start.1) } else { view.x - self.left };
                    // An end of a line that is chosen shows as half a letter.
                    let b = if l == s.end.0 { at(s.end.1) } else { at(line.len()) + w / 2 };
                    let color = if ui.is_live() && (focused || self.search.is_some()) { theme::ACCENT_DEEP } else { theme::LINE & 0xff_ffff };
                    ui.fill(Rect::new(a, y, b - a, h), theme::solid(color));
                }
                draw(ui, line, view.x - self.left, y, w, body);
            }
            if focused && ui.is_live() {
                let line = &self.text.lines()[cursor.0];
                let x = view.x + columns(line, cursor.1) as i32 * w - self.left;
                let y = view.y + cursor.0 as i32 * h - up;
                let phase = ui.now().saturating_sub(self.still);
                if (phase / BLINK).is_multiple_of(2) {
                    ui.fill(Rect::new(x - 1, y, 2, h), theme::solid(theme::ACCENT));
                }
                ui.wake_at(ui.now() + BLINK - phase % BLINK);
            }
        });
    }

    fn menus(&mut self, ui: &mut Ui) {
        let Some(at) = self.menu else { return };
        let some = !self.text.selection().is_empty();
        let items = [
            Item::new("Вырезать").hint("Ctrl+X").on(some),
            Item::new("Копировать").icon(Icon::Copy).hint("Ctrl+C").on(some),
            Item::new("Вставить").hint("Ctrl+V").on(ui.can_paste()),
            Item::Line,
            Item::new("Выделить всё").hint("Ctrl+A"),
            Item::new("Перейти к строке…").hint("Ctrl+L"),
            Item::new("Сохранить как…").hint("Ctrl+Shift+S"),
        ];
        let Some(a) = ui.menu("menu", at, &items) else { return };
        self.menu = None;
        match a {
            Answer::Chosen(0) => self.copy(ui, true),
            Answer::Chosen(1) => self.copy(ui, false),
            Answer::Chosen(2) => self.paste(ui),
            Answer::Chosen(4) => self.text.select_all(),
            Answer::Chosen(5) => {
                self.answer = Field::default();
                self.asked = Some(Asked::Line);
            }
            Answer::Chosen(6) => self.save_as(Then::Nothing),
            _ => {}
        }
    }

    fn questions(&mut self, ui: &mut Ui) {
        let Some(asked) = self.asked.clone() else { return };
        let f = &mut self.answer;
        let answer = match &asked {
            Asked::Open => ui.ask_text("open", "Открыть файл", f, "Путь к файлу", "Открыть", "Отмена"),
            Asked::SaveAs(_) => ui.ask_text("save as", "Сохранить как", f, "Путь к файлу", "Сохранить", "Отмена"),
            Asked::Line => ui.ask_text("line", "Перейти к строке", f, "Номер строки", "Перейти", "Отмена"),
            Asked::Leave(_) => {
                let text = format!("В «{}» есть изменения. Без сохранения они пропадут.", self.name());
                let b = [("Не сохранять", Weight::Danger), ("Отмена", Weight::Plain), ("Сохранить", Weight::Main)];
                ui.ask("leave", "Сохранить изменения?", &text, &b, 2)
            }
            Asked::Changed(_) => {
                let text = format!("«{}» записала другая программа. Её изменения пропадут.", self.name());
                let b = [("Записать моё", Weight::Danger), ("Отмена", Weight::Main)];
                ui.ask("changed", "Файл изменился", &text, &b, 1)
            }
            Asked::Exists(p, _) => {
                let text = format!("{} уже есть. Записать на его место?", p.display());
                let b = [("Заменить", Weight::Danger), ("Отмена", Weight::Main)];
                ui.ask("exists", "Такой файл есть", &text, &b, 1)
            }
        };
        let Some(answer) = answer else { return };
        self.asked = None;
        let Answer::Chosen(i) = answer else { return };
        let typed = self.answer.text().trim().to_owned();
        match asked {
            Asked::Open | Asked::SaveAs(_) if typed.is_empty() => {}
            Asked::Open => self.open(typed.as_ref()),
            Asked::SaveAs(then) => {
                let path = plain(typed.as_ref());
                if self.path.as_ref() != Some(&path) && path.exists() {
                    self.asked = Some(Asked::Exists(path, then));
                } else if self.path.as_ref() == Some(&path) {
                    self.save(then);
                } else {
                    self.write(path, then);
                }
            }
            Asked::Line => match typed.parse::<usize>() {
                Ok(n) if n > 0 => {
                    self.text.go((n - 1, 0), false);
                    self.follow = true;
                }
                _ => self.say("Нужен номер строки", true),
            },
            Asked::Leave(then) => match i {
                0 => self.go_on(then),
                2 => self.save(then),
                _ => {}
            },
            Asked::Changed(then) if i == 0 => {
                let path = self.path.clone().unwrap_or_default();
                self.write(path, then);
            }
            Asked::Exists(path, then) if i == 0 => self.write(path, then),
            _ => {}
        }
    }
}

/// The same after a change of directory, and without "..".
fn plain(path: &Path) -> PathBuf {
    let path = std::path::absolute(path).unwrap_or_else(|_| path.into());
    let dir = path.parent().and_then(|p| p.canonicalize().ok());
    match (dir, path.file_name()) {
        (Some(d), Some(n)) => d.join(n),
        _ => path,
    }
}

/// What can be seen of a line: a letter a cell, whatever it is.
fn draw(ui: &mut Ui, line: &str, x: i32, y: i32, w: i32, view: Rect) {
    let mut n = 0i32;
    let mut run = (0, String::new());
    for c in line.chars() {
        let at = x + n * w;
        if at >= view.right() {
            break;
        }
        let step = if c == '\t' { text::TAB as i32 - n % text::TAB as i32 } else { 1 };
        if c == '\t' || at + w <= view.x {
            if !run.1.is_empty() {
                ui.text(run.0, y, Style::Code, theme::TEXT, &run.1);
                run.1.clear();
            }
        } else {
            if run.1.is_empty() {
                run.0 = at;
            }
            run.1.push(if c.is_control() { '·' } else { c });
        }
        n += step;
    }
    if !run.1.trim().is_empty() {
        ui.text(run.0, y, Style::Code, theme::TEXT, &run.1);
    }
}

/// In words, where there are better ones than the system's.
fn reason(e: &std::io::Error) -> String {
    use std::io::ErrorKind::*;
    match e.kind() {
        NotFound => "нет такого каталога".into(),
        PermissionDenied => "нет прав".into(),
        StorageFull => "на диске нет места".into(),
        ReadOnlyFilesystem => "диск только для чтения".into(),
        _ => e.to_string(),
    }
}

impl meecho_toolkit::App for Edit {
    fn title(&self) -> String {
        let mark = if self.text.is_changed() { "• " } else { "" };
        format!("{mark}{}", self.name())
    }

    fn ui(&mut self, ui: &mut Ui) {
        if self.still == 0 {
            self.still = ui.now();
        }
        let mut all = ui.area();
        let bar = all.cut_top(BAR);
        let foot = all.cut_bottom(FOOT);
        // Before the text: a key that a field wants is the field's.
        self.bar(ui, bar);
        self.body(ui, all);
        self.shortcuts(ui);
        self.foot(ui, foot);
        self.menus(ui);
        self.questions(ui);
        if self.quit {
            ui.quit();
        }
    }

    fn close(&mut self) -> bool {
        if self.asked.is_none() || !self.text.is_changed() {
            self.menu = None;
            self.leave(Then::Quit);
        }
        self.quit
    }

    fn min_size(&self) -> (i32, i32) {
        (560, 240)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use meecho_toolkit::{keymap, App, Input};
    use std::fs;

    const BOTH: u32 = mods::CTRL | mods::SHIFT;

    struct Desk {
        e: Edit,
        ui: Ui,
        now: u64,
    }

    impl Desk {
        fn new() -> Desk {
            let mut d = Desk { e: Edit::default(), ui: Ui::default(), now: 1_000_000 };
            d.pass(Input::default());
            d
        }

        fn pass(&mut self, i: Input) {
            // As a window does it: once with the event, once to be drawn.
            for i in [i, Input { mods: i.mods, pointer: i.pointer, ..Input::default() }] {
                self.now += 10_000;
                self.ui.pass(Input { now: self.now, focused: true, ..i }, (900, 640), |ui| self.e.ui(ui));
                if self.ui.clip_alone() {
                    self.ui.pass(Input { now: self.now, focused: true, ..Input::default() }, (900, 640), |ui| self.e.ui(ui));
                }
            }
        }

        fn key(&mut self, key: u32, mods: u32) {
            let k = Key { key, mods, char: keymap::char_of(key, mods) };
            self.pass(Input { key: Some(k), mods, ..Input::default() });
        }

        fn write(&mut self, text: &str) {
            for c in text.chars() {
                let k = Key { key: 0, mods: 0, char: Some(c) };
                self.pass(Input { key: Some(k), ..Input::default() });
            }
        }

        fn click(&mut self, x: i32, y: i32, n: u32) {
            let i = Input { pointer: Some((x, y)), ..Input::default() };
            self.pass(Input { pressed: Some((1, n)), ..i });
            self.pass(Input { released: Some(1), ..i });
        }

        fn all(&self) -> String {
            self.e.text.lines().join("\n")
        }
    }

    fn place(name: &str) -> PathBuf {
        std::env::temp_dir().join(format!("edit-app-{name}-{}", std::process::id()))
    }

    #[test]
    fn a_file_is_written_changed_and_left() {
        let p = place("a");
        let _ = fs::remove_file(&p);
        let mut d = Desk::new();
        d.e.open(&p);
        d.write("привет");
        d.key(key::ENTER, 0);
        d.key(key::TAB, 0);
        d.write("мир");
        assert_eq!((d.all().as_str(), d.e.title().starts_with('•')), ("привет\n\tмир", true));
        d.key(key::S, mods::CTRL);
        assert_eq!(fs::read_to_string(&p).unwrap(), "привет\n\tмир");
        assert!(!d.e.title().starts_with('•') && d.e.asked.is_none());

        // Somebody else writes it: asked, and only then lost.
        fs::write(&p, "чужое").unwrap();
        d.write("!");
        d.key(key::S, mods::CTRL);
        assert_eq!(d.e.asked, Some(Asked::Changed(Then::Nothing)));
        d.key(key::ENTER, 0);
        assert!(d.e.asked.is_none() && fs::read_to_string(&p).unwrap() == "чужое");
        // The cross: Escape stays, Enter saves; the file has changed, still.
        assert!(!d.e.close());
        d.pass(Input::default());
        d.key(key::ESCAPE, 0);
        assert!(d.e.asked.is_none() && !d.e.quit);
        assert!(!d.e.close());
        d.pass(Input::default());
        d.key(key::ENTER, 0);
        assert_eq!(d.e.asked, Some(Asked::Changed(Then::Quit)));
        d.key(key::ESCAPE, 0);
        d.e.write(p.clone(), Then::Nothing);
        assert!(d.e.close());
        fs::remove_file(&p).unwrap();
    }

    #[test]
    fn a_text_without_a_name_gets_one() {
        let p = place("b");
        fs::write(&p, "old").unwrap();
        let mut d = Desk::new();
        d.write("abc");
        d.e.leave(Then::Quit);
        d.pass(Input::default());
        d.key(key::ENTER, 0);
        assert_eq!(d.e.asked, Some(Asked::SaveAs(Then::Quit)));
        d.key(key::A, mods::CTRL);
        d.write(p.to_str().unwrap());
        d.key(key::ENTER, 0);
        assert_eq!(d.e.asked, Some(Asked::Exists(p.clone(), Then::Quit)));
        d.key(key::TAB, mods::SHIFT);
        d.key(key::ENTER, 0);
        assert_eq!(fs::read_to_string(&p).unwrap(), "abc");
        assert!(d.e.quit);
        fs::remove_file(&p).unwrap();
    }

    #[test]
    fn the_search_and_the_mouse() {
        let mut d = Desk::new();
        d.e.text = Text::new(&(1..=500).map(|i| format!("line {i}\n")).collect::<String>());
        d.key(key::F, mods::CTRL);
        d.write("LINE 48");
        d.key(key::ENTER, 0);
        assert_eq!(d.e.text.selection(), (479, 0)..(479, 7));
        assert!(d.e.down.target() > 450 * 20);
        d.key(key::ENTER, mods::SHIFT);
        assert_eq!(d.e.text.selection().start, (47, 0));
        d.write("x");
        assert!(d.e.missing);
        d.key(key::ESCAPE, 0);
        assert!(d.e.search.is_none());
        d.key(key::HOME, mods::CTRL);
        // Three letters in the gutter and its edges: the text begins at 57.
        let (x, y) = (57 + 9, BAR + 6 + 20 + 5);
        d.click(x, y, 2);
        assert_eq!(d.e.text.selected(), "line");
        d.click(x, y, 3);
        assert_eq!(d.e.text.selected(), "line 2\n");
        d.key(key::X, mods::CTRL);
        d.click(20, y + 20, 1);
        assert_eq!(d.e.text.selected(), "line 4\n");
        d.key(key::V, mods::CTRL);
        assert!(d.all().starts_with("line 1\nline 3\nline 2\nline 5\n"));
        // From one place to another, and out of the window: it scrolls.
        d.pass(Input { pointer: Some((x, y)), pressed: Some((1, 1)), ..Input::default() });
        for _ in 0..5 {
            d.pass(Input { pointer: Some((x, 700)), ..Input::default() });
        }
        assert!(d.e.down.target() > 0 && d.e.text.selection().end.0 > 30, "{}", d.e.down.target());
        d.pass(Input { released: Some(1), ..Input::default() });
        d.key(key::L, mods::CTRL);
        d.write("400");
        d.key(key::ENTER, 0);
        assert_eq!(d.e.text.cursor(), (399, 0));
    }

    #[test]
    fn whatever_happens() {
        // Some of it answers the question for a path, and is saved there.
        let there = std::env::temp_dir().join(format!("edit-{}", std::process::id()));
        std::fs::create_dir_all(&there).unwrap();
        std::env::set_current_dir(&there).unwrap();
        let mut d = Desk::new();
        d.e.text = Text::new("жук\n\tone\ttwo\n\n£ and more\u{7}\n");
        let keys = [
            key::LEFT, key::RIGHT, key::UP, key::DOWN, key::HOME, key::END, key::PAGE_UP, key::PAGE_DOWN, key::ENTER,
            key::TAB, key::BACKSPACE, key::DELETE, key::INSERT, key::ESCAPE, key::F3, key::A, key::C, key::F, key::L,
            key::N, key::V, key::X, key::Y, key::Z, key::Q,
        ];
        let mut seed = 3u32;
        for _ in 0..6_000 {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            let r = (seed >> 16) as usize;
            let at = ((r * 7 % 900) as i32, (seed >> 8) as i32 % 640);
            match r % 8 {
                0 => d.click(at.0, at.1, r as u32 / 64 % 4 + 1),
                1 => d.pass(Input { pointer: Some(at), pressed: Some((2, 1)), ..Input::default() }),
                2 => d.pass(Input { pointer: Some(at), wheel: r as i32 % 200 - 100, ..Input::default() }),
                _ => {
                    let mods = [0, 0, mods::SHIFT, mods::CTRL, BOTH][r / 8 % 5];
                    d.key(keys[r / 64 % keys.len()], mods);
                }
            }
            let (l, b) = d.e.text.cursor();
            assert!(d.e.text.lines()[l].is_char_boundary(b));
            if d.all().len() > 20_000 {
                d.e.text = Text::new("a");
            }
        }
        std::fs::remove_dir_all(&there).unwrap();
    }
}
