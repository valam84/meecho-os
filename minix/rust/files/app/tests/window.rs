//! What a click and a key do to files.  One test, for there is one HOME.

mod stage;

use files::place::Place;
use files::window::Files;
use meecho_toolkit::{key, mods};
use stage::Stage;
use std::path::{Path, PathBuf};

struct Desk {
    dir: PathBuf,
    s: Stage,
}

impl Desk {
    fn get(&self, name: &str) -> String {
        std::fs::read_to_string(self.dir.join(name)).unwrap_or_else(|e| format!("<{}>", e.kind()))
    }

    fn has(&self, name: &str) -> bool {
        self.dir.join(name).symlink_metadata().is_ok()
    }

    /// Clicks on what has this name.
    fn pick(&mut self, name: &str, clicks: u32) {
        let names = self.s.app.names();
        let n = names.iter().position(|n| n == name).unwrap_or_else(|| panic!("no {name} in {names:?}"));
        self.s.click(400, Stage::line(n), 1, 1);
        if clicks == 2 {
            self.s.click(400, Stage::line(n), 1, 2);
        }
    }

    fn go(&mut self, path: &str) {
        self.s.key(key::L, mods::CTRL);
        let path = if path.starts_with("trash") { path.into() } else { self.dir.join(path).display().to_string() };
        self.s.text(&path);
        self.s.key(key::ENTER, 0);
    }

    fn put(&self, name: &str, what: &str) {
        let p = self.dir.join(name);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, what).unwrap();
    }

    fn at(&self) -> String {
        self.s.app.where_now()
    }
}

