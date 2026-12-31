//! The programs the start menu has, and those started from here.

use meecho_toolkit::Icon;
use std::io;
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::path::Path;
use std::process::{Child, Command, Stdio};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct App {
    pub name: &'static str,
    pub about: &'static str,
    /// Other words to find it by.
    words: &'static str,
    pub icon: Icon,
    pub path: &'static str,
    args: &'static [&'static str],
}

pub const TERMINAL: &str = "/usr/bin/term";
pub const FILES: &str = "/usr/bin/files";

/// All that there may be; the menu shows those that are installed.
const APPS: [App; 6] = [
    App {
        name: "Терминал",
        about: "Команды системы",
        words: "terminal term console консоль шелл",
        icon: Icon::Program,
        path: TERMINAL,
        args: &[],
    },
    App {
        name: "Файлы",
        about: "Папки, диски и архивы",
        words: "files explorer проводник папки",
        icon: Icon::Folder,
        path: FILES,
        args: &[],
    },
    App {
        name: "Редактор",
        about: "Текст и файлы настроек",
        words: "editor edit text notepad блокнот текст",
        icon: Icon::Edit,
        path: "/usr/bin/edit",
        args: &[],
    },
    App {
        name: "Удалённый рабочий стол",
        about: "Подключиться к компьютеру",
        words: "rdp remote desktop удаленный подключение",
        icon: Icon::Window,
        path: "/usr/bin/rdp",
        args: &[],
    },
    App {
        name: "Элементы окон",
        about: "Кнопки, списки, поля и меню",
        words: "uidemo toolkit widgets demo тулкит",
        icon: Icon::Menu,
        path: "/usr/bin/uidemo",
        args: &[],
    },
    App {
        name: "Пробные окна",
        about: "Проверка экрана и мыши",
        words: "windemo demo windows",
        icon: Icon::Picture,
        path: "/usr/bin/windemo",
        args: &["-n", "3"],
    },
];

pub fn all() -> Vec<App> {
    APPS.to_vec()
}

pub fn installed() -> Vec<App> {
    APPS.iter().filter(|a| Path::new(a.path).exists()).cloned().collect()
}

impl App {
    /// Whether somebody who types this may mean it.
    pub fn answers_to(&self, text: &str) -> bool {
        let text = text.trim().to_lowercase();
        let has = |s: &str| s.to_lowercase().split_whitespace().any(|w| w.starts_with(&text));
        text.is_empty() || self.name.to_lowercase().starts_with(&text) || has(self.name) || has(self.words)
    }
}

/// The sign for a window: what its program is known by, if it is.
pub fn sign_of(pid: i32) -> Icon {
    // "version type endpoint name ...", see minix/fs/procfs/pid.c.
    let info = std::fs::read_to_string(format!("/proc/{pid}/psinfo")).unwrap_or_default();
    let name = info.split(' ').nth(3).unwrap_or("");
    let known = APPS.iter().find(|a| a.path.rsplit('/').next() == Some(name));
    known.map_or(Icon::Window, |a| a.icon)
}

/// The programs that we have started and that are not over.
#[derive(Default)]
pub struct Children(Vec<(String, Child)>);

impl Children {
    pub fn start(&mut self, name: &str, path: &str, args: &[&str]) -> io::Result<()> {
        // In a group of its own: what is typed at our terminal is not for it.
        let child = Command::new(path)
            .args(args)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .process_group(0)
            .spawn()?;
        self.0.push((name.into(), child));
        Ok(())
    }

    pub fn start_app(&mut self, a: &App) -> io::Result<()> {
        self.start(a.name, a.path, a.args)
    }

    /// Those that have ended badly since: the name, and how.
    pub fn fallen(&mut self) -> Vec<(String, String)> {
        let mut out = Vec::new();
        self.0.retain_mut(|(name, child)| match child.try_wait() {
            Ok(None) => true,
            Ok(Some(s)) if s.success() => false,
            Ok(Some(s)) => {
                let how = match (s.signal(), s.code()) {
                    (Some(n), _) => format!("Процесс остановлен сигналом {n}{}", meaning(n)),
                    (_, code) => format!("Код ошибки {}", code.unwrap_or(-1)),
                };
                out.push((std::mem::take(name), how));
                false
            }
            Err(_) => false,
        });
        out
    }
}

fn meaning(signal: i32) -> &'static str {
    match signal {
        4 => ": негодная команда процессора",
        6 => ": программа остановила себя сама",
        8 => ": ошибка в вычислении",
        9 => "",
        11 => ": обращение к чужой памяти",
        _ => "",
    }
}
