//! What is still to be sent to a client: a ring of messages of a fixed size,
//! so that a client that does not read costs that much and no more.

use meecho_display_proto::{Event, Wire, SIZE};

/// About two seconds of everything a person can do with a mouse and a
/// keyboard, after the pointer's motion has been joined.
const SLOTS: usize = 512;

pub struct Queue {
    ring: Box<[Wire; SLOTS]>,
    /// The last message put in, to join motion with.
    last: Option<Event>,
    head: usize,
    len: usize,
    /// Bytes of the first message that are sent already.
    sent: usize,
    overrun: bool,
}

impl Default for Queue {
    fn default() -> Queue {
        Queue {
            ring: Box::new([[0; SIZE]; SLOTS]),
            last: None,
            head: 0,
            len: 0,
            sent: 0,
            overrun: false,
        }
    }
}

impl Queue {
    pub fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// How many more events it can hold.
    pub fn room(&self) -> usize {
        SLOTS - self.len
    }

    /// The client has not read for so long that an event had to be dropped.
    /// It no longer knows what happened: there is nothing left but to hang up.
    pub fn is_overrun(&self) -> bool {
        self.overrun
    }

    pub fn push(&mut self, e: Event) {
        // Motion after motion on the same surface is one longer motion.
        let whole = self.len > 1 || (self.len == 1 && self.sent == 0);
        let e = match (self.last, e) {
            (
                Some(Event::PointerMove { surface: s, dx: ax, dy: ay, .. }),
                Event::PointerMove { surface, time, x, y, dx, dy },
            ) if whole && s == surface => {
                self.len -= 1;
                let (dx, dy) = (ax.saturating_add(dx), ay.saturating_add(dy));
                Event::PointerMove { surface, time, x, y, dx, dy }
            }
            _ => e,
        };
        if self.len == SLOTS {
            self.overrun = true;
            return;
        }
        self.ring[(self.head + self.len) % SLOTS] = e.encode();
        self.len += 1;
        self.last = Some(e);
    }

    /// The bytes to send next: as many as lie together.
    pub fn bytes(&self) -> &[u8] {
        let n = self.len.min(SLOTS - self.head);
        &self.ring.as_flattened()[self.head * SIZE + self.sent..(self.head + n) * SIZE]
    }

    /// So many of them have gone.
    pub fn advance(&mut self, bytes: usize) {
        let all = self.sent + bytes;
        self.head = (self.head + all / SIZE) % SLOTS;
        self.len -= all / SIZE;
        self.sent = all % SIZE;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn moved(x: i32, dx: i32) -> Event {
        Event::PointerMove { surface: 1, time: x as u64, x, y: 0, dx, dy: 1 }
    }

    fn drain(q: &mut Queue, step: usize) -> Vec<Event> {
        let mut all = Vec::new();
        while !q.is_empty() {
            let n = q.bytes().len().min(step);
            all.extend_from_slice(&q.bytes()[..n]);
            q.advance(n);
        }
        all.chunks_exact(SIZE).map(|w| Event::decode(w.try_into().unwrap()).unwrap()).collect()
    }

    #[test]
    fn motion_is_joined_and_order_kept() {
        let mut q = Queue::default();
        let key = Event::PointerLeave { surface: 1, time: 0 };
        for e in [moved(1, 1), moved(3, 2), key, moved(4, 1), moved(6, 2)] {
            q.push(e);
        }
        let want = |x, dx| Event::PointerMove { surface: 1, time: x as u64, x, y: 0, dx, dy: 2 };
        assert_eq!(drain(&mut q, 1000), [want(3, 3), key, want(6, 3)]);
    }

    #[test]
    fn a_message_half_sent_is_left_alone() {
        let mut q = Queue::default();
        q.push(moved(1, 1));
        q.advance(5);
        q.push(moved(2, 1));
        q.push(moved(3, 1));
        assert_eq!(q.len, 2);
        q.advance(SIZE - 5);
        assert_eq!(q.len, 1);
    }

    #[test]
    fn it_goes_round_in_any_pieces_and_ends() {
        let mut q = Queue::default();
        for round in 0..5u64 {
            let all: Vec<_> =
                (0..300).map(|i| Event::PointerLeave { surface: 1, time: round * 300 + i }).collect();
            all.iter().for_each(|e| q.push(*e));
            assert_eq!(drain(&mut q, 7 + round as usize * 50), all);
        }
        for i in 0..SLOTS as u64 {
            q.push(Event::PointerLeave { surface: 1, time: i });
        }
        assert!(!q.is_overrun());
        q.push(Event::PointerLeave { surface: 1, time: 0 });
        assert!(q.is_overrun());
    }
}
