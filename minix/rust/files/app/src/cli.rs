//! The same work from a shell.

use crate::job::{self, Clash, Job, Taken, Talk, Trouble, What};
use crate::look::Seen;
use crate::place::{Listing, Place};
use crate::text::{items, reason, t};
use meecho_toolkit::{say, warn};
use rf_core::entry::Filter;
use rf_core::format;
use rf_core::sort::{SortDir, SortKey, SortSpec};
use std::ffi::OsString;
use std::io::{BufRead, IsTerminal, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

const COMMANDS: [&str; 16] = [
    "ls", "cp", "mv", "rename", "mkdir", "trash", "trash-list", "restore", "trash-empty", "delete", "pack", "unpack", "add",
    "view", "help", "--help",
];

pub fn is_command(a: &str) -> bool {
    COMMANDS.contains(&a)
}

const USAGE: [&str; 2] = [
    "files [PLACE]                        a window at the place: a folder, an archive or trash:
files ls [-a] [-r] [-s name|size|date|type] [-f FILTER] [PLACE]
files cp|mv [-o|-k|-n] WHAT... FOLDER    -o replace, -k keep both, -n skip what is there
files cp [-p PASSWORD] ARCHIVE/WHAT... FOLDER
files rename WHAT NAME
files mkdir FOLDER...
files trash WHAT...                  into the trash
files trash-list
files restore [-a] NAME...           back out of the trash
files trash-empty
files delete WHAT...                 for good
files pack [-p PASSWORD] ARCHIVE WHAT...
files unpack [-p PASSWORD] [-o|-k|-n] ARCHIVE [FOLDER]
files add ARCHIVE[/FOLDER] WHAT...   into an archive that is there
files view FILE",
    "files [МЕСТО]                        окно: папка, архив или trash: (корзина)
files ls [-a] [-r] [-s name|size|date|type] [-f ФИЛЬТР] [МЕСТО]
files cp|mv [-o|-k|-n] ЧТО... ПАПКА    -o заменить, -k оставить оба, -n пропустить занятые имена
files cp [-p ПАРОЛЬ] АРХИВ/ЧТО... ПАПКА
files rename ЧТО ИМЯ
files mkdir ПАПКА...
files trash ЧТО...                   в корзину
files trash-list
files restore [-a] ИМЯ...            вернуть из корзины
files trash-empty
files delete ЧТО...                  удалить насовсем
files pack [-p ПАРОЛЬ] АРХИВ ЧТО...
files unpack [-p ПАРОЛЬ] [-o|-k|-n] АРХИВ [ПАПКА]
files add АРХИВ[/ПАПКА] ЧТО...       положить в готовый архив
files view ФАЙЛ",
];

static STOP: AtomicBool = AtomicBool::new(false);

extern "C" fn stop(_: libc::c_int) {
    STOP.store(true, Ordering::Relaxed);
}

struct Terminal {
    always: Option<Taken>,
    /// There is a person to see the progress.
    person: bool,
}

impl Terminal {
    fn wipe(&self) {
        if self.person {
            let _ = std::io::stderr().write_all(b"\r\x1b[K");
        }
    }
}

impl Talk for Terminal {
    fn progress(&self, done: u64, total: u64, name: &str) {
        if self.person && total > 0 {
            let short: String = name.chars().take(50).collect();
            let _ = write!(std::io::stderr(), "\r{:3} % {short}\x1b[K", (done as u128 * 100 / total as u128).min(100));
        }
    }

    fn ask(&self, clashes: &[Clash]) -> Option<Vec<Taken>> {
        self.wipe();
        if let Some(a) = &self.always {
            return Some(vec![a.clone(); clashes.len()]);
        }
        let mut answers = Vec::new();
        for c in clashes {
            if !std::io::stdin().is_terminal() {
                warn!("{}: {}", c.there.display(), t("is there already; say -o, -k or -n", "уже есть; скажите -o, -k или -n"));
                return None;
            }
            let of = |i: usize| format!("{}, {}", format::size(c.sizes[i]), format::datetime(c.times[i]));
            warn!("{}\n  {} {}\n  {} {}", c.there.display(), t("there:", "есть:"), of(1), t("new:  ", "новый:"), of(0));
            loop {
                let _ = write!(std::io::stderr(), "{} ", t("replace, both, skip, stop? [r/b/s/q]", "заменить, оба, пропустить, стоп? [r/b/s/q]"));
                let mut line = String::new();
                std::io::stdin().lock().read_line(&mut line).ok().filter(|n| *n > 0)?;
                answers.push(match line.trim() {
                    "r" => Taken::Replace,
                    "b" => Taken::KeepBoth,
                    "s" => Taken::Skip,
                    "q" => return None,
                    _ => continue,
                });
                break;
            }
        }
        Some(answers)
    }

    fn cancelled(&self) -> bool {
        STOP.load(Ordering::Relaxed)
    }
}

/// The switches of a command, and the rest.
#[derive(Default)]
struct Args {
    rest: Vec<OsString>,
    always: Option<Taken>,
    all: bool,
    reverse: bool,
    sort: String,
    filter: String,
    password: String,
}

fn parse(args: &[OsString]) -> Option<Args> {
    let mut a = Args::default();
    let mut it = args.iter();
    while let Some(arg) = it.next() {
        match arg.to_str() {
            Some("--") => {
                a.rest.extend(it.cloned());
                break;
            }
            Some("-o") => a.always = Some(Taken::Replace),
            Some("-k") => a.always = Some(Taken::KeepBoth),
            Some("-n") => a.always = Some(Taken::Skip),
            Some("-a") => a.all = true,
            Some("-r") => a.reverse = true,
            Some("-s") => a.sort = it.next()?.to_str()?.into(),
            Some("-f") => a.filter = it.next()?.to_str()?.into(),
            Some("-p") => a.password = it.next()?.to_str()?.into(),
            Some(s) if s.starts_with('-') && s.len() > 1 => return None,
            _ => a.rest.push(arg.clone()),
        }
    }
    Some(a)
}

type Outcome = Result<(), Trouble>;

fn failed(name: &Path, why: &str) -> Trouble {
    Trouble::Failed(format!("{}: {why}", name.display()))
}

pub fn main(args: &[OsString]) -> ExitCode {
    unsafe { libc::signal(libc::SIGINT, stop as extern "C" fn(libc::c_int) as libc::sighandler_t) };
    let command = args[0].to_str().unwrap_or("");
    let Some(a) = parse(&args[1..]) else { return usage() };
    let here = std::env::current_dir().unwrap_or("/".into());
    let whole = |p: &OsString| here.join(p);
    let n = a.rest.len();
    let run = |job: Job| {
        let talk = Arc::new(Terminal { always: a.always.clone(), person: std::io::stderr().is_terminal() });
        let end = job::run(&job.password(&a.password), &(talk.clone() as Arc<dyn Talk>));
        talk.wipe();
        if let Ok(e) = &end && !e.note.is_empty() {
            warn!("{}", e.note);
        }
        end
    };
    let none: [OsString; 0] = [];
    let r = match (command, n) {
        ("help" | "--help", _) => {
            say!("{}", t(USAGE[0], USAGE[1]));
            Ok(())
        }
        ("ls", 0 | 1) => {
            let place = a.rest.first().map_or(Place::Folder(here.clone()), |p| place_of(p, &here));
            ls(&place, &a, &run)
        }
        ("cp" | "mv", 2..) => {
            let (last, first) = a.rest.split_last().unwrap();
            let into = whole(last);
            if !into.is_dir() {
                Err(failed(&into, t("not a folder", "это не папка")))
            } else {
                transfer(command == "mv", first, &into, &here, &run)
            }
        }
        ("rename", 2) => rename(&place_of(&a.rest[0], &here), &a.rest[1].to_string_lossy(), &run),
        ("mkdir", 1..) => a.rest.iter().try_for_each(|p| match place_of(p, &here) {
            Place::Archive { file, inner } if !inner.is_empty() => {
                let (at, name) = inner.rsplit_once('/').unwrap_or(("", &inner));
                run(Job::new(What::FolderIn, [name], &file).name(at)).map(|_| ())
            }
            _ => std::fs::create_dir(whole(p)).map_err(|e| failed(Path::new(p), &reason(&e))),
        }),
        ("trash" | "delete", 1..) => remove(command == "trash", &a.rest, &here, &run),
        ("trash-list", 0) => trash_list(),
        ("restore", _) if n > 0 || a.all => restore(&a, &run),
        ("trash-empty", 0) => run(Job::new(What::EmptyTrash, none, Path::new(""))).map(|_| ()),
        ("pack", 2..) => pack(&whole(&a.rest[0]), a.rest[1..].iter().map(whole).collect(), &a, &run),
        ("unpack", 1 | 2) => {
            let into = a.rest.get(1).map_or(here.clone(), whole);
            run(Job::new(What::Unpack, [&into], &whole(&a.rest[0]))).map(|e| e.made.iter().for_each(|p| say!("{}", p.display())))
        }
        ("add", 2..) => match place_of(&a.rest[0], &here) {
            Place::Archive { file, inner } => {
                run(Job::new(What::PutIn, a.rest[1..].iter().map(whole), &file).name(&inner)).map(|_| ())
            }
            p => Err(Trouble::Failed(format!("{}: {}", p.show(), t("not an archive", "это не архив")))),
        },
        ("view", 1) => view(&place_of(&a.rest[0], &here), &run),
        _ => return usage(),
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("files: {}", match e {
                Trouble::Cancelled => t("stopped", "остановлено").into(),
                Trouble::Password(false) => t("the archive has a password: -p", "архив с паролем: -p").into(),
                Trouble::Password(true) => t("the password is wrong", "неверный пароль").into(),
                Trouble::Failed(why) => why,
            });
            ExitCode::FAILURE
        }
    }
}

