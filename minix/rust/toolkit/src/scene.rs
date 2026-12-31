//! A picture as a list of what is in it.  A new one is compared with the last,
//! and only where they differ is anything drawn.

use crate::icon::Icon;
use meecho_raster::shape::{coverage, round_rect};
use meecho_raster::{fade, over, premultiply, Canvas, Damage, Image, Rect, Stencil};
use meecho_text::{Face, Font};
use std::cell::RefCell;
use std::collections::{HashMap, VecDeque};
use std::hash::{Hash, Hasher};
use std::rc::Rc;
use std::sync::atomic::{AtomicU64, Ordering};

/// The kinds of letters there are.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Style {
    Small,
    Body,
    Bold,
    Title,
    /// All letters of one width, nine pixels.
    Code,
}

/// Colours of shapes are premultiplied, those of text and icons are straight
/// with the opacity above them.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub(crate) enum Shape {
    /// What is under everything: it replaces what is there, clear or not.
    Ground(u32),
    Fill(u32),
    Round { radius: i32, color: u32 },
    Ring { radius: i32, color: u32 },
    Text { style: Style, color: u32, text: Box<str> },
    Icon { icon: Icon, color: u32 },
    Shadow { opacity: u32 },
    Picture { picture: Picture, opacity: u32 },
}

/// Pixels of a program's own making, drawn once and then shown wherever it
/// likes.  A copy is the same picture.
#[derive(Clone)]
pub struct Picture {
    id: u64,
    pixels: Rc<[u32]>,
    width: i32,
    height: i32,
    alpha: bool,
}

impl Picture {
    /// `draw` finds it black, or clear if it has `alpha`.
    pub fn new(width: i32, height: i32, alpha: bool, draw: impl FnOnce(&mut Canvas)) -> Picture {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        let (width, height) = (width.max(0), height.max(0));
        let mut pixels = vec![0; width as usize * height as usize];
        if let Some(mut c) = Canvas::new(&mut pixels, width, height, width as usize) {
            draw(&mut c);
        }
        let id = NEXT.fetch_add(1, Ordering::Relaxed);
        Picture { id, pixels: pixels.into(), width, height, alpha }
    }

    pub fn width(&self) -> i32 {
        self.width
    }

    pub fn height(&self) -> i32 {
        self.height
    }
}

impl PartialEq for Picture {
    fn eq(&self, o: &Picture) -> bool {
        self.id == o.id
    }
}

impl Eq for Picture {}

impl Hash for Picture {
    fn hash<H: Hasher>(&self, h: &mut H) {
        self.id.hash(h);
    }
}

impl std::fmt::Debug for Picture {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "Picture {}: {}x{}", self.id, self.width, self.height)
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub(crate) struct Op {
    pub place: Rect,
    /// Nothing of it is drawn outside, whatever it is.
    pub clip: Rect,
    pub shape: Shape,
}

/// Where a picture of `new` is not the one of `old`.  What is in both, in the
/// same order, is the same in both.
pub(crate) fn compare(old: &[Op], new: &[Op], damage: &mut Damage) {
    let same = old.iter().zip(new).take_while(|(a, b)| a == b).count();
    let (old, new) = (&old[same..], &new[same..]);
    let same = old.iter().rev().zip(new.iter().rev()).take_while(|(a, b)| a == b).count();
    let (old, new) = (&old[..old.len() - same], &new[..new.len() - same]);

    let mut places: HashMap<&Op, VecDeque<usize>> = HashMap::new();
    for (i, op) in old.iter().enumerate() {
        places.entry(op).or_default().push_back(i);
    }
    let mut next = 0;
    for op in new {
        let place = places.get_mut(op).and_then(|p| {
            while p.front().is_some_and(|i| *i < next) {
                p.pop_front();
            }
            p.pop_front()
        });
        match place {
            Some(i) => {
                old[next..i].iter().for_each(|gone| damage.add(gone.clip));
                next = i + 1;
            }
            None => damage.add(op.clip),
        }
    }
    old[next..].iter().for_each(|gone| damage.add(gone.clip));
}

/// How far a shadow reaches.
pub(crate) const REACH: i32 = 24;
const SHADOW: i32 = 2 * (REACH + 16) + 1;

/// What it takes to draw: letters, icons, a shadow, each made once.
pub struct Painter {
    faces: [Face; 5],
    icons: HashMap<(Icon, i32), Vec<u8>>,
    shadow: Vec<u32>,
}

const REGULAR: &[u8] = include_bytes!("../../../../external/ofl/inter/dist/Inter-Regular.ttf");
const BOLD: &[u8] = include_bytes!("../../../../external/ofl/inter/dist/Inter-Bold.ttf");
const CODE: &[u8] =
    include_bytes!("../../../../external/ofl/jetbrains-mono/dist/JetBrainsMono-Regular.ttf");

impl Default for Painter {
    fn default() -> Painter {
        let face = |file: &'static [u8], size| {
            Face::new(Font::parse(file).expect("a font of ours"), size)
        };
        let half = SHADOW as f32 / 2.0;
        let shadow = (0..SHADOW * SHADOW)
            .map(|i| {
                let (x, y) = ((i % SHADOW) as f32 + 0.5, (i / SHADOW) as f32 + 0.5);
                let inner = half - REACH as f32;
                let d = round_rect(x, y, half, half, inner, inner, 10.0);
                let t = (1.0 - d.max(0.0) / REACH as f32).max(0.0);
                premultiply(0, (t * t * t * 110.0) as u32)
            })
            .collect();
        Painter {
            faces: [
                face(REGULAR, 12.0),
                face(REGULAR, 14.0),
                face(BOLD, 14.0),
                face(BOLD, 20.0),
                face(CODE, 15.0),
            ],
            icons: HashMap::new(),
            shadow,
        }
    }
}

