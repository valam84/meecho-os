//! What only the shell does: see "The shell" in the protocol.

use crate::{is_gone, Action, Display, Event, Role};
use meecho_display_proto::{state, Request};
use std::io;

impl Display {
    /// Request the shell role. Only the keeper's shell can obtain it.
    /// A refusal is an error with the next event.
    pub fn be_shell(&mut self) -> io::Result<()> {
        self.shell = true;
        match self.put(Request::Shell, None) {
            Err(e) if is_gone(&e) => self.recover(),
            r => r,
        }
    }

    /// Say what a surface is and where, before it is shown for the first
    /// time; or move it.
    pub fn place(&mut self, surface: u32, role: Role, x: i32, y: i32) -> io::Result<()> {
        let r = Request::Place { surface, role, x, y };
        if let Some(s) = self.surface(surface) {
            s.place = Some(r);
        }
        self.send(r, None)
    }

    pub fn act(&mut self, window: u32, action: Action) -> io::Result<()> {
        self.send(Request::Act { window, action }, None)
    }

    pub fn next_layout(&mut self) -> io::Result<()> {
        self.send(Request::NextLayout, None)
    }

    /// Everything in this scale from now on; `Event::Scale` says that it is.
    pub fn set_scale(&mut self, percent: u32) -> io::Result<()> {
        self.send(Request::SetScale { percent }, None)
    }

    /// Dark after so many seconds without input, 0: never.
    pub fn set_rest(&mut self, seconds: u32) -> io::Result<()> {
        self.send(Request::SetRest { seconds }, None)
    }

    /// The end of the display server, and of us.
    pub fn quit_desktop(&mut self) -> io::Result<()> {
        self.send(Request::Quit, None)
    }
}

/// A window of some program.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Window {
    pub number: u32,
    pub pid: i32,
    pub state: u32,
    pub title: String,
}

impl Window {
    pub fn is(&self, state: u32) -> bool {
        self.state & state != 0
    }
}

/// What a program has told.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Told {
    pub pid: i32,
    pub about: String,
    pub more: String,
}

/// The windows, as the shell is told of them, and what else it hears.
#[derive(Default)]
pub struct Desk {
    /// In the order they came in.
    pub windows: Vec<Window>,
    /// Their numbers, the one used last first.
    pub recent: Vec<u32>,
    /// The locks and the keyboard's layout, as in `mods`.
    pub locks: u32,
    pub told: Vec<Told>,
    /// Text of which more is to come.
    text: Vec<u8>,
}

impl Desk {
    /// True if it was about any of this.
    pub fn take(&mut self, e: &Event) -> bool {
        match *e {
            Event::Window { window: number, pid, state } => {
                match self.windows.iter_mut().find(|w| w.number == number) {
                    Some(w) => w.state = state,
                    None => {
                        self.windows.push(Window { number, pid, state, title: String::new() });
                        self.recent.push(number);
                    }
                }
                if state & state::ACTIVE != 0 {
                    self.recent.retain(|w| *w != number);
                    self.recent.insert(0, number);
                }
            }
            Event::WindowGone { window } => {
                self.windows.retain(|w| w.number != window);
                self.recent.retain(|w| *w != window);
            }
            Event::WindowTitle { window, at, len, ref text } => {
                if let Some(title) = self.gather(at, len, text) {
                    if let Some(w) = self.windows.iter_mut().find(|w| w.number == window) {
                        w.title = title;
                    }
                }
            }
            Event::Told { pid, at, len, ref text } => {
                if let Some(text) = self.gather(at, len, text) {
                    let (about, more) = text.split_once('\n').unwrap_or((&text, ""));
                    self.told.push(Told { pid, about: about.into(), more: more.into() });
                }
            }
            Event::Locks { mods } => self.locks = mods,
            _ => return false,
        }
        true
    }

    /// The server sends the pieces of one text without anything between them.
    fn gather(&mut self, at: u32, len: u32, piece: &[u8]) -> Option<String> {
        if at == 0 {
            self.text.clear();
        }
        let left = (len as usize).saturating_sub(self.text.len());
        self.text.extend_from_slice(&piece[..piece.len().min(left)]);
        (self.text.len() == len as usize)
            .then(|| String::from_utf8_lossy(&std::mem::take(&mut self.text)).into_owned())
    }

    pub fn window(&self, number: u32) -> Option<&Window> {
        self.windows.iter().find(|w| w.number == number)
    }

    pub fn active(&self) -> Option<&Window> {
        self.windows.iter().find(|w| w.is(state::ACTIVE))
    }
}
