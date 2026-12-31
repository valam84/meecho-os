//! The other end of `helper`: one job from standard input, its story to
//! standard output, and out.

use crate::job::{self, Clash, End, Job, Taken, Talk, Trouble};
use crate::wire::{Decoder, Message};
use rf_archive::ArchiveEntry;
use std::io::{Read, Write};
use std::process::ExitCode;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Instant;

/// The first argument that makes this program a worker.
pub const NAME: &str = "--worker";

/// To the worker.
pub const JOB: u8 = b'j';
pub const ANSWERS: u8 = b'a';
pub const STOP: u8 = b'x';
/// From it.
pub const PROGRESS: u8 = b'P';
pub const ASK: u8 = b'A';
pub const ENTRIES: u8 = b'E';
pub const SEEN: u8 = b'S';
pub const DONE: u8 = b'D';
pub const FAILED: u8 = b'F';
pub const PASSWORD: u8 = b'W';
pub const CANCELLED: u8 = b'C';

struct Pipe {
    incoming: Mutex<Decoder>,
    /// The window has said stop, or is gone.
    stop: AtomicBool,
    told: Mutex<Option<Instant>>,
}

impl Pipe {
    /// The next message, waited for.
    fn receive(&self) -> Option<Message> {
        let mut d = self.incoming.lock().unwrap();
        let mut b = [0; 4096];
        loop {
            if let Some(m) = d.next().ok()? {
                return Some(m);
            }
            match std::io::stdin().read(&mut b) {
                Ok(0) | Err(_) => return None,
                Ok(n) => d.push(&b[..n]),
            }
        }
    }

    fn send(&self, m: &Message) {
        let mut out = std::io::stdout();
        if out.write_all(&m.encode()).and_then(|()| out.flush()).is_err() {
            self.stop.store(true, Ordering::Relaxed);
        }
    }
}

impl Talk for Pipe {
    fn progress(&self, done: u64, total: u64, name: &str) {
        let mut told = self.told.lock().unwrap();
        if told.is_none_or(|t| t.elapsed().as_millis() >= 40) {
            *told = Some(Instant::now());
            self.send(&Message::new(PROGRESS).number(done).number(total).str(name));
        }
    }

    fn ask(&self, clashes: &[Clash]) -> Option<Vec<Taken>> {
        self.send(&encode_clashes(clashes));
        let m = self.receive().filter(|m| m.kind == ANSWERS);
        if m.is_none() {
            self.stop.store(true, Ordering::Relaxed);
        }
        let answers = decode_answers(&m?);
        (answers.len() == clashes.len()).then_some(answers)
    }

    fn cancelled(&self) -> bool {
        let mut p = libc::pollfd { fd: 0, events: libc::POLLIN, revents: 0 };
        // Whatever comes now, a word or an end, means stop.
        if unsafe { libc::poll(&mut p, 1, 0) } > 0 {
            self.stop.store(true, Ordering::Relaxed);
        }
        self.stop.load(Ordering::Relaxed)
    }
}

pub fn encode_clashes(all: &[Clash]) -> Message {
    all.iter().fold(Message::new(ASK), |m, c| {
        let m = m.str(&c.name).os(&c.there).number(c.folders as u64);
        m.number(c.sizes[0]).number(c.sizes[1]).number(c.times[0] as u64).number(c.times[1] as u64)
    })
}

pub fn decode_clashes(m: &Message) -> Vec<Clash> {
    let mut f = m.read();
    let mut all = Vec::new();
    while f.left() > 0 {
        all.push(Clash {
            name: f.str(),
            there: f.os().into(),
            folders: f.number() != 0,
            sizes: [f.number(), f.number()],
            times: [f.number() as i64, f.number() as i64],
        });
    }
    all
}

pub fn encode_answers(all: &[Taken]) -> Message {
    all.iter().fold(Message::new(ANSWERS), |m, a| match a {
        Taken::Replace => m.str("r"),
        Taken::Skip => m.str("s"),
        Taken::KeepBoth => m.str("b"),
        Taken::As(name) => m.str(&format!("={name}")),
    })
}

/// What cannot be understood is left alone.
fn decode_answers(m: &Message) -> Vec<Taken> {
    let mut f = m.read();
    let one = |s: String| match &*s {
        "r" => Taken::Replace,
        "b" => Taken::KeepBoth,
        s => s.strip_prefix('=').map_or(Taken::Skip, |name| Taken::As(name.into())),
    };
    std::iter::from_fn(|| (f.left() > 0).then(|| one(f.str()))).collect()
}

fn encode_entries(all: &[ArchiveEntry]) -> Message {
    all.iter().fold(Message::new(ENTRIES), |m, e| {
        let flags = e.is_dir as u64 | (e.encrypted as u64) << 1 | (e.is_link as u64) << 2;
        m.str(&e.path).number(e.size).number(e.packed).number(e.modified_ms as u64).number(flags)
    })
}

pub fn decode_entries(m: &Message) -> Vec<ArchiveEntry> {
    let mut f = m.read();
    let mut all = Vec::new();
    while f.left() > 0 {
        let (path, size, packed, modified_ms, flags) = (f.str(), f.number(), f.number(), f.number() as i64, f.number());
        let (is_dir, encrypted, is_link) = (flags & 1 != 0, flags & 2 != 0, flags & 4 != 0);
        all.push(ArchiveEntry { path, size, packed, modified_ms, is_dir, encrypted, is_link });
    }
    all
}

pub fn main() -> ExitCode {
    let pipe = Arc::new(Pipe { incoming: Mutex::default(), stop: AtomicBool::new(false), told: Mutex::default() });
    let Some(job) = pipe.receive().filter(|m| m.kind == JOB).and_then(|m| Job::decode(m.read())) else {
        return ExitCode::FAILURE;
    };
    let talk: Arc<dyn Talk> = pipe.clone();
    match job::run(&job, &talk) {
        Ok(End { made, note, entries, seen }) => {
            for some in entries.chunks(500) {
                pipe.send(&encode_entries(some));
            }
            if let Some(s) = seen {
                pipe.send(&s.encode(SEEN));
            }
            pipe.send(&made.iter().fold(Message::new(DONE).str(&note), |m, p| m.os(p)));
        }
        Err(Trouble::Cancelled) => pipe.send(&Message::new(CANCELLED)),
        Err(Trouble::Password(wrong)) => pipe.send(&Message::new(PASSWORD).number(wrong as u64)),
        Err(Trouble::Failed(why)) => pipe.send(&Message::new(FAILED).str(&why)),
    }
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn questions_and_answers_come_back_as_they_went() {
        let clashes = [
            Clash { name: "a".into(), there: "/x/a".into(), folders: true, sizes: [1, 2], times: [-3, 4] },
            Clash { name: "б".into(), there: "/x/б".into(), folders: false, sizes: [5, 6], times: [0, 0] },
        ];
        assert_eq!(decode_clashes(&encode_clashes(&clashes)), clashes);
        let answers = [Taken::Replace, Taken::Skip, Taken::KeepBoth, Taken::As("имя (2)".into())];
        assert_eq!(decode_answers(&encode_answers(&answers)), answers);
        let e = ArchiveEntry { path: "a/б".into(), size: 1, packed: 2, is_dir: false, modified_ms: -5, encrypted: true, is_link: true };
        assert_eq!(decode_entries(&encode_entries(&[e.clone()])), [e]);
    }
}
