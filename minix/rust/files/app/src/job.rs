//! What can be asked for, and the doing of it.  Everything that changes a
//! disk or opens an archive goes through `run`, from the window (by way of
//! `worker`) as from the command line.

use crate::look::{self, Seen};
use crate::text::{reason, t};
use crate::wire::{Fields, Message};
use anyhow::Context;
use rf_archive::{ArchiveEntry, CompressOptions, Format, Options, PasswordError, Progress};
use rf_core::freedesktop_trash::Trash;
use rf_ops::fastcopy::{Conflict, Resolve};
use rf_ops::fileops::{ByteProgress, Tracker, Transfer};
use std::ffi::OsString;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Instant, SystemTime, UNIX_EPOCH};

pub use rf_archive::Taken;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum What {
    /// `items` into the folder `to`.
    Copy = 1,
    Move,
    Trash,
    Delete,
    /// `items` are where they lie in the trash.
    Restore,
    EmptyTrash,
    /// `items`, where they lie in the trash, for good.
    Purge,
    /// The archive `to`: all of it into the folder `items[0]`, one of its own
    /// if it holds more than one thing.
    Unpack,
    /// The members `items` of the archive `to` into the folder `name`.
    TakeOut,
    /// `items` into a new archive `to`.
    Pack,
    /// `items` into the folder `name` of the archive `to`.
    PutIn,
    /// The members `items` of the archive `to` go.
    CutOut,
    /// The member `items[0]` of the archive `to` is `name` now.
    RenameIn,
    /// A folder `items[0]` in the folder `name` of the archive `to`.
    FolderIn,
    /// What is in the archive `to`.
    List,
    /// The file `to` for a preview; `items[0]` is a member of it.
    Look,
}

const ALL: [What; 16] = {
    use What::*;
    [Copy, Move, Trash, Delete, Restore, EmptyTrash, Purge, Unpack, TakeOut, Pack, PutIn, CutOut, RenameIn, FolderIn, List, Look]
};

#[derive(Clone, Debug, PartialEq)]
pub struct Job {
    pub what: What,
    pub items: Vec<OsString>,
    pub to: PathBuf,
    pub name: String,
    pub password: String,
}

impl Job {
    pub fn new(what: What, items: impl IntoIterator<Item = impl Into<OsString>>, to: &Path) -> Job {
        let items = items.into_iter().map(|i| i.into()).collect();
        Job { what, items, to: to.to_path_buf(), name: String::new(), password: String::new() }
    }

    pub fn name(self, name: &str) -> Job {
        Job { name: name.into(), ..self }
    }

    pub fn password(self, password: &str) -> Job {
        Job { password: password.into(), ..self }
    }

    pub fn encode(&self, kind: u8) -> Message {
        let head = Message::new(kind).number(self.what as u64).os(&self.to).str(&self.name).str(&self.password);
        self.items.iter().fold(head, |m, i| m.os(i))
    }

    pub fn decode(mut f: Fields) -> Option<Job> {
        let what = f.number();
        let what = ALL.into_iter().find(|w| *w as u64 == what)?;
        let (to, name, password) = (f.os().into(), f.str(), f.str());
        Some(Job { what, to, name, password, items: std::iter::from_fn(|| (f.left() > 0).then(|| f.os())).collect() })
    }

    fn paths(&self) -> Vec<PathBuf> {
        self.items.iter().map(PathBuf::from).collect()
    }

    fn names(&self) -> Vec<String> {
        self.items.iter().map(|i| i.to_string_lossy().into_owned()).collect()
    }
}

/// A name that is taken where something is to go.
#[derive(Clone, Debug, PartialEq)]
pub struct Clash {
    pub name: String,
    pub there: PathBuf,
    pub folders: bool,
    /// Of what comes and of what is there.
    pub sizes: [u64; 2],
    /// Milliseconds since 1970, 0 when unknown.
    pub times: [i64; 2],
}

/// The one who has asked for a job.
pub trait Talk: Send + Sync {
    fn progress(&self, done: u64, total: u64, name: &str);
    /// An answer for each, or None to stop.
    fn ask(&self, clashes: &[Clash]) -> Option<Vec<Taken>>;
    fn cancelled(&self) -> bool;
}

#[derive(Debug, Default)]
pub struct End {
    /// What is there now that was not: the window selects it.
    pub made: Vec<PathBuf>,
    pub note: String,
    pub entries: Vec<ArchiveEntry>,
    pub seen: Option<Seen>,
}

