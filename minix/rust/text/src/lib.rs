//! Text: a TrueType font, its glyphs drawn once at a size and kept, and lines
//! of them put on a canvas.  From left to right, a glyph for a character:
//! what Latin and Cyrillic need.

mod fill;
mod font;

pub use font::Font;

use meecho_raster::{Canvas, Rect, Stencil};
use std::collections::HashMap;

/// Glyphs begin at a quarter of a pixel: at small sizes whole ones make
/// uneven gaps.
const STEPS: i32 = 4;
/// A cache this full is begun again.
const MAX_GLYPHS: usize = 2048;

struct Glyph {
    coverage: Vec<u8>,
    /// Where its corner is, from the pen and the baseline.
    x: i32,
    y: i32,
    width: i32,
}

/// A font at one size.
pub struct Face {
    font: Font,
    scale: f32,
    glyphs: HashMap<(u16, i32), Glyph>,
}

impl Face {
    /// `size` is that of an em, in pixels.
    pub fn new(font: Font, size: f32) -> Face {
        Face { scale: size / font.units, font, glyphs: HashMap::new() }
    }

    /// From the top of the tallest letters to the baseline.
    pub fn ascent(&self) -> i32 {
        (self.font.ascent * self.scale).round() as i32
    }

    /// The height of a line.
    pub fn height(&self) -> i32 {
        ((self.font.ascent + self.font.descent) * self.scale).ceil() as i32
    }

    pub fn width(&self, text: &str) -> f32 {
        text.chars().map(|c| self.font.advance(self.font.glyph(c)) * self.scale).sum()
    }

    /// The place between two letters nearest to `x`, as a byte offset.
    pub fn hit(&self, text: &str, x: f32) -> usize {
        let mut pen = 0.0;
        for (i, c) in text.char_indices() {
            let w = self.width(c.encode_utf8(&mut [0; 4]));
            if x < pen + w / 2.0 {
                return i;
            }
            pen += w;
        }
        text.len()
    }

