//! A program with a window: events in, passes over the interface, pictures
//! out, as often as the screen shows them and never without need.

use crate::keymap::{char_of, plain};
use crate::ui::{Input, Key, Ui};
use meecho_display::{now, Buffer, Display, Event, NOTCH, SUBPIXEL};
use meecho_raster::{Canvas, Damage};
use std::io;
use std::os::fd::BorrowedFd;
use std::time::Duration;

pub trait App {
    fn title(&self) -> String;

    fn ui(&mut self, ui: &mut Ui);

    /// The window's cross.  False: not yet, for instance because the program
    /// asks something first; it ends with `Ui::quit`.
    fn close(&mut self) -> bool {
        true
    }

    /// The least size that the window makes sense at.
    fn min_size(&self) -> (i32, i32) {
        (240, 120)
    }

    /// Descriptors to wake up for, pipes of helpers for instance.
    fn watch(&self) -> Vec<BorrowedFd<'_>> {
        Vec::new()
    }

    /// One of them can be read, or has ended: read what there is, without
    /// waiting for more.  `i` is its place in what `watch` gave.
    fn ready(&mut self, _i: usize) {}
}

/// How long a key is held before it repeats, and between two repeats.
const DELAY: u64 = 420_000;
const REPEAT: u64 = 33_000;
/// Two clicks this near in time and place are a double one.
const DOUBLE: u64 = 450_000;
const NEAR: i32 = 4;
/// A notch of the wheel moves by so many pixels.
const WHEEL: i32 = 84;
/// Without news of a frame's showing, go on after this.
const LOST: u64 = 200_000;
/// What moves too little to be seen is not looked at more often than this.
const TICK: u64 = 15_000;

const SURFACE: u32 = 1;

struct Page {
    buffer: Buffer,
    /// Where it is older than the picture.
    stale: Damage,
}

struct Window<'a, A> {
    d: Display,
    app: &'a mut A,
    ui: Ui,
    size: (i32, i32),
    pages: Vec<Page>,
    next_buffer: u32,
    title: String,

    pointer: Option<(i32, i32)>,
    focused: bool,
    mods: u32,
    wheel: i32,
    /// The last press: button, count, time and place.
    click: (u32, u32, u64, (i32, i32)),
    /// The key that is held and when it repeats.
    held: Option<(u32, u64)>,

    /// Something has happened since the last picture.
    dirty: bool,
    /// A frame is on its way, sent then.
    sent: Option<u64>,
    seq: u64,
    /// All pages are with the server: the next that is free is waited for.
    blocked: bool,
    /// When the last picture was made.
    last: u64,
    done: bool,
}

/// Show the program's window until it ends.
pub fn run(app: &mut impl App, size: (i32, i32)) -> io::Result<()> {
    let mut d = Display::connect()?;
    let s = d.screen();
    let size = (size.0.min(s.width as i32), size.1.min(s.height as i32));
    d.create_surface(SURFACE, size.0 as u32, size.1 as u32)?;
    let title = app.title();
    d.set_title(SURFACE, &title)?;
    let min = app.min_size();
    d.set_limits(SURFACE, (min.0 as u32, min.1 as u32), (0, 0))?;
    let mut w = Window {
        d,
        app,
        ui: Ui::default(),
        size,
        pages: Vec::new(),
        next_buffer: 1,
        title,
        pointer: None,
        focused: false,
        mods: 0,
        wheel: 0,
        click: (0, 0, 0, (0, 0)),
        held: None,
        dirty: true,
        sent: None,
        seq: 0,
        blocked: false,
        last: 0,
        done: false,
    };
    while !w.done {
        w.round()?;
    }
    w.d.destroy_surface(SURFACE)
}

