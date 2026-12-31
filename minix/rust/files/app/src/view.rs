//! What the window looks like.

use crate::job::{Taken, What};
use crate::look::{is_picture, Seen};
use crate::place::Place;
use crate::text::{items, t};
use crate::window::{is_archive, Asking, Files, KINDS};
use meecho_toolkit::*;
use rf_core::format;
use rf_core::sort::{SortDir, SortKey};

const BAR: i32 = 48;
const SIDE: i32 = 190;
const DETAILS: i32 = 300;
/// Work that takes less is not shown.
const SHOWN_AFTER: u128 = 250;

/// The parts of a text that are filled in.
fn fill(text: &str, with: &[(&str, &str)]) -> String {
    with.iter().fold(text.to_string(), |s, (hole, w)| s.replace(hole, w))
}

impl Files {
    pub(crate) fn draw(&mut self, ui: &mut Ui) {
        self.tick(ui);
        self.look_at(ui);
        let mut all = ui.area();
        self.bar(ui, all.cut_top(BAR));
        ui.rule(all.cut_top(1));
        let status = all.cut_bottom(28);
        ui.rule(all.cut_bottom(1));
        self.status(ui, status);
        self.progress(ui, &mut all);

        let side = all.cut_left(SIDE);
        ui.rule(all.cut_left(1));
        let places = &self.places;
        let l = ui.list("places", side, &mut self.side, &[Column::new("", 0)], None, places.len(), |i, _| Cell {
            icon: Some((places[i].0, theme::QUIET)),
            text: places[i].1.clone(),
            color: None,
        });
        let picked = self.side.selected().next().filter(|_| l.changed || l.opened.is_some());
        if let Some(i) = picked {
            self.go(self.places[i].2.clone());
        }

        if self.details && all.w >= 2 * DETAILS {
            let right = all.cut_right(DETAILS);
            ui.rule(all.cut_right(1));
            self.show_details(ui, right.inset(theme::MARGIN));
        }
        self.files(ui, all);
        self.keys(ui);
        self.ask(ui);
        if self.quit {
            ui.quit();
        }
    }

    fn bar(&mut self, ui: &mut Ui, bar: Rect) {
        let mut bar = bar.inset(8);
        let mut square = || {
            let b = bar.cut_left(theme::CONTROL);
            bar.cut_left(4);
            b
        };
        if ui.icon_button("back", square(), Icon::Back, self.can_step(true)) {
            self.step(true);
        }
        if ui.icon_button("forward", square(), Icon::Forward, self.can_step(false)) {
            self.step(false);
        }
        if ui.icon_button("up", square(), Icon::Up, self.place.up().is_some()) {
            self.up();
        }
        if ui.icon_button("again", square(), Icon::Refresh, true) {
            self.refresh();
        }
        bar.cut_left(4);
        let info = bar.cut_right(theme::CONTROL);
        if ui.icon_button("details", info, Icon::Text, true) {
            self.details = !self.details;
        }
        bar.cut_right(8);
        let find = bar.cut_right(190);
        bar.cut_right(8);
        if let Some((file, _)) = self.inside() {
            let editable = rf_archive::is_editable(file);
            let text = t("Unpack", "Распаковать");
            let b = bar.cut_right(ui.button_width(text));
            bar.cut_right(8);
            if ui.push_button("unpack", b, None, text, if editable { Weight::Plain } else { Weight::Main }, true) {
                self.unpack();
            }
        } else if self.place == Place::Trash && !self.all.entries.is_empty() {
            let text = t("Empty", "Очистить");
            let b = bar.cut_right(ui.button_width(text));
            bar.cut_right(8);
            if ui.push_button("empty", b, None, text, Weight::Danger, true) {
                self.asking = Asking::Empty;
            }
        }
        let e = ui.field("address", bar, &mut self.address, t("Path", "Путь"));
        if e.done {
            self.typed();
            ui.set_focus(ui.id("list"));
        }
        if e.left {
            self.address.set(&self.place.show());
            ui.set_focus(ui.id("list"));
        }
        let e = ui.field("filter", find, &mut self.filter, t("Filter", "Фильтр"));
        if e.left {
            self.filter = Field::default();
        }
        if e.changed || e.left {
            self.rearrange();
        }
        if e.done || e.left {
            ui.set_focus(ui.id("list"));
        }
    }

