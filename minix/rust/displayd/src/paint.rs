//! What the server draws around a client's picture: the title bar, the edge,
//! the shadow.  The slow part, distances and blurs, is done once when the
//! server starts; a frame is then put together by copying and blending.

use crate::picture::{glass, Picture};
use meecho_palette as palette;
use meecho_raster::shape::{coverage, round_rect, segment};
use meecho_raster::{fade, premultiply, Canvas, Image, Rect, Scale, Stencil};
use meecho_text::{Face, Font};
use std::cell::Cell;

thread_local! {
    /// The server is one thread, and a test has a desktop of its own.
    static SCALE: Cell<Scale> = Cell::new(Scale::parse(&std::env::var("MEECHO_SCALE").unwrap_or_default()));
}

/// What the desktop is drawn in, MEECHO_SCALE until the user chooses.  All
/// frame geometry, including the compositor's hit tests, uses this grid.
pub fn scale() -> Scale {
    SCALE.get()
}

/// What has been made for the scale before is wrong then: `Decor::rescale`.
pub fn set_scale(scale: Scale) {
    SCALE.set(scale);
}

pub fn px(points: i32) -> i32 {
    scale().px(points)
}

/// Height of a title bar in points.
pub const BAR: i32 = 34;

pub fn bar_height() -> i32 {
    px(BAR)
}

/// Space for a scaled window's content, leaving its edges on screen.
pub fn room(work: Rect) -> (i32, i32) {
    (work.w - 2 * EDGE, work.h - bar_height() - EDGE)
}

/// The edge, a line around bar and content.
pub const EDGE: i32 = 1;
/// How round the corners are.
const ROUND: i32 = 10;
/// How far a shadow reaches, and how much lower than its window it lies.
const REACH: i32 = 34;
const DROP: i32 = 9;
/// A title bar button: its width, and the disc behind it.
const BUTTON: i32 = 38;
const DISC: i32 = 26;
const ICON: i32 = 16;
const TITLE_SIZE: f32 = 14.0;
const TITLE_LEFT: i32 = 14;

/// The parts of a window that are the server's to act on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Button {
    Minimise,
    Maximise,
    Close,
}

/// From the corner.
const BUTTONS: [Button; 3] = [Button::Close, Button::Maximise, Button::Minimise];

/// Which buttons there are besides the one that closes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Can {
    pub maximise: bool,
    pub minimise: bool,
}

impl Can {
    fn has(self, b: Button) -> bool {
        match b {
            Button::Close => true,
            Button::Maximise => self.maximise,
            Button::Minimise => self.minimise,
        }
    }

    pub fn buttons(self) -> i32 {
        1 + self.maximise as i32 + self.minimise as i32
    }
}

/// What is around a client's picture.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Frame {
    /// A bar, an edge, a shadow.
    Window,
    /// A bar alone: it fills the screen or a side of it.
    Flat,
    /// An edge and a shadow, and frosted glass under the picture: a menu.
    Card,
    /// Nothing but the glass: the panel.
    Strip,
}

impl Frame {
    fn bar(self) -> i32 {
        if self.is_bare() { 0 } else { bar_height() }
    }

    fn edge(self) -> i32 {
        if self.is_flat() { 0 } else { EDGE }
    }

    fn round(self) -> i32 {
        if self.is_flat() { 0 } else { px(ROUND) }
    }

    fn is_flat(self) -> bool {
        matches!(self, Frame::Flat | Frame::Strip)
    }

    fn is_bare(self) -> bool {
        matches!(self, Frame::Card | Frame::Strip)
    }
}

/// A shape made once.
struct Mask {
    coverage: Vec<u8>,
    width: i32,
}

impl Mask {
    fn make(width: i32, height: i32, f: impl Fn(f32, f32) -> f32) -> Mask {
        let pixels = (0..height).flat_map(|y| (0..width).map(move |x| (x, y)));
        let coverage = pixels.map(|(x, y)| coverage(f(x as f32 + 0.5, y as f32 + 0.5)) as u8);
        Mask { coverage: coverage.collect(), width }
    }

    /// Evaluate the vector outline in points, but coverage in pixels.
    fn icon(f: impl Fn(f32, f32) -> f32) -> Mask {
        let k = scale().factor();
        Mask::make(px(ICON), px(ICON), |x, y| k * f(x / k, y / k))
    }

    fn stencil(&self) -> Stencil<'_> {
        Stencil::new(&self.coverage, self.width)
    }
}

/// A title, drawn.
#[derive(Default)]
pub struct Label {
    coverage: Vec<u8>,
    width: i32,
    /// What it was made of.
    text: String,
    room: i32,
}

