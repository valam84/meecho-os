//! What the server shows without clients, as a PPM file on the standard
//! output: "picture WIDTH HEIGHT X Y", the pointer at (X, Y).  The stand,
//! port/test/x86_64/qemu-display.py, compares it with the screen.

use displayd::desk::{Desk, Memory};
use displayd::pointer::Action;
use meecho_raster::Canvas;
use std::io::Write;

struct Nothing;

impl Memory for Nothing {
    fn pixels(&self) -> *const u32 {
        std::ptr::null()
    }
}

fn main() {
    let a: Vec<i32> = std::env::args().skip(1).map(|a| a.parse().expect("a number")).collect();
    let [w, h, x, y] = a[..] else { panic!("picture WIDTH HEIGHT X Y") };
    let mut desk = Desk::<Nothing>::new(w, h, 0);
    desk.pointer_action(0, Action::Motion { dx: x - w / 2, dy: y - h / 2 });
    let mut frame = vec![0; (w * h) as usize];
    desk.compose(&mut Canvas::new(&mut frame, w, h, w as usize).expect("a size"), 1);
    let mut out = format!("P6\n{w} {h}\n255\n").into_bytes();
    out.extend(frame.iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8]));
    std::io::stdout().write_all(&out).expect("the output");
}