    /// `text` in lines no wider than `width`, broken at spaces where there
    /// are any and at line feeds always.
    pub fn wrap<'a>(&self, text: &'a str, width: f32) -> Vec<&'a str> {
        let mut lines = Vec::new();
        for whole in text.split('\n') {
            let mut rest = whole;
            loop {
                let (mut pen, mut space, mut end) = (0.0, None, rest.len());
                for (i, c) in rest.char_indices() {
                    pen += self.width(c.encode_utf8(&mut [0; 4]));
                    if c == ' ' {
                        space = Some(i);
                    } else if pen > width && i > 0 {
                        end = space.unwrap_or(i);
                        break;
                    }
                }
                lines.push(rest[..end].trim_end());
                if end == rest.len() {
                    break;
                }
                rest = rest[end..].trim_start_matches(' ');
            }
        }
        lines
    }

    /// As much of `text` as is `width` wide, and "…" if that is not all.
    pub fn fit<'a>(&self, text: &'a str, width: f32) -> std::borrow::Cow<'a, str> {
        if self.width(text) <= width {
            return text.into();
        }
        let mut left = width - self.width("…");
        let fits = text.char_indices().find(|(_, c)| {
            left -= self.width(c.encode_utf8(&mut [0; 4]));
            left < 0.0
        });
        let end = fits.map_or(text.len(), |(i, _)| i);
        format!("{}…", text[..end].trim_end()).into()
    }

    /// Draw a line with its top left corner at (x, y), inside `clip`.  The
    /// result is where the next letter would be.
    pub fn draw(&mut self, c: &mut Canvas, x: f32, y: i32, clip: Rect, color: u32, text: &str) -> f32 {
        self.draw_faded(c, x, y, clip, color, 255, text)
    }

    /// The same, `opacity` of 255 there.
    #[allow(clippy::too_many_arguments)]
    pub fn draw_faded(
        &mut self,
        c: &mut Canvas,
        x: f32,
        y: i32,
        clip: Rect,
        color: u32,
        opacity: u32,
        text: &str,
    ) -> f32 {
        let base = y + self.ascent();
        let mut pen = x;
        for ch in text.chars() {
            let glyph = self.font.glyph(ch);
            let quarters = (pen * STEPS as f32).round() as i32;
            let (at, part) = (quarters.div_euclid(STEPS), quarters.rem_euclid(STEPS));
            if self.glyphs.len() > MAX_GLYPHS {
                self.glyphs.clear();
            }
            let (font, scale) = (&self.font, self.scale);
            let g = self.glyphs.entry((glyph, part)).or_insert_with(|| {
                fill::glyph(&font.outline(glyph), scale, part as f32 / STEPS as f32)
            });
            if g.width > 0 {
                let shape = Stencil::new(&g.coverage, g.width);
                c.tint(&shape, at + g.x, base + g.y, clip, color, opacity);
            }
            pen += self.font.advance(glyph) * self.scale;
        }
        pen
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const INTER: &str = "../../../external/ofl/inter/dist/Inter-Regular.ttf";

    fn face(size: f32) -> Face {
        Face::new(Font::parse(std::fs::read(INTER).unwrap()).unwrap(), size)
    }

    #[test]
    fn letters_have_their_shapes() {
        let mut f = face(32.0);
        let mut px = vec![0u32; 200 * 50];
        let mut c = Canvas::new(&mut px, 200, 50, 200).unwrap();
        let end = f.draw(&mut c, 4.0, 2, Rect::new(0, 0, 200, 50), 0xffffff, "lоЙ");
        assert!((end - 4.0 - f.width("lоЙ")).abs() < 0.01 && end < 80.0, "{end}");
        let base = 2 + f.ascent();
        // l: a full stroke, one piece, from the baseline up.
        let ink = |x: i32, y: i32| px[(y * 200 + x) as usize] & 0xff;
        let row: Vec<i32> = (0..10).filter(|x| ink(*x, base - 10) > 0x80).collect();
        assert!((2..=4).contains(&row.len()), "{row:?}");
        assert!((0..200).all(|x| ink(x, base + 2) == 0), "nothing hangs below");
        // o: a hole in the middle.
        let o = 4.0 + f.width("l");
        let mid = (o + f.width("о") / 2.0) as i32;
        assert!(ink(mid, base - 9) < 8, "hole {}", ink(mid, base - 9));
        assert!(ink(mid, base - 1) > 0x60 || ink(mid, base) > 0x60);
    }

    #[test]
    fn what_does_not_fit_is_cut() {
        let f = face(14.0);
        assert_eq!(f.fit("Окно", 200.0), "Окно");
        let cut = f.fit("A long name of a window", 80.0);
        assert!(cut.ends_with('…') && f.width(&cut) <= 80.0, "{cut}");
        assert_eq!(f.fit("Window", 1.0), "…");
    }

    #[test]
    fn lines_are_broken_at_spaces() {
        let f = face(14.0);
        let text = "Удалить два файла без возврата?\n\nWithoutanyspacesinitatall";
        for width in [1.0, 60.0, 110.0, 1000.0] {
            let lines = f.wrap(text, width);
            let all: String = lines.concat().replace(' ', "");
            assert_eq!(all, text.replace([' ', '\n'], ""));
            assert!(lines.iter().all(|l| f.width(l) <= width || l.chars().count() == 1), "{lines:?}");
        }
        assert_eq!(f.wrap(text, 1000.0).len(), 3);
        assert_eq!(f.wrap("", 10.0), [""]);
        assert_eq!((f.hit("ёж", -5.0), f.hit("ёж", 9.0), f.hit("ёж", 99.0)), (0, 2, 4));
    }

    /// A broken file is refused or gives blank glyphs.
    #[test]
    fn broken_files() {
        let good = std::fs::read(INTER).unwrap();
        assert!(Font::parse(Vec::new()).is_none());
        let mut seed = 7u32;
        for round in 0..200 {
            let mut bad = good.clone();
            if round % 4 == 0 {
                bad.truncate(good.len() * round / 200);
            }
            for _ in 0..200.min(bad.len()) {
                seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
                let i = (seed >> 8) as usize % bad.len();
                bad[i] = seed as u8;
            }
            let Some(font) = Font::parse(bad) else { continue };
            let mut f = Face::new(font, 14.0);
            let mut px = vec![0u32; 300 * 20];
            let mut c = Canvas::new(&mut px, 300, 20, 300).unwrap();
            f.draw(&mut c, 0.0, 0, Rect::new(0, 0, 300, 20), 0xffffff, "Window ÄЁй 12");
        }
    }
}