    fn status(&mut self, ui: &mut Ui, r: Rect) {
        let mut line = r.inset(4);
        line.cut_left(8);
        line.cut_right(8);
        let chosen = self.chosen();
        let count = if chosen.is_empty() {
            items(self.seen.len())
        } else {
            let size: u64 = chosen.iter().map(|i| self.all.entries[*i].size).sum();
            let n = format!("{} {} {}", chosen.len(), t("of", "из"), self.seen.len());
            if size > 0 { format!("{n}, {}", format::size(size)) } else { n }
        };
        let right = line.cut_right(ui.width(Style::Small, &count) + 8);
        ui.label(right, Style::Small, theme::QUIET, Align::Right, &count);
        ui.label(line, Style::Small, theme::QUIET, Align::Left, &self.note);
    }

    fn progress(&mut self, ui: &mut Ui, all: &mut Rect) {
        let Some(b) = &self.busy else { return };
        let ms = b.since.elapsed().as_millis();
        if ms < SHOWN_AFTER {
            ui.wake_at(ui.now() + (SHOWN_AFTER - ms) as u64 * 1000);
            return;
        }
        let r = all.cut_bottom(56);
        ui.rule(all.cut_bottom(1));
        let mut r = r.inset(12);
        let what = match b.job.what {
            _ if b.stopping => t("Stopping", "Останавливаю"),
            What::Copy | What::TakeOut => t("Copying", "Копирую"),
            What::Move => t("Moving", "Переношу"),
            What::Trash | What::Delete | What::Purge | What::EmptyTrash => t("Deleting", "Удаляю"),
            What::Unpack => t("Unpacking", "Распаковываю"),
            What::Pack => t("Packing", "Упаковываю"),
            _ => t("Working", "Работаю"),
        };
        let mut text = what.to_string();
        if !b.name.is_empty() {
            let name = b.name.rsplit('/').next().unwrap_or("");
            text += &format!(": {name}");
        }
        let mut numbers = String::new();
        if b.total > 0 {
            numbers = format!("{} {} {}", format::size(b.done), t("of", "из"), format::size(b.total));
        }
        if !self.queue.is_empty() {
            numbers += &fill(t(", {n} more waiting", ", ещё в очереди: {n}"), &[("{n}", &self.queue.len().to_string())]);
        }
        let part = if b.total > 0 { b.done as f32 / b.total as f32 } else { 0.0 };
        let stop = t("Stop", "Остановить");
        let button = r.cut_right(ui.button_width(stop));
        r.cut_right(theme::MARGIN);
        let stopping = b.stopping;
        let mut line = r.cut_top(20);
        ui.label(line.cut_right(ui.width(Style::Small, &numbers)), Style::Small, theme::QUIET, Align::Right, &numbers);
        ui.label(line, Style::Small, theme::TEXT, Align::Left, &text);
        ui.progress(r.cut_bottom(8), part.clamp(0.0, 1.0));
        if ui.push_button("stop", button, None, stop, Weight::Plain, !stopping) {
            self.stop();
        }
    }

    fn icon(&self, i: usize) -> (Icon, u32) {
        let e = &self.all.entries[i];
        let mode = self.all.modes[i];
        let kind = mode & libc::S_IFMT as u32;
        match () {
            _ if e.is_dir() => (Icon::Folder, theme::ACCENT),
            _ if kind == libc::S_IFLNK as u32 => (Icon::Link, theme::DANGER),
            _ if kind != libc::S_IFREG as u32 && kind != 0 => (Icon::Drive, theme::QUIET),
            _ if is_archive(e) => (Icon::Drive, theme::WARN),
            _ if is_picture(&e.ext) => (Icon::Picture, theme::GOOD),
            _ if &*e.ext == "exe" || mode & 0o111 != 0 && self.inside().is_none() => (Icon::Program, theme::STRONG),
            _ if matches!(&*e.ext, "txt" | "md" | "conf" | "c" | "h" | "rs" | "py" | "sh" | "log" | "toml" | "yml" | "json" | "xml" | "html") => (Icon::Text, theme::QUIET),
            _ => (Icon::File, theme::QUIET),
        }
    }