fn usage() -> ExitCode {
    warn!("{}", t(USAGE[0], USAGE[1]));
    ExitCode::from(2)
}

fn place_of(p: &OsString, here: &Path) -> Place {
    if p == crate::place::TRASH { Place::Trash } else { Place::of(&here.join(p)) }
}

type Run<'a> = dyn Fn(Job) -> Result<job::End, Trouble> + 'a;

fn ls(place: &Place, a: &Args, run: &Run) -> Outcome {
    let l = match place {
        Place::Folder(p) => Listing::folder(p).map_err(|e| failed(p, &reason(&e)))?,
        Place::Trash => Listing::trash()?,
        Place::Archive { file, inner } => {
            let all = run(Job::new(What::List, [""; 0], file))?.entries;
            let l = Listing::archive(&all, inner);
            if l.entries.is_empty() && !inner.is_empty() {
                return Err(Trouble::Failed(format!("{}: {}", place.show(), t("not there", "не найдено"))));
            }
            l
        }
    };
    let key = match &*a.sort {
        "" | "name" => SortKey::Name,
        "size" => SortKey::Size,
        "date" => SortKey::Modified,
        "type" => SortKey::Type,
        _ => return Err(Trouble::Failed(t("sort by name, size, date or type", "сортировка: name, size, date или type").into())),
    };
    let filter = Filter { show_hidden: a.all, dot_hidden: true, query: a.filter.clone(), ..Default::default() };
    let mut order: Vec<u32> = (0..l.entries.len() as u32).collect();
    let dir = if a.reverse { SortDir::Desc } else { SortDir::Asc };
    SortSpec { key, dir, ..Default::default() }.sort_indices(&l.entries, &mut order);
    let order = filter.filter_indices(&l.entries, &order);
    let inside = matches!(place, Place::Archive { .. });
    let mut total = 0;
    for i in &order {
        let e = &l.entries[*i as usize];
        total += e.size;
        let size = if e.is_dir() && !inside { "-".into() } else { format::size(e.size) };
        let end = if e.is_dir() { "/" } else if e.link { "@" } else { "" };
        say!("{size:>10}  {}  {}{end}", format::datetime(e.modified_ms), e.name);
    }
    say!("{}, {}", items(order.len()), format::size(total));
    Ok(())
}

