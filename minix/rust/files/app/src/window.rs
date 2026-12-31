//! What the window knows and does; `view` is what it looks like.

use crate::cli::rename_file;
use crate::helper::{Helper, News};
use crate::job::{Clash, End, Job, Taken, Trouble, What};
use crate::look::{self, Seen};
use crate::place::{stamp, Listing, Place};
use crate::text::{items, reason, t};
use meecho_toolkit::*;
use rf_archive::ArchiveEntry;
use rf_core::entry::{Entry, Filter};
use rf_core::sort::SortSpec;
use std::collections::{HashMap, HashSet, VecDeque};
use std::ffi::OsString;
use std::io::Read;
use std::os::fd::BorrowedFd;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitCode, Stdio};
use std::time::{Instant, SystemTime, UNIX_EPOCH};

/// How often a folder is asked whether it is as it was, microseconds.
const POLL: u64 = 2_000_000;
/// A line is selected for so long before it is looked at.
const REST: u64 = 120_000;
const EDITOR: &str = "/usr/bin/edit";

/// A question that waits for its answer.
pub(crate) enum Asking {
    Nothing,
    Menu((i32, i32)),
    /// In the list itself: line and new name.
    Rename(usize, Field),
    /// A folder, or an empty file.
    New { folder: bool, name: Field },
    Delete,
    Empty,
    Run(PathBuf),
    Pack { name: Field, kind: usize, password: Field },
    Password { job: Job, wrong: bool, field: Field },
    Trouble { title: String, text: String },
    /// The window is to close with work under way.
    Leave,
}

/// What an archive can be made into.
pub(crate) const KINDS: [&str; 4] = ["zip", "7z", "tar.gz", "tar.zst"];

/// Work that changes something: one after the other, for they may be about
/// the same files.
pub(crate) struct Busy {
    pub job: Job,
    pub helper: Helper,
    pub since: Instant,
    pub done: u64,
    pub total: u64,
    pub name: String,
    pub stopping: bool,
    /// Names that are taken, and the answers so far.
    pub clashes: Vec<Clash>,
    pub answers: Vec<Taken>,
}

/// What has been copied or cut.
struct Clip {
    place: Place,
    names: Vec<OsString>,
    cut: bool,
}

struct Archive {
    file: PathBuf,
    stamp: Option<(i64, i64)>,
    entries: Vec<ArchiveEntry>,
}

/// The look at what is selected.
#[derive(Default)]
pub(crate) struct Look {
    /// What it is of, and since when that is selected.
    of: Option<PathBuf>,
    since: u64,
    helper: Option<Helper>,
    asked: bool,
    pub seen: Option<Seen>,
    pub picture: Option<Picture>,
    pub scroll: Scroll,
    /// The lines of a text, at the width they are for.
    pub lines: (i32, Vec<String>),
}

pub struct Files {
    pub(crate) place: Place,
    back: Vec<Place>,
    forward: Vec<Place>,
    pub(crate) all: Listing,
    /// Those of them that are to be seen, in their order.
    pub(crate) seen: Vec<usize>,
    pub(crate) sort: SortSpec,
    pub(crate) list: List,
    pub(crate) hidden: bool,
    pub(crate) address: Field,
    pub(crate) filter: Field,
    pub(crate) places: Vec<(Icon, String, Place)>,
    pub(crate) side: List,
    pub(crate) details: bool,

    archive: Option<Archive>,
    passwords: HashMap<PathBuf, String>,
    /// The archive that is being read, where in it one wants to be, and what
    /// is to be selected there.
    reading: Option<(PathBuf, String, Vec<String>, Helper)>,

    pub(crate) busy: Option<Busy>,
    pub(crate) queue: VecDeque<Job>,
    /// Helpers that have been told to stop and are cleaning up.
    leaving: Vec<Helper>,
    clip: Option<Clip>,
    pub(crate) look: Look,
    pub(crate) asking: Asking,
    /// The answer about a name goes for all the others.
    pub(crate) clash_all: bool,
    pub(crate) note: String,
    /// The folder as it was read, and when to ask again.
    stamp: Option<(i64, i64)>,
    ask_at: u64,
    /// Read within the second in which it changed: that may not be all.
    young: bool,
    children: Vec<Child>,
    pub(crate) quit: bool,
}

pub(crate) fn home() -> PathBuf {
    std::env::var_os("HOME").map(PathBuf::from).filter(|h| h.is_absolute()).unwrap_or("/".into())
}