impl Label {
    pub fn text(&self) -> &str {
        &self.text
    }
}

/// Everything a window looks like; the desk knows where it is and why.
pub struct Look<'a> {
    /// The client's picture and where its corner is.
    pub image: Option<Image>,
    /// The part of the window that is the client's.
    pub content: Rect,
    pub label: &'a Label,
    pub frame: Frame,
    pub active: bool,
    /// The program does not answer.
    pub hung: bool,
    pub maximised: bool,
    /// The buttons there are, and the one that the pointer is on.
    pub can: Can,
    pub hot: Option<(Button, bool)>,
    pub opacity: u32,
}

/// The window with its frame, around the content.
pub fn outer(content: Rect, frame: Frame) -> Rect {
    let (e, bar) = (frame.edge(), frame.bar());
    let top = bar.max(e);
    Rect::new(content.x - e, content.y - top, content.w + 2 * e, content.h + top + e)
}

/// The content of a window that fills `r`.
pub fn filling(r: Rect) -> Rect {
    Rect::new(r.x, r.y + bar_height(), r.w, r.h - bar_height())
}

/// All that a window touches, the shadow with it.
pub fn extent(content: Rect, frame: Frame) -> Rect {
    let o = outer(content, frame);
    if frame.is_flat() { o } else { spread(o) }
}

fn spread(o: Rect) -> Rect {
    Rect::new(o.x - px(REACH), o.y - px(REACH), o.w + 2 * px(REACH), o.h + 2 * px(REACH) + px(DROP))
}

/// All that the title bar's things are drawn on: in a window that is too narrow
/// for its buttons that is the edge too.
pub fn bar(content: Rect) -> Rect {
    Rect::new(content.x - EDGE, content.y - bar_height(), content.w + 2 * EDGE, bar_height())
}

/// Where a button is, the way out in the corner.
pub fn button(content: Rect, b: Button, can: Can) -> Rect {
    if !can.has(b) {
        return Rect::default();
    }
    let n = BUTTONS.iter().take_while(|o| **o != b).filter(|o| can.has(**o)).count() as i32;
    Rect::new(content.right() - px(4) - (n + 1) * px(BUTTON), content.y - bar_height(), px(BUTTON), bar_height())
}

pub fn button_at(content: Rect, can: Can, x: i32, y: i32) -> Option<Button> {
    BUTTONS.into_iter().find(|b| button(content, *b, can).has(x, y))
}

pub struct Decor {
    pub background: Picture,
    /// The background out of focus: the bar of the active window.
    glass: Picture,
    /// Shadows and edges, active and not, to be stretched.
    shadows: [Picture; 2],
    edges: [Picture; 2],
    /// The four rounded corners: top left, top right, bottom left and right.
    corners: [Mask; 4],
    disc: Mask,
    close: Mask,
    maximise: Mask,
    minimise: Mask,
    restore: Mask,
    face: Face,
}

impl Decor {
    pub fn new(width: i32, height: i32) -> Decor {
        let background = crate::picture::background(width, height);
        Decor::around(glass(&background), background)
    }

    /// Everything but the background anew, in the scale there is now.
    pub fn rescale(&mut self) {
        let nothing = || Picture::make(1, 1, false, |_, _| 0);
        let glass = std::mem::replace(&mut self.glass, nothing());
        let background = std::mem::replace(&mut self.background, nothing());
        *self = Decor::around(glass, background);
    }

