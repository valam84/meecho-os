//! The clipboard: one text, and who may touch it now.  No program can read
//! what another has copied, or put something else in its place, but in answer
//! to a key or a button that the user has pressed for it.

use crate::desk::ClientId;
use meecho_display_proto::CLIP_MAX;

/// How long a press is an answer to: a program may be slow, but what it does
/// much later is not what the user asked for.
const GOOD_FOR: u64 = 3_000_000;

/// The surface that has the keyboard, by its client and its name there.
type Name = (ClientId, u32);

struct Press {
    by: Name,
    time: u64,
    copy: bool,
    paste: bool,
}

#[derive(Default)]
pub(crate) struct Clip {
    text: Vec<u8>,
    /// 0: there is no text.
    version: u32,
    press: Option<Press>,
    /// Has changed since `news` was last called.
    changed: bool,
}

impl Clip {
    pub fn version(&self) -> u32 {
        self.version
    }

    pub fn text(&self) -> &[u8] {
        &self.text
    }

    /// The user has pressed something, and `by`, which has the keyboard, has
    /// been told.
    pub fn pressed(&mut self, by: Name, time: u64) {
        self.press = Some(Press { by, time, copy: true, paste: true });
    }

    /// The keyboard belongs to somebody else now.
    pub fn forget_press(&mut self) {
        self.press = None;
    }

    fn press_of(&mut self, by: Name, now: u64) -> Option<&mut Press> {
        self.press.as_mut().filter(|p| p.by == by && now.saturating_sub(p.time) < GOOD_FOR)
    }

    /// Whether `by` may copy now.  It may only once.
    pub fn may_copy(&mut self, by: Name, now: u64) -> bool {
        self.press_of(by, now).is_some_and(|p| std::mem::take(&mut p.copy))
    }

    pub fn may_paste(&mut self, by: Name, now: u64) -> bool {
        self.press_of(by, now).is_some_and(|p| std::mem::take(&mut p.paste))
    }

    /// False if it is no text.
    pub fn set(&mut self, text: Vec<u8>) -> bool {
        if text.is_empty() || text.len() > CLIP_MAX || std::str::from_utf8(&text).is_err() {
            return false;
        }
        self.text = text;
        self.version = self.version.wrapping_add(1).max(1);
        self.changed = true;
        true
    }

    /// The text, if it is another one than at the last call.
    pub fn news(&mut self) -> Option<&[u8]> {
        std::mem::take(&mut self.changed).then_some(&self.text)
    }
}
