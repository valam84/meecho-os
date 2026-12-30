//! Everything the toolkit has, in one window: something to look at, to try
//! and to copy from.  It looks into directories and changes nothing there.

use meecho_raster::shape::{coverage, round_rect};
use meecho_toolkit::*;
use std::path::{Path, PathBuf};

#[derive(Clone)]
pub struct Entry {
    pub name: String,
    pub size: u64,
    pub dir: bool,
}

enum Asking {
    Nothing,
    Menu((i32, i32)),
    Delete,
    Rename(Field),
}

pub struct Demo {
    path: PathBuf,
    all: Vec<Entry>,
    /// Those of `all` that the filter lets through, in their order.
    seen: Vec<usize>,
    list: List,
    sorted: (usize, bool),
    address: Field,
    filter: Field,
    hidden: bool,
    wide: bool,
    done: f32,
    note: String,
    asking: Asking,
    about: Scroll,
    picture: Picture,
}

const ABOUT: &str = "Это пробное окно тулкита MEECHO. Слева кнопки, флажки и ход работы, \
посередине список, в котором строк может быть сколько угодно: рисуются только видимые.\n\n\
Щелчок по заголовку меняет порядок. Ctrl и Shift выбирают несколько строк, буквы ищут \
по началу имени, правая кнопка открывает меню.\n\n\
Раскладку переключают Alt+Shift или Super+пробел. Tab переходит от одного к другому.\n\n\
Nothing here changes a file: deleting and renaming only ask.";

impl Demo {
    pub fn new(path: &Path) -> Demo {
        let mut d = Demo::with(Vec::new());
        d.open(path.to_path_buf());
        d
    }

    /// Without looking at a disk: for tests.
    pub fn with(all: Vec<Entry>) -> Demo {
        let picture = Picture::new(200, 120, true, |c| {
            let all = c.bounds();
            for (i, color) in [theme::ACCENT, theme::GOOD, theme::WARN, theme::DANGER].into_iter().enumerate() {
                let x = 46.0 + i as f32 * 36.0;
                c.shade(all, |px, py, old| {
                    let d = round_rect(px as f32 + 0.5, py as f32 + 0.5, x, 60.0, 34.0, 34.0, 34.0);
                    meecho_raster::over(theme::sheer(color, coverage(d) * 150 / 255), old)
                });
            }
        });
        let mut d = Demo {
            path: "/".into(),
            all,
            seen: Vec::new(),
            list: List::default(),
            sorted: (0, false),
            address: Field::new("/"),
            filter: Field::default(),
            hidden: false,
            wide: true,
            done: 0.35,
            note: String::new(),
            asking: Asking::Nothing,
            about: Scroll::default(),
            picture,
        };
        d.sort();
        d
    }

    fn open(&mut self, path: PathBuf) {
        let read = std::fs::read_dir(&path).map(|all| {
            let entry = |e: std::fs::DirEntry| {
                let m = e.metadata().ok();
                Entry {
                    name: e.file_name().to_string_lossy().into_owned(),
                    size: m.as_ref().map_or(0, |m| m.len()),
                    dir: m.is_some_and(|m| m.is_dir()),
                }
            };
            all.flatten().map(entry).filter(|e| e.name != "." && e.name != "..").collect()
        });
        match read {
            Ok(all) => {
                self.all = all;
                self.address.set(&path.to_string_lossy());
                self.path = path;
                self.filter = Field::default();
                self.list = List::default();
                self.note.clear();
                self.sort();
            }
            Err(e) => self.note = format!("{}: {e}", path.display()),
        }
    }

    fn sort(&mut self) {
        let want = self.filter.text().to_lowercase();
        let all = &self.all;
        self.seen = (0..all.len())
            .filter(|i| self.hidden || !all[*i].name.starts_with('.'))
            .filter(|i| all[*i].name.to_lowercase().contains(&want))
            .collect();
        let (column, back) = self.sorted;
        self.seen.sort_by(|a, b| {
            let (a, b) = (&all[*a], &all[*b]);
            let by = match column {
                1 => a.size.cmp(&b.size),
                _ => a.name.to_lowercase().cmp(&b.name.to_lowercase()),
            };
            b.dir.cmp(&a.dir).then(if back { by.reverse() } else { by })
        });
        self.list.clear();
    }

