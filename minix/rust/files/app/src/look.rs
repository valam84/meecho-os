//! What a file looks like, for the preview.

use crate::text::t;
use crate::wire::{Fields, Message};
use image::{ImageReader, Limits};
use rf_core::textload::{break_long_lines, detect, detect_and_decode};
use std::io::Read;
use std::path::Path;

/// Pictures are made to fit this: the pane they are shown in.
pub const FIT: (u32, u32) = (268, 400);
/// Of a member of an archive, so much is unpacked for a look at it.
pub const MOST: u64 = 32 << 20;
/// Of a text, so much is read.
const TEXT: u64 = 48 << 10;
const LINES: usize = 600;

#[derive(Clone, PartialEq)]
pub enum Seen {
    /// `code`: a table of bytes, to be shown in letters of one width.
    Text { text: String, encoding: String, code: bool, whole: bool },
    /// Straight ARGB.
    Picture { size: (u32, u32), full: (u32, u32), pixels: Vec<u32> },
    /// Neither: a folder, a device, an empty file.
    Nothing,
}

impl std::fmt::Debug for Seen {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self {
            Seen::Text { text, encoding, .. } => write!(f, "text in {encoding}, {} bytes", text.len()),
            Seen::Picture { size, full, .. } => write!(f, "picture of {full:?} at {size:?}"),
            Seen::Nothing => write!(f, "nothing"),
        }
    }
}

impl Seen {
    pub fn encode(&self, kind: u8) -> Message {
        let m = Message::new(kind);
        match self {
            Seen::Nothing => m.number(0),
            Seen::Text { text, encoding, code, whole } => {
                m.number(1).str(text).str(encoding).number(*code as u64).number(*whole as u64)
            }
            Seen::Picture { size, full, pixels } => {
                let bytes: Vec<u8> = pixels.iter().flat_map(|p| p.to_le_bytes()).collect();
                [size.0, size.1, full.0, full.1].iter().fold(m.number(2), |m, n| m.number(*n as u64)).bytes(&bytes)
            }
        }
    }

    pub fn decode(mut f: Fields) -> Seen {
        match f.number() {
            1 => Seen::Text { text: f.str(), encoding: f.str(), code: f.number() != 0, whole: f.number() != 0 },
            2 => {
                let mut n = || f.number() as u32;
                let (size, full) = ((n(), n()), (n(), n()));
                let pixels: Vec<u32> = f.bytes().chunks_exact(4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).collect();
                let right = size.0 <= FIT.0 && size.1 <= FIT.1 && pixels.len() == (size.0 * size.1) as usize;
                if right { Seen::Picture { size, full, pixels } } else { Seen::Nothing }
            }
            _ => Seen::Nothing,
        }
    }
}

/// Whether a name promises a picture that can be shown.
pub fn is_picture(ext: &str) -> bool {
    matches!(ext, "png" | "jpg" | "jpeg" | "gif" | "bmp" | "webp")
}

pub fn at(path: &Path) -> std::io::Result<Seen> {
    // Reading anything but a plain file may never end.
    if !path.metadata()?.is_file() {
        return Ok(Seen::Nothing);
    }
    let mut head = Vec::new();
    std::fs::File::open(path)?.take(TEXT + 1).read_to_end(&mut head)?;
    if head.is_empty() {
        return Ok(Seen::Nothing);
    }
    if let Some(p) = picture(path, &head) {
        return Ok(p);
    }
    let whole = head.len() as u64 <= TEXT;
    head.truncate(TEXT as usize);
    Ok(words(&head, whole))
}

fn picture(path: &Path, head: &[u8]) -> Option<Seen> {
    image::guess_format(head).ok()?;
    let mut r = ImageReader::open(path).ok()?.with_guessed_format().ok()?;
    // A few bytes can say that they are a hundred gigabytes.
    let mut limits = Limits::default();
    (limits.max_image_width, limits.max_image_height, limits.max_alloc) = (Some(20_000), Some(20_000), Some(256 << 20));
    r.limits(limits);
    let picture = r.decode().ok()?;
    let full = (picture.width(), picture.height());
    let small = if full.0 > FIT.0 || full.1 > FIT.1 { picture.thumbnail(FIT.0, FIT.1) } else { picture };
    let small = small.into_rgba8();
    let pixels = small.pixels().map(|p| u32::from_be_bytes([p.0[3], p.0[0], p.0[1], p.0[2]])).collect();
    Some(Seen::Picture { size: small.dimensions(), full, pixels })
}