    fn around(glass: Picture, background: Picture) -> Decor {
        let r = px(ROUND) as f32;
        let corner = |right: bool, bottom: bool| {
            Mask::make(px(ROUND), px(ROUND), |x, y| {
                let (x, y) = (if right { r - x } else { x }, if bottom { r - y } else { y });
                round_rect(x, y, 2.0 * r, 2.0 * r, 2.0 * r, 2.0 * r, r)
            })
        };
        let line = |x: f32, y: f32, ends: &[(f32, f32)]| {
            let d = ends.windows(2).map(|e| segment(x, y, e[0], e[1]));
            d.fold(f32::MAX, f32::min) - 0.6
        };
        let square = |x: f32, y: f32, cx: f32, cy: f32, h: f32| {
            round_rect(x, y, cx, cy, h, h, 1.5).abs() - 0.6
        };
        let font: &[u8] = include_bytes!("../../../../external/ofl/inter/dist/Inter-Regular.ttf");
        let font = Font::parse(font).expect("Inter is a font");
        Decor {
            glass,
            background,
            shadows: [shadow(px(24) as f32, 84.0), shadow(px(REACH) as f32, 150.0)],
            edges: [edge(palette::LINE, 200), edge(palette::DIM, 220)],
            corners: [corner(false, false), corner(true, false), corner(false, true), corner(true, true)],
            disc: Mask::make(px(DISC), px(DISC), |x, y| {
                let c = px(DISC) as f32 / 2.0;
                round_rect(x, y, c, c, c, c, c)
            }),
            close: Mask::icon(|x, y| {
                line(x, y, &[(4.0, 4.0), (12.0, 12.0)]).min(line(x, y, &[(12.0, 4.0), (4.0, 12.0)]))
            }),
            maximise: Mask::icon(|x, y| square(x, y, 8.0, 8.0, 4.5)),
            minimise: Mask::icon(|x, y| line(x, y, &[(3.5, 8.5), (12.5, 8.5)])),
            restore: Mask::icon(|x, y| {
                let behind = line(x, y, &[(6.0, 4.0), (6.0, 3.0), (13.0, 3.0), (13.0, 10.0), (12.0, 10.0)]);
                square(x, y, 6.5, 9.5, 3.5).min(behind)
            }),
            face: Face::new(font, TITLE_SIZE * scale().factor()),
        }
    }

    /// Draw a title for a window so wide, if it is not that already.
    pub fn letter(&mut self, l: &mut Label, title: &str, content_width: i32, buttons: i32) {
        let room = (content_width - px(TITLE_LEFT) - px(8) - buttons * px(BUTTON)).max(0);
        let natural = self.face.width(title).ceil() as i32;
        let room = room.min(natural);
        if l.text == title && l.room == room {
            return;
        }
        let text = self.face.fit(title, room as f32);
        let (w, h) = (self.face.width(&text).ceil() as i32 + 2, self.face.height());
        let mut pixels = vec![0u32; (w * h) as usize];
        if let Some(mut c) = Canvas::new(&mut pixels, w, h, w as usize) {
            self.face.draw(&mut c, 0.0, 0, Rect::new(0, 0, w, h), 0xff_ffff, &text);
        }
        l.coverage = pixels.iter().map(|p| *p as u8).collect();
        (l.width, l.room, l.text) = (w, room, title.into());
    }

    /// The part of a window that hides whatever is under it.
    pub fn opaque(l: &Look) -> Rect {
        let clear = l.image.is_some_and(|i| !i.is_opaque()) && !l.frame.is_bare();
        if l.opacity < 255 || clear {
            return Rect::default();
        }
        let (o, round) = (outer(l.content, l.frame), l.frame.round());
        Rect::new(o.x, o.y + round, o.w, o.h - 2 * round)
    }

    /// The part of a window that is inside `r`.
    pub fn window(&self, c: &mut Canvas, l: &Look, r: Rect) {
        let r = r.intersect(&extent(l.content, l.frame));
        if r.is_empty() || l.opacity == 0 {
            return;
        }
        let o = outer(l.content, l.frame);
        if !l.frame.is_flat() {
            let s = &self.shadows[l.active as usize];
            c.draw_stretched(&s.image(), spread(o), r, l.opacity);
        }
        if l.frame.is_bare() {
            self.card(c, l, o, r);
        } else {
            self.bar(c, l, o, r);
            self.content(c, l, o, r);
        }
        if !l.frame.is_flat() {
            c.draw_stretched(&self.edges[l.active as usize].image(), o, r, l.opacity);
        }
        if l.hung {
            self.veil(c, l, o, r);
        }
    }

    /// The client's picture on glass.
    fn card(&self, c: &mut Canvas, l: &Look, o: Rect, r: Rect) {
        let r = r.intersect(&o);
        let (glass, at) = (self.glass.image(), (l.content.x, l.content.y));
        let picture = l.image.as_ref().map(|i| i.bounds().moved(at.0, at.1).intersect(&l.content));
        let picture = picture.unwrap_or_default();
        for part in body(o, l.frame.round()) {
            let part = part.intersect(&r);
            c.draw_faded(&glass, 0, 0, part, l.opacity);
            if let Some(image) = &l.image {
                c.draw_faded(image, at.0, at.1, part.intersect(&picture), l.opacity);
            }
        }
        if l.frame.is_flat() {
            return;
        }
        for (m, x, y) in self.corners(o) {
            c.draw_masked(&glass, (0, 0), &m.stencil(), x, y, r, l.opacity);
            if let Some(image) = &l.image {
                c.draw_masked(image, at, &m.stencil(), x, y, r.intersect(&picture), l.opacity);
            }
        }
    }