    fn enter(&mut self, i: usize) {
        let e = &self.all[self.seen[i]];
        if e.dir {
            self.open(self.path.join(&e.name));
        } else {
            self.note = format!("{}: {}", e.name, size(e.size));
        }
    }

    fn up(&mut self) {
        if let Some(p) = self.path.parent() {
            self.open(p.to_path_buf());
        }
    }

    fn ask(&mut self, ui: &mut Ui) {
        match &mut self.asking {
            Asking::Nothing => {}
            Asking::Menu(at) => {
                let some = self.list.count() > 0;
                let one = self.list.count() == 1;
                let items = [
                    Item::new("Открыть").hint("Enter").on(one),
                    Item::new("Переименовать").icon(Icon::Edit).hint("F2").on(one),
                    Item::new("Копировать имя").icon(Icon::Copy).hint("Ctrl+C").on(some),
                    Item::Line,
                    Item::new("Удалить").icon(Icon::Trash).hint("Del").on(some),
                ];
                let answer = ui.menu("menu", *at, &items);
                if answer.is_some() {
                    self.asking = Asking::Nothing;
                }
                match answer {
                    Some(Answer::Chosen(0)) => self.enter(self.list.cursor()),
                    Some(Answer::Chosen(1)) => self.rename(),
                    Some(Answer::Chosen(2)) => self.copy(ui),
                    Some(Answer::Chosen(4)) => self.asking = Asking::Delete,
                    _ => {}
                }
            }
            Asking::Delete => {
                let text = format!(
                    "Выбрано: {}. Это только проба, на диске ничего не изменится.",
                    self.list.count()
                );
                let buttons = [("Отмена", Weight::Plain), ("Удалить", Weight::Danger)];
                if let Some(a) = ui.ask("delete", "Удалить выбранное?", &text, &buttons, 0) {
                    if a == Answer::Chosen(1) {
                        self.note = "Удалили бы, но это проба".into();
                    }
                    self.asking = Asking::Nothing;
                }
            }
            Asking::Rename(f) => {
                if let Some(a) = ui.ask_text("rename", "Новое имя", f, "Имя", "Готово", "Отмена") {
                    if let Answer::Chosen(_) = a {
                        self.note = format!("Назвали бы «{}»", f.text());
                    }
                    self.asking = Asking::Nothing;
                }
            }
        }
    }

    fn rename(&mut self) {
        if let Some(i) = self.seen.get(self.list.cursor()) {
            let mut f = Field::new(&self.all[*i].name);
            // The name without its ending.
            let end = f.text().rfind('.').filter(|i| *i > 0).unwrap_or(f.text().len());
            f.select(0, end);
            self.asking = Asking::Rename(f);
        }
    }

    fn copy(&mut self, ui: &mut Ui) {
        let names: Vec<&str> = self.list.selected().map(|i| &*self.all[self.seen[i]].name).collect();
        ui.set_clipboard(&names.join(" "));
        self.note = "Скопировано".into();
    }
}

fn size(bytes: u64) -> String {
    let mut v = bytes as f64;
    for unit in ["Б", "КБ", "МБ"] {
        if v < 1000.0 {
            return if unit == "Б" { format!("{bytes} Б") } else { format!("{v:.1} {unit}") };
        }
        v /= 1024.0;
    }
    format!("{v:.1} ГБ")
}

impl App for Demo {
    fn title(&self) -> String {
        format!("{}, тулкит", self.path.display())
    }

    fn min_size(&self) -> (i32, i32) {
        (620, 360)
    }

