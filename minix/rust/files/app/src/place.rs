//! Where one is, and what is there: a folder, the inside of an archive, the
//! trash.

use rf_archive::ArchiveEntry;
use rf_core::entry::{attrs, Entry, EntryKind};
use rf_core::freedesktop_trash::Trash;
use std::collections::HashMap;
use std::ffi::OsString;
use std::io;
use std::os::unix::fs::MetadataExt;
use std::path::{Component, Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

/// How the trash is written where a path is.
pub const TRASH: &str = "trash:";

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Place {
    Folder(PathBuf),
    /// `inner` is a folder in it, "" for all of it.
    Archive { file: PathBuf, inner: String },
    Trash,
}

impl Place {
    /// What has been typed: `~`, a path from `here` on, a path into an
    /// archive.
    pub fn parse(text: &str, here: &Path) -> Place {
        let text = text.trim();
        if text == TRASH {
            return Place::Trash;
        }
        let home = || std::env::var_os("HOME").map(PathBuf::from).unwrap_or("/".into());
        let path = match text.strip_prefix('~') {
            Some("") => home(),
            Some(rest) if rest.starts_with('/') => home().join(rest.trim_start_matches('/')),
            _ => here.join(text),
        };
        Place::of(&path)
    }

    pub fn of(path: &Path) -> Place {
        let mut clean = PathBuf::new();
        for c in path.components() {
            match c {
                Component::ParentDir => {
                    clean.pop();
                }
                Component::CurDir => {}
                c => clean.push(c),
            }
        }
        // The first part of it that is a file, if it is an archive.
        let mut parts: Vec<&Path> = clean.ancestors().collect();
        parts.reverse();
        for p in parts {
            if rf_archive::is_supported(p) && p.is_file() {
                let inner = clean.strip_prefix(p).unwrap_or(Path::new("")).to_string_lossy().into_owned();
                return Place::Archive { file: p.to_path_buf(), inner };
            }
        }
        Place::Folder(clean)
    }

    pub fn show(&self) -> String {
        match self {
            Place::Folder(p) => p.display().to_string(),
            Place::Archive { file, inner } if inner.is_empty() => file.display().to_string(),
            Place::Archive { file, inner } => format!("{}/{inner}", file.display()),
            Place::Trash => TRASH.into(),
        }
    }

    /// The folder this is in, and the name that it has there.
    pub fn up(&self) -> Option<(Place, String)> {
        let split = |p: &Path| Some((p.parent()?.to_path_buf(), p.file_name()?.to_string_lossy().into_owned()));
        match self {
            Place::Folder(p) => split(p).map(|(up, name)| (Place::Folder(up), name)),
            Place::Archive { file, inner } if inner.is_empty() => split(file).map(|(up, name)| (Place::Folder(up), name)),
            Place::Archive { file, inner } => {
                let (up, name) = inner.rsplit_once('/').unwrap_or(("", inner));
                Some((Place::Archive { file: file.clone(), inner: up.into() }, name.into()))
            }
            Place::Trash => None,
        }
    }

    /// The path of something here, `name` as the disk or the archive has it.
    pub fn path(&self, name: &std::ffi::OsStr) -> PathBuf {
        match self {
            Place::Folder(p) => p.join(name),
            Place::Archive { inner, .. } => Path::new(inner).join(name),
            Place::Trash => name.into(),
        }
    }
}

/// What is in a place.  The names in `entries` are for reading; `raw` are
/// the ones the system knows, which need not be text.  In the trash they are
/// whole paths.
#[derive(Clone, Default)]
pub struct Listing {
    pub entries: Vec<Entry>,
    pub raw: Vec<OsString>,
    pub modes: Vec<u32>,
    /// In the trash: where it was.
    pub from: Vec<PathBuf>,
}

fn millis(t: io::Result<SystemTime>) -> i64 {
    t.map_or(0, |s| match s.duration_since(UNIX_EPOCH) {
        Ok(d) => d.as_millis() as i64,
        Err(e) => -(e.duration().as_millis() as i64),
    })
}

fn kind(dir: bool) -> EntryKind {
    if dir { EntryKind::Dir } else { EntryKind::File }
}

fn hidden(name: &str) -> u32 {
    if name.starts_with('.') { attrs::HIDDEN } else { 0 }
}

impl Listing {
    fn push(&mut self, entry: Entry, raw: OsString, mode: u32) {
        self.entries.push(entry);
        self.raw.push(raw);
        self.modes.push(mode);
    }

    pub fn folder(path: &Path) -> io::Result<Listing> {
        let mut l = Listing::default();
        for e in std::fs::read_dir(path)?.flatten() {
            let (raw, path) = (e.file_name(), e.path());
            if raw == "." || raw == ".." {
                continue;
            }
            let Ok(own) = e.metadata() else { continue };
            let link = own.file_type().is_symlink();
            // A link shows what it leads to, if to anything.
            let m = if link { std::fs::metadata(&path).unwrap_or(own) } else { own };
            let name = raw.to_string_lossy();
            let mut entry = Entry::new(&name, kind(m.is_dir()), if m.is_dir() { 0 } else { m.len() }, millis(m.modified()), 0, hidden(&name));
            entry.link = link;
            l.push(entry, raw.clone(), m.mode());
        }
        Ok(l)
    }

    /// The folder `inner` of an archive that holds `all`.  A folder is there
    /// also if only what is in it says so.
    pub fn archive(all: &[ArchiveEntry], inner: &str) -> Listing {
        let mut l = Listing::default();
        let mut places: HashMap<&str, usize> = HashMap::new();
        for e in all {
            let path = e.path.trim_matches('/');
            let rest = match inner {
                "" => path,
                _ => match path.strip_prefix(inner).and_then(|p| p.strip_prefix('/')) {
                    Some(r) => r,
                    None => continue,
                },
            };
            if rest.is_empty() {
                continue;
            }
            let (name, deeper) = rest.split_once('/').map_or((rest, false), |(n, _)| (n, true));
            let dir = deeper || e.is_dir;
            let at = *places.entry(name).or_insert_with(|| {
                let mode = if dir { libc::S_IFDIR } else { libc::S_IFREG } as u32;
                l.push(Entry::new(name, kind(dir), 0, 0, 0, hidden(name)), name.into(), mode);
                l.entries.len() - 1
            });
            let entry = &mut l.entries[at];
            entry.link |= !deeper && e.is_link;
            // A folder is as big as what is in it, and as new as its newest.
            entry.size = entry.size.saturating_add(if e.is_dir { 0 } else { e.size });
            if !deeper || !entry.is_dir() {
                entry.modified_ms = e.modified_ms;
            } else {
                entry.modified_ms = entry.modified_ms.max(e.modified_ms);
            }
        }
        l
    }

    pub fn trash() -> io::Result<Listing> {
        let mut l = Listing::default();
        let items = Trash::from_env().map_or(Ok(Vec::new()), |t| t.list())?;
        for i in items {
            let name = i.original_path.file_name().unwrap_or_default().to_string_lossy().into_owned();
            let mode = i.trashed_path.symlink_metadata().map_or(0, |m| m.mode());
            l.push(Entry::new(&name, kind(i.is_dir), i.size, i.deleted_ms, 0, 0), i.trashed_path.into(), mode);
            l.from.push(i.original_path);
        }
        Ok(l)
    }
}

/// When a folder has last changed, to see whether it has since.
pub fn stamp(path: &Path) -> Option<(i64, i64)> {
    path.metadata().ok().map(|m| (m.mtime(), m.mtime_nsec()))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn member(path: &str, size: u64, is_dir: bool) -> ArchiveEntry {
        ArchiveEntry { path: path.into(), size, packed: size, is_dir, modified_ms: size as i64, encrypted: false, is_link: false }
    }

    fn names(l: &Listing) -> Vec<(&str, u64, bool)> {
        l.entries.iter().map(|e| (&*e.name, e.size, e.is_dir())).collect()
    }

    #[test]
    fn an_archive_is_folders() {
        let all = [member("a/", 0, true), member("a/x", 3, false), member("b/c/d", 5, false), member("ab", 1, false), member("b/c/e", 2, false)];
        assert_eq!(names(&Listing::archive(&all, "")), [("a", 3, true), ("b", 7, true), ("ab", 1, false)]);
        assert_eq!(names(&Listing::archive(&all, "b")), [("c", 7, true)]);
        assert_eq!(names(&Listing::archive(&all, "b/c")), [("d", 5, false), ("e", 2, false)]);
        assert_eq!(names(&Listing::archive(&all, "a")), [("x", 3, false)]);
        assert!(Listing::archive(&all, "nowhere").entries.is_empty());
    }

    #[test]
    fn a_path_leads_into_an_archive_and_out() {
        let d = std::env::temp_dir().join(format!("files-place-{}", std::process::id()));
        std::fs::create_dir_all(d.join("not.zip")).unwrap();
        std::fs::write(d.join("a.zip"), b"PK").unwrap();
        let inside = Place::parse("a.zip/x/../y/z", &d);
        assert_eq!(inside, Place::Archive { file: d.join("a.zip"), inner: "y/z".into() });
        let (up, name) = inside.up().unwrap();
        assert_eq!((up.show(), name.as_str()), (d.join("a.zip/y").display().to_string(), "z"));
        let (top, _) = up.up().unwrap();
        assert_eq!(top.up().unwrap(), (Place::Folder(d.clone()), "a.zip".into()));
        // A folder may have such a name.
        assert_eq!(Place::parse("not.zip", &d), Place::Folder(d.join("not.zip")));
        assert_eq!(Place::parse("..", &d), Place::Folder(d.parent().unwrap().into()));
        assert_eq!(Place::parse("/", &d).up(), None);
        std::fs::remove_dir_all(d).unwrap();
    }
}