pub(crate) fn is_archive(e: &Entry) -> bool {
    !e.is_dir() && rf_archive::is_supported_name(&e.name)
}

impl Files {
    pub fn new(place: Place) -> Files {
        let mut places = vec![(Icon::Home, t("Home", "Домашняя папка").to_string(), Place::Folder(home()))];
        places.push((Icon::Drive, t("Whole system", "Вся система").into(), Place::Folder("/".into())));
        for (path, name) in [
            ("/tmp", t("Temporary", "Временные файлы")),
            ("/usr/bin", t("Programs", "Программы")),
            ("/mnt", t("Other disks", "Другие диски")),
        ] {
            if Path::new(path).is_dir() {
                places.push((Icon::Folder, name.into(), Place::Folder(path.into())));
            }
        }
        places.push((Icon::Trash, t("Trash", "Корзина").into(), Place::Trash));
        let mut f = Files {
            place: Place::Folder("/".into()),
            back: Vec::new(),
            forward: Vec::new(),
            all: Listing::default(),
            seen: Vec::new(),
            sort: SortSpec::default(),
            list: List::default(),
            hidden: false,
            address: Field::default(),
            filter: Field::default(),
            places,
            side: List::default(),
            details: true,
            archive: None,
            passwords: HashMap::new(),
            reading: None,
            busy: None,
            queue: VecDeque::new(),
            leaving: Vec::new(),
            clip: None,
            look: Look::default(),
            asking: Asking::Nothing,
            clash_all: false,
            note: String::new(),
            stamp: None,
            ask_at: 0,
            young: false,
            children: Vec::new(),
            quit: false,
        };
        f.show(place, &[]);
        f
    }

    // Where one is.

    /// Goes somewhere, so that one can go back.
    pub(crate) fn go(&mut self, to: Place) {
        self.go_to(to, &[]);
    }

    fn go_to(&mut self, to: Place, select: &[String]) {
        let from = self.place.clone();
        if self.show(to, select) && self.place != from {
            self.back.push(from);
            self.forward.clear();
        }
    }

    pub(crate) fn can_step(&self, back: bool) -> bool {
        !if back { &self.back } else { &self.forward }.is_empty()
    }

    pub(crate) fn step(&mut self, back: bool) {
        let from = self.place.clone();
        let Some(to) = (if back { &mut self.back } else { &mut self.forward }).pop() else { return };
        // The folder one comes out of is the one that is looked for.
        let name = from.up().filter(|(up, _)| *up == to).map(|u| u.1);
        self.show(to, name.as_slice());
        if back { &mut self.forward } else { &mut self.back }.push(from);
    }

    pub(crate) fn up(&mut self) {
        if let Some((to, name)) = self.place.up() {
            self.go_to(to, &[name]);
        }
    }

    /// The folder this place is in or is, on the disk.
    pub(crate) fn folder(&self) -> Option<PathBuf> {
        match &self.place {
            Place::Folder(p) => Some(p.clone()),
            Place::Archive { file, .. } => file.parent().map(Path::to_path_buf),
            Place::Trash => None,
        }
    }

    pub(crate) fn typed(&mut self) {
        let here = self.folder().unwrap_or("/".into());
        match Place::parse(self.address.text(), &here) {
            Place::Folder(p) if p.is_file() => {
                let name = p.file_name().unwrap_or_default().to_string_lossy().into_owned();
                self.go_to(Place::Folder(p.parent().unwrap_or(Path::new("/")).into()), &[name]);
            }
            to => self.go(to),
        }
        if self.reading.is_none() {
            self.address.set(&self.place.show());
        }
    }

