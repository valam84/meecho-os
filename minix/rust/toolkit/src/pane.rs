//! One surface of a program: its events in, passes over its interface,
//! pictures out, as often as the screen shows them and never without need.
//! A window has one; a program with several, such as the shell, has one for
//! each and gives every one its events.

use crate::keymap::{char_of, plain};
use crate::ui::{Input, Key, Ui};
use meecho_display::{now, Buffer, Display, Event, NOTCH, SUBPIXEL};
use meecho_raster::{Canvas, Damage, Rect, Scale};
use std::io;

/// How long a key is held before it repeats, and between two repeats.
const DELAY: u64 = 420_000;
const REPEAT: u64 = 33_000;
/// Two clicks this near in time and place are a double one.
const DOUBLE: u64 = 450_000;
const NEAR: i32 = 4;
/// A notch of the wheel moves by so many points.
const WHEEL: i32 = 84;
/// Without news of a frame's showing, go on after this.
const LOST: u64 = 200_000;
/// What moves too little to be seen is not looked at more often than this.
const TICK: u64 = 15_000;

/// The program's function that says what there is.
pub type Say<'a> = &'a mut dyn FnMut(&mut Ui);

struct Page {
    buffer: Buffer,
    /// Where it is older than the picture.
    stale: Damage,
}

pub struct Pane {
    surface: u32,
    pub ui: Ui,
    size: (i32, i32),
    alpha: bool,
    pages: Vec<Page>,

    pointer: Option<(i32, i32)>,
    focused: bool,
    mods: u32,
    wheel: i32,
    /// The last press: button, count, time and place.
    click: (u32, u32, u64, (i32, i32)),
    near: i32,
    /// The key that is held and when it repeats.
    held: Option<(u32, u64)>,

    /// Something has happened since the last picture.
    dirty: bool,
    /// A frame is on its way, sent then.
    sent: Option<u64>,
    /// The server has not said when that was shown, nor anything since.
    silent: bool,
    seq: u64,
    /// All pages are with the server: the next that is free is waited for.
    blocked: bool,
    /// When the last picture was made.
    last: u64,
}

impl Pane {
    /// For the surface of this name, which is made already.  With `alpha` it
    /// can be seen through: see `Ui::set_ground`.
    pub fn new(surface: u32, size: (i32, i32), alpha: bool) -> Pane {
        // Points are pixels.
        Self::at_scale(surface, size, alpha, Scale::Normal)
    }

    pub fn at_scale(surface: u32, size: (i32, i32), alpha: bool, scale: Scale) -> Pane {
        Pane {
            surface,
            ui: Ui::at_scale(scale),
            size,
            alpha,
            pages: Vec::new(),
            pointer: None,
            focused: false,
            mods: 0,
            wheel: 0,
            click: (0, 0, 0, (0, 0)),
            near: scale.px(NEAR),
            held: None,
            dirty: true,
            sent: None,
            silent: false,
            seq: 0,
            blocked: false,
            last: 0,
        }
    }

    pub fn surface(&self) -> u32 {
        self.surface
    }

    pub fn size(&self) -> (i32, i32) {
        self.size
    }

    pub fn resize(&mut self, size: (i32, i32)) {
        self.dirty |= size != self.size;
        self.size = size;
    }

    /// The desktop has another scale: draw all of it anew.  The size that goes
    /// with it comes by itself.
    pub fn set_scale(&mut self, scale: Scale) {
        self.ui.set_scale(scale);
        self.near = scale.px(NEAR);
        let (w, h) = self.size;
        self.pages.iter_mut().for_each(|p| p.stale.add(Rect::new(0, 0, w, h)));
        self.dirty = true;
    }

    /// The pointer is on it.
    pub fn is_hot(&self) -> bool {
        self.pointer.is_some()
    }

    /// Something that it shows has changed: another pass is needed.
    pub fn stir(&mut self) {
        self.dirty = true;
    }

