//! A TrueType file: which glyph a character has, how wide it is and its
//! outline.  A file that is broken gives fewer glyphs, never a fault: every
//! read is checked.

use std::borrow::Cow;

/// Compound glyphs refer to others; a file may do so in a circle.
const MAX_DEPTH: u32 = 4;

/// Bytes that may end sooner than expected, big-endian.
#[derive(Clone, Copy)]
struct Bytes<'a>(&'a [u8]);

impl<'a> Bytes<'a> {
    fn from(&self, at: usize) -> Option<Bytes<'a>> {
        self.0.get(at..).map(Bytes)
    }

    fn u8(&self, at: usize) -> Option<u8> {
        self.0.get(at).copied()
    }

    fn u16(&self, at: usize) -> Option<u16> {
        Some(u16::from_be_bytes(self.0.get(at..at.checked_add(2)?)?.try_into().ok()?))
    }

    fn i16(&self, at: usize) -> Option<i16> {
        self.u16(at).map(|v| v as i16)
    }

    fn u32(&self, at: usize) -> Option<u32> {
        Some(u32::from_be_bytes(self.0.get(at..at.checked_add(4)?)?.try_into().ok()?))
    }
}

/// A point of an outline, in the font's units, y upwards.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Point {
    pub x: f32,
    pub y: f32,
    /// On the curve; else it only pulls at it.
    pub on: bool,
}

pub(crate) type Outline = Vec<Vec<Point>>;

struct Table {
    at: usize,
    len: usize,
}

pub struct Font {
    /// Borrowed if it is a part of the program.
    data: Cow<'static, [u8]>,
    glyf: Table,
    loca: Table,
    hmtx: Table,
    /// The subtable of cmap that is used, and its format.
    cmap: (usize, u16),
    long_loca: bool,
    /// How many glyphs have an advance of their own.
    advances: u16,
    pub(crate) units: f32,
    pub(crate) ascent: f32,
    pub(crate) descent: f32,
}

impl Font {
    /// `None` if this is not a TrueType font with outlines.
    pub fn parse(data: impl Into<Cow<'static, [u8]>>) -> Option<Font> {
        let data = data.into();
        let b = Bytes(&data);
        let table = |tag: &[u8; 4]| {
            let n = b.u16(4)? as usize;
            let entry = (0..n).map(|i| 12 + 16 * i).find(|&e| b.0.get(e..e + 4) == Some(tag))?;
            let t = Table { at: b.u32(entry + 8)? as usize, len: b.u32(entry + 12)? as usize };
            b.0.get(t.at..t.at.checked_add(t.len)?).map(|_| t)
        };
        let (head, hhea) = (b.from(table(b"head")?.at)?, b.from(table(b"hhea")?.at)?);
        let units = head.u16(18)? as f32;
        if units == 0.0 {
            return None;
        }
        let at = table(b"cmap")?.at;
        let c = b.from(at)?;
        // Unicode, all of it (12) sooner than its first plane (4).
        let cmap = (0..c.u16(2)? as usize)
            .filter_map(|i| {
                let platform = (c.u16(4 + 8 * i)?, c.u16(6 + 8 * i)?);
                let sub = at.checked_add(c.u32(8 + 8 * i)? as usize)?;
                let format = b.u16(sub)?;
                let unicode = matches!(platform, (0, _) | (3, 1) | (3, 10));
                (unicode && matches!(format, 4 | 12)).then_some((sub, format))
            })
            .max_by_key(|s| s.1)?;
        Some(Font {
            glyf: table(b"glyf")?,
            loca: table(b"loca")?,
            hmtx: table(b"hmtx")?,
            cmap,
            long_loca: head.i16(50)? != 0,
            advances: hhea.u16(34)?.max(1),
            units,
            ascent: hhea.i16(4)? as f32,
            descent: -(hhea.i16(6)? as f32),
            data,
        })
    }

    /// The glyph of a character; 0, an empty box, if there is none.
    pub(crate) fn glyph(&self, c: char) -> u16 {
        let sub = Bytes(&self.data).from(self.cmap.0);
        let find = if self.cmap.1 == 12 { Self::in_format_12 } else { Self::in_format_4 };
        sub.and_then(|s| find(s, c as u32)).unwrap_or(0)
    }

    fn in_format_4(t: Bytes, c: u32) -> Option<u16> {
        let c = u16::try_from(c).ok()?;
        let twice = t.u16(6)? as usize;
        let i = (0..twice / 2).find(|i| t.u16(14 + 2 * i).is_some_and(|end| end >= c))?;
        let start = t.u16(16 + twice + 2 * i)?;
        if c < start {
            return None;
        }
        let delta = t.u16(16 + 2 * twice + 2 * i)?;
        let at = 16 + 3 * twice + 2 * i;
        match t.u16(at)? {
            0 => Some(c.wrapping_add(delta)),
            offset => match t.u16(at + offset as usize + 2 * (c - start) as usize)? {
                0 => None,
                g => Some(g.wrapping_add(delta)),
            },
        }
    }

    fn in_format_12(t: Bytes, c: u32) -> Option<u16> {
        let (mut low, mut high) = (0, t.u32(12)? as usize);
        while low < high {
            let mid = (low + high) / 2;
            let g = 16 + 12 * mid;
            if c < t.u32(g)? {
                high = mid;
            } else if c > t.u32(g + 4)? {
                low = mid + 1;
            } else {
                return u16::try_from(t.u32(g + 8)?.checked_add(c - t.u32(g)?)?).ok();
            }
        }
        None
    }