#[derive(Debug, PartialEq)]
pub enum Trouble {
    Cancelled,
    /// An archive has a password; true: not the one that was given.
    Password(bool),
    Failed(String),
}

impl From<anyhow::Error> for Trouble {
    fn from(e: anyhow::Error) -> Trouble {
        if e.downcast_ref::<rf_archive::Cancelled>().is_some() {
            return Trouble::Cancelled;
        }
        if let Some(p) = e.downcast_ref::<PasswordError>() {
            return Trouble::Password(*p == PasswordError::Wrong);
        }
        let say = |e: &(dyn std::error::Error + 'static)| e.downcast_ref().map_or_else(|| e.to_string(), reason);
        Trouble::Failed(e.chain().map(say).collect::<Vec<_>>().join(": "))
    }
}

impl From<std::io::Error> for Trouble {
    fn from(e: std::io::Error) -> Trouble {
        Trouble::Failed(reason(&e))
    }
}

fn millis(t: Option<SystemTime>) -> i64 {
    t.and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map_or(0, |d| d.as_millis() as i64)
}

/// rustyfiles' engine reports to a tracker, from wherever it is; there is no
/// second thread that looks at it, so it calls and asks from in there.
fn tracker(talk: &Arc<dyn Talk>) -> Tracker {
    let cancel = Arc::new(AtomicBool::new(false));
    let name = Arc::new(Mutex::new(String::new()));
    let told = Mutex::new(None::<Instant>);
    let (talking, stop, now) = (talk.clone(), cancel.clone(), name.clone());
    let bytes = ByteProgress::watched(move |done, total| {
        if talking.cancelled() {
            stop.store(true, Ordering::Relaxed);
        }
        let mut told = told.lock().unwrap();
        if told.is_none_or(|t| t.elapsed().as_millis() >= 50) {
            *told = Some(Instant::now());
            talking.progress(done, total, &now.lock().unwrap());
        }
    });
    let (talking, stop) = (talk.clone(), cancel.clone());
    let mut tracker = Tracker::new(
        Box::new(move |_, _, item| {
            if let Some(item) = item {
                *name.lock().unwrap() = item;
            }
            if talking.cancelled() {
                stop.store(true, Ordering::Relaxed);
            }
        }),
        cancel,
    );
    tracker.bytes = Arc::new(bytes);
    let talking = talk.clone();
    tracker.ask = Some(Box::new(move |all| {
        let clashes: Vec<Clash> = all.iter().map(clash).collect();
        let answers = talking.ask(&clashes)?;
        let resolve = |a| match a {
            Taken::Replace => Resolve::Replace,
            Taken::Skip => Resolve::Skip,
            Taken::KeepBoth => Resolve::KeepBoth,
            Taken::As(name) => Resolve::As(name),
        };
        Some(answers.into_iter().map(resolve).collect())
    }));
    tracker
}

fn clash(c: &Conflict) -> Clash {
    Clash {
        name: c.dst.file_name().unwrap_or_default().to_string_lossy().into_owned(),
        there: c.dst.clone(),
        folders: c.src_dir && c.dst_dir,
        sizes: [c.src_size, c.dst_size],
        times: [millis(c.src_time), millis(c.dst_time)],
    }
}

/// How the engine's work has ended; its own words are for a log, the failures
/// for the user.
fn ended(tracker: &Tracker, r: anyhow::Result<bool>) -> Result<Vec<PathBuf>, Trouble> {
    let failures = std::mem::take(&mut *tracker.failures.lock().unwrap());
    let made = std::mem::take(&mut *tracker.results.lock().unwrap()).into_iter().map(|r| r.1).collect();
    match r {
        Ok(true) => Ok(made),
        Ok(false) => Err(Trouble::Cancelled),
        Err(e) if failures.is_empty() => Err(e.into()),
        Err(_) => Err(Trouble::Failed(list(failures.into_iter().map(|(code, path)| {
            (path.unwrap_or_default(), std::io::Error::from_raw_os_error(code))
        })))),
    }
}

/// The first few of many.
fn list(all: impl Iterator<Item = (PathBuf, std::io::Error)>) -> String {
    const SHOWN: usize = 6;
    let mut lines: Vec<String> = all.map(|(p, e)| format!("{}: {}", p.display(), reason(&e))).collect();
    if lines.len() > SHOWN {
        let more = lines.len() - SHOWN;
        lines.truncate(SHOWN);
        lines.push(t("and {n} more", "и ещё {n}").replace("{n}", &more.to_string()));
    }
    lines.join("\n")
}

fn trash() -> Result<Trash, Trouble> {
    Trash::from_env().ok_or_else(|| Trouble::Failed(t("no home folder, so no trash", "нет домашней папки, а значит, и корзины").into()))
}

/// The kind of archive a name asks for.
pub fn format_of(name: &Path) -> Option<Format> {
    let name = name.file_name()?.to_string_lossy().to_lowercase();
    let kinds = [("zip", Format::Zip), ("7z", Format::SevenZ), ("tar.zst", Format::TarZst), ("tar.gz", Format::TarGz), ("tgz", Format::TarGz), ("tar", Format::Tar)];
    kinds.into_iter().find(|(e, _)| name.strip_suffix(e).is_some_and(|s| s.ends_with('.'))).map(|k| k.1)
}

/// A folder beside what it is for, gone when it is dropped.
struct Aside(PathBuf);

impl Aside {
    fn new(within: &Path) -> std::io::Result<Aside> {
        for n in 0..1000 {
            let p = within.join(format!(".files-{}-{n}", std::process::id()));
            match std::fs::create_dir(&p) {
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
                r => return r.map(|()| Aside(p)),
            }
        }
        Err(std::io::ErrorKind::AlreadyExists.into())
    }
}

impl Drop for Aside {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

pub fn run(job: &Job, talk: &Arc<dyn Talk>) -> Result<End, Trouble> {
    let password = (!job.password.is_empty()).then(|| job.password.clone());
    let opts = Options { password: password.clone().map(Into::into), only_case_sensitive: true, ..Default::default() };
    let to = &*job.to;
    let mut progress = |p: Progress| talk.progress(p.done_bytes, p.total_bytes, &p.current);
    let cancelled = || talk.cancelled();
    let mut end = End::default();
    match job.what {
        What::Copy | What::Move => {
            let kind = if job.what == What::Copy { Transfer::Copy } else { Transfer::Move };
            let tracker = tracker(talk);
            end.made = ended(&tracker, rf_ops::transfer(kind, &job.paths(), to, &tracker))?;
        }
        What::Trash | What::Delete => {
            let tracker = tracker(talk);
            ended(&tracker, rf_ops::delete_tracked(&job.paths(), job.what == What::Delete, &tracker))?;
        }
        What::Restore => {
            let trash = trash()?;
            let wanted = job.paths();
            let items: Vec<_> = trash.list()?.into_iter().filter(|i| wanted.contains(&i.trashed_path)).collect();
            let mut failed = Vec::new();
            for (item, r) in trash.restore(&items) {
                match r {
                    Ok(p) => end.made.push(p),
                    Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
                        failed.push((item.original_path, std::io::Error::from_raw_os_error(libc::EEXIST)))
                    }
                    Err(e) => failed.push((item.original_path, e)),
                }
            }
            if !failed.is_empty() {
                return Err(Trouble::Failed(list(failed.into_iter())));
            }
        }
        What::Purge => {
            let trash = trash()?;
            let wanted = job.paths();
            let items: Vec<_> = trash.list()?.into_iter().filter(|i| wanted.contains(&i.trashed_path)).collect();
            trash.delete(&items)?;
        }
        What::EmptyTrash => trash()?.empty()?,
        What::Unpack => {
            let into = PathBuf::from(job.items.first().cloned().unwrap_or_default());
            let (stats, at) =
                rf_archive::extract_asking(to, &into, rf_archive::Place::Smart, &opts, &mut |c| ask_about(c, &**talk), &mut progress, &cancelled)?;
            end.made = vec![at];
            end.note = left_out(stats.skipped);
        }
        What::TakeOut => {
            // Beside the place first, then moved as files are: the question
            // about names is the same, and a failure leaves nothing.
            let into = Path::new(&job.name);
            let aside = Aside::new(into)?;
            let stats = rf_archive::extract_with(to, &aside.0, &Options { only: job.names(), ..opts }, &mut progress, &cancelled)?;
            let found: Vec<PathBuf> = job.items.iter().map(|i| aside.0.join(i)).filter(|p| p.symlink_metadata().is_ok()).collect();
            if found.is_empty() {
                return Err(Trouble::Failed(t("nothing was taken out", "ничего не извлечено").into()));
            }
            let tracker = tracker(talk);
            end.made = ended(&tracker, rf_ops::transfer(Transfer::Move, &found, into, &tracker))?;
            end.note = left_out(stats.skipped);
        }
        What::Pack => {
            let format = format_of(to).ok_or_else(|| {
                Trouble::Failed(t("the name must end in .zip, .7z, .tar, .tar.gz or .tar.zst", "имя должно кончаться на .zip, .7z, .tar, .tar.gz или .tar.zst").into())
            })?;
            // A password without chance in it protects nothing; the crates
            // would say no too, but not why.
            if password.is_some() && getrandom::fill(&mut [0; 8]).is_err() {
                return Err(Trouble::Failed(t("the system has no random numbers yet, so it cannot lock an archive with a password", "в системе пока нет случайных чисел, поэтому закрыть архив паролем нельзя").into()));
            }
            let opts = CompressOptions { password, ..Default::default() };
            let made = rf_archive::compress_with(&job.paths(), to, format, 5, &opts, &mut progress, &cancelled)?;
            end.made = vec![made.path];
        }
        What::PutIn => {
            let sources = job.paths();
            let taken = rf_archive::add_clashes(to, &sources, &job.name, &opts)?;
            let clashes: Vec<Clash> = taken
                .iter()
                .map(|(name, there)| {
                    let come = sources.iter().find(|s| s.file_name().is_some_and(|n| n.to_string_lossy() == *name));
                    let come = come.and_then(|s| std::fs::metadata(s).ok());
                    Clash {
                        name: name.clone(),
                        there: to.join(&there.path),
                        folders: false,
                        sizes: [come.as_ref().map_or(0, |m| m.len()), there.size],
                        times: [millis(come.and_then(|m| m.modified().ok())), there.modified_ms],
                    }
                })
                .collect();
            let answers = if clashes.is_empty() { Vec::new() } else { talk.ask(&clashes).ok_or(Trouble::Cancelled)? };
            let settle = |name: &str| {
                let at = taken.iter().position(|(n, _)| n == name);
                at.and_then(|i| answers.get(i)).cloned().unwrap_or(Taken::KeepBoth)
            };
            rf_archive::add_with(to, &sources, &job.name, &opts, &settle, &mut progress, &cancelled)?;
        }
        What::CutOut => {
            rf_archive::delete(to, &job.names(), &opts, &mut progress, &cancelled)?;
        }
        What::RenameIn => {
            let from = job.names().into_iter().next().unwrap_or_default();
            rf_archive::rename(to, &from, &job.name, &opts, &mut progress, &cancelled)?;
        }
        What::FolderIn => {
            let name = job.names().into_iter().next().unwrap_or_default();
            rf_archive::create_dir(to, &job.name, &name, &opts, &mut progress, &cancelled)?;
        }
        What::List => end.entries = rf_archive::list_with(to, &opts)?,
        What::Look => {
            let Some(member) = job.items.first() else {
                end.seen = Some(look::at(to)?);
                return Ok(end);
            };
            let aside = Aside::new(&std::env::temp_dir()).context(t("no room to look inside", "негде распаковать для просмотра"))?;
            let only = Options { only: job.names(), max_bytes: Some(look::MOST), ..opts };
            rf_archive::extract_with(to, &aside.0, &only, &mut progress, &cancelled)?;
            let at = aside.0.join(member);
            // A link in an archive may name anything.
            end.seen = Some(if at.symlink_metadata()?.is_file() { look::at(&at)? } else { Seen::Nothing });
        }
    }
    Ok(end)
}

fn left_out(links: u64) -> String {
    if links == 0 {
        return String::new();
    }
    t("Links left out: {n}", "Пропущено ссылок: {n}").replace("{n}", &links.to_string())
}

fn ask_about(found: &[rf_archive::Clash], talk: &dyn Talk) -> Option<Vec<Taken>> {
    let clashes: Vec<Clash> = found
        .iter()
        .map(|c| {
            let there = std::fs::metadata(&c.there).ok();
            Clash {
                name: c.name.clone(),
                there: c.there.clone(),
                folders: false,
                sizes: [c.size, there.as_ref().map_or(0, |m| m.len())],
                times: [c.modified_ms, millis(there.and_then(|m| m.modified().ok()))],
            }
        })
        .collect();
    talk.ask(&clashes)
}

/// For tests and for those who are not asked: what to answer, always.
pub struct Quiet(pub Option<Taken>);

impl Talk for Quiet {
    fn progress(&self, _: u64, _: u64, _: &str) {}
    fn ask(&self, clashes: &[Clash]) -> Option<Vec<Taken>> {
        self.0.clone().map(|a| vec![a; clashes.len()])
    }
    fn cancelled(&self) -> bool {
        false
    }
}
