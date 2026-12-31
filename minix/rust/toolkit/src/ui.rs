//! One pass over a program's interface: the program says what there is, from
//! its own data and every time anew, and is told at once what the user has
//! done to it.  `if ui.button("save", place, "Save") { save() }` is all there
//! is to a button.
//!
//! What must last from one pass to the next is little: which thing has the
//! keyboard, which one the mouse button is held on, how far a movement is.
//! It is kept here under the thing's name.

use crate::icon::Icon;
use crate::keymap::key;
use crate::scene::{compare, Op, Painter, Picture, Shape, Style, REACH};
use crate::theme;
use meecho_display::mods;
use meecho_motion::Spring;
use meecho_raster::{fade, mix, Canvas, Damage, Rect, Scale};
use std::cell::RefCell;
use std::collections::HashMap;
use std::hash::{DefaultHasher, Hash, Hasher};
use std::rc::Rc;

pub type Id = u64;

/// The window itself, below all layers.
const BASE: Id = 0;

/// A key going down, or repeating.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Key {
    /// See `keymap::key`.
    pub key: u32,
    pub mods: u32,
    pub char: Option<char>,
}

impl Key {
    pub fn shift(&self) -> bool {
        self.mods & mods::SHIFT != 0
    }

    pub fn ctrl(&self) -> bool {
        self.mods & mods::CTRL != 0
    }

    /// This key with these of Ctrl, Alt, Shift and Super and no others.
    pub fn is(&self, key: u32, m: u32) -> bool {
        const ALL: u32 = mods::CTRL | mods::ALT | mods::SHIFT | mods::SUPER;
        self.key == key && self.mods & ALL == m
    }
}

/// What has happened since the pass before: one thing at a time.
#[derive(Clone, Copy, Debug, Default)]
pub struct Input {
    pub now: u64,
    /// Where the pointer is, if it is on the window.
    pub pointer: Option<(i32, i32)>,
    /// A button of the mouse and whether this is its first, second... click.
    pub pressed: Option<(u32, u32)>,
    pub released: Option<u32>,
    /// Points to scroll down.
    pub wheel: i32,
    pub key: Option<Key>,
    pub mods: u32,
    /// The window has the keyboard.
    pub focused: bool,
}

/// How the user is dealing with a thing.
#[derive(Clone, Copy, Debug, Default)]
pub struct Touch {
    pub hot: bool,
    pub held: bool,
    /// The left button went down on it: the number of the click.
    pub pressed: Option<u32>,
    /// And up again.
    pub clicked: bool,
    pub right: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Align {
    Left,
    Middle,
    Right,
}

struct Layer {
    id: Id,
    ops: Vec<Op>,
}

/// Movements and numbers that things keep.
struct Kept {
    spring: Spring,
    pass: u64,
}

pub struct Ui {
    pub(crate) input: Input,
    size: (i32, i32),
    scale: Scale,
    pixels: Rect,
    painter: Rc<RefCell<Painter>>,

    layers: Vec<Layer>,
    current: usize,
    clip: Rect,
    /// Of 255, for what is coming or going.
    opacity: u32,
    seeds: Vec<Id>,

    /// The layer above all others in the pass before: it alone hears.
    top: Id,
    /// Which thing has the keyboard, for each layer there is.
    focus: HashMap<Id, Id>,
    /// Those that could have it, in this pass, in their order.
    order: Vec<Id>,
    active: Option<Id>,
    active_seen: bool,
    kept: HashMap<Id, Kept>,
    pub(crate) numbers: HashMap<Id, (i32, u64)>,
    pass: u64,

