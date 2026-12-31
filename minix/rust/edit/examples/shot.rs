//! The editor as a picture, made on this machine: `shot FILE TEXT [WORD]`, a
//! PPM; with a word, that is searched for.

use meecho_toolkit::*;
use std::io::Write;

fn main() {
    let mut args = std::env::args().skip(1);
    let file = args.next().expect("a file");
    let mut e = ::edit::Edit::default();
    e.open(args.next().expect("a text").as_ref());
    let (w, h) = (900, 640);
    let mut ui = Ui::default();
    let mut i = Input { now: 1_000_000, focused: true, ..Input::default() };
    ui.pass(i, (w, h), |ui| e.ui(ui));
    if let Some(word) = args.next() {
        let first = Key { key: key::F, mods: mods::CTRL, char: None };
        let rest = word.chars().map(|c| Key { key: 0, mods: 0, char: Some(c) });
        for k in std::iter::once(first).chain(rest) {
            ui.pass(Input { key: Some(k), ..i }, (w, h), |ui| e.ui(ui));
            ui.pass(i, (w, h), |ui| e.ui(ui));
        }
    }
    for _ in 0..3 {
        i.now += 2_120_000;
        ui.pass(i, (w, h), |ui| e.ui(ui));
    }
    ui.compare(&mut Damage::default());
    let mut px = vec![0u32; (w * h) as usize];
    ui.paint(&mut Canvas::new(&mut px, w, h, w as usize).unwrap(), Rect::new(0, 0, w, h));
    let mut out = std::io::BufWriter::new(std::fs::File::create(file).unwrap());
    writeln!(out, "P6 {w} {h} 255").unwrap();
    px.iter().for_each(|p| out.write_all(&p.to_be_bytes()[1..]).unwrap());
}