/// A text, or bytes when it is none.
fn words(head: &[u8], whole: bool) -> Seen {
    let (encoding, mark) = detect(head);
    let wide = mark > 0 || encoding.name().starts_with("UTF-16");
    if !wide && head.iter().take(4096).any(|b| *b == 0) {
        return Seen::Text { text: bytes(&head[..head.len().min(1024)]), encoding: t("bytes", "байты").into(), code: true, whole: whole && head.len() <= 1024 };
    }
    // Cut in the middle of a letter, UTF-8 would not be taken for itself.
    let mut end = head.len();
    if !whole && let Err(e) = std::str::from_utf8(head) && e.error_len().is_none() {
        end = e.valid_up_to();
    }
    let (text, encoding) = detect_and_decode(&head[..end]);
    // A tab is four spaces, what else cannot be seen is nothing.
    let clean: String = text.replace("\r\n", "\n").chars().flat_map(|c| {
        let (c, n) = match c {
            '\t' => (' ', 4),
            '\r' => ('\n', 1),
            c if c.is_control() && c != '\n' => (' ', 0),
            c => (c, 1),
        };
        std::iter::repeat_n(c, n)
    }).collect();
    let clean = break_long_lines(clean, 400);
    let some: Vec<&str> = clean.lines().take(LINES).collect();
    let whole = whole && clean.lines().nth(LINES).is_none();
    Seen::Text { text: some.join("\n"), encoding: encoding.into(), code: false, whole }
}

fn bytes(b: &[u8]) -> String {
    let line = |row: &[u8]| {
        // In pairs, or it is too wide for the pane.
        let codes: Vec<String> = row.chunks(2).map(|p| p.iter().map(|b| format!("{b:02x}")).collect()).collect();
        let signs: String = row.iter().map(|b| if b.is_ascii_graphic() || *b == b' ' { *b as char } else { '.' }).collect();
        format!("{:<19}  {signs}", codes.join(" "))
    };
    b.chunks(8).map(line).collect::<Vec<_>>().join("\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn text(b: &[u8]) -> (String, bool) {
        match words(b, true) {
            Seen::Text { text, code, .. } => (text, code),
            s => panic!("{s:?}"),
        }
    }

    #[test]
    fn texts_in_what_people_write_them_in() {
        assert_eq!(text("a\tб\r\nв".as_bytes()), ("a    б\nв".into(), false));
        let utf16: Vec<u8> = "\u{feff}Привет".encode_utf16().flat_map(u16::to_le_bytes).collect();
        assert_eq!(text(&utf16), ("Привет".into(), false));
        let (t, code) = text(&[0x7f, b'E', b'L', b'F', 0, 1]);
        assert!(code && t.starts_with("7f45 4c46 0001") && t.ends_with(".ELF.."), "{t}");
    }

    #[test]
    fn a_letter_cut_in_two_does_not_change_the_rest() {
        let long = "ж".repeat(5000);
        let Seen::Text { text, encoding, .. } = words(&long.as_bytes()[..9999], false) else { panic!() };
        assert_eq!((encoding.as_str(), text.replace('\n', "").chars().count()), ("UTF-8", 4999));
    }

    #[test]
    fn a_picture_goes_through_the_pipe_and_a_wrong_one_does_not() {
        let p = Seen::Picture { size: (2, 1), full: (20, 10), pixels: vec![0xff00_ff00, 1] };
        let m = p.encode(1);
        assert!(Seen::decode(m.read()) == p);
        let bad = Seen::Picture { size: (3, 1), full: (20, 10), pixels: vec![1, 1] };
        assert!(Seen::decode(bad.encode(1).read()) == Seen::Nothing);
    }
}
