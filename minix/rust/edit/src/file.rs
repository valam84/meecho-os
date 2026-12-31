//! A text on the disk.

use std::fs::{self, File, Metadata, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};

/// Larger files are not opened: all of one is in the memory, some times over.
pub const MOST: u64 = 32 << 20;

/// What tells whether somebody else has written it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Mark(u64, u64, i64, i64);

fn mark(m: &Metadata) -> Mark {
    Mark(m.ino(), m.len(), m.mtime(), m.mtime_nsec())
}

pub struct Loaded {
    pub text: String,
    /// Its lines end as those of Windows do.
    pub crlf: bool,
    pub mark: Mark,
    pub writable: bool,
}

fn other(text: impl Into<String>) -> io::Error {
    io::Error::other(text.into())
}

/// None: there is no such file yet.
pub fn load(path: &Path) -> io::Result<Option<Loaded>> {
    // A pipe or a terminal must not keep us.
    let m = match fs::metadata(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        m => m?,
    };
    if m.is_dir() {
        return Err(other("это каталог"));
    }
    if !m.is_file() {
        return Err(other("это не обычный файл"));
    }
    if m.len() > MOST {
        return Err(other(format!("файл больше {} МБ", MOST >> 20)));
    }
    let mut bytes = Vec::new();
    File::open(path)?.take(MOST + 1).read_to_end(&mut bytes)?;
    if bytes.contains(&0) {
        return Err(other("это не текст"));
    }
    let text = String::from_utf8(bytes).map_err(|_| other("текст не в UTF-8"))?;
    let lines = text.matches('\n').count();
    // Only if all of them do: anything else has to stay as it is.
    let crlf = lines > 0 && text.matches("\r\n").count() == lines;
    let text = if crlf { text.replace("\r\n", "\n") } else { text };
    let writable = OpenOptions::new().write(true).open(path).is_ok();
    Ok(Some(Loaded { text, crlf, mark: mark(&m), writable }))
}

/// How the file is now.
pub fn look(path: &Path) -> Option<Mark> {
    fs::metadata(path).ok().map(|m| mark(&m))
}

/// All of the old file or all of the new one is there, whatever happens
/// between.
pub fn save(path: &Path, lines: &[String], crlf: bool) -> io::Result<Mark> {
    let bytes = lines.join(if crlf { "\r\n" } else { "\n" }).into_bytes();
    // A link stays one: what it leads to is written.
    let path = fs::canonicalize(path).unwrap_or_else(|_| path.into());
    let old = fs::metadata(&path).ok();
    if old.as_ref().is_some_and(|m| !m.is_file()) {
        return Err(other("это не обычный файл"));
    }
    // Another name of the same file would keep the old text.
    let linked = old.as_ref().is_some_and(|m| m.nlink() > 1);
    // Nor is a file that must not be written to be replaced.
    if let Some(false) = old.as_ref().map(|_| OpenOptions::new().write(true).open(&path).is_ok()) {
        return Err(io::ErrorKind::PermissionDenied.into());
    }
    if !linked {
        match replace(&path, &bytes, old.as_ref()) {
            Ok(m) => return Ok(m),
            // Not in this directory; the file itself may still be ours.
            Err(e) if old.is_some() && e.kind() == io::ErrorKind::PermissionDenied => {}
            Err(e) => return Err(e),
        }
    }
    let mut f = OpenOptions::new().write(true).create(true).truncate(true).open(&path)?;
    f.write_all(&bytes)?;
    f.sync_all()?;
    Ok(mark(&f.metadata()?))
}

fn replace(path: &Path, bytes: &[u8], old: Option<&Metadata>) -> io::Result<Mark> {
    let name = path.file_name().ok_or_else(|| other("у файла нет имени"))?;
    let mut new = std::ffi::OsString::from(".");
    new.push(name);
    new.push(format!(".{}", std::process::id()));
    let new: PathBuf = path.with_file_name(new);
    let _ = fs::remove_file(&new);
    let mode = old.map_or(0o666, |m| m.mode() & 0o7777);
    let first = if old.is_some() { 0o600 } else { mode };
    let mut f = OpenOptions::new().write(true).create_new(true).mode(first).open(&new)?;
    let written = (|| {
        f.write_all(bytes)?;
        if let Some(m) = old {
            let mine = f.metadata()?;
            if (mine.uid(), mine.gid()) != (m.uid(), m.gid()) {
                std::os::unix::fs::fchown(&f, Some(m.uid()), Some(m.gid()))?;
            }
            f.set_permissions(m.permissions())?;
        }
        f.sync_all()?;
        fs::rename(&new, path)?;
        f.metadata()
    })();
    if written.is_err() {
        let _ = fs::remove_file(&new);
    }
    written.map(|m| mark(&m))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::{symlink, PermissionsExt};

    struct Place(PathBuf);

    impl Place {
        fn new(name: &str) -> Place {
            let p = std::env::temp_dir().join(format!("edit-{name}-{}", std::process::id()));
            fs::create_dir_all(&p).unwrap();
            Place(p)
        }
    }

    impl Drop for Place {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn lines(t: &str) -> Vec<String> {
        t.split('\n').map(String::from).collect()
    }

    #[test]
    fn what_was_there_stays_as_it_was() {
        let d = Place::new("same");
        let p = d.0.join("a");
        for text in ["", "\n", "one", "one\n", "a\r\nb\r\n", "a\r\nb\n", "a\rb", "жук\n\n"] {
            fs::write(&p, text).unwrap();
            let l = load(&p).unwrap().unwrap();
            assert_eq!(save(&p, &lines(&l.text), l.crlf).unwrap(), look(&p).unwrap());
            assert_eq!(fs::read_to_string(&p).unwrap(), text);
        }
        assert_eq!(fs::read_dir(&d.0).unwrap().count(), 1);
    }

    #[test]
    fn modes_links_and_names() {
        let d = Place::new("links");
        let (p, link, twin) = (d.0.join("a"), d.0.join("link"), d.0.join("twin"));
        fs::write(&p, "old").unwrap();
        fs::set_permissions(&p, fs::Permissions::from_mode(0o750)).unwrap();
        symlink("a", &link).unwrap();
        let before = look(&link).unwrap();
        assert_ne!(save(&link, &lines("new"), false).unwrap(), before);
        assert_eq!(fs::read_to_string(&p).unwrap(), "new");
        assert!(fs::symlink_metadata(&link).unwrap().is_symlink());
        assert_eq!(fs::metadata(&p).unwrap().mode() & 0o7777, 0o750);
        fs::hard_link(&p, &twin).unwrap();
        save(&p, &lines("both"), false).unwrap();
        assert_eq!(fs::read_to_string(&twin).unwrap(), "both");
    }

    #[test]
    fn not_everything_is_a_text() {
        let d = Place::new("bad");
        let p = d.0.join("a");
        assert!(load(&p).unwrap().is_none());
        assert!(load(&d.0).is_err() && load("/dev/null".as_ref()).is_err());
        for bytes in [&b"a\0b"[..], b"\xff\xfe"] {
            fs::write(&p, bytes).unwrap();
            assert!(load(&p).is_err());
        }
        assert!(save(&d.0, &lines("x"), false).is_err());
        assert!(save(&d.0.join("no/such"), &lines("x"), false).is_err());
    }
}
