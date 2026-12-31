//! Where the windows are, as words in memory that outlives the server: after
//! a fall the next one reads them and puts the windows back.
//!
//! There are two copies, written in turn, each with a number and a checksum.
//! A server that falls while it writes one leaves the other.

use crate::window::Fill;
use meecho_raster::Rect;

pub const MAX_SAVED: usize = 64;

/// One window.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Saved {
    /// Whose it is: programs are known by their process, surfaces by the name
    /// the program gave them.
    pub pid: i32,
    pub surface: u32,
    /// Its place among the others, from the bottom.
    pub rank: u32,
    pub fill: Fill,
    pub focused: bool,
    pub minimised: bool,
    pub place: Rect,
    pub restore: Rect,
}

const WORDS: usize = 12;
/// The number, the checksum and how many windows.
const HEAD: usize = 3;
const COPY: usize = HEAD + MAX_SAVED * WORDS;
/// Words of the memory.
pub const SIZE: usize = 2 * COPY;

const FILLS: [Fill; 4] = [Fill::None, Fill::Screen, Fill::Left, Fill::Right];

fn checksum(words: &[u32]) -> u32 {
    // FNV-1a; against accidents, not against malice.
    words.iter().fold(0x811c_9dc5, |h, w| (h ^ w).wrapping_mul(0x0100_0193))
}

/// Copy number `n`, to be put at its offset in the memory.
pub fn write(n: u32, all: &[Saved]) -> (usize, Vec<u32>) {
    let mut out = vec![n, 0, all.len().min(MAX_SAVED) as u32];
    for s in all.iter().take(MAX_SAVED) {
        let rect = |r: Rect| [r.x, r.y, r.w, r.h].map(|v| v as u32);
        let fill = FILLS.iter().position(|f| *f == s.fill).unwrap_or(0) as u32;
        out.extend([s.pid as u32, s.surface, s.rank, fill | (s.focused as u32) << 8 | (s.minimised as u32) << 9]);
        out.extend(rect(s.place));
        out.extend(rect(s.restore));
    }
    out[1] = checksum(&out[2..]) ^ n;
    (n as usize % 2 * COPY, out)
}

/// The later of the copies that are whole, and its number.
pub fn read(memory: &[u32]) -> (u32, Vec<Saved>) {
    let copy = |c: &[u32]| {
        let (n, windows) = (*c.first()?, *c.get(2)? as usize);
        let body = c.get(2..HEAD + windows.min(MAX_SAVED) * WORDS)?;
        if n == 0 || windows > MAX_SAVED || c[1] != checksum(body) ^ n {
            return None;
        }
        let rect = |w: &[u32]| Rect::new(w[0] as i32, w[1] as i32, w[2] as i32, w[3] as i32);
        let saved = body[1..].chunks_exact(WORDS).map(|w| Saved {
            pid: w[0] as i32,
            surface: w[1],
            rank: w[2],
            fill: FILLS[w[3] as usize % 4],
            focused: w[3] & 0x100 != 0,
            minimised: w[3] & 0x200 != 0,
            place: rect(&w[4..8]),
            restore: rect(&w[8..12]),
        });
        Some((n, saved.collect()))
    };
    memory.chunks(COPY).filter_map(copy).max_by_key(|c| c.0).unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_half_written_copy_is_not_believed() {
        let saved = |x| Saved {
            pid: 7,
            surface: 1,
            rank: 0,
            fill: Fill::Left,
            focused: true,
            minimised: false,
            place: Rect::new(x, -2, 3, 4),
            restore: Rect::new(5, 6, 7, 8),
        };
        let mut memory = vec![0; SIZE];
        assert_eq!(read(&memory), (0, vec![]));
        for n in 1..6 {
            let all = vec![saved(n as i32); n as usize];
            let (at, words) = write(n, &all);
            // As far as the middle: the one before is what counts.
            let half = words.len() / 2;
            memory[at..at + half].copy_from_slice(&words[..half]);
            assert_eq!(read(&memory).0, n - 1);
            memory[at..at + words.len()].copy_from_slice(&words);
            assert_eq!(read(&memory), (n, all));
        }
        for i in 0..SIZE {
            let mut bad = memory.clone();
            bad[i] = bad[i].wrapping_mul(77).wrapping_add(1);
            read(&bad);
        }
    }
}