    fn files(&mut self, ui: &mut Ui, all: Rect) {
        if ui.is_unfocused() {
            ui.set_focus(ui.id("list"));
        }
        let date = if self.place == Place::Trash { t("Deleted", "Удалён") } else { t("Changed", "Изменён") };
        let columns = [Column::new(t("Name", "Имя"), 0), Column::new(t("Size", "Размер"), 90).right(), Column::new(date, 140).right()];
        let keys = [SortKey::Name, SortKey::Size, SortKey::Modified];
        let sorted = keys.iter().position(|k| *k == self.sort.key).map(|c| (c, self.sort.dir == SortDir::Desc));
        let mut list = std::mem::take(&mut self.list);
        let renamed = if let Asking::Rename(line, _) = &self.asking { Some(*line) } else { None };
        let l = ui.list("list", all, &mut list, &columns, sorted, self.seen.len(), |line, c| {
            let i = self.seen[line];
            let e = &self.all.entries[i];
            match c {
                0 => {
                    let faint = &*e.name != "" && (e.name.starts_with('.') || self.is_cut(&self.all.raw[i]));
                    let name = if renamed == Some(line) { String::new() } else { e.name.to_string() };
                    Cell { icon: Some(self.icon(i)), text: name, color: faint.then_some(theme::FAINT) }
                }
                1 if e.is_dir() && self.inside().is_none() => "".into(),
                1 => format::size(e.size).into(),
                _ if e.modified_ms == 0 => "".into(),
                _ => format::datetime(e.modified_ms).into(),
            }
        });
        self.list = list;
        if self.seen.is_empty() {
            let text = if self.filter.is_empty() { t("Nothing here", "Здесь ничего нет") } else { t("Nothing has such a name", "Ничего с таким именем") };
            ui.label(all, Style::Body, theme::FAINT, Align::Middle, text);
        }

        if let Asking::Rename(line, field) = &mut self.asking {
            let line = *line;
            let mut r = self.list.place(line);
            r.cut_left(34);
            r.cut_right(240);
            let id = ui.id("rename");
            let (e, name) = ui.clipped(all, |ui| {
                let had = ui.has_focus(id);
                let e = ui.field("rename", r, field, "");
                if !had && !e.done && !e.left {
                    ui.set_focus(id);
                }
                (e, field.text().trim().to_string())
            });
            if e.done || e.left || l.changed {
                self.asking = Asking::Nothing;
                ui.set_focus(ui.id("list"));
                if !e.left && !l.changed {
                    self.rename_now(line, &name);
                }
            }
            return;
        }
        if let Some(c) = l.sort {
            self.sort = self.sort.toggled(keys[c]);
            self.rearrange();
        }
        if let Some(at) = l.menu {
            self.asking = Asking::Menu(at);
        }
        if let Some(i) = l.opened {
            self.open(i);
        }
    }

    fn show_details(&mut self, ui: &mut Ui, mut r: Rect) {
        let chosen = self.chosen();
        let Some(i) = chosen.first().copied() else {
            ui.label(r, Style::Small, theme::FAINT, Align::Middle, t("Select something to look at it", "Выберите файл, чтобы посмотреть"));
            return;
        };
        if chosen.len() > 1 {
            ui.label(r.cut_top(28), Style::Bold, theme::STRONG, Align::Left, &items(chosen.len()));
            let size: u64 = chosen.iter().map(|i| self.all.entries[*i].size).sum();
            ui.label(r.cut_top(22), Style::Small, theme::QUIET, Align::Left, &format::size(size));
            return;
        }
        let e = &self.all.entries[i];
        let mode = self.all.modes[i];
        let lines: Vec<String> = ui.wrap(Style::Bold, &e.name, r.w).into_iter().take(3).map(String::from).collect();
        for l in &lines {
            ui.label(r.cut_top(20), Style::Bold, theme::STRONG, Align::Left, l);
        }
        r.cut_top(6);
        let mut facts = Vec::new();
        let kind = match () {
            _ if e.is_dir() => t("folder", "папка").to_string(),
            _ if is_archive(e) => t("archive", "архив").into(),
            _ if e.ext.is_empty() => t("file", "файл").into(),
            _ => format!("{} {}", t("file", "файл"), e.ext),
        };
        let size = if e.is_dir() && self.inside().is_none() { String::new() } else { format!(", {}", format::size(e.size)) };
        facts.push(format!("{kind}{size}"));
        if e.link {
            facts.push(t("reached by a link", "по ссылке").into());
        }
        if e.modified_ms != 0 {
            let what = if self.place == Place::Trash { t("deleted", "удалён") } else { t("changed", "изменён") };
            facts.push(format!("{what} {}", format::datetime(e.modified_ms)));
        }
        if let Some(p) = self.all.from.get(i) {
            facts.push(format!("{} {}", t("was", "был"), p.display()));
        } else if self.inside().is_none() {
            let who: String = (0..9).rev().map(|b| if mode >> b & 1 != 0 { ["x", "w", "r"][b % 3] } else { "-" }).collect();
            facts.push(format!("{} {who}", t("access", "доступ")));
        }
        for f in &facts {
            for l in ui.wrap(Style::Small, f, r.w).into_iter().map(String::from).collect::<Vec<_>>() {
                ui.label(r.cut_top(18), Style::Small, theme::QUIET, Align::Left, &l);
            }
        }
        r.cut_top(12);
        self.show_look(ui, r);
    }