    /// The four corner squares of `o`, each with its shape.
    fn corners(&self, o: Rect) -> impl Iterator<Item = (&Mask, i32, i32)> {
        self.corners.iter().enumerate().map(move |(i, m)| {
            let x = if i % 2 == 0 { o.x } else { o.right() - px(ROUND) };
            let y = if i < 2 { o.y } else { o.bottom() - px(ROUND) };
            (m, x, y)
        })
    }

    fn bar(&self, c: &mut Canvas, l: &Look, o: Rect, r: Rect) {
        let b = Rect::new(o.x, o.y, o.w, bar_height());
        let r = r.intersect(&b);
        if r.is_empty() {
            return;
        }
        let glass = self.glass.image();
        let fill = |c: &mut Canvas, part: Rect| {
            let part = part.intersect(&r);
            if l.active {
                c.draw_faded(&glass, 0, 0, part, l.opacity);
            } else {
                paint(c, part, palette::INK, l.opacity);
            }
        };
        if l.frame.is_flat() {
            fill(c, b);
        } else {
            fill(c, Rect::new(o.x + px(ROUND), o.y, o.w - 2 * px(ROUND), px(ROUND)));
            fill(c, Rect::new(o.x, o.y + px(ROUND), o.w, bar_height() - px(ROUND)));
            for (m, x, y) in self.corners(o).take(2) {
                if l.active {
                    c.draw_masked(&glass, (0, 0), &m.stencil(), x, y, r, l.opacity);
                } else {
                    c.tint(&m.stencil(), x, y, r, palette::INK, l.opacity);
                }
            }
        }

        let label = Stencil::new(&l.label.coverage, l.label.width);
        let color = if l.active { palette::BRIGHT } else { palette::MUTED };
        let y = o.y + (bar_height() - label.height()) / 2;
        c.tint(&label, l.content.x + px(TITLE_LEFT), y, r, color, l.opacity);
        for b in BUTTONS {
            let at = button(l.content, b, l.can);
            let r = r.intersect(&at);
            if r.is_empty() {
                continue;
            }
            let hot = l.hot.filter(|h| h.0 == b);
            let middle = |size: i32| (at.x + (at.w - size) / 2, at.y + (at.h - size) / 2);
            if let Some((_, pressed)) = hot {
                let (x, y) = middle(self.disc.width);
                let (color, much) = match b {
                    Button::Close => (palette::RED, if pressed { 170 } else { 255 }),
                    _ => (palette::BRIGHT, if pressed { 60 } else { 34 }),
                };
                c.tint(&self.disc.stencil(), x, y, r, color, much * l.opacity / 255);
            }
            let icon = match b {
                Button::Close => &self.close,
                Button::Minimise => &self.minimise,
                Button::Maximise if l.maximised => &self.restore,
                Button::Maximise => &self.maximise,
            };
            let color = match b {
                Button::Close if hot.is_some() => palette::INK_DEEP,
                _ if l.active => palette::TEXT,
                _ => palette::MUTED,
            };
            let (x, y) = middle(icon.width);
            c.tint(&icon.stencil(), x, y, r, color, l.opacity);
        }
    }

    fn content(&self, c: &mut Canvas, l: &Look, o: Rect, r: Rect) {
        let below = Rect::new(o.x, o.y + bar_height(), o.w, o.h - bar_height());
        let r = r.intersect(&below);
        if r.is_empty() {
            return;
        }
        // Where the picture is, and the ground where it is not: a client that
        // has not caught up with its size yet.
        let at = (l.content.x, l.content.y);
        let picture = l.image.as_ref().map(|i| i.bounds().moved(at.0, at.1).intersect(&l.content));
        let picture = picture.unwrap_or_default();
        let round = l.frame.round();
        let straight = [
            Rect::new(o.x, below.y, o.w, below.h - round),
            Rect::new(o.x + round, o.bottom() - round, o.w - 2 * round, round),
        ];
        for part in straight {
            let part = part.intersect(&r);
            for bare in around(part, picture) {
                paint(c, bare, palette::SURFACE, l.opacity);
            }
            if let Some(image) = &l.image {
                c.draw_faded(image, at.0, at.1, part.intersect(&picture), l.opacity);
            }
        }
        if l.frame.is_flat() {
            return;
        }
        for (m, x, y) in self.corners(o).skip(2) {
            let square = Rect::new(x, y, px(ROUND), px(ROUND)).intersect(&r);
            for bare in around(square, picture) {
                c.tint(&m.stencil(), x, y, bare, palette::SURFACE, l.opacity);
            }
            if let Some(image) = &l.image {
                c.draw_masked(image, at, &m.stencil(), x, y, square.intersect(&picture), l.opacity);
            }
        }
    }

