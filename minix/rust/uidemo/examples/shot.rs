//! The demo as a picture, made on this machine: `cargo run --example shot --
//! FILE [menu|ask|rename]`, a PPM.

use meecho_toolkit::*;
use std::io::Write;

fn main() {
    let mut args = std::env::args().skip(1);
    let (file, what) = (args.next().expect("a file"), args.next().unwrap_or_default());
    let (w, h) = (1000, 620);
    let mut demo = uidemo::Demo::new("/".as_ref());
    let mut ui = Ui::default();
    let mut i = Input { now: 1_000_000, focused: true, pointer: Some((420, 200)), ..Input::default() };
    let press = |i: Input, b| Input { pressed: Some((b, 1)), ..i };
    let mut steps = vec![i, i, press(i, 1), Input { released: Some(1), ..i }];
    let tap = |k| Input { key: Some(Key { key: k, mods: 0, char: None }), ..i };
    match &*what {
        "menu" => steps.extend([press(i, 2), i, tap(key::DOWN)]),
        "ask" => steps.push(tap(key::DELETE)),
        "rename" => steps.push(tap(key::F2)),
        _ => {}
    }
    i.now += 2_000_000;
    steps.extend([i, i]);
    for s in steps {
        ui.pass(s, (w, h), |ui| demo.ui(ui));
    }
    ui.compare(&mut Damage::default());
    let mut px = vec![0u32; (w * h) as usize];
    let t = std::time::Instant::now();
    for _ in 0..100 {
        ui.paint(&mut Canvas::new(&mut px, w, h, w as usize).unwrap(), Rect::new(0, 0, w, h));
    }
    println!("all of it: {:?}", t.elapsed() / 100);
    let t = std::time::Instant::now();
    for _ in 0..100 {
        ui.pass(i, (w, h), |ui| demo.ui(ui));
    }
    println!("a pass: {:?}", t.elapsed() / 100);
    let mut out = std::io::BufWriter::new(std::fs::File::create(file).unwrap());
    write!(out, "P6 {w} {h} 255\n").unwrap();
    px.iter().for_each(|p| out.write_all(&p.to_be_bytes()[1..]).unwrap());
}