    fn show_look(&mut self, ui: &mut Ui, mut r: Rect) {
        if self.looking() {
            ui.label(r.cut_top(24), Style::Small, theme::FAINT, Align::Left, t("Looking…", "Открываю…"));
            return;
        }
        let look = &mut self.look;
        match &look.seen {
            Some(Seen::Picture { full, .. }) => {
                let Some(p) = &look.picture else { return };
                let area = Rect::new(r.x, r.y, r.w, p.height().min(r.h - 24));
                ui.clipped(area, |ui| ui.picture(r.x + (r.w - p.width()) / 2, r.y, p));
                r.cut_top(area.h + 6);
                let size = format!("{} × {}", full.0, full.1);
                ui.label(r.cut_top(18), Style::Small, theme::QUIET, Align::Middle, &size);
            }
            Some(Seen::Text { text, encoding, whole, .. }) => {
                let foot = r.cut_bottom(20);
                let mut note = encoding.clone();
                if !whole {
                    note += t(", the beginning", ", только начало");
                }
                ui.label(foot, Style::Small, theme::FAINT, Align::Left, &note);
                let width = r.w - 14;
                if look.lines.0 != width {
                    look.lines = (width, ui.wrap(Style::Code, text, width).into_iter().map(String::from).collect());
                }
                let h = ui.line_height(Style::Code) + 2;
                let lines = &look.lines.1;
                ui.scrolled("look", r, &mut look.scroll, lines.len() as i32 * h, |ui, r| {
                    let seen = ui.visible();
                    let first = ((seen.y - r.y) / h).max(0) as usize;
                    for (i, l) in lines.iter().enumerate().skip(first).take((seen.h / h + 2) as usize) {
                        ui.text(r.x, r.y + i as i32 * h, Style::Code, theme::TEXT, l);
                    }
                });
            }
            _ => {}
        }
    }

    fn keys(&mut self, ui: &mut Ui) {
        const SHIFT: u32 = mods::SHIFT;
        const CTRL: u32 = mods::CTRL;
        if ui.shortcut(key::BACKSPACE, 0) {
            self.up();
        }
        if ui.shortcut(key::LEFT, mods::ALT) {
            self.step(true);
        }
        if ui.shortcut(key::RIGHT, mods::ALT) {
            self.step(false);
        }
        if ui.shortcut(key::UP, mods::ALT) {
            self.up();
        }
        if ui.shortcut(key::F5, 0) {
            self.refresh();
        }
        if ui.shortcut(key::F2, 0) {
            self.rename();
        }
        if ui.shortcut(key::F3, 0) {
            self.details = !self.details;
        }
        if ui.shortcut(key::DELETE, 0) {
            self.delete(false);
        }
        if ui.shortcut(key::DELETE, SHIFT) {
            self.delete(true);
        }
        if ui.shortcut(key::C, CTRL) {
            self.clip(false);
        }
        if ui.shortcut(key::X, CTRL) {
            self.clip(true);
        }
        if ui.shortcut(key::V, CTRL) {
            self.paste();
        }
        if ui.shortcut(key::H, CTRL) {
            self.hidden = !self.hidden;
            self.rearrange();
        }
        if ui.shortcut(key::L, CTRL) {
            self.address.select_all();
            ui.set_focus(ui.id("address"));
        }
        if ui.shortcut(key::F, CTRL) {
            ui.set_focus(ui.id("filter"));
        }
        if ui.shortcut(key::N, CTRL | SHIFT) && self.can_write() {
            self.asking = self.new_one(true);
        }
        if ui.shortcut(key::W, CTRL) || ui.shortcut(key::Q, CTRL) {
            self.quit = self.close();
        }
    }