    /// How far the next glyph is, in units.
    pub(crate) fn advance(&self, glyph: u16) -> f32 {
        let i = glyph.min(self.advances - 1) as usize;
        let v = (i * 4 < self.hmtx.len).then(|| Bytes(&self.data).u16(self.hmtx.at + i * 4));
        v.flatten().unwrap_or(0) as f32
    }

    pub(crate) fn outline(&self, glyph: u16) -> Outline {
        let mut out = Vec::new();
        // What a broken glyph had before it broke would be a blot.
        if self.add_outline(glyph, 0, &mut out).is_none() {
            out.clear();
        }
        out
    }

    fn add_outline(&self, glyph: u16, depth: u32, out: &mut Outline) -> Option<()> {
        let b = Bytes(&self.data);
        let g = glyph as usize;
        let loca = Bytes(b.0.get(self.loca.at..self.loca.at + self.loca.len)?);
        let place = |i: usize| match self.long_loca {
            true => loca.u32(4 * i).map(|v| v as usize),
            false => loca.u16(2 * i).map(|v| v as usize * 2),
        };
        let (from, to) = (place(g)?, place(g + 1)?);
        if from == to {
            return Some(()); // a space
        }
        let glyf = b.0.get(self.glyf.at..self.glyf.at + self.glyf.len)?;
        let t = Bytes(glyf.get(from..to)?);
        match t.i16(0)? {
            n @ 0.. => Self::simple(t, n as usize, out),
            _ if depth < MAX_DEPTH => self.compound(t, depth, out),
            _ => None,
        }
    }

    fn simple(t: Bytes, contours: usize, out: &mut Outline) -> Option<()> {
        if contours == 0 {
            return Some(());
        }
        let end = |i: usize| t.u16(10 + 2 * i).map(|v| v as usize + 1);
        let n = end(contours - 1)?;
        let mut at = 10 + 2 * contours;
        at += 2 + t.u16(at)? as usize; // the hinting program is not run

        const ON: u8 = 1;
        const REPEAT: u8 = 8;
        let mut flags = Vec::with_capacity(n);
        while flags.len() < n {
            let f = t.u8(at)?;
            at += 1;
            let mut times = 1;
            if f & REPEAT != 0 {
                times += t.u8(at)? as usize;
                at += 1;
            }
            flags.extend(std::iter::repeat_n(f, times));
        }
        flags.truncate(n);
        // Differences: a byte with its sign in a flag, two bytes, or none.
        let mut axis = |short: u8, same: u8| -> Option<Vec<f32>> {
            let mut v = 0i32;
            flags
                .iter()
                .map(|f| {
                    if f & short != 0 {
                        let d = t.u8(at)? as i32;
                        at += 1;
                        v += if f & same != 0 { d } else { -d };
                    } else if f & same == 0 {
                        v += t.i16(at)? as i32;
                        at += 2;
                    }
                    Some(v as f32)
                })
                .collect()
        };
        let (xs, ys) = (axis(2, 16)?, axis(4, 32)?);
        let mut first = 0;
        for i in 0..contours {
            let last = end(i)?;
            if last < first || last > n {
                return None;
            }
            let points = (first..last).map(|k| Point { x: xs[k], y: ys[k], on: flags[k] & ON != 0 });
            out.push(points.collect());
            first = last;
        }
        Some(())
    }

    fn compound(&self, t: Bytes, depth: u32, out: &mut Outline) -> Option<()> {
        const WORDS: u16 = 0x1;
        const OFFSETS: u16 = 0x2;
        const SCALE: u16 = 0x8;
        const MORE: u16 = 0x20;
        const TWO_SCALES: u16 = 0x40;
        const MATRIX: u16 = 0x80;
        let mut at = 10;
        loop {
            let flags = t.u16(at)?;
            let glyph = t.u16(at + 2)?;
            at += 4;
            let (dx, dy) = if flags & WORDS != 0 {
                at += 4;
                (t.i16(at - 4)? as f32, t.i16(at - 2)? as f32)
            } else {
                at += 2;
                (t.u8(at - 2)? as i8 as f32, t.u8(at - 1)? as i8 as f32)
            };
            // Points to be laid on each other are not in the fonts we have.
            let (dx, dy) = if flags & OFFSETS != 0 { (dx, dy) } else { (0.0, 0.0) };
            let mut part = || {
                at += 2;
                t.i16(at - 2).map(|v| v as f32 / 16384.0)
            };
            let m = if flags & SCALE != 0 {
                let s = part()?;
                [s, 0.0, 0.0, s]
            } else if flags & TWO_SCALES != 0 {
                [part()?, 0.0, 0.0, part()?]
            } else if flags & MATRIX != 0 {
                [part()?, part()?, part()?, part()?]
            } else {
                [1.0, 0.0, 0.0, 1.0]
            };
            let begin = out.len();
            self.add_outline(glyph, depth + 1, out)?;
            for p in out[begin..].iter_mut().flatten() {
                (p.x, p.y) = (p.x * m[0] + p.y * m[2] + dx, p.x * m[1] + p.y * m[3] + dy);
            }
            if flags & MORE == 0 || out.len() > 1000 {
                return Some(());
            }
        }
    }
}
