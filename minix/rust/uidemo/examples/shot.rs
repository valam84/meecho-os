//! The demo as a picture, made on this machine, after a script of a user's
//! doings: `shot FILE DIRECTORY WORD...`, a PPM.  Words: `at:X,Y` moves the
//! pointer in pixels, `wheel:N` scrolls N points, `press:B` and `release:B` a button, `key:K,MODS` a key by its
//! usage on the keyboard's page, `away` takes the pointer out, `time` says
//! what a pass and a picture cost here.
//!
//! port/test/x86_64/qemu-toolkit.py does the same to the program in MEECHO
//! and compares.

use meecho_toolkit::*;
use std::io::Write;
use std::time::Instant;

fn main() {
    let mut args = std::env::args().skip(1);
    let file = args.next().expect("a file");
    let mut demo = uidemo::Demo::new(args.next().unwrap_or("/".into()).as_ref());
    // The guest may have received Resize to leave room for the frame.
    let scale = theme::scale();
    let (w, h) = match std::env::var("SHOT_SIZE") {
        Ok(size) => {
            let (w, h) = size.split_once('x').expect("SHOT_SIZE=WIDTHxHEIGHT");
            (w.parse().unwrap(), h.parse().unwrap())
        }
        Err(_) => (scale.px(1000), scale.px(620)),
    };
    let mut ui = Ui::at_scale(scale);
    let mut i = Input { now: 1_000_000, focused: true, ..Input::default() };
    let mut px = vec![0u32; (w * h) as usize];
    let mut timed = false;
    let mut pass = |i| ui.pass(i, (w, h), |ui| demo.ui(ui));
    pass(i);
    for word in args {
        let (what, rest) = word.split_once(':').unwrap_or((&word, ""));
        let n: Vec<i32> = rest.split(',').filter_map(|v| v.parse().ok()).collect();
        match (what, &n[..]) {
            ("at", [x, y]) => i.pointer = Some((*x, *y)),
            ("away", _) => i.pointer = None,
            ("wheel", [wheel]) => pass(Input { wheel: *wheel, ..i }),
            ("press", [b]) => pass(Input { pressed: Some((*b as u32, 1)), ..i }),
            ("release", [b]) => pass(Input { released: Some(*b as u32), ..i }),
            ("key", [k, m]) => {
                let (key, mods) = (7 << 16 | *k as u32, *m as u32);
                pass(Input { key: Some(Key { key, mods, char: keymap::char_of(key, mods) }), mods, ..i })
            }
            ("time", _) => timed = true,
            _ => panic!("what is {word}?"),
        }
        pass(i);
    }
    // All that moves comes to rest; a cursor is seen in every other second.
    for _ in 0..3 {
        i.now += 2_120_000;
        pass(i);
    }
    if timed {
        let t = Instant::now();
        (0..100).for_each(|_| pass(i));
        println!("a pass: {:?}", t.elapsed() / 100);
    }
    ui.compare(&mut Damage::default());
    let t = Instant::now();
    for _ in 0..if timed { 100 } else { 1 } {
        ui.paint(&mut Canvas::new(&mut px, w, h, w as usize).unwrap(), Rect::new(0, 0, w, h));
    }
    if timed {
        println!("all of it: {:?}", t.elapsed() / 100);
    }
    let mut out = std::io::BufWriter::new(std::fs::File::create(file).unwrap());
    writeln!(out, "P6 {w} {h} 255").unwrap();
    px.iter().for_each(|p| out.write_all(&p.to_be_bytes()[1..]).unwrap());
}