    fn menu(&mut self, ui: &mut Ui, at: (i32, i32)) {
        #[derive(Clone, Copy)]
        enum Do {
            Open, Cut, Copy, Paste, Path, Rename, Trash, Delete, Pack, Unpack, Folder, File, Restore, Hidden,
        }
        let chosen = self.chosen();
        let (some, one) = (!chosen.is_empty(), chosen.len() == 1);
        let write = self.can_write();
        let archives = some && self.inside().is_none() && chosen.iter().all(|i| is_archive(&self.all.entries[*i]));
        let mut all: Vec<(Item, Option<Do>)> = Vec::new();
        let mut add = |item: Item<'static>, what| all.push((item, Some(what)));
        if self.place == Place::Trash {
            add(Item::new(t("Restore", "Восстановить")).icon(Icon::Back).on(some), Do::Restore);
            add(Item::new(t("Delete for good", "Удалить насовсем")).icon(Icon::Trash).hint("Del").on(some), Do::Delete);
        } else if some {
            let inside = self.inside().is_some();
            add(Item::new(t("Open", "Открыть")).hint("Enter").on(one), Do::Open);
            if archives {
                add(Item::new(t("Unpack here", "Распаковать сюда")), Do::Unpack);
            }
            all.push((Item::Line, None));
            let mut add = |item: Item<'static>, what| all.push((item, Some(what)));
            add(Item::new(t("Cut", "Вырезать")).hint("Ctrl+X").on(!inside), Do::Cut);
            add(Item::new(t("Copy", "Копировать")).icon(Icon::Copy).hint("Ctrl+C"), Do::Copy);
            add(Item::new(t("Paste", "Вставить")).hint("Ctrl+V").on(self.can_paste()), Do::Paste);
            add(Item::new(t("Copy the path", "Копировать путь")), Do::Path);
            all.push((Item::Line, None));
            let mut add = |item: Item<'static>, what| all.push((item, Some(what)));
            add(Item::new(t("Rename", "Переименовать")).icon(Icon::Edit).hint("F2").on(one && write), Do::Rename);
            if inside {
                add(Item::new(t("Delete", "Удалить")).icon(Icon::Trash).hint("Del").on(write), Do::Delete);
            } else {
                add(Item::new(t("Pack…", "Упаковать…")), Do::Pack);
                add(Item::new(t("Into the trash", "В корзину")).icon(Icon::Trash).hint("Del"), Do::Trash);
                add(Item::new(t("Delete for good", "Удалить насовсем")).hint("Shift+Del"), Do::Delete);
            }
        } else {
            add(Item::new(t("New folder", "Новая папка")).icon(Icon::Plus).hint("Ctrl+Shift+N").on(write), Do::Folder);
            add(Item::new(t("New file", "Новый файл")).on(write && self.inside().is_none()), Do::File);
            add(Item::new(t("Paste", "Вставить")).hint("Ctrl+V").on(self.can_paste()), Do::Paste);
            all.push((Item::Line, None));
            let hidden = Item::new(t("Hidden files", "Скрытые файлы")).hint("Ctrl+H");
            all.push((if self.hidden { hidden.icon(Icon::Check) } else { hidden }, Some(Do::Hidden)));
        }
        let (items, what): (Vec<Item>, Vec<Option<Do>>) = all.into_iter().unzip();
        let Some(answer) = ui.menu("menu", at, &items) else { return };
        self.asking = Asking::Nothing;
        let Answer::Chosen(i) = answer else { return };
        match what[i] {
            None => {}
            Some(Do::Open) => {
                let line = self.list.selected().next().unwrap_or(0);
                self.open(line);
            }
            Some(Do::Cut) => self.clip(true),
            Some(Do::Copy) => self.clip(false),
            Some(Do::Paste) => self.paste(),
            Some(Do::Path) => {
                let base = self.place.show();
                let path = |i: &usize| format!("{}/{}", base.trim_end_matches('/'), self.all.entries[*i].name);
                ui.set_clipboard(&chosen.iter().map(path).collect::<Vec<_>>().join(" "));
            }
            Some(Do::Rename) => self.rename(),
            Some(Do::Trash) => self.delete(false),
            Some(Do::Delete) => self.delete(true),
            Some(Do::Pack) => self.pack(),
            Some(Do::Unpack) => self.unpack(),
            Some(Do::Folder) => self.asking = self.new_one(true),
            Some(Do::File) => self.asking = self.new_one(false),
            Some(Do::Restore) => self.restore(),
            Some(Do::Hidden) => {
                self.hidden = !self.hidden;
                self.rearrange();
            }
        }
    }