    /// When to have another pass without anything happening.
    wake: Option<u64>,
    shown: Vec<Op>,
    /// Cut or copied in this pass, for the program's connection to take.
    pub(crate) copied: Option<String>,
    /// Who has asked for the text in the clipboard, and for whom it is here.
    pub(crate) asks: Option<Id>,
    pub(crate) pasted: Option<(Id, Rc<str>)>,
    pub(crate) can_paste: bool,
    quit: bool,
    ground: u32,
}

impl Default for Ui {
    fn default() -> Ui {
        Ui::at_scale(theme::scale())
    }
}

impl Ui {
    /// A surface at a fixed scale. Ui::default uses MEECHO_SCALE.
    pub fn at_scale(scale: Scale) -> Ui {
        Ui {
            scale,
            pixels: Rect::default(),
            input: Input::default(),
            size: (0, 0),
            painter: Painter::shared(scale),
            layers: Vec::new(),
            current: 0,
            clip: Rect::default(),
            opacity: 255,
            seeds: vec![1],
            top: BASE,
            focus: HashMap::new(),
            order: Vec::new(),
            active: None,
            active_seen: false,
            kept: HashMap::new(),
            numbers: HashMap::new(),
            pass: 0,
            wake: None,
            shown: Vec::new(),
            copied: None,
            asks: None,
            pasted: None,
            can_paste: false,
            quit: false,
            ground: theme::BACK,
        }
    }
}

/// A pass and what is made of it.
impl Ui {
    /// From the next pass on.  What is on the surface is out of date then.
    pub(crate) fn set_scale(&mut self, scale: Scale) {
        (self.scale, self.painter) = (scale, Painter::shared(scale));
    }

    /// Size and pointer arrive in surface pixels. The application sees
    /// points throughout, including the distance scrolled per wheel notch.
    pub fn pass(&mut self, mut input: Input, size: (i32, i32), f: impl FnOnce(&mut Ui)) {
        self.pixels = Rect::new(0, 0, size.0, size.1);
        let size = (self.scale.points(size.0), self.scale.points(size.1));
        input.pointer = input.pointer.map(|(x, y)| (self.scale.point(x), self.scale.point(y)));
        self.pass += 1;
        (self.input, self.size, self.wake) = (input, size, None);
        self.layers = vec![Layer { id: BASE, ops: Vec::new() }];
        (self.current, self.clip, self.opacity) = (0, self.area(), 255);
        self.order.clear();
        self.active_seen = false;
        let area = self.area();
        self.put(area, area, Shape::Ground(self.ground));
        f(self);
        self.pasted = None;

        if !self.active_seen || input.released == Some(1) {
            self.active = None;
        }
        // The layer that was on top when the keys were given out.
        let old_top = self.top;
        self.top = self.layers.last().map_or(BASE, |l| l.id);
        let layers = &self.layers;
        self.focus.retain(|layer, _| layers.iter().any(|l| l.id == *layer));
        if old_top != self.top {
            // This pass drew focus and hover for the previous top layer.
            // If release and Enter arrived in one frame, there may be no
            // further event after a dialog closes. Redraw the exposed layer.
            self.wake_at(input.now);
        } else {
            let at = self.focus.get(&old_top).and_then(|f| self.order.iter().position(|o| o == f));
            if at.is_none() {
                self.focus.remove(&old_top);
            }
            let n = self.order.len();
            let tab = self.input.key.filter(|k| k.key == key::TAB && !k.ctrl() && n > 0);
            if let Some(k) = tab {
                let next = match at {
                    None => 0,
                    Some(i) if k.shift() => (i + n - 1) % n,
                    Some(i) => (i + 1) % n,
                };
                self.focus.insert(old_top, self.order[next]);
            }
        }
        let pass = self.pass;
        self.kept.retain(|_, k| k.pass == pass);
        self.numbers.retain(|_, n| n.1 == pass);
    }

    /// Compare what the last pass said with what was drawn last, and take it
    /// as drawn.
    pub fn compare(&mut self, damage: &mut Damage) {
        let ops: Vec<Op> = self.layers.drain(..).flat_map(|l| l.ops).collect();
        compare(&self.shown, &ops, damage);
        self.shown = ops;
    }

    /// Draw the part `r` of the picture.
    pub fn paint(&mut self, c: &mut Canvas, r: Rect) {
        self.painter.borrow_mut().paint(c, &self.shown, r);
    }

    /// When the next pass is due even if nothing happens; a time that has
    /// passed means with the next frame.
    pub fn wake(&self) -> Option<u64> {
        self.wake
    }