#[test]
fn a_day_with_files() {
    files::text::speak(false);
    files::helper::set_program(Path::new(env!("CARGO_BIN_EXE_files")));
    let dir = std::env::temp_dir().join(format!("files-window-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("home")).unwrap();
    unsafe {
        std::env::set_var("HOME", dir.join("home"));
        std::env::remove_var("XDG_DATA_HOME");
        std::env::set_var("RARCHIVE_NO_THREADS", "1");
    }
    let mut d = Desk { s: Stage::new(Files::new(Place::Folder(dir.clone()))), dir };
    d.put("a/one.txt", "1");
    d.put("a/two.txt", "2");
    d.put("b/one.txt", "other");
    d.s.key(key::F5, 0);
    assert_eq!(d.s.app.names(), ["a", "b", "home"]);

    // In, back out with the folder one was in selected, and there again.
    d.pick("a", 2);
    assert_eq!(d.s.app.names(), ["one.txt", "two.txt"]);
    d.s.key(key::BACKSPACE, 0);
    assert_eq!(d.s.app.selected(), ["a"]);
    d.s.key(key::LEFT, mods::ALT);
    assert!(d.at().ends_with("/a"), "{}", d.at());

    // Two copied where one has its like: the question, and both are kept.
    d.s.key(key::A, mods::CTRL);
    d.s.key(key::C, mods::CTRL);
    d.go("b");
    d.s.key(key::V, mods::CTRL);
    assert!(d.s.app.is_asking(), "no question about one.txt: {} {:?} {}", d.at(), d.s.app.names(), d.get("b/one.txt"));
    d.s.key(key::ENTER, 0);
    assert_eq!((d.get("b/one.txt"), d.get("b/one (2).txt"), d.get("b/two.txt")), ("other".into(), "1".into(), "2".into()));
    assert_eq!(d.s.app.selected(), ["one (2).txt", "two.txt"]);

    // A copy beside itself is not asked about.
    d.pick("two.txt", 1);
    d.s.key(key::C, mods::CTRL);
    d.s.key(key::V, mods::CTRL);
    assert_eq!(d.get("b/two (2).txt"), "2");

    // Cut, and here it is.
    d.pick("two (2).txt", 1);
    d.s.key(key::X, mods::CTRL);
    d.go("a");
    d.s.key(key::V, mods::CTRL);
    assert!(d.has("a/two (2).txt") && !d.has("b/two (2).txt"));

    // Another name, in the list; the ending stays.
    d.pick("two (2).txt", 1);
    d.s.key(key::F2, 0);
    d.s.text("второй");
    d.s.key(key::ENTER, 0);
    assert_eq!(d.get("a/второй.txt"), "2");
    assert_eq!(d.s.app.selected(), ["второй.txt"]);
    // A name that is taken is not given.
    d.s.key(key::F2, 0);
    d.s.text("one");
    d.s.key(key::ENTER, 0);
    assert_eq!((d.get("a/one.txt"), d.get("a/второй.txt")), ("1".into(), "2".into()));
    d.s.key(key::ENTER, 0);
    // Escape leaves it.
    d.s.key(key::F2, 0);
    d.s.text("x");
    d.s.key(key::ESCAPE, 0);
    assert!(d.has("a/второй.txt"));

    // A folder.
    d.s.key(key::N, mods::CTRL | mods::SHIFT);
    d.s.text("новая");
    d.s.key(key::ENTER, 0);
    assert!(d.has("a/новая"));

    // Into the trash and out.
    d.pick("второй.txt", 1);
    d.s.key(key::DELETE, 0);
    assert!(!d.has("a/второй.txt"));
    d.go("trash:");
    assert_eq!(d.s.app.names(), ["второй.txt"]);
    d.s.click(400, Stage::line(0), 2, 1);
    d.s.key(key::DOWN, 0);
    d.s.key(key::ENTER, 0);
    assert_eq!(d.get("a/второй.txt"), "2");

    // For good: only after a yes.
    d.go("a");
    d.pick("новая", 1);
    d.s.key(key::DELETE, mods::SHIFT);
    d.s.key(key::ENTER, 0);
    assert!(d.has("a/новая"), "Enter alone deletes");
    d.s.key(key::DELETE, mods::SHIFT);
    d.s.key(key::TAB, 0);
    d.s.key(key::ENTER, 0);
    assert!(!d.has("a/новая"));

    // An archive of the folder, by its menu.
    d.go("");
    d.pick("a", 1);
    d.s.app.ask_to_pack();
    d.s.rest();
    d.s.text("архив");
    d.s.key(key::ENTER, 0);
    assert!(d.has("архив.zip"), "{:?}", d.s.app.names());
    assert_eq!(d.s.app.selected(), ["архив.zip"]);
    d.pick("архив.zip", 2);
    assert!(d.at().ends_with("архив.zip"), "{}", d.at());
    d.pick("a", 2);
    assert_eq!(d.s.app.names(), ["one.txt", "two.txt", "второй.txt"]);
    // Out of it by copying, and into it.
    d.pick("second.txt".replace("second", "второй").as_str(), 1);
    d.s.key(key::C, mods::CTRL);
    d.go("b");
    d.s.key(key::V, mods::CTRL);
    assert_eq!(d.get("b/второй.txt"), "2");
    d.pick("one (2).txt", 1);
    d.s.key(key::C, mods::CTRL);
    d.go("архив.zip/a");
    d.s.key(key::V, mods::CTRL);
    assert!(d.s.app.names().contains(&"one (2).txt".to_string()), "{:?}", d.s.app.names());
    // A member's name and its end.
    d.pick("one (2).txt", 1);
    d.s.key(key::F2, 0);
    d.s.text("член");
    d.s.key(key::ENTER, 0);
    assert_eq!(d.s.app.selected(), ["член.txt"]);
    d.s.key(key::DELETE, 0);
    d.s.key(key::TAB, 0);
    d.s.key(key::ENTER, 0);
    assert_eq!(d.s.app.names(), ["one.txt", "two.txt", "второй.txt"]);
    d.s.key(key::BACKSPACE, 0);
    d.s.key(key::BACKSPACE, 0);
    assert_eq!(d.s.app.selected(), ["архив.zip"]);

    // The filter.
    d.go("a");
    d.s.key(key::F, mods::CTRL);
    d.s.text("ОДИН");
    assert!(d.s.app.names().is_empty());
    d.s.key(key::ESCAPE, 0);
    d.s.key(key::F, mods::CTRL);
    d.s.text("ВТОР");
    assert_eq!(d.s.app.names(), ["второй.txt"]);

    // What others do to the folder is seen.
    d.s.key(key::ESCAPE, 0);
    d.put("a/новое", "");
    d.s.rest();
    assert!(d.s.app.names().contains(&"новое".to_string()));
    // And when it goes, one stands in what is left.
    std::fs::remove_dir_all(d.dir.join("a")).unwrap();
    d.s.rest();
    assert_eq!(d.at(), d.dir.display().to_string());

    // A locked archive wants its password.
    std::fs::copy(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../../port/test/files/secret.zip"), d.dir.join("s.zip")).unwrap();
    d.s.key(key::F5, 0);
    d.pick("s.zip", 1);
    d.s.app.ask_to_unpack();
    d.s.rest();
    assert!(d.s.app.is_asking());
    d.s.text("не тот");
    d.s.key(key::ENTER, 0);
    assert!(d.s.app.is_asking() && !d.has("имя.txt"));
    d.s.text("abc");
    d.s.key(key::ENTER, 0);
    assert_eq!(d.get("имя.txt"), "тайна\n");

    let _ = std::fs::remove_dir_all(&d.dir);
}