    fn ask(&mut self, ui: &mut Ui) {
        let no = t("Cancel", "Отмена");
        // What is asked is taken out, and put back while it has no answer.
        let mut asking = std::mem::replace(&mut self.asking, Asking::Nothing);
        let mut open = false;
        match &mut asking {
            Asking::Nothing => {
                self.clash(ui);
                return;
            }
            Asking::Rename(..) => open = true,
            Asking::Menu(at) => {
                let at = *at;
                self.asking = asking;
                return self.menu(ui, at);
            }
            Asking::New { folder, name } => {
                let folder = *folder;
                let title = if folder { t("New folder", "Новая папка") } else { t("New file", "Новый файл") };
                match ui.ask_text("new", title, name, t("Name", "Имя"), t("Create", "Создать"), no) {
                    Some(Answer::Chosen(_)) => self.make(name.text().trim(), folder),
                    Some(Answer::Left) => {}
                    None => open = true,
                }
            }
            Asking::Delete => {
                let chosen = self.chosen();
                let name = match &chosen[..] {
                    [one] => format!("«{}»", self.all.entries[*one].name),
                    _ => items(chosen.len()),
                };
                let text = fill(t("{name} will be gone for good.", "{name}: вернуть будет нельзя."), &[("{name}", &name)]);
                let buttons = [(no, Weight::Plain), (t("Delete", "Удалить"), Weight::Danger)];
                match ui.ask("delete", t("Delete for good?", "Удалить насовсем?"), &text, &buttons, 0) {
                    Some(Answer::Chosen(1)) => self.delete_now(),
                    Some(_) => {}
                    None => open = true,
                }
            }
            Asking::Empty => {
                let text = fill(t("In it: {n}. They will be gone for good.", "В ней {n}. Вернуть их будет нельзя."), &[("{n}", &items(self.all.entries.len()))]);
                let buttons = [(no, Weight::Plain), (t("Empty", "Очистить"), Weight::Danger)];
                match ui.ask("empty", t("Empty the trash?", "Очистить корзину?"), &text, &buttons, 0) {
                    Some(Answer::Chosen(1)) => self.work(crate::job::Job::new(What::EmptyTrash, [""; 0], "".as_ref())),
                    Some(_) => {}
                    None => open = true,
                }
            }
            Asking::Run(path) => {
                let name = path.file_name().unwrap_or_default().to_string_lossy().into_owned();
                let buttons = [(no, Weight::Plain), (t("Run", "Запустить"), Weight::Main)];
                let text = fill(t("“{name}” is a program. Run it?", "«{name}»: это программа. Запустить её?"), &[("{name}", &name)]);
                match ui.ask("run", t("Program", "Программа"), &text, &buttons, 1) {
                    Some(Answer::Chosen(1)) => self.start(path, None),
                    Some(_) => {}
                    None => open = true,
                }
            }
            Asking::Pack { name, kind, password } => match pack(ui, name, kind, password, self.list.count()) {
                Some(true) => self.pack_now(name.text().trim(), KINDS[*kind], password.text()),
                Some(false) => {}
                None => open = true,
            },
            Asking::Password { job, wrong, field } => {
                let title = if *wrong { t("The password is wrong", "Пароль не подошёл") } else { t("The archive has a password", "Архив закрыт паролем") };
                match ui.ask_text("password", title, field, t("Password", "Пароль"), t("Open", "Открыть"), no) {
                    Some(Answer::Chosen(_)) => self.unlock(job.clone(), field.text()),
                    Some(Answer::Left) => {}
                    None => open = true,
                }
            }
            Asking::Trouble { title, text } => {
                let answer = ui.ask("trouble", title, text, &[(t("Close", "Закрыть"), Weight::Main)], 0);
                open = answer.is_none();
            }
            Asking::Leave => {
                let buttons = [(t("Wait", "Подождать"), Weight::Main), (t("Stop and close", "Остановить и закрыть"), Weight::Danger)];
                let text = t("Files are still being worked on.", "Работа с файлами ещё не закончена.");
                let stopping = self.busy.as_ref().is_some_and(|b| b.stopping);
                match ui.ask("leave", t("Close the window?", "Закрыть окно?"), text, &buttons, 0) {
                    Some(Answer::Chosen(1)) => {
                        self.stop();
                        open = true;
                    }
                    Some(_) => open = stopping,
                    None => open = true,
                }
            }
        }
        if open {
            self.asking = asking;
        }
    }