thread_local! {
    static PAINTER: Rc<RefCell<Painter>> = Rc::default();
}

impl Painter {
    /// The program's one.  A menu that opens finds the letters that the
    /// panel has drawn: to make them all again is what it would wait for.
    pub(crate) fn shared() -> Rc<RefCell<Painter>> {
        PAINTER.with(Rc::clone)
    }

    pub(crate) fn face(&self, style: Style) -> &Face {
        &self.faces[style as usize]
    }

    /// Everything of `ops` that is in `r`.
    pub(crate) fn paint(&mut self, c: &mut Canvas, ops: &[Op], r: Rect) {
        for op in ops {
            let clip = op.clip.intersect(&r);
            if clip.is_empty() {
                continue;
            }
            let p = op.place;
            match &op.shape {
                Shape::Ground(color) => c.fill(p.intersect(&clip), *color),
                Shape::Fill(color) if color >> 24 == 255 => c.fill(p.intersect(&clip), *color),
                Shape::Fill(color) => c.wash(p.intersect(&clip), *color),
                Shape::Round { radius, color } => round(c, p, clip, *radius, *color),
                Shape::Ring { radius, color } => ring(c, p, clip, *radius, *color),
                Shape::Text { style, color, text } => {
                    let face = &mut self.faces[*style as usize];
                    face.draw_faded(c, p.x as f32, p.y, clip, *color & 0xff_ffff, *color >> 24, text);
                }
                Shape::Icon { icon, color } => {
                    let ink = self.icons.entry((*icon, p.w)).or_insert_with(|| icon.coverage(p.w));
                    c.tint(&Stencil::new(ink, p.w), p.x, p.y, clip, *color & 0xff_ffff, *color >> 24);
                }
                Shape::Picture { picture: i, opacity } => {
                    if let Some(image) = Image::new(&i.pixels, i.width, i.height, i.alpha) {
                        c.draw_faded(&image, p.x, p.y, clip, *opacity);
                    }
                }
                Shape::Shadow { opacity } => {
                    if let Some(i) = Image::new(&self.shadow, SHADOW, SHADOW, true) {
                        c.draw_stretched(&i, p, clip, *opacity);
                    }
                }
            }
        }
    }
}

/// The corners a point at a time, the rest in strips.
fn round(c: &mut Canvas, p: Rect, clip: Rect, radius: i32, color: u32) {
    let r = radius.min(p.w / 2).min(p.h / 2).max(0);
    let solid = |c: &mut Canvas, q: Rect| {
        let q = q.intersect(&clip);
        if color >> 24 == 255 { c.fill(q, color) } else { c.wash(q, color) }
    };
    solid(c, Rect::new(p.x, p.y + r, p.w, p.h - 2 * r));
    solid(c, Rect::new(p.x + r, p.y, p.w - 2 * r, r));
    solid(c, Rect::new(p.x + r, p.bottom() - r, p.w - 2 * r, r));
    corners(c, p, clip, r, coverage, color);
}

/// A line of one pixel along the inside of the edge.
fn ring(c: &mut Canvas, p: Rect, clip: Rect, radius: i32, color: u32) {
    let r = radius.min(p.w / 2).min(p.h / 2).max(1);
    for q in [
        Rect::new(p.x + r, p.y, p.w - 2 * r, 1),
        Rect::new(p.x + r, p.bottom() - 1, p.w - 2 * r, 1),
        Rect::new(p.x, p.y + r, 1, p.h - 2 * r),
        Rect::new(p.right() - 1, p.y + r, 1, p.h - 2 * r),
    ] {
        c.wash(q.intersect(&clip), color);
    }
    corners(c, p, clip, r, |d| coverage(d) - coverage(d + 1.0), color);
}

fn corners(c: &mut Canvas, p: Rect, clip: Rect, r: i32, ink: impl Fn(f32) -> u32, color: u32) {
    let (hx, hy) = (p.w as f32 / 2.0, p.h as f32 / 2.0);
    let (cx, cy) = (p.x as f32 + hx, p.y as f32 + hy);
    for (x, y) in [
        (p.x, p.y),
        (p.right() - r, p.y),
        (p.x, p.bottom() - r),
        (p.right() - r, p.bottom() - r),
    ] {
        c.shade(Rect::new(x, y, r, r).intersect(&clip), |x, y, old| {
            let d = round_rect(x as f32 + 0.5, y as f32 + 0.5, cx, cy, hx, hy, r as f32);
            over(fade(color, ink(d)), old)
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn op(x: i32, color: u32) -> Op {
        let r = Rect::new(x, 0, 10, 10);
        Op { place: r, clip: r, shape: Shape::Fill(color) }
    }

    fn changed(old: &[Op], new: &[Op]) -> Vec<Rect> {
        let mut d = Damage::default();
        compare(old, new, &mut d);
        d.rects().to_vec()
    }

    #[test]
    fn only_what_differs() {
        let old: Vec<Op> = (0..9).map(|i| op(i * 100, 1)).collect();
        assert!(changed(&old, &old).is_empty());
        let mut new = old.clone();
        new[2] = op(205, 1);
        new[7] = op(700, 2);
        new.insert(5, op(450, 3));
        let mut at: Vec<i32> = changed(&old, &new).iter().map(|r| r.x).collect();
        at.sort();
        assert_eq!(at, [200, 450, 700]);
        // The other way about, and an order that changes.
        assert_eq!(changed(&new, &old).len(), 3);
        assert_eq!(changed(&[op(0, 1), op(0, 2)], &[op(0, 2), op(0, 1)]).len(), 1);
    }
}