    /// Shows a place, with these names selected; false if it cannot be.
    fn show(&mut self, place: Place, select: &[String]) -> bool {
        let read = match &place {
            Place::Folder(p) => {
                self.stamp = stamp(p);
                let now = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64);
                self.young = self.stamp.is_some_and(|s| now - s.0 < 2);
                Listing::folder(p)
            }
            Place::Trash => Listing::trash(),
            Place::Archive { file, inner } => {
                let now = stamp(file);
                match &self.archive {
                    Some(a) if a.file == *file && a.stamp == now => Ok(Listing::archive(&a.entries, inner)),
                    _ => {
                        // It is shown when it has been read.
                        self.read_archive(file.clone(), inner.clone(), select.to_vec());
                        return true;
                    }
                }
            }
        };
        // Whatever was being read is not wanted any more.
        if let Some((.., helper)) = self.reading.take() {
            self.leave(helper);
        }
        let all = match read {
            Ok(all) => all,
            Err(e) => {
                self.note = format!("{}: {}", place.show(), reason(&e));
                self.address.set(&self.place.show());
                return false;
            }
        };
        self.all = all;
        if place != self.place || self.address.is_empty() {
            self.list = List::default();
            self.filter = Field::default();
            self.note.clear();
            // Not otherwise: someone may be writing in it.
            self.address.set(&place.show());
        }
        self.place = place;
        self.side.clear();
        if let Some(i) = self.places.iter().position(|p| p.2 == self.place) {
            self.side.select(i);
        }
        self.arrange(select);
        true
    }

    fn read_archive(&mut self, file: PathBuf, inner: String, select: Vec<String>) {
        if let Some((.., helper)) = self.reading.take() {
            self.leave(helper);
        }
        let job = Job::new(What::List, [""; 0], &file).password(self.password_of(&file));
        self.note = t("Reading the archive…", "Читаю архив…").into();
        match Helper::start(&job) {
            Ok(h) => self.reading = Some((file, inner, select, h)),
            Err(e) => self.trouble(t("The helper does not start", "Помощник не запускается"), &reason(&e)),
        }
    }

    fn password_of(&self, file: &Path) -> &str {
        self.passwords.get(file).map_or("", |p| p)
    }

    /// The same place again; what is selected stays so.
    pub(crate) fn refresh(&mut self) {
        let chosen = self.selected();
        self.archive = None;
        if !self.show(self.place.clone(), &chosen) {
            // It is gone: the nearest folder that is not.
            while let Some((up, _)) = self.place.up() {
                self.place = up;
                if matches!(&self.place, Place::Folder(p) if p.is_dir()) {
                    break;
                }
            }
            self.address = Field::default();
            self.show(self.place.clone(), &[]);
        }
    }

    /// Order and filter anew, then select these names.
    fn arrange(&mut self, select: &[String]) {
        let entries = &self.all.entries;
        let mut order: Vec<u32> = (0..entries.len() as u32).collect();
        self.sort.sort_indices(entries, &mut order);
        let filter = Filter {
            show_hidden: self.hidden,
            dot_hidden: true,
            query: self.filter.text().trim().into(),
            ..Default::default()
        };
        self.seen = filter.filter_indices(entries, &order).into_iter().map(|i| i as usize).collect();
        self.list.clear();
        let wanted: HashSet<&str> = select.iter().map(|s| &**s).collect();
        let found: Vec<usize> = (0..self.seen.len()).filter(|i| wanted.contains(&*entries[self.seen[*i]].name)).collect();
        if let Some((first, rest)) = found.split_first() {
            self.list.select(*first);
            rest.iter().for_each(|i| self.list.toggle(*i));
        }
    }

    pub(crate) fn rearrange(&mut self) {
        let chosen = self.selected();
        self.arrange(&chosen);
    }

    // What is selected.

    /// By their numbers in `all`.
    pub(crate) fn chosen(&self) -> Vec<usize> {
        self.list.selected().filter_map(|i| self.seen.get(i).copied()).collect()
    }

    pub(crate) fn only(&self) -> Option<usize> {
        Some(self.chosen()).filter(|c| c.len() == 1).map(|c| c[0])
    }

    fn chosen_names(&self) -> Vec<OsString> {
        self.chosen().iter().map(|i| self.all.raw[*i].clone()).collect()
    }

    fn chosen_paths(&self) -> Vec<PathBuf> {
        self.chosen_names().iter().map(|n| self.place.path(n)).collect()
    }

    pub(crate) fn inside(&self) -> Option<(&Path, &str)> {
        match &self.place {
            Place::Archive { file, inner } => Some((file, inner)),
            _ => None,
        }
    }

    /// Whether things can be put here, or changed.
    pub(crate) fn can_write(&self) -> bool {
        match &self.place {
            Place::Folder(_) => true,
            Place::Archive { file, .. } => rf_archive::is_editable(file),
            Place::Trash => false,
        }
    }

    // Doing things.

    pub(crate) fn open(&mut self, i: usize) {
        let Some(i) = self.seen.get(i).copied() else { return };
        let e = &self.all.entries[i];
        let raw = &self.all.raw[i];
        let (dir, archive) = (e.is_dir(), is_archive(e));
        match &self.place {
            Place::Trash => self.note = t("Restore it to open it", "Чтобы открыть, сначала восстановите").into(),
            Place::Archive { file, inner } if dir => {
                let inner = Path::new(inner).join(raw).to_string_lossy().into_owned();
                self.go(Place::Archive { file: file.clone(), inner });
            }
            Place::Archive { .. } => {
                self.details = true;
                self.note = t("Copy it out of the archive to open it", "Чтобы открыть, скопируйте из архива").into();
            }
            Place::Folder(p) => {
                let path = p.join(raw);
                if dir {
                    self.go(Place::Folder(path));
                } else if archive {
                    self.go(Place::Archive { file: path, inner: String::new() });
                } else {
                    self.open_file(path, self.all.modes[i]);
                }
            }
        }
    }

    fn open_file(&mut self, path: PathBuf, mode: u32) {
        let plain = path.is_file();
        let mut head = Vec::new();
        if plain && let Ok(f) = std::fs::File::open(&path) {
            let _ = f.take(4096).read_to_end(&mut head);
        }
        let windows = head.starts_with(b"MZ");
        if plain && mode & 0o111 != 0 && (head.starts_with(b"\x7fELF") || head.starts_with(b"#!")) || windows {
            self.asking = Asking::Run(path);
        } else if plain && !head.contains(&0) && Path::new(EDITOR).is_file() {
            self.start(Path::new(EDITOR), Some(&path));
        } else {
            self.details = true;
            self.note = t("Nothing to open it with; a look at it is on the right", "Открыть нечем; просмотр справа").into();
        }
    }

    pub(crate) fn start(&mut self, program: &Path, file: Option<&Path>) {
        let mut c = Command::new(program);
        c.args(file).stdin(Stdio::null());
        if let Some(d) = self.folder() {
            c.current_dir(d);
        }
        let name = program.file_name().unwrap_or_default().to_string_lossy();
        match c.spawn() {
            Ok(child) => {
                self.children.push(child);
                self.note = format!("{}: {name}", t("Started", "Запущено"));
            }
            Err(e) => self.trouble(t("It does not start", "Не запускается"), &format!("{name}: {}", reason(&e))),
        }
    }

    pub(crate) fn trouble(&mut self, title: &str, text: &str) {
        self.asking = Asking::Trouble { title: title.into(), text: text.into() };
    }

    /// The names of what is selected go to the clipboard of the window.
    pub(crate) fn clip(&mut self, cut: bool) {
        let names = self.chosen_names();
        if names.is_empty() || self.place == Place::Trash {
            return;
        }
        if cut && self.inside().is_some() {
            self.note = t("Out of an archive things are copied, not moved", "Из архива можно только копировать").into();
            return;
        }
        let what = if cut { t("Cut", "Вырезано") } else { t("Copied", "Скопировано") };
        self.note = format!("{what}: {}", items(names.len()));
        self.clip = Some(Clip { place: self.place.clone(), names, cut });
    }

    pub(crate) fn can_paste(&self) -> bool {
        self.can_write() && self.clip.is_some()
    }

    /// Whether something waits to be moved from here.
    pub(crate) fn is_cut(&self, raw: &OsString) -> bool {
        self.clip.as_ref().is_some_and(|c| c.cut && c.place == self.place && c.names.contains(raw))
    }

    pub(crate) fn paste(&mut self) {
        let Some(clip) = self.clip.as_ref().filter(|_| self.can_paste()) else { return };
        let paths = clip.names.iter().map(|n| clip.place.path(n));
        let job = match (&clip.place, &self.place) {
            (Place::Folder(from), Place::Folder(to)) if clip.cut && from == to => {
                self.clip = None;
                return;
            }
            (Place::Folder(_), Place::Folder(to)) => Job::new(if clip.cut { What::Move } else { What::Copy }, paths, to),
            (Place::Folder(_), Place::Archive { file, inner }) => Job::new(What::PutIn, paths, file).name(inner),
            (Place::Archive { file, .. }, Place::Folder(to)) => {
                Job::new(What::TakeOut, paths, file).name(&to.to_string_lossy()).password(self.password_of(file))
            }
            _ => {
                self.note = t("From archive to archive: by way of a folder", "Из архива в архив: через обычную папку").into();
                return;
            }
        };
        if clip.cut {
            self.clip = None;
        }
        self.work(job);
    }

    pub(crate) fn delete(&mut self, for_good: bool) {
        if self.chosen().is_empty() {
            return;
        }
        if for_good || self.place == Place::Trash || self.inside().is_some() {
            if self.place == Place::Trash || self.can_write() {
                self.asking = Asking::Delete;
            }
        } else {
            self.work(Job::new(What::Trash, self.chosen_paths(), Path::new("")));
        }
    }

    pub(crate) fn delete_now(&mut self) {
        let paths = self.chosen_paths();
        let job = match &self.place {
            Place::Trash => Job::new(What::Purge, paths, Path::new("")),
            Place::Folder(_) => Job::new(What::Delete, paths, Path::new("")),
            Place::Archive { file, .. } => Job::new(What::CutOut, paths, file).password(self.password_of(file)),
        };
        self.work(job);
    }

    pub(crate) fn restore(&mut self) {
        self.work(Job::new(What::Restore, self.chosen_paths(), Path::new("")));
    }

    pub(crate) fn rename(&mut self) {
        let Some(i) = self.only().filter(|_| self.can_write()) else { return };
        let e = &self.all.entries[i];
        let mut f = Field::new(&e.name);
        // The name without its ending.
        let end = rf_core::rename::split_ext(&e.name, e.is_dir()).0.len();
        f.select(0, end);
        let line = self.list.selected().next().unwrap_or(0);
        self.list.select(line);
        self.asking = Asking::Rename(line, f);
    }

    pub(crate) fn rename_now(&mut self, line: usize, name: &str) {
        let Some(i) = self.seen.get(line).copied() else { return };
        if name == &*self.all.entries[i].name || name.is_empty() {
            return;
        }
        let path = self.place.path(&self.all.raw[i]);
        if let Some((file, _)) = self.inside() {
            let job = Job::new(What::RenameIn, [path], file).name(name).password(self.password_of(file));
            self.work(job);
            return;
        }
        match rename_file(&path, name) {
            Ok(_) => {
                self.show(self.place.clone(), &[name.into()]);
            }
            Err(why) => self.trouble(t("The name stays as it is", "Имя осталось прежним"), &format!("{name}: {why}")),
        }
    }

    /// A folder, or an empty file.
    pub(crate) fn make(&mut self, name: &str, folder: bool) {
        if name.is_empty() {
            return;
        }
        if let (Some((file, inner)), true) = (self.inside(), folder) {
            let job = Job::new(What::FolderIn, [name], file).name(inner).password(self.password_of(file));
            self.work(job);
            return;
        }
        let Place::Folder(at) = &self.place else { return };
        let path = at.join(name);
        let made = match rf_core::rename::validate(name) {
            Err(e) => Err(e.to_string()),
            Ok(_) if folder => std::fs::create_dir(path).map_err(|e| reason(&e)),
            Ok(_) => std::fs::File::create_new(path).map(|_| ()).map_err(|e| reason(&e)),
        };
        match made {
            Ok(()) => {
                self.show(self.place.clone(), &[name.into()]);
            }
            Err(why) => self.trouble(t("It could not be made", "Создать не получилось"), &format!("{name}: {why}")),
        }
    }

    /// A question after the name of a new one, with one that nothing has.
    pub(crate) fn new_one(&self, folder: bool) -> Asking {
        let (stem, end) = if folder { (t("New folder", "Новая папка"), "") } else { (t("New file", "Новый файл"), ".txt") };
        let taken = |n: &str| self.all.entries.iter().any(|e| &*e.name == n);
        let mut free = format!("{stem}{end}");
        for i in 2.. {
            if !taken(&free) {
                break;
            }
            free = format!("{stem} ({i}){end}");
        }
        let mut name = Field::new(&free);
        name.select(0, free.len() - end.len());
        Asking::New { folder, name }
    }

    pub(crate) fn pack(&mut self) {
        let chosen = self.chosen();
        let (Some(first), Place::Folder(at)) = (chosen.first(), &self.place) else { return };
        let one = &self.all.entries[*first];
        let name = match chosen.len() {
            1 => rf_core::rename::split_ext(&one.name, one.is_dir()).0.to_string(),
            _ => at.file_name().map_or("archive".into(), |n| n.to_string_lossy().into_owned()),
        };
        let mut name = Field::new(&name);
        name.select_all();
        self.asking = Asking::Pack { name, kind: 0, password: Field::default() };
    }

    pub(crate) fn pack_now(&mut self, name: &str, kind: &str, password: &str) {
        let Place::Folder(at) = &self.place else { return };
        let full = format!("{name}.{kind}");
        if let Err(e) = rf_core::rename::validate(&full) {
            return self.trouble(t("No such name", "Такое имя не подходит"), &e.to_string());
        }
        let to = at.join(&full);
        if to.symlink_metadata().is_ok() {
            return self.trouble(t("The name is taken", "Имя занято"), &full);
        }
        // Only a zip or a 7z has a lock.
        let password = if kind.starts_with("tar") { "" } else { password };
        self.work(Job::new(What::Pack, self.chosen_paths(), &to).password(password));
    }

    /// Unpacks the archives that are selected, or the one that is open, to
    /// where they lie.
    pub(crate) fn unpack(&mut self) {
        let Some(to) = self.folder() else { return };
        let archives = match self.inside() {
            Some((file, _)) => vec![file.to_path_buf()],
            None => self.chosen().iter().filter(|i| is_archive(&self.all.entries[**i])).map(|i| to.join(&self.all.raw[*i])).collect(),
        };
        for a in archives {
            let job = Job::new(What::Unpack, [&to], &a).password(self.password_of(&a));
            self.work(job);
        }
    }

    // Work.

    pub(crate) fn work(&mut self, job: Job) {
        self.queue.push_back(job);
        self.next_job();
    }

    fn next_job(&mut self) {
        if self.busy.is_some() {
            return;
        }
        let Some(job) = self.queue.pop_front() else { return };
        self.note.clear();
        match Helper::start(&job) {
            Ok(helper) => {
                self.busy = Some(Busy {
                    job,
                    helper,
                    since: Instant::now(),
                    done: 0,
                    total: 0,
                    name: String::new(),
                    stopping: false,
                    clashes: Vec::new(),
                    answers: Vec::new(),
                })
            }
            Err(e) => {
                self.queue.clear();
                self.trouble(t("The helper does not start", "Помощник не запускается"), &reason(&e));
            }
        }
    }

    pub(crate) fn stop(&mut self) {
        self.queue.clear();
        if let Some(b) = &mut self.busy {
            b.clashes.clear();
            b.stopping = true;
            b.helper.stop();
        }
    }

    /// The answer for the clash that is asked about, or for all that are left.
    pub(crate) fn answer(&mut self, a: Taken, all: bool) {
        let Some(b) = &mut self.busy else { return };
        let left = b.clashes.len() - b.answers.len();
        b.answers.extend(std::iter::repeat_n(a, if all { left } else { left.min(1) }));
        if b.answers.len() == b.clashes.len() {
            b.helper.answer(Some(&b.answers));
            b.clashes.clear();
            b.answers.clear();
        }
    }

    fn ended(&mut self, job: Job, r: Result<End, Trouble>) {
        let archive = matches!(job.what, What::PutIn | What::CutOut | What::RenameIn | What::FolderIn);
        let mut select = Vec::new();
        match r {
            Ok(end) => {
                // What has come here is what one wants to see.
                for p in &end.made {
                    if let (Some(name), Place::Folder(here)) = (p.file_name(), &self.place)
                        && p.parent() == Some(here)
                    {
                        select.push(name.to_string_lossy().into_owned());
                    }
                }
                match job.what {
                    What::RenameIn => select.push(job.name.clone()),
                    What::FolderIn => select.extend(job.items.first().map(|n| n.to_string_lossy().into_owned())),
                    What::PutIn => {
                        let name = |i: &OsString| Path::new(i).file_name().map(|n| n.to_string_lossy().into_owned());
                        select.extend(job.items.iter().filter_map(name));
                    }
                    _ => {}
                }
                let n = items(job.items.len());
                self.note = match job.what {
                    What::Copy | What::TakeOut | What::PutIn => format!("{}: {n}", t("Copied", "Скопировано")),
                    What::Move => format!("{}: {n}", t("Moved", "Перенесено")),
                    What::Trash => format!("{}: {n}", t("In the trash", "В корзине")),
                    What::Delete | What::CutOut | What::Purge => format!("{}: {n}", t("Deleted", "Удалено")),
                    What::Restore => format!("{}: {n}", t("Restored", "Восстановлено")),
                    What::Unpack => t("Unpacked", "Распаковано").into(),
                    What::Pack => t("The archive is ready", "Архив готов").into(),
                    _ => String::new(),
                };
                if !end.note.is_empty() {
                    self.note = format!("{}. {}", self.note, end.note);
                }
            }
            Err(Trouble::Cancelled) => self.note = t("Stopped", "Остановлено").into(),
            Err(Trouble::Password(wrong)) => {
                self.asking = Asking::Password { job, wrong, field: Field::default() };
                return;
            }
            Err(Trouble::Failed(why)) => {
                self.queue.clear();
                self.trouble(t("Not everything went well", "Получилось не всё"), &why);
            }
        }
        if archive {
            self.archive = None;
        }
        if select.is_empty() {
            self.refresh();
        } else {
            self.show(self.place.clone(), &select);
        }
    }

    pub(crate) fn unlock(&mut self, job: Job, password: &str) {
        self.passwords.insert(job.to.clone(), password.into());
        if job.what == What::List {
            self.go(Place::Archive { file: job.to, inner: job.name });
        } else {
            self.queue.push_front(job.password(password));
            self.next_job();
        }
    }

    fn leave(&mut self, mut helper: Helper) {
        helper.stop();
        self.leaving.push(helper);
    }

    // The look at what is selected.

    pub(crate) fn look_at(&mut self, ui: &mut Ui) {
        let of = self.only().filter(|_| self.details).and_then(|i| {
            let e = &self.all.entries[i];
            let plain = self.all.modes[i] & libc::S_IFMT as u32 == libc::S_IFREG as u32;
            let small = self.inside().is_none() || e.size <= look::MOST;
            (plain && small && !e.link || plain && self.inside().is_none()).then(|| self.place.path(&self.all.raw[i]))
        });
        if self.look.of != of {
            let old = std::mem::take(&mut self.look);
            if let Some(h) = old.helper {
                self.leave(h);
            }
            self.look = Look { of, since: ui.now(), ..Look::default() };
        }
        if self.look.asked || self.look.of.is_none() {
            return;
        }
        if ui.now() < self.look.since + REST {
            ui.wake_at(self.look.since + REST);
            return;
        }
        let path = self.look.of.clone().unwrap_or_default();
        let job = match self.inside() {
            Some((file, _)) => Job::new(What::Look, [path], file).password(self.password_of(file)),
            None => Job::new(What::Look, [""; 0], &path),
        };
        self.look.asked = true;
        self.look.helper = Helper::start(&job).ok();
        self.look.seen = self.look.helper.is_none().then_some(Seen::Nothing);
    }

    pub(crate) fn looking(&self) -> bool {
        self.look.of.is_some() && self.look.seen.is_none()
    }

    fn looked(&mut self, seen: Option<Seen>) {
        self.look.helper = None;
        let seen = seen.unwrap_or(Seen::Nothing);
        if let Seen::Picture { size: (w, h), pixels, .. } = &seen {
            let (w, h) = (*w as i32, *h as i32);
            self.look.picture = Some(Picture::new(w, h, true, |c| {
                let all = c.bounds();
                // The toolkit wants the colours multiplied by how solid they are.
                c.shade(all, |x, y, _| {
                    let p = pixels[(y * w + x) as usize];
                    let a = p >> 24;
                    let part = |shift: u32| ((p >> shift & 255) * a + 127) / 255 << shift;
                    a << 24 | part(16) | part(8) | part(0)
                });
            }));
        }
        self.look.seen = Some(seen);
    }

    // The clock.

    pub(crate) fn tick(&mut self, ui: &mut Ui) {
        self.children.retain_mut(|c| matches!(c.try_wait(), Ok(None)));
        if ui.now() >= self.ask_at {
            // Not under someone's hands.
            if let (Place::Folder(p), Asking::Nothing, false) = (&self.place, &self.asking, self.ask_at == 0) {
                let now = stamp(p);
                if now != self.stamp || std::mem::take(&mut self.young) {
                    self.refresh();
                }
            }
            self.ask_at = ui.now() + POLL;
        }
        ui.wake_at(self.ask_at);
    }

    /// All that the helpers have to say, by the order of `watch`.
    fn hear(&mut self, i: usize) {
        let mut i = i;
        if self.busy.is_some() {
            if i == 0 {
                return self.hear_busy();
            }
            i -= 1;
        }
        if self.reading.is_some() {
            if i == 0 {
                return self.hear_reading();
            }
            i -= 1;
        }
        if let Some(h) = &mut self.look.helper {
            if i == 0 {
                for n in h.read() {
                    if let News::Ended(r) = n {
                        return self.looked(r.ok().and_then(|e| e.seen));
                    }
                }
                return;
            }
            i -= 1;
        }
        if let Some(h) = self.leaving.get_mut(i)
            && h.read().iter().any(|n| matches!(n, News::Ended(_)))
        {
            self.leaving.remove(i);
        }
    }

    fn hear_busy(&mut self) {
        let b = self.busy.as_mut().unwrap();
        for n in b.helper.read() {
            match n {
                News::Progress { done, total, name } => (b.done, b.total, b.name) = (done, total, name),
                News::Ask(clashes) => {
                    // A copy in the same folder is a second one, no question.
                    let own = |i: &OsString| Path::new(i).parent() == Some(&b.job.to);
                    if b.job.what == What::Copy && b.job.items.iter().all(own) {
                        b.helper.answer(Some(&vec![Taken::KeepBoth; clashes.len()]));
                    } else if !b.stopping {
                        b.clashes = clashes;
                    }
                }
                News::Ended(r) => {
                    let b = self.busy.take().unwrap();
                    self.ended(b.job, r);
                    self.next_job();
                    if self.busy.is_none() && matches!(self.asking, Asking::Leave) {
                        self.quit = true;
                    }
                    return;
                }
            }
        }
    }

    fn hear_reading(&mut self) {
        let ended = self.reading.as_mut().unwrap().3.read().into_iter().find_map(|n| match n {
            News::Ended(r) => Some(r),
            _ => None,
        });
        let Some(r) = ended else { return };
        let (file, inner, select, _) = self.reading.take().unwrap();
        self.note.clear();
        match r {
            Ok(end) => {
                self.archive = Some(Archive { stamp: stamp(&file), file: file.clone(), entries: end.entries });
                self.go_to(Place::Archive { file, inner }, &select);
            }
            Err(e) => {
                self.address.set(&self.place.show());
                match e {
                    Trouble::Password(wrong) => {
                        let job = Job::new(What::List, [""; 0], &file).name(&inner);
                        self.asking = Asking::Password { job, wrong, field: Field::default() };
                    }
                    Trouble::Failed(why) => self.trouble(t("The archive cannot be read", "Архив не читается"), &why),
                    Trouble::Cancelled => {}
                }
            }
        }
    }

    // For tests and pictures.

    pub fn names(&self) -> Vec<String> {
        self.seen.iter().map(|i| self.all.entries[*i].name.to_string()).collect()
    }

    pub fn selected(&self) -> Vec<String> {
        self.chosen().iter().map(|i| self.all.entries[*i].name.to_string()).collect()
    }

    pub fn where_now(&self) -> String {
        self.place.show()
    }

    pub fn is_asking(&self) -> bool {
        !matches!(self.asking, Asking::Nothing) || self.busy.as_ref().is_some_and(|b| !b.clashes.is_empty())
    }

    pub fn ask_to_pack(&mut self) {
        self.pack();
    }

    pub fn ask_to_unpack(&mut self) {
        self.unpack();
    }

    /// Goes on until no helper is at work.
    pub fn settle(&mut self) {
        while self.busy.as_ref().is_none_or(|b| b.clashes.is_empty())
            && let Some(h) = self.watch().first().copied()
        {
            let mut p = libc::pollfd { fd: std::os::fd::AsRawFd::as_raw_fd(&h), events: libc::POLLIN, revents: 0 };
            unsafe { libc::poll(&mut p, 1, -1) };
            self.ready(0);
        }
    }
}