    /// Dusk over a program that does not answer.
    fn veil(&self, c: &mut Canvas, l: &Look, o: Rect, r: Rect) {
        let much = 130 * l.opacity / 255;
        for part in body(o, l.frame.round()) {
            c.wash(part.intersect(&r), premultiply(palette::INK_DEEP, much));
        }
        if !l.frame.is_flat() {
            for (m, x, y) in self.corners(o) {
                c.tint(&m.stencil(), x, y, r, palette::INK_DEEP, much);
            }
        }
    }
}

/// All of `o` but its corners.
fn body(o: Rect, round: i32) -> [Rect; 3] {
    [
        Rect::new(o.x + round, o.y, o.w - 2 * round, round),
        Rect::new(o.x, o.y + round, o.w, o.h - 2 * round),
        Rect::new(o.x + round, o.bottom() - round, o.w - 2 * round, round),
    ]
}

/// Where a window will be if it is let go: a light over that part.
pub fn preview(c: &mut Canvas, place: Rect, r: Rect, opacity: u32) {
    let inner = Rect::new(place.x + 2, place.y + 2, place.w - 4, place.h - 4);
    c.wash(inner.intersect(&r), fade(premultiply(palette::ACCENT, 52), opacity));
    for line in around(place, inner) {
        c.wash(line.intersect(&r), fade(premultiply(palette::ACCENT, 190), opacity));
    }
}

/// `r` without `hole`: up to four rectangles, of which none is in another.
pub fn around(r: Rect, hole: Rect) -> impl Iterator<Item = Rect> {
    let h = r.intersect(&hole);
    let parts = if h.is_empty() {
        [r, Rect::default(), Rect::default(), Rect::default()]
    } else {
        [
            Rect::new(r.x, r.y, r.w, h.y - r.y),
            Rect::new(r.x, h.bottom(), r.w, r.bottom() - h.bottom()),
            Rect::new(r.x, h.y, h.x - r.x, h.h),
            Rect::new(h.right(), h.y, r.right() - h.right(), h.h),
        ]
    };
    parts.into_iter().filter(|p| !p.is_empty())
}

fn paint(c: &mut Canvas, r: Rect, color: u32, opacity: u32) {
    if opacity == 255 {
        c.fill(r, color | 0xff00_0000);
    } else {
        c.wash(r, premultiply(color, opacity));
    }
}

/// The shadow of a window as small as can be, with nothing under the window
/// itself: it would show through a translucent one.
fn shadow(reach: f32, dark: f32) -> Picture {
    // Straight in the middle, also for the part that lies lower.
    let (reach_px, drop, round) = (px(REACH), px(DROP), px(ROUND));
    let side = 2 * (reach_px + drop + round + px(6)) + 1;
    let (w, h) = ((side - 2 * reach_px) as f32 / 2.0, (side - 2 * reach_px - drop) as f32 / 2.0);
    let (cx, cy) = (side as f32 / 2.0, reach_px as f32 + h);
    let inset = px(4) as f32;
    Picture::make(side, side, true, |x, y| {
        let (x, y) = (x as f32 + 0.5, y as f32 + 0.5);
        let window = coverage(round_rect(x, y, cx, cy, w, h, round as f32)) as f32 / 255.0;
        // One wide and soft, below; one close, that parts edge and ground.
        let d = round_rect(x, y, cx, cy + drop as f32, w - inset, h - inset, round as f32);
        let wide = (1.0 - (d + px(6) as f32) / reach).clamp(0.0, 1.0);
        let d = round_rect(x, y, cx, cy + 1.0, w, h, round as f32);
        let near = (1.0 - d / px(5) as f32).clamp(0.0, 1.0);
        let a = dark * wide * wide + 46.0 * near * near;
        premultiply(0, (a.min(255.0) * (1.0 - window) + 0.5) as u32)
    })
}

/// The line around a window.
fn edge(color: u32, much: u32) -> Picture {
    let side = 2 * px(ROUND) + 1;
    let h = side as f32 / 2.0;
    Picture::make(side, side, true, |x, y| {
        let d = round_rect(x as f32 + 0.5, y as f32 + 0.5, h, h, h, h, px(ROUND) as f32);
        let ring = coverage(d) - coverage(d + EDGE as f32);
        premultiply(color, ring * much / 255)
    })
}