    pub(crate) fn is_quit(&self) -> bool {
        self.quit
    }
}

/// What a program asks and says.
impl Ui {
    /// The whole window.
    pub fn area(&self) -> Rect {
        Rect::new(0, 0, self.size.0, self.size.1)
    }

    /// Microseconds, of the clock of `meecho_display::now`.
    pub fn now(&self) -> u64 {
        self.input.now
    }

    pub fn wake_at(&mut self, time: u64) {
        self.wake = Some(self.wake.map_or(time, |w| w.min(time)));
    }

    /// What everything stands on, premultiplied: of a picture with alpha it
    /// need not be opaque.
    pub fn set_ground(&mut self, color: u32) {
        self.ground = color;
    }

    /// The program ends after this pass.
    pub fn quit(&mut self) {
        self.quit = true;
    }

    /// Text cut or copied, for all programs.  Only in answer to a key or a
    /// button: at other times it is not taken.
    pub fn set_clipboard(&mut self, text: &str) {
        if !text.is_empty() {
            self.copied = Some(text.into());
        }
    }

    /// Whether there is something to paste.
    pub fn can_paste(&self) -> bool {
        self.can_paste
    }

    /// The user wants the clipboard's text in the thing of this name.  It gets
    /// it by `pasted` in the next pass, before anything that happens later; or
    /// not at all, if there is none.
    pub fn ask_paste(&mut self, id: Id) {
        self.asks = Some(id);
    }

    /// The text that this thing has asked for.
    pub fn pasted(&mut self, id: Id) -> Option<Rc<str>> {
        self.pasted.take_if(|p| p.0 == id).map(|p| p.1)
    }

    /// For a program that is run without a server, in a test: it has a
    /// clipboard of its own.  True: another pass is to follow, with the text.
    pub fn clip_alone(&mut self) -> bool {
        self.can_paste = self.copied.is_some();
        self.pasted = self.asks.take().and_then(|id| Some((id, self.copied.as_deref()?.into())));
        self.pasted.is_some()
    }

    /// The number a name stands for.  Names must differ among those of one
    /// `within`.
    pub fn id(&self, name: impl Hash) -> Id {
        let mut h = DefaultHasher::new();
        (self.seeds.last(), name).hash(&mut h);
        h.finish().max(1)
    }

    /// Names in `f` are apart from the same names elsewhere.
    pub fn within<R>(&mut self, name: impl Hash, f: impl FnOnce(&mut Ui) -> R) -> R {
        let id = self.id(name);
        self.seeds.push(id);
        let r = f(self);
        self.seeds.pop();
        r
    }

    /// Whether this layer hears the mouse and the keys.
    pub fn listens(&self) -> bool {
        self.layers[self.current].id == self.top
    }

    /// The key, if it is one that `f` wants: it is gone then.  Shortcuts of
    /// the whole program are asked for last, after every field that might
    /// have a better use for them.
    pub fn key(&mut self, f: impl FnOnce(&Key) -> bool) -> Option<Key> {
        if !self.listens() {
            return None;
        }
        let k = self.input.key.filter(|k| f(k))?;
        self.input.key = None;
        Some(k)
    }

    pub fn shortcut(&mut self, key: u32, m: u32) -> bool {
        self.key(|k| k.is(key, m)).is_some()
    }

    /// What the mouse does to `r`, which is named `id`.
    pub fn touch(&mut self, id: Id, r: Rect) -> Touch {
        let mine = self.active == Some(id);
        self.active_seen |= mine;
        let r = r.intersect(&self.clip);
        let over = self.input.pointer.is_some_and(|(x, y)| r.has(x, y)) && self.listens();
        let hot = over && (mine || self.active.is_none());
        let mut t = Touch { hot, held: mine, ..Touch::default() };
        match self.input.pressed {
            Some((1, clicks)) if hot && !mine => {
                (self.active, self.active_seen) = (Some(id), true);
                (t.held, t.pressed) = (true, Some(clicks));
            }
            Some((2, _)) if hot => t.right = true,
            _ => {}
        }
        if self.input.released == Some(1) && mine {
            t.held = false;
            t.clicked = over;
        }
        t
    }