    /// When there will be something to do if nothing comes; None: nothing.
    pub fn due(&self) -> Option<u64> {
        let frame = match self.sent {
            Some(s) => Some(s + LOST),
            None if self.dirty => Some(0),
            None => self.wake(),
        };
        self.held.filter(|_| self.heard()).map(|h| h.1).into_iter().chain(frame).min()
    }

    /// A key repeats only while the server answers: of one that hangs or is
    /// falling we would not learn that the key is up.
    fn heard(&self) -> bool {
        self.sent.is_none() && !self.silent
    }

    /// When the interface itself wants a pass.
    fn wake(&self) -> Option<u64> {
        self.ui.wake().map(|w| w.max(self.last + TICK))
    }

    /// Do what is due: keys that repeat, and the picture if it has changed.
    pub fn turn(&mut self, d: &mut Display, say: Say) -> io::Result<()> {
        let t = now();
        if let Some((key, due)) = self.held.filter(|h| t >= h.1 && self.heard()) {
            // One at a time: what cannot be drawn is not to be piled up.
            self.held = Some((key, (due + REPEAT).max(t)));
            self.press(key, say);
            self.exchange(d, say)?;
        }
        if self.sent.is_some_and(|s| t > s + LOST) {
            (self.sent, self.silent) = (None, true);
        }
        let due = self.wake().is_some_and(|w| t >= w);
        if (self.dirty || due) && self.sent.is_none() {
            self.ui.can_paste = d.can_paste();
            self.show(d, say)?;
        }
        Ok(())
    }

    /// Give to the clipboard and take from it what the last passes have asked
    /// for.  The text comes before the next event: letters typed after Ctrl-V
    /// stay after it.
    fn exchange(&mut self, d: &mut Display, say: Say) -> io::Result<()> {
        if let Some(text) = self.ui.copied.take() {
            d.copy(self.surface, &text)?;
        }
        if let Some(id) = self.ui.asks.take() {
            if let Some(text) = d.paste(self.surface)? {
                self.ui.pasted = Some((id, text));
                self.pass(self.input(), say);
            }
        }
        Ok(())
    }

    fn input(&self) -> Input {
        Input {
            now: now(),
            pointer: self.pointer,
            mods: self.mods,
            focused: self.focused,
            ..Input::default()
        }
    }

    fn pass(&mut self, input: Input, say: Say) {
        self.ui.pass(input, self.size, say);
        self.dirty = true;
    }

    fn press(&mut self, key: u32, say: Say) {
        let (mods, char) = (self.mods, char_of(key, self.mods));
        let key = Key { key: plain(key, mods), mods, char };
        self.pass(Input { key: Some(key), ..self.input() }, say);
    }

    /// Take in an event, if it is for this surface.
    pub fn take(&mut self, d: &mut Display, e: Event, say: Say) -> io::Result<()> {
        if let Event::Clip { .. } = e {
            // A menu may be open that offers to paste.
            self.dirty = true;
        }
        self.ui.can_paste = d.can_paste();
        self.hear(e, say);
        self.exchange(d, say)
    }