/// What is asked for, apart: files, and members by their archive.
fn sort_out(what: &[OsString], here: &Path) -> (Vec<PathBuf>, Vec<(PathBuf, Vec<OsString>)>) {
    let (mut files, mut members) = (Vec::new(), Vec::<(PathBuf, Vec<OsString>)>::new());
    for w in what {
        match Place::of(&here.join(w)) {
            Place::Archive { file, inner } if !inner.is_empty() => match members.iter_mut().find(|m| m.0 == file) {
                Some(m) => m.1.push(inner.into()),
                None => members.push((file, vec![inner.into()])),
            },
            _ => files.push(here.join(w)),
        }
    }
    (files, members)
}

fn there(files: &[PathBuf]) -> Outcome {
    files.iter().try_for_each(|f| f.symlink_metadata().map(|_| ()).map_err(|e| failed(f, &reason(&e))))
}

fn transfer(moves: bool, what: &[OsString], into: &Path, here: &Path, run: &Run) -> Outcome {
    let (files, members) = sort_out(what, here);
    there(&files)?;
    if moves && !members.is_empty() {
        return Err(Trouble::Failed(t("out of an archive things are copied, not moved", "из архива можно копировать, но не переносить").into()));
    }
    if !files.is_empty() {
        run(Job::new(if moves { What::Move } else { What::Copy }, files, into))?;
    }
    for (file, inner) in members {
        run(Job::new(What::TakeOut, inner, &file).name(&into.to_string_lossy()))?;
    }
    Ok(())
}

