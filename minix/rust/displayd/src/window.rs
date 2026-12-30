//! One window: a client's surface, where it is, where it is going, and what
//! it has been told of its size.

use crate::desk::ClientId;
use crate::motion::Spring;
use crate::paint::{self, Label};
use meecho_raster::{Damage, Image, Rect};
use std::rc::Rc;

/// The memory of a buffer.  Somebody else may write to it at any moment.
pub trait Memory {
    /// At least the length that was asked for, for as long as this lives.
    fn pixels(&self) -> *const u32;
}

pub(crate) struct Buffer<M> {
    pub id: u32,
    pub width: i32,
    pub height: i32,
    pub stride: usize,
    pub alpha: bool,
    pub memory: M,
}

impl<M: Memory> Buffer<M> {
    pub fn image(&self) -> Image {
        // SAFETY: create_buffer() has checked the size against the memory's
        // with the one who mapped it, and the image does not outlive a call.
        unsafe {
            Image::from_raw(self.memory.pixels(), self.width, self.height, self.stride, self.alpha)
        }
    }
}

/// How much of the screen a window takes by itself.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Fill {
    #[default]
    None,
    Screen,
    Left,
    Right,
}

#[derive(Clone, Copy)]
pub(crate) struct Commit {
    pub seq: u64,
    /// The frame it went out with, 0 until there is one.
    pub frame: u64,
}

/// The least a window may be made.
pub(crate) const MIN: (i32, i32) = (160, 24);
/// How far a new window rises while it appears.
const RISE: f32 = 18.0;

pub(crate) struct Window<M> {
    /// None: the client has gone, the picture is fading.
    pub client: Option<ClientId>,
    pub id: u32,
    /// How it looked when its client went: active, and hung.
    pub last: (bool, bool),
    pub title: String,
    /// The pieces of a title that have come so far.
    pub spelled: Vec<u8>,
    pub label: Label,
    /// The buffer on the screen; None until the first commit.
    pub buffer: Option<Rc<Buffer<M>>>,
    /// Told by Damage, not committed yet.
    pub pending: Damage,
    /// Committed; to be answered with Shown.
    pub commit: Option<Commit>,

    /// The content's place, when all movement has ended.
    pub place: Rect,
    pub fill: Fill,
    /// Its place before it filled anything.
    pub restore: Rect,
    /// The way there: x, y, width, height.
    way: Option<[Spring; 4]>,
    /// From 0 to 1 while it appears, to 0 while it goes.
    fade: Option<Spring>,
    /// Where it is on the screen now, and how much of it is there.
    pub drawn: Rect,
    pub opacity: u32,

    /// It was here before the server fell: its place among the others then,
    /// and whether the keyboard was its.
    pub returns: Option<u32>,
    pub wants_focus: bool,

    pub min: (i32, i32),
    pub max: (i32, i32),
    /// The last size asked for with Resize, its serial, and the serial of the
    /// last that the client has obeyed.
    pub asked: (i32, i32),
    pub serial: u32,
    pub obeyed: u32,
}

impl<M: Memory> Window<M> {
    pub fn new(client: ClientId, id: u32, place: Rect) -> Window<M> {
        Window {
            client: Some(client),
            id,
            last: (false, false),
            title: String::new(),
            spelled: Vec::new(),
            label: Label::default(),
            buffer: None,
            pending: Damage::default(),
            commit: None,
            place,
            fill: Fill::None,
            restore: place,
            way: None,
            fade: None,
            drawn: place,
            opacity: 0,
            returns: None,
            wants_focus: false,
            min: MIN,
            max: (i32::MAX, i32::MAX),
            asked: (place.w, place.h),
            serial: 0,
            obeyed: 0,
        }
    }

    pub fn is(&self, client: ClientId, id: u32) -> bool {
        self.client == Some(client) && self.id == id
    }

    /// Somebody can see it and do something with it.
    pub fn live(&self) -> bool {
        self.client.is_some() && self.buffer.is_some()
    }

    /// It has no edge and no shadow; one on its way there still has them.
    pub fn flat(&self) -> bool {
        self.fill != Fill::None && self.way.is_none() && self.fade.is_none()
    }

    pub fn extent(&self) -> Rect {
        if self.buffer.is_none() {
            return Rect::default();
        }
        paint::extent(self.drawn, self.flat())
    }

    pub fn can_resize(&self) -> bool {
        self.min != self.max
    }

    /// The nearest size to (w, h) that it may have.
    pub fn allowed(&self, w: i32, h: i32) -> (i32, i32) {
        // A maximum below the minimum is a mistake; the minimum wins.
        (w.min(self.max.0).max(self.min.0), h.min(self.max.1).max(self.min.1))
    }

    /// Be there at once: a hand moves it.
    pub fn put(&mut self, place: Rect) {
        self.place = place;
        self.way = None;
        self.drawn = place;
    }

    /// Go there.
    pub fn send(&mut self, place: Rect, now: u64) {
        self.place = place;
        let to = [place.x, place.y, place.w, place.h].map(|v| v as f32);
        match &mut self.way {
            Some(way) => way.iter_mut().zip(to).for_each(|(s, v)| s.aim(v, now)),
            None => {
                let d = self.drawn;
                let from = [d.x, d.y, d.w, d.h].map(|v| v as f32);
                self.way = Some(std::array::from_fn(|i| Spring::new(from[i], to[i], now)));
            }
        }
    }

    pub fn appear(&mut self, now: u64) {
        self.fade = Some(Spring::new(0.0, 1.0, now));
        self.step(now);
    }

    pub fn vanish(&mut self, now: u64) {
        self.client = None;
        self.commit = None;
        match &mut self.fade {
            Some(f) => f.aim(0.0, now),
            None => self.fade = Some(Spring::new(1.0, 0.0, now)),
        }
    }

    pub fn moves(&self) -> bool {
        self.way.is_some() || self.fade.is_some()
    }

    /// What the springs say of this moment.  False when it has faded away.
    pub fn step(&mut self, now: u64) -> bool {
        if self.way.is_some_and(|w| w.iter().all(|s| s.rests(0.5, now))) {
            self.way = None;
        }
        self.drawn = match &self.way {
            None => self.place,
            Some(way) => {
                // The sides, not the sizes, are rounded: they do not tremble.
                let [x, y, w, h] = way.map(|s| s.at(now));
                let (left, top) = (x.round() as i32, y.round() as i32);
                let (right, bottom) = ((x + w).round() as i32, (y + h).round() as i32);
                Rect::new(left, top, (right - left).max(MIN.0), (bottom - top).max(MIN.1))
            }
        };
        self.opacity = 255;
        if let Some(f) = self.fade {
            if f.rests(0.01, now) {
                self.fade = None;
                return self.client.is_some();
            }
            let much = f.at(now).clamp(0.0, 1.0);
            self.opacity = (much * 255.0) as u32;
            self.drawn.y += ((1.0 - much) * RISE) as i32;
        }
        true
    }
}