    /// Of two with one name.
    fn clash(&mut self, ui: &mut Ui) {
        let Some(b) = &self.busy else { return };
        let Some(c) = b.clashes.get(b.answers.len()) else { return };
        let left = b.clashes.len() - b.answers.len();
        let title = if c.folders { t("Such a folder is there already", "Такая папка уже есть") } else { t("Such a file is there already", "Такой файл уже есть") };
        let of = |i: usize| format!("{}, {}", format::size(c.sizes[i]), format::datetime(c.times[i]));
        let (name, old, new) = (c.name.clone(), of(1), of(0));
        let folders = c.folders;
        let mut all = self.clash_all;
        let mut answer = None;
        ui.dialog("clash", 520, if left > 1 { 236 } else { 204 }, title, |ui, mut r| {
            let replace = if folders { t("Merge", "Объединить") } else { t("Replace", "Заменить") };
            let buttons = [
                (t("Stop", "Остановить"), Weight::Flat),
                (t("Skip", "Пропустить"), Weight::Plain),
                (t("Keep both", "Оставить оба"), Weight::Plain),
                (replace, Weight::Main),
            ];
            let chosen = ui.answers(&mut r, &buttons, 2);
            ui.label(r.cut_top(26), Style::Bold, theme::STRONG, Align::Left, &name);
            if !folders {
                ui.label(r.cut_top(22), Style::Small, theme::QUIET, Align::Left, &format!("{} {old}", t("There:", "Уже есть:")));
                ui.label(r.cut_top(22), Style::Small, theme::QUIET, Align::Left, &format!("{} {new}", t("Comes:", "Новый:")));
            }
            if left > 1 {
                r.cut_top(4);
                let text = fill(t("The same for the other {n}", "Так же для остальных: {n}"), &[("{n}", &(left - 1).to_string())]);
                ui.checkbox("all", r.cut_top(26), &text, &mut all);
            }
            answer = if ui.shortcut(key::ESCAPE, 0) { Some(0) } else { chosen };
        });
        self.clash_all = all;
        match answer {
            Some(0) => self.stop(),
            Some(1) => self.answer(Taken::Skip, all),
            Some(2) => self.answer(Taken::KeepBoth, all),
            Some(_) => self.answer(Taken::Replace, all),
            None => {}
        }
    }
}

/// True: do it; false: do not.
fn pack(ui: &mut Ui, name: &mut Field, kind: &mut usize, password: &mut Field, count: usize) -> Option<bool> {
    let locks = !KINDS[*kind].starts_with("tar");
    ui.dialog("pack", 460, 262, t("Pack", "Упаковать"), |ui, mut r| {
        if ui.is_unfocused() {
            ui.set_focus(ui.id("name"));
        }
        ui.label(r.cut_top(24), Style::Small, theme::QUIET, Align::Left, &items(count));
        let e = ui.field("name", r.cut_top(theme::CONTROL), name, t("Name of the archive", "Имя архива"));
        r.cut_top(theme::GAP);
        let mut row = r.cut_top(theme::CONTROL);
        for (i, k) in KINDS.iter().enumerate() {
            let b = row.cut_left(86);
            row.cut_left(theme::GAP);
            if ui.push_button(("kind", i), b, None, k, if i == *kind { Weight::Main } else { Weight::Plain }, true) {
                *kind = i;
            }
        }
        r.cut_top(theme::GAP);
        let place = r.cut_top(theme::CONTROL);
        let mut p = Edited::default();
        if locks {
            p = ui.field("password", place, password, t("Password, if wanted", "Пароль, если нужен"));
        } else {
            ui.label(place, Style::Small, theme::FAINT, Align::Left, t("This kind has no password", "У этого вида пароля не бывает"));
        }
        let answer = ui.answers(&mut r, &[(t("Cancel", "Отмена"), Weight::Plain), (t("Pack", "Упаковать"), Weight::Main)], 1);
        match answer {
            _ if e.left || p.left || ui.shortcut(key::ESCAPE, 0) => Some(false),
            _ if (e.done || p.done || answer == Some(1)) && !name.is_empty() => Some(true),
            Some(0) => Some(false),
            _ => None,
        }
    })
}