fn remove(trash: bool, what: &[OsString], here: &Path, run: &Run) -> Outcome {
    let (files, members) = sort_out(what, here);
    there(&files)?;
    if trash && !members.is_empty() {
        return Err(Trouble::Failed(t("an archive has no trash: delete", "у архива нет корзины: delete").into()));
    }
    if !files.is_empty() {
        run(Job::new(if trash { What::Trash } else { What::Delete }, files, Path::new("")))?;
    }
    for (file, inner) in members {
        run(Job::new(What::CutOut, inner, &file))?;
    }
    Ok(())
}

/// Gives something in a folder another name; what has it already stays.
pub fn rename_file(path: &Path, name: &str) -> Result<PathBuf, String> {
    rf_core::rename::validate(name).map_err(|e| e.to_string())?;
    let to = path.with_file_name(name);
    let same = |a: &Path, b: &Path| {
        use std::os::unix::fs::MetadataExt;
        a.symlink_metadata().ok().zip(b.symlink_metadata().ok()).is_some_and(|(a, b)| (a.dev(), a.ino()) == (b.dev(), b.ino()))
    };
    if to.symlink_metadata().is_ok() && !same(path, &to) {
        return Err(t("the name is taken", "имя занято").into());
    }
    std::fs::rename(path, &to).map(|()| to).map_err(|e| reason(&e))
}

fn rename(what: &Place, name: &str, run: &Run) -> Outcome {
    match what {
        Place::Archive { file, inner } if !inner.is_empty() => {
            run(Job::new(What::RenameIn, [inner], file).name(name)).map(|_| ())
        }
        Place::Archive { file: p, .. } | Place::Folder(p) => rename_file(p, name).map(|_| ()).map_err(|e| failed(p, &e)),
        Place::Trash => Err(Trouble::Failed(t("not the trash", "только не корзину").into())),
    }
}

fn trash_list() -> Outcome {
    let l = Listing::trash()?;
    for (e, from) in l.entries.iter().zip(&l.from) {
        say!("{:>10}  {}  {}", format::size(e.size), format::datetime(e.modified_ms), from.display());
    }
    say!("{}", items(l.entries.len()));
    Ok(())
}

fn restore(a: &Args, run: &Run) -> Outcome {
    let l = Listing::trash()?;
    let mut wanted = Vec::new();
    if a.all {
        wanted = l.raw.clone();
    }
    for name in &a.rest {
        // By its name or by where it was; of several the last one thrown away.
        let fits = |i: &usize| l.from[*i] == Path::new(name) || l.from[*i].file_name() == Some(name);
        let Some(i) = (0..l.raw.len()).filter(fits).max_by_key(|i| l.entries[*i].modified_ms) else {
            return Err(failed(Path::new(name), t("not in the trash", "в корзине нет")));
        };
        wanted.push(l.raw[i].clone());
    }
    run(Job::new(What::Restore, wanted, Path::new(""))).map(|e| e.made.iter().for_each(|p| say!("{}", p.display())))
}

fn pack(to: &Path, what: Vec<PathBuf>, a: &Args, run: &Run) -> Outcome {
    there(&what)?;
    if to.symlink_metadata().is_ok() && a.always != Some(Taken::Replace) {
        return Err(failed(to, t("is there already; -o replaces it", "уже есть; -o заменит")));
    }
    run(Job::new(What::Pack, what, to)).map(|_| ())
}

fn view(what: &Place, run: &Run) -> Outcome {
    let job = match what {
        Place::Archive { file, inner } if !inner.is_empty() => Job::new(What::Look, [inner], file),
        Place::Archive { file: p, .. } | Place::Folder(p) => Job::new(What::Look, [""; 0], p),
        Place::Trash => return Ok(()),
    };
    match run(job)?.seen {
        Some(Seen::Text { text, .. }) => say!("{text}"),
        Some(Seen::Picture { full, .. }) => say!("{} {}x{}", t("picture", "картинка"), full.0, full.1),
        _ => say!("{}", t("nothing to show", "показывать нечего")),
    }
    Ok(())
}
