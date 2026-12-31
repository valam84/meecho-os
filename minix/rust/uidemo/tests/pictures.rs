//! The whole toolkit with a user who does anything at all: what is drawn bit
//! by bit is what would be drawn at once.

use meecho_toolkit::*;
use uidemo::{Demo, Entry};

const SIZE: (i32, i32) = (900, 520);

struct Stage {
    ui: Ui,
    demo: Demo,
    size: (i32, i32),
    kept: Vec<u32>,
    state: Input,
}

impl Stage {
    fn new() -> Stage {
        let names = ["bin", "usr", "etc", "Документы", ".profile", "readme.txt", "ядро"];
        let entry = |i: usize| Entry {
            name: format!("{}{}", names[i % names.len()], if i < 7 { String::new() } else { i.to_string() }),
            size: (i * i * 977) as u64,
            dir: i % 7 < 4,
        };
        Stage {
            ui: Ui::default(),
            demo: Demo::with((0..300).map(entry).collect()),
            size: SIZE,
            kept: vec![0; (SIZE.0 * SIZE.1) as usize],
            state: Input { now: 1_000_000, focused: true, ..Input::default() },
        }
    }

    fn pass(&mut self, i: Input) {
        let demo = &mut self.demo;
        self.ui.pass(i, self.size, |ui| demo.ui(ui));
        if self.ui.clip_alone() {
            self.ui.pass(self.state, self.size, |ui| demo.ui(ui));
        }
    }

    /// The part of the window drawn anew; panics if that is not enough.
    fn show(&mut self, check: bool) -> i64 {
        self.pass(self.state);
        let mut d = Damage::default();
        self.ui.compare(&mut d);
        let (w, h) = self.size;
        let mut c = Canvas::new(&mut self.kept, w, h, w as usize).unwrap();
        for r in d.rects() {
            self.ui.paint(&mut c, *r);
        }
        if check {
            let mut all = vec![0u32; (w * h) as usize];
            let mut c = Canvas::new(&mut all, w, h, w as usize).unwrap();
            self.ui.paint(&mut c, Rect::new(0, 0, w, h));
            let bad = all.iter().zip(&self.kept).position(|(a, b)| a != b);
            assert_eq!(bad.map(|i| (i as i32 % w, i as i32 / w)), None, "{:?}", d.rects());
        }
        d.rects().iter().map(|r| r.area()).sum()
    }

    fn key(&mut self, key: u32, mods: u32) {
        let char = keymap::char_of(key, mods);
        self.pass(Input { key: Some(Key { key, mods, char }), mods, ..self.state });
    }

    fn click(&mut self, x: i32, y: i32, button: u32, n: u32) {
        self.state.pointer = Some((x, y));
        self.pass(self.state);
        self.pass(Input { pressed: Some((button, n)), ..self.state });
        self.pass(Input { released: Some(button), ..self.state });
    }
}

#[test]
fn anything_at_all() {
    let mut s = Stage::new();
    s.show(true);
    let mut seed = 11u32;
    let keys = [
        key::UP, key::DOWN, key::LEFT, key::RIGHT, key::HOME, key::END, key::PAGE_DOWN, key::ENTER,
        key::ESCAPE, key::TAB, key::BACKSPACE, key::DELETE, key::SPACE, key::F2, key::MENU, key::A,
        key::C, key::V, key::X,
    ];
    for round in 0..3000 {
        let mut r = || {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            (seed >> 16) as i32
        };
        s.state.now += [3_000, 16_000, 40_000, 600_000][r() as usize % 4];
        let at = (r() % 920 - 10, r() % 540 - 10);
        match r() % 8 {
            0 | 1 => s.state.pointer = (r() % 9 != 0).then_some(at),
            2 => {
                let n = 1 + r() as u32 % 3;
                s.pass(Input { pressed: Some((1 + (r() % 5 == 0) as u32, n)), ..s.state });
            }
            3 => s.pass(Input { released: Some(1 + (r() % 5 == 0) as u32), ..s.state }),
            4 => s.pass(Input { wheel: (r() % 7 - 3) * 60, ..s.state }),
            5 | 6 => {
                let k = if r() % 3 == 0 { 0x7_0004 + r() as u32 % 0x35 } else { keys[r() as usize % keys.len()] };
                let m = [0, 0, 1, 2, 3, 64][r() as usize % 6];
                // The demo ends with it.
                if (k, m & 2) != (key::Q, 2) && k != key::ENTER {
                    s.key(k, m);
                }
            }
            _ => s.state.focused = r() % 4 != 0,
        }
        s.show(round % 2 == 0);
    }
}

#[test]
fn a_user_with_a_purpose() {
    let mut s = Stage::new();
    s.show(false);
    // Nothing happens: nothing is drawn, nobody wakes up.
    assert_eq!((s.show(true), s.ui.wake()), (0, None));

    // Into the filter with the mouse, Russian letters.
    s.click(860, 24, 1, 1);
    for k in [0x10, 0x07] {
        s.key(0x7_0000 | k, 64);
    }
    s.show(true);
    assert!(s.demo.title().starts_with("/,"));
    // A cursor blinks and little is drawn for it.
    assert!(s.ui.wake().is_some());
    s.state.now += 530_000;
    assert!((1..200).contains(&s.show(true)), "the cursor alone");

    // The menu by the right button, then away from it.
    for k in [key::BACKSPACE, key::BACKSPACE] {
        s.key(k, 0);
    }
    s.click(400, 100, 2, 1);
    s.state.now += 1_000_000;
    s.show(true);
    s.show(true);
    // Under it nothing is hot: a click beside it only closes it.
    s.click(80, 120, 1, 1);
    s.state.now += 1_000_000;
    s.show(true);
    // The button under the pointer lights up now that it can.
    s.state.now += 1_000_000;
    s.show(true);
    assert_eq!(s.ui.wake(), None, "all is at rest");
}