    /// Where the pointer is, if it is on the window.
    pub fn pointer(&self) -> Option<(i32, i32)> {
        self.input.pointer
    }

    /// The modifiers that are down, `mods`.
    pub fn mods(&self) -> u32 {
        self.input.mods
    }

    /// The wheel over `r`, for one that does not `scroll`: points down.
    pub fn wheel(&mut self, r: Rect) -> i32 {
        let over = self.listens() && self.pointer().is_some_and(|(x, y)| r.has(x, y));
        if over { std::mem::take(&mut self.input.wheel) } else { 0 }
    }

    /// Say that `id` can have the keyboard; whether it has it.
    pub fn takes_focus(&mut self, id: Id) -> bool {
        if self.listens() {
            self.order.push(id);
        }
        self.has_focus(id)
    }

    pub fn has_focus(&self, id: Id) -> bool {
        self.focus.get(&self.layers[self.current].id) == Some(&id)
    }

    /// Give the keyboard to a thing of this layer.
    pub fn set_focus(&mut self, id: Id) {
        self.focus.insert(self.layers[self.current].id, id);
    }

    /// Nothing in this layer has had the keyboard yet.
    pub fn is_unfocused(&self) -> bool {
        !self.focus.contains_key(&self.layers[self.current].id)
    }

    /// The window has the keyboard, and this layer: cursors blink.
    pub fn is_live(&self) -> bool {
        self.input.focused && self.listens()
    }

    /// A number on its way to `target`: it is there at first.
    pub fn moving(&mut self, id: Id, target: f32) -> f32 {
        self.moving_from(id, target, target)
    }

    /// The same, but it begins at `from`.
    pub fn moving_from(&mut self, id: Id, from: f32, target: f32) -> f32 {
        let (now, pass) = (self.input.now, self.pass);
        let k = self.kept.entry(id).or_insert(Kept { spring: Spring::new(from, target, now), pass });
        k.pass = pass;
        if k.spring.target() != target {
            k.spring.aim(target, now);
        }
        if k.spring.rests(0.004, now) {
            return target;
        }
        let v = k.spring.at(now);
        self.wake_at(now);
        v
    }

    /// A number that a thing keeps as long as it is there.
    pub(crate) fn number(&mut self, id: Id, first: i32) -> i32 {
        let n = self.numbers.entry(id).or_insert((first, 0));
        n.1 = self.pass;
        n.0
    }

    pub(crate) fn set_number(&mut self, id: Id, n: i32) {
        self.numbers.insert(id, (n, self.pass));
    }
}

/// Drawing.
impl Ui {
    fn put(&mut self, place: Rect, clip: Rect, shape: Shape) {
        let clip = clip.intersect(&self.clip);
        if !clip.is_empty() && self.opacity > 0 {
            // Compare, damage and rasterise in the same coordinate system.
            let place = self.scale.rect(place);
            let clip = self.scale.rect(clip).intersect(&self.pixels);
            self.layers[self.current].ops.push(Op { place, clip, shape });
        }
    }

    fn tone(&self, color: u32) -> u32 {
        if self.opacity == 255 { color } else { fade(color, self.opacity) }
    }

    /// Of a straight colour.
    fn ink(&self, color: u32) -> u32 {
        self.opacity << 24 | color & 0xff_ffff
    }

    /// Nothing that `f` draws is outside of `r`, and nothing there is hot.
    pub fn clipped<R>(&mut self, r: Rect, f: impl FnOnce(&mut Ui) -> R) -> R {
        let old = self.clip;
        self.clip = old.intersect(&r);
        let v = f(self);
        self.clip = old;
        v
    }

    /// The part of the window that is not cut off here.
    pub fn visible(&self) -> Rect {
        self.clip
    }

    /// Colours of areas are premultiplied: `theme::solid` and `theme::sheer`
    /// make them.
    pub fn fill(&mut self, r: Rect, color: u32) {
        let color = self.tone(color);
        self.put(r, r, Shape::Fill(color));
    }

    pub fn round(&mut self, r: Rect, radius: i32, color: u32) {
        let color = self.tone(color);
        self.put(r, r, Shape::Round { radius, color });
    }

