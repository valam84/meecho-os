//! Messages between the window and its helper: a letter, then strings of
//! bytes with their lengths.  Both ends are this program, but the helper may
//! have read something hostile: a length is believed only up to a limit.

use std::ffi::{OsStr, OsString};
use std::os::unix::ffi::{OsStrExt, OsStringExt};

/// More than any picture that is asked for.
const LONGEST: usize = 64 << 20;

#[derive(Clone, Debug, PartialEq)]
pub struct Message {
    pub kind: u8,
    pub fields: Vec<Vec<u8>>,
}

impl Message {
    pub fn new(kind: u8) -> Message {
        Message { kind, fields: Vec::new() }
    }

    pub fn bytes(mut self, b: &[u8]) -> Message {
        self.fields.push(b.to_vec());
        self
    }

    pub fn str(self, s: &str) -> Message {
        self.bytes(s.as_bytes())
    }

    pub fn os(self, s: impl AsRef<OsStr>) -> Message {
        self.bytes(s.as_ref().as_bytes())
    }

    pub fn number(self, n: u64) -> Message {
        self.bytes(&n.to_le_bytes())
    }

    pub fn encode(&self) -> Vec<u8> {
        let mut out = vec![self.kind];
        out.extend((self.fields.len() as u32).to_le_bytes());
        for f in &self.fields {
            out.extend((f.len() as u32).to_le_bytes());
            out.extend(f);
        }
        out
    }

    pub fn read(&self) -> Fields<'_> {
        Fields(self.fields.iter())
    }
}

/// The fields in their order; one that is missing is empty, or 0.
pub struct Fields<'a>(std::slice::Iter<'a, Vec<u8>>);

impl<'a> Fields<'a> {
    pub fn left(&self) -> usize {
        self.0.len()
    }

    pub fn bytes(&mut self) -> &'a [u8] {
        self.0.next().map_or(&[], |f| f)
    }

    pub fn str(&mut self) -> String {
        String::from_utf8_lossy(self.bytes()).into_owned()
    }

    pub fn os(&mut self) -> OsString {
        OsString::from_vec(self.bytes().to_vec())
    }

    pub fn number(&mut self) -> u64 {
        self.bytes().try_into().map_or(0, u64::from_le_bytes)
    }
}

/// Bytes as they come, messages as they are whole.
#[derive(Default)]
pub struct Decoder {
    data: Vec<u8>,
    at: usize,
}

#[derive(Debug, PartialEq)]
pub struct Nonsense;

impl Decoder {
    pub fn push(&mut self, b: &[u8]) {
        self.data.drain(..self.at);
        self.at = 0;
        self.data.extend_from_slice(b);
    }

    pub fn next(&mut self) -> Result<Option<Message>, Nonsense> {
        let d = &self.data[self.at..];
        let word = |at: usize| d.get(at..at + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()) as usize);
        let Some(n) = word(1) else { return Ok(None) };
        if n > LONGEST / 4 {
            return Err(Nonsense);
        }
        let mut at = 5;
        // Looked at before anything is taken: a big one comes in many pieces.
        let mut places = Vec::new();
        for _ in 0..n {
            let Some(len) = word(at) else { return Ok(None) };
            if len > LONGEST {
                return Err(Nonsense);
            }
            places.push(at + 4..at + 4 + len);
            at += 4 + len;
            if at > d.len() {
                return Ok(None);
            }
        }
        let m = Message { kind: d[0], fields: places.into_iter().map(|r| d[r].to_vec()).collect() };
        self.at += at;
        Ok(Some(m))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn messages_come_whole_however_they_are_cut() {
        let all = [Message::new(1), Message::new(2).str("имя").number(7), Message::new(3).bytes(&[]).os("x\u{ff}")];
        let bytes: Vec<u8> = all.iter().flat_map(|m| m.encode()).collect();
        for step in 1..bytes.len() + 1 {
            let mut d = Decoder::default();
            let mut got = Vec::new();
            for part in bytes.chunks(step) {
                d.push(part);
                while let Some(m) = d.next().unwrap() {
                    got.push(m);
                }
            }
            assert_eq!(got, all, "cut by {step}");
        }
    }

    #[test]
    fn a_length_that_cannot_be_is_an_end() {
        let mut d = Decoder::default();
        d.push(&[1, 1, 0, 0, 0, 0xff, 0xff, 0xff, 0xff]);
        assert_eq!(d.next(), Err(Nonsense));
        let mut d = Decoder::default();
        d.push(&[1, 0xff, 0xff, 0xff, 0xff]);
        assert_eq!(d.next(), Err(Nonsense));
    }

    #[test]
    fn what_is_missing_is_empty() {
        let m = Message::new(1).str("a").bytes(&[1, 2]);
        let mut f = m.read();
        assert_eq!((f.str(), f.number(), f.number(), f.str()), ("a".into(), 0, 0, String::new()));
    }
}
