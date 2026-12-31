//! A job in a process of its own, from the window's side.

use crate::job::{Clash, End, Job, Taken, Trouble};
use crate::look::Seen;
use crate::text::t;
use crate::wire::{Decoder, Message};
use crate::worker::{self, *};
use std::io::{self, Read, Write};
use std::os::fd::{AsFd, BorrowedFd};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};

pub enum News {
    Progress { done: u64, total: u64, name: String },
    Ask(Vec<Clash>),
    /// The last one.
    Ended(Result<End, Trouble>),
}

pub struct Helper {
    child: Child,
    to: Option<ChildStdin>,
    from: ChildStdout,
    decoder: Decoder,
    end: End,
    ended: bool,
}

static PROGRAM: OnceLock<PathBuf> = OnceLock::new();

/// Tests are not the program that they test.
pub fn set_program(p: &Path) {
    let _ = PROGRAM.set(p.to_path_buf());
}

/// This program's own file.  The system may not be able to tell, and then it
/// is where programs are.
fn program() -> PathBuf {
    if let Some(p) = PROGRAM.get() {
        return p.clone();
    }
    let own = std::env::current_exe().ok().filter(|p| p.is_file());
    own.or_else(|| {
        let name = PathBuf::from(std::env::args_os().next()?);
        if name.components().count() > 1 {
            return Some(name);
        }
        let path = std::env::var_os("PATH")?;
        std::env::split_paths(&path).map(|p| p.join(&name)).find(|p| p.is_file())
    })
    .unwrap_or("/usr/bin/files".into())
}

impl Helper {
    pub fn start(job: &Job) -> io::Result<Helper> {
        Helper::start_as(&program(), job)
    }

    pub fn start_as(program: &Path, job: &Job) -> io::Result<Helper> {
        let mut child =
            Command::new(program).arg(worker::NAME).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn()?;
        let (mut to, from) = (child.stdin.take().unwrap(), child.stdout.take().unwrap());
        // If it is gone already, its silence will say so.
        let _ = to.write_all(&job.encode(JOB).encode());
        Ok(Helper { child, to: Some(to), from, decoder: Decoder::default(), end: End::default(), ended: false })
    }

    pub fn fd(&self) -> BorrowedFd<'_> {
        self.from.as_fd()
    }

    pub fn answer(&mut self, answers: Option<&[Taken]>) {
        let m = answers.map_or(Message::new(STOP), encode_answers);
        if let Some(to) = &mut self.to {
            let _ = to.write_all(&m.encode());
        }
    }

    /// Please stop; it cleans up and then says that it has.
    pub fn stop(&mut self) {
        self.answer(None);
        self.to = None;
    }

    /// One reading, which does not wait if `fd` can be read.
    pub fn read(&mut self) -> Vec<News> {
        let mut news = Vec::new();
        let mut b = vec![0; 1 << 16];
        let n = match self.from.read(&mut b) {
            Err(e) if e.kind() == io::ErrorKind::Interrupted => return news,
            r => r.unwrap_or(0),
        };
        self.decoder.push(&b[..n]);
        while !self.ended {
            let m = match self.decoder.next() {
                Ok(Some(m)) => m,
                Ok(None) => break,
                Err(_) => {
                    let _ = self.child.kill();
                    break;
                }
            };
            let mut f = m.read();
            match m.kind {
                PROGRESS => news.push(News::Progress { done: f.number(), total: f.number(), name: f.str() }),
                ASK => news.push(News::Ask(decode_clashes(&m))),
                ENTRIES => self.end.entries.extend(decode_entries(&m)),
                SEEN => self.end.seen = Some(Seen::decode(f)),
                DONE => {
                    let mut end = std::mem::take(&mut self.end);
                    end.note = f.str();
                    end.made = std::iter::from_fn(|| (f.left() > 0).then(|| f.os().into())).collect();
                    self.over(&mut news, Ok(end));
                }
                CANCELLED => self.over(&mut news, Err(Trouble::Cancelled)),
                PASSWORD => {
                    let wrong = f.number() != 0;
                    self.over(&mut news, Err(Trouble::Password(wrong)));
                }
                FAILED => {
                    let why = f.str();
                    self.over(&mut news, Err(Trouble::Failed(why)));
                }
                _ => {}
            }
        }
        if n == 0 && !self.ended {
            let how = self.child.wait().map_or_else(|e| e.to_string(), |s| s.to_string());
            let why = t("the helper has fallen ({how}); the files that were being worked on may be incomplete", "помощник упал ({how}); файлы, с которыми он работал, могли остаться недописанными");
            self.over(&mut news, Err(Trouble::Failed(why.replace("{how}", &how))));
        }
        news
    }

    fn over(&mut self, news: &mut Vec<News>, r: Result<End, Trouble>) {
        self.ended = true;
        self.to = None;
        news.push(News::Ended(r));
    }
}

impl Drop for Helper {
    fn drop(&mut self) {
        // Its input at an end is its sign to stop and to clean up behind it.
        self.to = None;
        for _ in 0..200 {
            if !matches!(self.child.try_wait(), Ok(None)) {
                return;
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}
