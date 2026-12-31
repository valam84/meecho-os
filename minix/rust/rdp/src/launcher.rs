// SPDX-License-Identifier: BSD-2-Clause
use crate::profile::{self, Profile, SIZES};
use anyhow::{Context, Result, ensure};
use meecho_toolkit::{theme::*, *};
use std::{
    io::{Read, Write},
    os::fd::{AsFd, BorrowedFd},
    path::PathBuf,
    process::{Child, Command, Stdio},
};
use zeroize::{Zeroize, Zeroizing};

// A cached, vector-sized illustration. Only the small controls change while typing.
fn horizon() -> Picture {
    Picture::new(320, 152, false, |canvas| {
        canvas.shade(canvas.bounds(), |x, y, _| {
            let (a, b) = (x as f32, y as f32);
            let mix = |l, h, t: f32| Ui::between(l, h, t.clamp(0., 1.));
            let ridge = |p: f32| {
                (a * 0.026 + p).sin() * 12.
                    + (a * 0.059 + p).cos() * 4.
                    + (a * 0.012 + p).cos() * 19.
            };
            let sky = mix(0xff172658, 0xff697eec, b / 91.);
            let sky = mix(
                sky,
                0xffff997f,
                ((b - 40.) / 70.) * (1. - (a - 252.).abs() / 210.),
            );
            let d = (a - 267.).hypot(b - 62.);
            let mut color = mix(sky, 0xffffcd97, 0.5 - d / 110.);
            color = mix(color, 0xffffecd1, 24. - d);
            if y < 53 && (x * 117 + y * 887 + x * y * 37) % 307 == 2 {
                color = 0xffd7ebff;
            }
            for (h, p, c) in [
                (89., 0.2, 0xff5856b4),
                (102., 2.2, 0xff303884),
                (124., 1.4, 0xff162455),
                (144., 4., 0xff111c38),
            ] {
                color = mix(color, c, b - h + ridge(p));
            }
            solid(color)
        });
    })
}

pub struct Launcher {
    path: Option<PathBuf>,
    profiles: Vec<Profile>,
    selected: Option<usize>,
    scroll: Scroll,
    name: Field,
    address: Field,
    user: Field,
    password: Zeroizing<String>,
    size: usize,
    login: bool,
    notice: String,
    deleting: bool,
    host_page: bool,
    bind: Field,
    worker: Option<Child>,
    stage: u8,
    picture: Picture,
}