    fn hear(&mut self, e: Event, say: Say) {
        if let Event::Released { buffer } = e {
            let mine = self.pages.iter_mut().filter(|p| p.buffer.id() == buffer);
            if mine.map(|p| p.buffer.release(buffer)).count() > 0 && std::mem::take(&mut self.blocked) {
                self.sent = None;
            }
            return;
        }
        if e.surface() != Some(self.surface) {
            return;
        }
        self.silent = false;
        let at = |x: i32, y: i32| Some((x.div_euclid(SUBPIXEL), y.div_euclid(SUBPIXEL)));
        match e {
            Event::Resize { width, height, .. } => {
                self.size = (width as i32, height as i32);
                self.dirty = true;
            }
            Event::Shown { seq, .. } if seq == self.seq => self.sent = None,
            Event::Focus { gained, mods, .. } => {
                (self.focused, self.mods, self.held) = (gained, mods, None);
                self.dirty = true;
            }
            Event::PointerMove { x, y, .. } => {
                self.pointer = at(x, y);
                // Several of them make one pass; a press and a release have
                // passes of their own, where they happen.
                self.dirty = true;
            }
            Event::PointerLeave { .. } => {
                self.pointer = None;
                self.dirty = true;
            }
            Event::Button { button, pressed, x, y, time, .. } => {
                // A thing learns that the pointer is there before the press.
                self.pointer = at(x, y);
                self.pass(self.input(), say);
                let p = self.pointer.unwrap_or_default();
                if pressed {
                    let (b, n, t, q) = self.click;
                    let again = b == button
                        && time < t + DOUBLE
                        && (p.0 - q.0).abs() <= self.near
                        && (p.1 - q.1).abs() <= self.near;
                    let n = if again { n + 1 } else { 1 };
                    self.click = (button, n, time, p);
                    self.pass(Input { pressed: Some((button, n)), ..self.input() }, say);
                } else {
                    self.pass(Input { released: Some(button), ..self.input() }, say);
                }
            }
            Event::Wheel { dy, .. } => {
                self.wheel -= dy * WHEEL;
                let wheel = self.wheel / NOTCH;
                self.wheel -= wheel * NOTCH;
                self.pass(Input { wheel, ..self.input() }, say);
            }
            Event::Key { key, pressed, mods, .. } => {
                self.mods = mods;
                if !pressed {
                    self.held = self.held.filter(|h| h.0 != key);
                    self.dirty = true;
                } else {
                    // Shift and its like do not repeat.
                    let quiet = (0x7_00e0..0x7_00e8).contains(&key);
                    if !quiet {
                        self.held = Some((key, now() + DELAY));
                    }
                    self.press(key, say);
                }
            }
            _ => {}
        }
    }

    /// The pass without an event, whose picture is drawn.
    fn show(&mut self, d: &mut Display, say: Say) -> io::Result<()> {
        let size = (self.size.0 as u32, self.size.1 as u32);
        let old = |p: &Page| (p.buffer.width(), p.buffer.height()) != size;
        while let Some(i) = self.pages.iter().position(|p| old(p) && !p.buffer.is_busy()) {
            d.destroy_buffer(self.pages.remove(i).buffer)?;
        }
        let mut free = self.pages.iter().position(|p| !old(p) && !p.buffer.is_busy());
        // One is on the screen, one is drawn; after a change of size the old
        // ones are still there for a moment.
        if free.is_none() && self.pages.iter().filter(|p| !old(p)).count() < 2 {
            let buffer = d.new_buffer(size.0, size.1, self.alpha)?;
            let mut stale = Damage::default();
            stale.add(Rect::new(0, 0, self.size.0, self.size.1));
            self.pages.push(Page { buffer, stale });
            free = Some(self.pages.len() - 1);
        }
        let Some(i) = free else {
            (self.blocked, self.sent) = (true, Some(now()));
            return Ok(());
        };

        self.last = now();
        self.pass(self.input(), say);
        self.dirty = false;
        let mut damage = Damage::default();
        self.ui.compare(&mut damage);
        for p in &mut self.pages {
            damage.rects().iter().for_each(|r| p.stale.add(*r));
        }
        let p = &mut self.pages[i];
        let (w, h) = self.size;
        // The first picture of a size is all of it.
        let whole = p.stale.rects().iter().any(|r| r.w >= w && r.h >= h);
        if damage.is_empty() && !whole {
            return Ok(());
        }
        let Some(mut c) = Canvas::new(p.buffer.pixels(), w, h, w as usize) else { return Ok(()) };
        for r in p.stale.rects() {
            self.ui.paint(&mut c, *r);
        }
        p.stale.clear();
        if !whole {
            for r in damage.rects() {
                d.damage(self.surface, r.x, r.y, r.w, r.h)?;
            }
        }
        self.seq += 1;
        self.sent = Some(now());
        d.commit(self.surface, &mut p.buffer, self.seq)
    }

    /// Take it from the screen, and its buffers with it.
    pub fn close(self, d: &mut Display) -> io::Result<()> {
        d.destroy_surface(self.surface)?;
        self.pages.into_iter().try_for_each(|p| d.destroy_buffer(p.buffer))
    }
}