impl App for Files {
    fn title(&self) -> String {
        let name = match &self.place {
            Place::Folder(p) => p.file_name().map_or("/".into(), |n| n.to_string_lossy().into_owned()),
            Place::Archive { file, .. } => file.file_name().unwrap_or_default().to_string_lossy().into_owned(),
            Place::Trash => t("Trash", "Корзина").into(),
        };
        format!("{name} — {}", t("Files", "Файлы"))
    }

    fn min_size(&self) -> (i32, i32) {
        (640, 360)
    }

    fn ui(&mut self, ui: &mut Ui) {
        self.draw(ui);
    }

    fn close(&mut self) -> bool {
        if self.busy.is_some() || !self.queue.is_empty() {
            self.asking = Asking::Leave;
            return false;
        }
        true
    }

    fn watch(&self) -> Vec<BorrowedFd<'_>> {
        let some = [self.busy.as_ref().map(|b| &b.helper), self.reading.as_ref().map(|r| &r.3), self.look.helper.as_ref()];
        some.into_iter().flatten().chain(&self.leaving).map(|h| h.fd()).collect()
    }

    fn ready(&mut self, i: usize) {
        self.hear(i);
    }
}

pub fn main(place: Option<&OsString>) -> ExitCode {
    // A helper that has gone must not take the window with it; Rust sees to
    // SIGPIPE itself.
    let here = std::env::current_dir().unwrap_or("/".into());
    let place = place.map_or(Place::Folder(home()), |p| Place::parse(&p.to_string_lossy(), &here));
    match run(&mut Files::new(place), (1040, 640)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("files: {e}");
            ExitCode::FAILURE
        }
    }
}