impl Launcher {
    pub fn new() -> Self {
        let path = std::env::var_os("HOME")
            .map(PathBuf::from)
            .filter(|p| p.is_absolute())
            .map(|p| p.join(".meecho-rdp"));
        let saved = path.as_deref().context("HOME").and_then(profile::load);
        let mut app = Self {
            path: if saved.is_ok() { path } else { None },
            profiles: saved.unwrap_or_default(),
            selected: None,
            scroll: Scroll::default(),
            name: Field::default(),
            address: Field::default(),
            user: Field::default(),
            password: Zeroizing::new(String::with_capacity(512)),
            size: 0,
            login: false,
            notice: String::new(),
            deleting: false,
            host_page: false,
            bind: Field::new("127.0.0.1:3389"),
            worker: None,
            stage: 0,
            picture: horizon(),
        };
        app.select((!app.profiles.is_empty()).then_some(0));
        app
    }
    fn select(&mut self, i: Option<usize>) {
        let p = i.map(|n| self.profiles[n].clone()).unwrap_or_default();
        self.name.set(&p.name);
        self.address.set(&p.address);
        self.user.set(&p.user);
        self.login = p.login_screen;
        self.size = p.size;
        self.selected = i;
        self.password.zeroize();
        self.notice.clear();
        self.deleting = false;
    }
    fn profile(&self) -> Result<Profile> {
        let address = self.address.text().trim().to_owned();
        let name = self.name.text().trim();
        let p = Profile {
            name: if name.is_empty() {
                address.clone()
            } else {
                name.into()
            },
            address,
            user: self.user.text().trim().into(),
            size: self.size,
            login_screen: self.login,
        };
        p.validate()?;
        Ok(p)
    }
    fn store(&mut self, remove: bool) -> Result<()> {
        let path = self.path.as_ref().context("Файл профилей недоступен")?;
        let mut list = self.profiles.clone();
        let i = self.selected.unwrap_or(list.len());
        if remove {
            list.remove(i);
        } else if i == list.len() {
            list.push(self.profile()?);
        } else {
            list[i] = self.profile()?;
        }
        profile::save(path, &list).context("Не удалось записать профили")?;
        self.profiles = list;
        self.select((!remove).then_some(i));
        self.notice = if remove {
            "Компьютер удалён"
        } else {
            "Сохранено без пароля"
        }
        .into();
        Ok(())
    }
    fn connect(&mut self) -> Result<()> {
        let p = self.profile()?;
        ensure!(
            p.login_screen || !(p.user.is_empty() || self.password.is_empty()),
            "Введите имя пользователя и пароль"
        );
        let mut child = Self::process().arg("--session").spawn()?;
        let mut pipe = child.stdin.take().unwrap();
        let sent =
            writeln!(pipe, "{}", p.encode()).and_then(|_| pipe.write_all(self.password.as_bytes()));
        drop(pipe);
        self.password.zeroize();
        self.worker = Some(child);
        self.stage = b'D';
        self.notice.clear();
        if sent.is_err() {
            self.stop();
            anyhow::bail!("Не удалось запустить сеанс");
        }
        Ok(())
    }
    fn process() -> Command {
        let exe = std::env::current_exe()
            .ok()
            .filter(|p| p.is_file())
            .unwrap_or_else(|| "/usr/bin/rdp".into());
        let mut cmd = Command::new(exe);
        cmd.stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null());
        cmd
    }

    fn host(&mut self) -> Result<()> {
        ensure!(
            meecho_sys::socket::effective_uid() != 0,
            "Нужен отдельный пользователь без прав root"
        );
        let addr = self
            .bind
            .text()
            .trim()
            .parse::<std::net::SocketAddr>()
            .context("Укажите IP и порт")?;
        ensure!(
            !addr.ip().is_unspecified() && addr.port() != 0,
            "Укажите конкретный IP и порт"
        );
        let dir = std::env::var_os("HOME")
            .map(PathBuf::from)
            .filter(|p| p.is_absolute())
            .context("Проверьте HOME")?
            .join(".meecho-rdp-host");
        let mut cmd = Self::process();
        cmd.arg("--host").arg(addr.to_string());
        for file in ["cert.pem", "key.pem", "account"] {
            let path = dir.join(file);
            ensure!(path.is_file(), "Нет файла {file} в ~/.meecho-rdp-host");
            cmd.arg(path);
        }
        self.worker = Some(cmd.spawn()?);
        self.stage = b'H';
        self.notice.clear();
        Ok(())
    }
    fn access(&mut self, ui: &mut Ui, x: i32, y: i32, w: i32) {
        let rect = |a, h| Rect::new(x, y + a, w, h);
        let active = self.worker.is_some();
        ui.label(
            rect(0, 32),
            Style::Title,
            STRONG,
            Align::Left,
            "Удалённый доступ",
        );
        ui.label(
            rect(53, 22),
            Style::Small,
            TEXT,
            Align::Left,
            "Принимать подключения на этом адресе",
        );
        if active {
            ui.label(
                rect(79, 34),
                Style::Code,
                TEXT,
                Align::Left,
                self.bind.text(),
            );
        } else {
            ui.field("bind", rect(79, 34), &mut self.bind, "IP:порт");
        }
        ui.round(rect(132, 151), 10, PANEL);
        for (i, text) in [
            "Отдельный рабочий стол  ·  1280 × 720  ·  NLA",
            "У удалённого пользователя будут ваши права.",
            "Закрытие программы завершит сеанс.",
            "Файлы в ~/.meecho-rdp-host",
            "cert.pem, key.pem и account",
        ]
        .iter()
        .enumerate()
        {
            ui.label(
                Rect::new(x + 18, y + 144 + i as i32 * 26, w - 36, 24),
                if i == 0 { Style::Bold } else { Style::Body },
                if i == 0 { STRONG } else { TEXT },
                Align::Left,
                text,
            );
        }
        let state = match self.stage {
            b'H' | b'B' => "Запуск…",
            b'L' => "Включён  ·  Ожидание подключения",
            b'C' => "Удалённый сеанс открыт",
            b'P' => "Сеанс сохранён · Ожидание повторного входа",
            b'F' => "Соединение отклонено или прервано",
            _ if self.notice.is_empty() => "Доступ выключен",
            _ => &self.notice,
        };
        ui.label(
            rect(301, 28),
            Style::Body,
            if active { GOOD } else { TEXT },
            Align::Left,
            state,
        );
        if active {
            if ui.push_button(
                "off",
                rect(348, 36),
                Some(Icon::Power),
                "Выключить доступ",
                Weight::Danger,
                true,
            ) {
                self.stop();
            }
        } else {
            if ui.button("back", Rect::new(x, y + 348, w / 3, 36), "Назад") {
                self.host_page = false;
                self.notice.clear();
            }
            if ui.push_button(
                "on",
                Rect::new(x + w / 3 + 10, y + 348, 2 * w / 3 - 10, 36),
                Some(Icon::Power),
                "Включить доступ",
                Weight::Main,
                true,
            ) && let Err(e) = self.host()
            {
                self.notice = e.to_string();
            }
        }
    }
    fn stop(&mut self) {
        if let Some(mut child) = self.worker.take() {
            if self.host_page {
                drop(child.stdin.take());
                // Allow the virtual display to tear down its shell and socket.
                for _ in 0..20 {
                    if let Ok(Some(_)) = child.try_wait() {
                        self.stage = 0;
                        return;
                    }
                    std::thread::sleep(std::time::Duration::from_millis(10));
                }
            }
            let _ = child.kill();
            let _ = child.wait();
        }
        self.stage = 0;
    }
    fn secret(&mut self, ui: &mut Ui, r: Rect) {
        let id = ui.id("secret");
        if ui.touch(id, r).pressed.is_some() {
            ui.set_focus(id);
        }
        let focused = ui.takes_focus(id);
        if focused
            && let Some(k) = ui.key(|k| !matches!(k.key, key::TAB | key::ENTER | key::ESCAPE))
        {
            if k.key == key::BACKSPACE {
                self.password.pop();
            } else if let Some(c) = k.char.filter(|c| !c.is_control() && !k.ctrl())
                && self.password.len() + c.len_utf8() <= 512
            {
                self.password.push(c);
            }
        }
        ui.round(r, 6, SUNKEN);
        ui.ring(r, 6, if focused { solid(ACCENT) } else { LINE });
        let mut dots = "•".repeat(self.password.chars().count().min((r.w / 10 - 2) as usize));
        if focused {
            dots.push('|');
        }
        ui.label(
            r.inset(6),
            Style::Body,
            if dots.is_empty() { QUIET } else { TEXT },
            Align::Left,
            if dots.is_empty() {
                "Только на этот сеанс"
            } else {
                &dots
            },
        );
    }
    fn sidebar(&mut self, ui: &mut Ui, h: i32) {
        ui.fill(Rect::new(0, 0, 320, h), SUNKEN);
        ui.picture(0, 0, &self.picture);
        ui.round(Rect::new(22, 21, 42, 42), 12, 0xff4769dd);
        ui.icon(Rect::new(22, 21, 42, 42), 25, Icon::Window, 0xffffff);
        ui.label(
            Rect::new(74, 18, 235, 28),
            Style::Title,
            STRONG,
            Align::Left,
            "MEECHO",
        );
        ui.label(
            Rect::new(74, 43, 220, 18),
            Style::Small,
            0xeaffff,
            Align::Left,
            "Удалённый рабочий стол",
        );
        ui.label(
            Rect::new(22, 162, 215, 34),
            Style::Bold,
            TEXT,
            Align::Left,
            "Мои компьютеры",
        );
        if ui.icon_button("add", Rect::new(262, 162, 36, 32), Icon::Plus, true)
            || ui.shortcut(key::N, mods::CTRL)
        {
            if self.host_page && self.worker.is_some() {
                return;
            }
            self.host_page = false;
            self.select(None);
            ui.set_focus(ui.id("address"));
        }
        if self.profiles.is_empty() {
            ui.icon(Rect::new(126, 232, 68, 56), 38, Icon::Window, FAINT);
            ui.label(
                Rect::new(8, 289, 304, 28),
                Style::Body,
                TEXT,
                Align::Middle,
                "Список пока пуст",
            );
            ui.label(
                Rect::new(8, 316, 304, 24),
                Style::Small,
                QUIET,
                Align::Middle,
                "Сохраните компьютер для быстрого входа",
            );
        }
        let mut select = None;
        ui.scrolled(
            "pcs",
            Rect::new(12, 204, 296, h - 270),
            &mut self.scroll,
            self.profiles.len() as i32 * 65,
            |ui, list| {
                for (i, p) in self.profiles.iter().enumerate() {
                    let r = Rect::new(list.x, list.y + i as i32 * 65, list.w, 60);
                    let t = ui.touch(ui.id(("pc", i)), r);
                    if t.clicked {
                        select = Some(i);
                    }
                    let chosen = Some(i) == self.selected;
                    if chosen || t.hot {
                        ui.round(r, 9, if chosen { 0xff263c62 } else { PANEL });
                    }
                    ui.icon(
                        Rect::new(r.x + 9, r.y + 9, 42, 42),
                        24,
                        if p.login_screen {
                            Icon::Program
                        } else {
                            Icon::Window
                        },
                        [0x81bbff, 0x79ddcd, 0xc6a5ff][i % 3],
                    );
                    ui.label(
                        Rect::new(r.x + 58, r.y + 6, r.w - 80, 24),
                        Style::Bold,
                        STRONG,
                        Align::Left,
                        &p.name,
                    );
                    ui.label(
                        Rect::new(r.x + 58, r.y + 30, r.w - 80, 21),
                        Style::Small,
                        if chosen { 0xaecbff } else { QUIET },
                        Align::Left,
                        &p.address,
                    );
                }
            },
        );
        if ui.push_button(
            "access",
            Rect::new(14, h - 52, 292, 36),
            Some(Icon::Link),
            "Удалённый доступ",
            if self.host_page {
                Weight::Plain
            } else {
                Weight::Flat
            },
            self.worker.is_none(),
        ) {
            self.host_page = true;
            self.password.zeroize();
            self.notice.clear();
            self.deleting = false;
        }
        if let Some(i) = select
            && !(self.host_page && self.worker.is_some())
        {
            self.host_page = false;
            self.select(Some(i));
        }
    }
}
impl Drop for Launcher {
    fn drop(&mut self) {
        self.stop();
    }
}
impl App for Launcher {
    fn title(&self) -> String {
        "Удалённый рабочий стол".into()
    }
    fn min_size(&self) -> (i32, i32) {
        (778, 446)
    }
    fn watch(&self) -> Vec<BorrowedFd<'_>> {
        self.worker
            .as_ref()
            .and_then(|c| c.stdout.as_ref())
            .map(|out| vec![out.as_fd()])
            .unwrap_or_default()
    }
    fn ready(&mut self, _: usize) {
        let Some(child) = &mut self.worker else {
            return;
        };
        let mut b = [0; 64];
        match child.stdout.as_mut().unwrap().read(&mut b) {
            Ok(n) if n > 0 => {
                self.stage = b[n - 1];
                return;
            }
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => return,
            _ => {}
        }
        let _ = child.wait();
        self.worker = None;
        self.notice = match self.stage {
            b'H' => "Проверьте сертификат, ключ и файл account",
            b'B' => "Адрес недоступен или порт занят",
            b'L' | b'C' | b'P' | b'F' => "Сервер остановлен",
            b'D' => "Проверьте адрес, порт и доступность сети",
            b'N' => "Сервер не поддерживает выбранный режим входа",
            b'T' => "Ошибка TLS. Проверьте сертификат, имя и дату",
            b'A' => "Сервер отказал во входе или создании сеанса",
            b'V' => "Не удалось открыть окно",
            b'X' => "Сеанс завершён",
            _ => "Соединение прервано",
        }
        .into();
        self.stage = 0;
    }
    fn ui(&mut self, ui: &mut Ui) {
        let area = ui.area();
        let h = area.h;
        ui.set_ground(BACK);
        self.sidebar(ui, h);
        let w = (area.w - 380).clamp(370, 620);
        let x = 320 + (area.w - 320 - w) / 2;
        let y = (h - 470).max(20) / 2;
        if self.host_page {
            self.access(ui, x, y, w);
            return;
        }
        let rect = |a, b| Rect::new(x, y + a, w, b);
        let gap = ((h - 426) / 4).clamp(0, 18);
        ui.label(
            rect(0, 32),
            Style::Title,
            STRONG,
            Align::Left,
            if self.selected.is_some() {
                "Подключение"
            } else {
                "Новый компьютер"
            },
        );
        if self.selected.is_some()
            && ui.icon_button(
                "delete",
                Rect::new(x + w - 36, y, 36, 32),
                Icon::Trash,
                true,
            )
        {
            self.deleting = !self.deleting;
        }
        let mut submit = false;
        for (idx, label, id, field, hint) in [
            (
                0,
                "Адрес компьютера",
                "address",
                &mut self.address,
                "Имя или IP, порт по умолчанию 3389",
            ),
            (1, "Название", "name", &mut self.name, "Как в адресе"),
        ] {
            let a = 42 + gap + idx * (64 + gap / 2);
            ui.label(rect(a, 22), Style::Small, TEXT, Align::Left, label);
            let action = ui.field(id, rect(a + 24, 34), field, hint);
            if action.changed {
                self.notice.clear();
                self.deleting = false;
                if idx == 0 {
                    self.password.zeroize();
                }
            }
            submit |= action.done;
        }
        let a = 172 + 2 * gap;
        let mut choose = |name: &str, at: i32, labels: &[&str], sel: &mut usize| {
            let n = labels.len() as i32;
            ui.round(rect(at, 34), 7, SUNKEN);
            for (i, s) in labels.iter().enumerate() {
                let r = Rect::new(x + i as i32 * w / n, y + at, w / n, 34).inset(2);
                let t = ui.touch(ui.id((name, i)), r);
                if t.clicked {
                    *sel = i;
                }
                if i == *sel || t.hot {
                    ui.round(r, 6, if i == *sel { 0xff354969 } else { PANEL });
                }
                ui.label(
                    r,
                    Style::Body,
                    if i == *sel { STRONG } else { TEXT },
                    Align::Middle,
                    s,
                );
            }
        };
        let mut mode = self.login as usize;
        choose(
            "mode",
            a,
            &["Учётная запись · NLA", "Вход на сервере · TLS"],
            &mut mode,
        );
        choose(
            "size",
            a + 132,
            &SIZES
                .map(|(w, h)| format!("{w} × {h}"))
                .each_ref()
                .map(String::as_str),
            &mut self.size,
        );
        if mode != self.login as usize {
            self.login = mode != 0;
            self.password.zeroize();
            self.notice.clear();
        }
        if self.login {
            ui.label(
                rect(a + 49, 34),
                Style::Body,
                TEXT,
                Align::Left,
                "Введите пароль на экране входа удалённого ПК.",
            );
        } else {
            for (offset, title) in [(0, "Пользователь"), (w / 2 + 6, "Пароль")] {
                ui.label(
                    Rect::new(x + offset, y + a + 41, w / 2 - 6, 22),
                    Style::Small,
                    TEXT,
                    Align::Left,
                    title,
                );
            }
            submit |= ui
                .field(
                    "user",
                    Rect::new(x, y + a + 64, w / 2 - 6, 34),
                    &mut self.user,
                    "Домен\\имя",
                )
                .done;
            self.secret(ui, Rect::new(x + w / 2 + 6, y + a + 64, w / 2 - 6, 34));
        }
        ui.label(
            rect(a + 106, 22),
            Style::Small,
            TEXT,
            Align::Left,
            "Разрешение сеанса",
        );
        let pos = a + 205 + gap / 2;
        let left = Rect::new(x, y + pos, w / 2 - 6, 36);
        let right = Rect::new(x + w / 2 + 6, y + pos, w / 2 - 6, 36);
        let status = match self.stage {
            b'D' => "Подключение…",
            b'N' => "Согласование RDP…",
            b'T' => "Проверка сертификата…",
            b'A' => "Вход…",
            b'V' => "Открытие окна…",
            b'R' => "Сеанс открыт в отдельном окне",
            b'X' => "Завершение…",
            _ => &self.notice,
        };
        ui.label(
            rect(pos - 33, 30),
            Style::Small,
            if self.deleting { WARN } else { ACCENT },
            Align::Left,
            if self.deleting {
                "Удалить этот компьютер из списка?"
            } else {
                status
            },
        );
        let mut result = Ok(());
        if self.deleting {
            if ui.button("back", left, "Отмена") || ui.shortcut(key::ESCAPE, 0) {
                self.deleting = false;
            }
            if ui.push_button("yes", right, None, "Удалить", Weight::Danger, true) {
                result = self.store(true);
                self.deleting = false;
            }
        } else {
            if ui.button("save", left, "Сохранить") || ui.shortcut(key::S, mods::CTRL) {
                result = self.store(false);
            }
            if self.worker.is_some() {
                if ui.button(
                    "stop",
                    right,
                    if self.stage == b'R' {
                        "Отключиться"
                    } else {
                        "Отмена"
                    },
                ) {
                    self.stop();
                }
            } else if ui.push_button(
                "connect",
                right,
                Some(Icon::Forward),
                "Подключиться",
                Weight::Main,
                true,
            ) || submit
                || ui.shortcut(key::ENTER, 0)
            {
                result = self.connect();
            }
        }
        if let Err(e) = result {
            self.notice = e.to_string();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn render() {
        let mut app = Launcher::new();
        app.path = None;
        app.profiles = ["Студия", "Разработка", "Лаборатория"]
            .into_iter()
            .zip(["studio", "dev", "lab"])
            .map(|(name, host)| Profile {
                name: name.into(),
                address: format!("{host}.example"),
                user: "alex".into(),
                size: 1,
                login_screen: host == "dev",
            })
            .collect();
        app.select(Some(0));
        for page in ["desktop", "server"] {
            app.host_page = page == "server";
            for scale in ["100", "125", "150", "200"] {
                let s = Scale::parse(scale);
                let (w, h) = (s.px(920), s.px(566).min(960));
                let mut ui = Ui::at_scale(s);
                for now in [1, 2500000, 5200000] {
                    ui.pass(
                        Input {
                            now,
                            focused: true,
                            ..Default::default()
                        },
                        (w, h),
                        |ui| app.ui(ui),
                    );
                }
                let mut px = vec![0; (w * h) as usize];
                ui.compare(&mut Damage::default());
                ui.paint(
                    &mut Canvas::new(&mut px, w, h, w as usize).unwrap(),
                    Rect::new(0, 0, w, h),
                );
                assert!(px.iter().all(|p| *p != 0));
                if let Ok(path) = std::env::var("RDP_SHOTS") {
                    let mut file = std::io::BufWriter::new(
                        std::fs::File::create(format!("{path}/{page}-{scale}.ppm")).unwrap(),
                    );
                    writeln!(file, "P6 {w} {h} 255").unwrap();
                    for p in px {
                        file.write_all(&p.to_be_bytes()[1..]).unwrap();
                    }
                }
            }
        }
    }
}