    fn ui(&mut self, ui: &mut Ui) {
        let mut all = ui.area();
        let mut bar = all.cut_top(48).inset(8);
        ui.rule(all.cut_top(1));
        let status = all.cut_bottom(28);
        ui.rule(all.cut_bottom(1));

        // The bar.
        let square = |r: &mut Rect| {
            let b = r.cut_left(theme::CONTROL);
            r.cut_left(4);
            b
        };
        let above = self.path.parent().is_some();
        if ui.icon_button("up", square(&mut bar), Icon::Up, above) {
            self.up();
        }
        if ui.icon_button("home", square(&mut bar), Icon::Home, true) {
            self.open("/".into());
        }
        if ui.icon_button("again", square(&mut bar), Icon::Refresh, true) {
            self.open(self.path.clone());
        }
        bar.cut_left(4);
        let find = bar.cut_right(200);
        bar.cut_right(8);
        let e = ui.field("address", bar, &mut self.address, "Путь");
        if e.done {
            self.open(self.address.text().into());
        }
        if ui.field("filter", find, &mut self.filter, "Фильтр").changed {
            self.sort();
        }

        // The left side.
        let mut left = all.cut_left(200);
        ui.rule(all.cut_left(1));
        left = left.inset(theme::MARGIN);
        ui.label(left.cut_top(24), Style::Bold, theme::QUIET, Align::Left, "Элементы");
        left.cut_top(8);
        let mut next = |h: i32| {
            let r = left.cut_top(h);
            left.cut_top(10);
            r
        };
        if ui.push_button("main", next(32), Some(Icon::Plus), "Добавить", Weight::Main, true) {
            self.done = (self.done + 0.1).min(1.0);
        }
        if ui.button("less", next(32), "Убавить") {
            self.done = (self.done - 0.1).max(0.0);
        }
        ui.push_button("off", next(32), None, "Недоступно", Weight::Plain, false);
        let some = self.list.count() > 0;
        if ui.push_button("delete", next(32), Some(Icon::Trash), "Удалить", Weight::Danger, some) {
            self.asking = Asking::Delete;
        }
        if ui.checkbox("hidden", next(24), "Скрытые файлы", &mut self.hidden) {
            self.sort();
        }
        ui.checkbox("wide", next(24), "Описание", &mut self.wide);
        let shown = ui.moving(ui.id("done"), self.done);
        ui.progress(next(16), shown);

        // The right side.
        if self.wide {
            let right = all.cut_right(260);
            ui.rule(all.cut_right(1));
            let mut r = right.inset(theme::MARGIN);
            ui.picture(r.x + (r.w - 200) / 2, r.y, &self.picture);
            r.cut_top(130);
            ui.label(r.cut_top(32), Style::Title, theme::STRONG, Align::Left, "О тулките");
            r.cut_top(6);
            let line = ui.line_height(Style::Body) + 3;
            let h = ui.wrap(Style::Body, ABOUT, r.w - 14).len() as i32 * line;
            ui.scrolled("about", r, &mut self.about, h, |ui, r| {
                ui.paragraph(Rect::new(r.x, r.y, r.w.min(260 - 2 * theme::MARGIN - 14), r.h), Style::Body, theme::TEXT, ABOUT);
            });
        }

        // The list.
        let columns = [Column::new("Имя", 0), Column::new("Размер", 100).right()];
        if ui.is_unfocused() {
            ui.set_focus(ui.id("list"));
        }
        let (files, seen) = (&self.all, &self.seen);
        let l = ui.list("list", all, &mut self.list, &columns, Some(self.sorted), seen.len(), |i, c| {
            let e = &files[seen[i]];
            match c {
                0 => Cell {
                    icon: Some(if e.dir { (Icon::Folder, theme::ACCENT) } else { (Icon::File, theme::QUIET) }),
                    text: e.name.clone(),
                    color: None,
                },
                _ if e.dir => "".into(),
                _ => size(e.size).into(),
            }
        });
        if seen.is_empty() {
            ui.label(all, Style::Body, theme::FAINT, Align::Middle, "Здесь ничего нет");
        }

        let mut line = status.inset(4);
        line.cut_left(8);
        line.cut_right(8);
        let count = format!("Всего {}, выбрано {}", self.seen.len(), self.list.count());
        ui.label(line, Style::Small, theme::QUIET, Align::Right, &count);
        ui.label(line, Style::Small, theme::QUIET, Align::Left, &self.note);

        if let Some(c) = l.sort {
            self.sorted = (c, self.sorted.0 == c && !self.sorted.1);
            self.sort();
        }
        if let Some(at) = l.menu {
            self.asking = Asking::Menu(at);
        }
        if let Some(i) = l.opened {
            self.enter(i);
        }
        if ui.shortcut(key::BACKSPACE, 0) {
            self.up();
        }
        if ui.shortcut(key::F2, 0) && self.list.count() == 1 {
            self.rename();
        }
        if ui.shortcut(key::DELETE, 0) && self.list.count() > 0 {
            self.asking = Asking::Delete;
        }
        if ui.shortcut(key::C, mods::CTRL) {
            self.copy(ui);
        }
        if ui.shortcut(key::Q, mods::CTRL) {
            ui.quit();
        }
        self.ask(ui);
    }
}
