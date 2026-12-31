//! The program as it is run, commands and helper, as in a system without
//! threads.  `port/test/x86_64/qemu-files.py` asks the same of MEECHO.

use files::helper::{Helper, News};
use files::job::{Clash, End, Job, Taken, Trouble, What};
use std::path::{Path, PathBuf};
use std::process::Command;

struct Dir(PathBuf);

impl Dir {
    fn new(name: &str) -> Dir {
        let d = std::env::temp_dir().join(format!("files-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("home")).unwrap();
        Dir(d)
    }

    fn put(&self, name: &str, what: impl AsRef<[u8]>) -> PathBuf {
        let p = self.0.join(name);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(&p, what).unwrap();
        p
    }

    fn get(&self, name: &str) -> String {
        std::fs::read_to_string(self.0.join(name)).unwrap_or_else(|e| format!("<{e}>"))
    }

    fn has(&self, name: &str) -> bool {
        self.0.join(name).symlink_metadata().is_ok()
    }

    /// Runs a command: whether it was content, and all it said.
    fn run(&self, line: &str) -> (bool, String) {
        let out = Command::new(env!("CARGO_BIN_EXE_files"))
            .args(line.split(' '))
            .current_dir(&self.0)
            .env("HOME", self.0.join("home"))
            .env_remove("XDG_DATA_HOME")
            .env("LANG", "en_US.UTF-8")
            .env_remove("LC_ALL")
            .env("RARCHIVE_NO_THREADS", "1")
            .stdin(std::process::Stdio::null())
            .output()
            .unwrap();
        (out.status.success(), String::from_utf8_lossy(&[out.stdout, out.stderr].concat()).into_owned())
    }

    fn ok(&self, line: &str) -> String {
        let (ok, said) = self.run(line);
        assert!(ok, "{line}: {said}");
        said
    }

    fn no(&self, line: &str, why: &str) {
        let (ok, said) = self.run(line);
        assert!(!ok && said.contains(why), "{line}: {said}");
    }
}

impl Drop for Dir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn copying_moving_and_names_that_are_taken() {
    let d = Dir::new("copy");
    d.put("a/имя.txt", "new");
    d.put("a/deep/er", "x");
    d.put("b/имя.txt", "old");
    d.no("cp a/имя.txt b", "is there already");
    assert_eq!(d.get("b/имя.txt"), "old");
    d.ok("cp -n a/имя.txt b");
    assert_eq!(d.get("b/имя.txt"), "old");
    d.ok("cp -k a/имя.txt b");
    assert_eq!((d.get("b/имя.txt"), d.get("b/имя (2).txt")), ("old".into(), "new".into()));
    d.ok("mv -o a/имя.txt b");
    assert_eq!(d.get("b/имя.txt"), "new");
    assert!(!d.has("a/имя.txt"));
    d.ok("cp a b");
    assert_eq!(d.get("b/a/deep/er"), "x");
    d.no("cp nothing b", "not there");
    d.no("mv b b/a", "");
    assert!(d.has("b/имя.txt"), "a folder moved into itself is gone");
}

#[test]
fn names_folders_and_going_for_good() {
    let d = Dir::new("names");
    d.put("a", "1");
    d.put("b", "2");
    d.no("rename a b", "taken");
    d.no("rename a x/y", "");
    d.ok("rename a в");
    assert_eq!((d.get("в"), d.get("b")), ("1".into(), "2".into()));
    d.ok("mkdir new");
    d.no("mkdir new", "taken");
    std::os::unix::fs::symlink(d.0.join("new"), d.0.join("link")).unwrap();
    d.put("new/keep", "k");
    d.ok("delete link");
    assert!(d.has("new/keep"), "deleting a link went through it");
    d.ok("delete new b");
    assert!(!d.has("new") && !d.has("b"));
}

#[test]
fn the_trash_gives_back() {
    let d = Dir::new("trash");
    d.put("доклад.txt", "1");
    d.put("dir/x", "2");
    d.ok("trash доклад.txt dir");
    assert!(!d.has("доклад.txt") && !d.has("dir"));
    let l = d.ok("trash-list");
    assert!(l.contains("доклад.txt") && l.contains("2 items"), "{l}");
    d.ok("restore dir");
    assert_eq!(d.get("dir/x"), "2");
    d.put("доклад.txt", "other");
    d.no("restore доклад.txt", "taken");
    assert_eq!(d.get("доклад.txt"), "other");
    d.ok("trash-empty");
    assert!(d.ok("trash-list").contains("0 items"));
}

#[test]
fn listing_sorts_and_filters() {
    let d = Dir::new("ls");
    for (n, s) in [("b.txt", 10), ("a.txt", 3000), (".h", 1)] {
        d.put(n, vec![b'x'; s]);
    }
    let order = |line: &str| {
        let l = d.ok(line);
        l.lines().filter_map(|l| l.split_whitespace().last().filter(|w| w.contains('.') || w.ends_with('/')).map(String::from)).collect::<Vec<_>>()
    };
    assert_eq!(order("ls"), ["home/", "a.txt", "b.txt"]);
    assert_eq!(order("ls -s size -r"), ["home/", "a.txt", "b.txt"]);
    assert_eq!(order("ls -s size"), ["home/", "b.txt", "a.txt"]);
    assert_eq!(order("ls -a -f h"), ["home/", ".h"]);
    d.no("ls none", "not there");
    d.no("ls -z", "files ls");
}

#[test]
fn archives_of_every_kind_are_folders() {
    for ext in ["zip", "7z", "tar", "tar.gz", "tar.zst"] {
        let d = Dir::new(ext);
        d.put("src/имя.txt", "текст");
        d.put("src/sub/big", vec![b'z'; 300_000]);
        let a = format!("a.{ext}");
        d.ok(&format!("pack {a} src"));
        d.no(&format!("pack {a} src"), "already");
        let l = d.ok(&format!("ls {a}/src"));
        assert!(l.contains("имя.txt") && l.contains("sub/"), "{ext}: {l}");
        assert_eq!(d.ok(&format!("view {a}/src/имя.txt")).trim(), "текст");
        d.ok("mkdir out");
        d.ok(&format!("unpack {a} out"));
        assert_eq!((d.get("out/src/имя.txt"), d.get("out/src/sub/big").len()), ("текст".into(), 300_000));
        d.ok(&format!("cp {a}/src/sub {a}/src/имя.txt out"));
        assert_eq!((d.get("out/имя.txt"), d.get("out/sub/big").len()), ("текст".into(), 300_000));
        // Changing what is inside.
        d.put("more", "+");
        d.ok(&format!("add {a}/src more"));
        d.ok(&format!("rename {a}/src/more ещё"));
        d.ok(&format!("delete {a}/src/sub"));
        let l = d.ok(&format!("ls {a}/src"));
        assert!(l.contains("ещё") && !l.contains("sub") && l.contains("имя.txt"), "{ext}: {l}");
        assert!(std::fs::read_dir(&d.0).unwrap().flatten().all(|e| !e.file_name().to_string_lossy().starts_with(".files-")));
    }
}

#[test]
fn a_password_is_asked_for() {
    let d = Dir::new("password");
    d.put("secret.txt", "тайна");
    d.ok("pack -p abc s.zip secret.txt");
    d.ok("mkdir out");
    d.no("unpack s.zip out", "has a password");
    d.no("unpack -p xyz s.zip out", "wrong");
    d.ok("unpack -p abc s.zip out");
    assert_eq!(d.get("out/secret.txt"), "тайна");
}

/// A job through the helper; `answer` is given each question, and the
/// progress to stop by.
fn helped(job: &Job, mut answer: impl FnMut(&[Clash]) -> Option<Vec<Taken>>, stop_at: Option<u64>) -> Result<End, Trouble> {
    let mut h = Helper::start_as(Path::new(env!("CARGO_BIN_EXE_files")), job).unwrap();
    loop {
        for n in h.read() {
            match n {
                News::Progress { done, .. } if stop_at.is_some_and(|s| done > s) => h.stop(),
                News::Progress { .. } => {}
                News::Ask(c) => h.answer(answer(&c).as_deref()),
                News::Ended(r) => return r,
            }
        }
    }
}

#[test]
fn the_helper_asks_stops_and_shows() {
    let d = Dir::new("helper");
    let (a, b, c) = (d.put("s/a", "1"), d.put("s/b", "2"), d.put("s/c", "3"));
    for n in ["t/a", "t/b"] {
        d.put(n, "there");
    }
    let t = d.0.join("t");
    let end = helped(&Job::new(What::Copy, [&a, &b, &c], &t), |q| {
        assert_eq!(q.iter().map(|c| &*c.name).collect::<Vec<_>>(), ["a", "b"]);
        Some(vec![Taken::Replace, Taken::KeepBoth])
    }, None)
    .unwrap();
    assert_eq!((d.get("t/a"), d.get("t/b"), d.get("t/b (2)"), d.get("t/c")), ("1".into(), "there".into(), "2".into(), "3".into()));
    assert_eq!(end.made.len(), 3, "{:?}", end.made);

    // Stopped at the question, nothing is done.
    let r = helped(&Job::new(What::Move, [&a], &t), |_| None, None);
    assert_eq!(r.unwrap_err(), Trouble::Cancelled);
    assert!(a.is_file());

    // Stopped in the middle, no half of a file is left.
    let big = d.put("big", vec![7; 400 << 20]);
    let r = helped(&Job::new(What::Copy, [&big], &t), |_| None, Some(1 << 20));
    assert_eq!(r.unwrap_err(), Trouble::Cancelled);
    assert!(!d.has("t/big"));

    let r = helped(&Job::new(What::Copy, [d.0.join("gone")], &t), |_| None, None);
    assert!(matches!(r, Err(Trouble::Failed(_))), "{r:?}");

    let p = d.put("p.txt", "видно");
    let end = helped(&Job::new(What::Look, [""; 0], &p), |_| None, None).unwrap();
    assert!(matches!(end.seen, Some(files::look::Seen::Text { text, .. }) if text == "видно"));
}