    /// A line around the inside of `r`.
    pub fn ring(&mut self, r: Rect, radius: i32, color: u32) {
        let color = self.tone(color);
        self.put(r, r, Shape::Ring { radius, color });
    }

    pub fn shadow(&mut self, r: Rect) {
        let r = r.inset(-REACH).moved(0, 6);
        let opacity = self.opacity;
        self.put(r, r, Shape::Shadow { opacity });
    }

    /// With its corner at (x, y); colours of text and icons are 0xRRGGBB.
    pub fn picture(&mut self, x: i32, y: i32, p: &Picture) {
        let r = Rect::new(x, y, p.width(), p.height());
        let opacity = self.opacity;
        self.put(r, r, Shape::Picture { picture: p.clone(), opacity });
    }

    pub fn icon(&mut self, r: Rect, size: i32, icon: Icon, color: u32) {
        let (r, color) = (r.middle(size, size), self.ink(color));
        self.put(r, r, Shape::Icon { icon, color });
    }

    pub fn width(&self, style: Style, text: &str) -> i32 {
        self.painter.borrow().face(style).width(text).ceil() as i32
    }

    pub fn line_height(&self, style: Style) -> i32 {
        self.painter.borrow().face(style).height()
    }

    /// The place between two letters of `text` nearest to `x` points.
    pub fn hit(&self, style: Style, text: &str, x: i32) -> usize {
        self.painter.borrow().face(style).hit(text, x as f32)
    }

    /// A line of text as it is, its corner at (x, y).
    pub fn text(&mut self, x: i32, y: i32, style: Style, color: u32, text: &str) {
        if text.is_empty() {
            return;
        }
        let r = Rect::new(x, y, self.width(style, text), self.line_height(style));
        let color = self.ink(color);
        // Letters may lean out a little.
        let clip = Rect::new(r.x - 2, r.y, r.w + 4, r.h);
        self.put(r, clip, Shape::Text { style, color, text: text.into() });
    }

    /// A line in the middle of the height of `r`, cut with "…" if it is wider.
    pub fn label(&mut self, r: Rect, style: Style, color: u32, align: Align, text: &str) {
        let text = self.painter.borrow().face(style).fit(text, r.w as f32).into_owned();
        let x = match align {
            Align::Left => r.x,
            Align::Middle => r.x + (r.w - self.width(style, &text)) / 2,
            Align::Right => r.right() - self.width(style, &text),
        };
        self.text(x, r.y + (r.h - self.line_height(style)) / 2, style, color, &text);
    }

    pub fn wrap<'a>(&self, style: Style, text: &'a str, width: i32) -> Vec<&'a str> {
        self.painter.borrow().face(style).wrap(text, width as f32)
    }

    /// Text in as many lines as it takes; how high it is.
    pub fn paragraph(&mut self, r: Rect, style: Style, color: u32, text: &str) -> i32 {
        let line = self.line_height(style) + 3;
        let lines = self.wrap(style, text, r.w);
        for (i, l) in lines.iter().enumerate() {
            self.text(r.x, r.y + i as i32 * line, style, color, l);
        }
        lines.len() as i32 * line
    }

    /// `a` when `t` is 0, `b` when it is 1; both straight.
    pub fn between(a: u32, b: u32, t: f32) -> u32 {
        mix(a, b, (t.clamp(0.0, 1.0) * 256.0) as u32)
    }

    /// What `f` draws is above everything else, and while it is there it
    /// alone hears the mouse and the keys.  It comes in softly.
    pub fn layer<R>(&mut self, name: impl Hash, f: impl FnOnce(&mut Ui, f32) -> R) -> R {
        let id = self.id(name);
        let t = self.moving_from(id, 0.0, 1.0);
        let old = (self.current, self.clip, self.opacity);
        self.layers.push(Layer { id, ops: Vec::new() });
        self.current = self.layers.len() - 1;
        (self.clip, self.opacity) = (self.area(), (t * 255.0) as u32);
        self.seeds.push(id);
        let r = f(self, t);
        self.seeds.pop();
        (self.current, self.clip, self.opacity) = old;
        r
    }
}