impl<A: App> Window<'_, A> {
    /// Wait for something, take in all there is, show what has come of it.
    fn round(&mut self) -> io::Result<()> {
        let mut limit = self.patience();
        loop {
            let fds = self.app.watch();
            let (e, ready) = self.d.next_or(&fds, limit)?;
            drop(fds);
            for i in ready {
                self.app.ready(i);
                self.dirty = true;
            }
            let Some(e) = e else { break };
            self.take(e);
            if self.done {
                return Ok(());
            }
            limit = Some(Duration::ZERO);
        }
        let t = now();
        if let Some((key, due)) = self.held.filter(|h| t >= h.1) {
            // One at a time: what cannot be drawn is not to be piled up.
            self.held = Some((key, (due + REPEAT).max(t)));
            self.press(key);
        }
        if self.sent.is_some_and(|s| t > s + LOST) {
            self.sent = None;
        }
        let due = self.due().is_some_and(|w| t >= w);
        if (self.dirty || due) && self.sent.is_none() {
            self.show()?;
        }
        Ok(())
    }

    /// How long nothing needs to be done if nothing comes.
    fn patience(&self) -> Option<Duration> {
        let repeat = self.held.map(|h| h.1);
        let frame = match self.sent {
            Some(s) => Some(s + LOST),
            None if self.dirty => Some(0),
            None => self.due(),
        };
        let until = repeat.into_iter().chain(frame).min()?;
        Some(Duration::from_micros(until.saturating_sub(now())))
    }

    /// When the interface itself wants a pass.
    fn due(&self) -> Option<u64> {
        self.ui.wake().map(|w| w.max(self.last + TICK))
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

    fn pass(&mut self, input: Input) {
        let app = &mut *self.app;
        self.ui.pass(input, self.size, |ui| app.ui(ui));
        self.dirty = true;
        self.done |= self.ui.is_quit();
    }

    fn press(&mut self, key: u32) {
        let (mods, char) = (self.mods, char_of(key, self.mods));
        let key = Key { key: plain(key, mods), mods, char };
        self.pass(Input { key: Some(key), ..self.input() });
    }

    fn take(&mut self, e: Event) {
        let at = |x: i32, y: i32| Some((x.div_euclid(SUBPIXEL), y.div_euclid(SUBPIXEL)));
        match e {
            Event::Resize { width, height, .. } => {
                self.size = (width as i32, height as i32);
                self.dirty = true;
            }
            Event::Released { buffer } => {
                self.pages.iter_mut().for_each(|p| p.buffer.release(buffer));
                if std::mem::take(&mut self.blocked) {
                    self.sent = None;
                }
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
                self.pass(self.input());
                let p = self.pointer.unwrap_or_default();
                if pressed {
                    let (b, n, t, q) = self.click;
                    let again = b == button
                        && time < t + DOUBLE
                        && (p.0 - q.0).abs() <= NEAR
                        && (p.1 - q.1).abs() <= NEAR;
                    let n = if again { n + 1 } else { 1 };
                    self.click = (button, n, time, p);
                    self.pass(Input { pressed: Some((button, n)), ..self.input() });
                } else {
                    self.pass(Input { released: Some(button), ..self.input() });
                }
            }
            Event::Wheel { dy, .. } => {
                self.wheel -= dy * WHEEL;
                let wheel = self.wheel / NOTCH;
                self.wheel -= wheel * NOTCH;
                self.pass(Input { wheel, ..self.input() });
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
                    self.press(key);
                }
            }
            Event::Close { .. } => {
                self.done = self.app.close();
                self.dirty = true;
            }
            _ => {}
        }
    }

    /// The pass without an event, whose picture is drawn.
    fn show(&mut self) -> io::Result<()> {
        let size = (self.size.0 as u32, self.size.1 as u32);
        let old = |p: &Page| (p.buffer.width(), p.buffer.height()) != size;
        while let Some(i) = self.pages.iter().position(|p| old(p) && !p.buffer.is_busy()) {
            self.d.destroy_buffer(self.pages.remove(i).buffer)?;
        }
        let mut free = self.pages.iter().position(|p| !old(p) && !p.buffer.is_busy());
        // One is on the screen, one is drawn; after a change of size the old
        // ones are still there for a moment.
        if free.is_none() && self.pages.iter().filter(|p| !old(p)).count() < 2 {
            let buffer = self.d.create_buffer(self.next_buffer, size.0, size.1, false)?;
            self.next_buffer += 1;
            let mut stale = Damage::default();
            stale.add(meecho_raster::Rect::new(0, 0, self.size.0, self.size.1));
            self.pages.push(Page { buffer, stale });
            free = Some(self.pages.len() - 1);
        }
        let Some(i) = free else {
            (self.blocked, self.sent) = (true, Some(now()));
            return Ok(());
        };

        self.last = now();
        self.pass(self.input());
        self.dirty = false;
        let title = self.app.title();
        if title != self.title {
            self.d.set_title(SURFACE, &title)?;
            self.title = title;
        }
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
                self.d.damage(SURFACE, r.x, r.y, r.w, r.h)?;
            }
        }
        self.seq += 1;
        self.sent = Some(now());
        self.d.commit(SURFACE, &mut p.buffer, self.seq)
    }
}
