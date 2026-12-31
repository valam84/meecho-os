//! The clipboard, which the server keeps for all programs.

use crate::{is_gone, Display};
use meecho_display_proto::{Event, Request, CLIP_MAX};
use meecho_sys::mem::Shared;
use meecho_sys::now;
use std::io;
use std::os::fd::AsFd;
use std::rc::Rc;
use std::time::Duration;

/// How long the server may take to give the text.  Nothing else is done
/// meanwhile: what the user types after Ctrl-V belongs after the text.
const PATIENCE: u64 = 700_000;

#[derive(Default)]
pub(crate) struct Clip {
    /// The server's number for the text there is.
    version: u32,
    /// The text of a number, as it was given to us: the key that repeats
    /// needs no other press.
    known: Option<(u32, Rc<str>)>,
    /// A text of our own that the server could not take: an old one, or one
    /// too long.  It is there for this program, until there is another.
    own: Option<Rc<str>>,
    serial: u32,
}

impl Clip {
    pub fn news(&mut self, version: u32) {
        if self.version != version {
            (self.version, self.own) = (version, None);
        }
    }

    /// Another server: its numbers are others.
    pub fn renew(&mut self) {
        (self.version, self.known) = (0, None);
    }
}

impl Display {
    /// Whether there is something to paste.
    pub fn can_paste(&self) -> bool {
        self.clip.own.is_some() || self.clip.version != 0
    }

    /// The user has copied this on the surface, by a key or a button pressed
    /// just now: otherwise the server does not take it.
    pub fn copy(&mut self, surface: u32, text: &str) -> io::Result<()> {
        if text.is_empty() {
            return Ok(());
        }
        (self.clip.own, self.clip.known) = (None, None);
        if self.minor < 4 || text.len() > CLIP_MAX {
            self.clip.own = Some(text.into());
            return Ok(());
        }
        let memory = Shared::new(text.len())?;
        // SAFETY: a new mapping of this size, which nobody else has yet.
        unsafe { memory.as_ptr().copy_from_nonoverlapping(text.as_ptr(), text.len()) };
        self.send(Request::Copy { surface, len: text.len() as u32 }, Some(memory.as_fd()))
    }

    /// What was copied last, here or elsewhere, for the user who has just
    /// pressed something on the surface to have it.  None: there is nothing,
    /// or it is not to be had.
    pub fn paste(&mut self, surface: u32) -> io::Result<Option<Rc<str>>> {
        if let Some(own) = &self.clip.own {
            return Ok(Some(own.clone()));
        }
        if let Some((_, text)) = self.clip.known.as_ref().filter(|k| k.0 == self.clip.version) {
            return Ok(Some(text.clone()));
        }
        if self.minor < 4 {
            return Ok(None);
        }
        // Only the pages that are written to take up memory.
        let memory = Shared::new(CLIP_MAX)?;
        self.clip.serial = self.clip.serial.wrapping_add(1);
        let serial = self.clip.serial;
        self.send(Request::Paste { surface, serial, size: CLIP_MAX as u32 }, Some(memory.as_fd()))?;
        let until = now() + PATIENCE;
        loop {
            let left = Duration::from_micros(until.saturating_sub(now()));
            match self.take(Some(left)) {
                Ok(Some(Event::Pasted { serial: s, len, version })) if s == serial => {
                    let len = len as usize;
                    if !(1..=CLIP_MAX).contains(&len) {
                        return Ok(None);
                    }
                    let mut text = vec![0; len];
                    // SAFETY: the mapping is of CLIP_MAX bytes, and the server
                    // has written all it will.
                    unsafe { memory.as_ptr().copy_to_nonoverlapping(text.as_mut_ptr(), len) };
                    let Ok(text) = String::from_utf8(text) else { return Ok(None) };
                    let text: Rc<str> = text.into();
                    self.clip.news(version);
                    self.clip.known = Some((version, text.clone()));
                    return Ok(Some(text));
                }
                Ok(Some(e)) => self.made.push_back(e),
                Ok(None) => return Ok(None),
                Err(e) if is_gone(&e) => {
                    self.recover()?;
                    return Ok(None);
                }
                Err(e) => return Err(e),
            }
        }
    }
}
