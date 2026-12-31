//! The window as pictures, made on this machine: `cargo run --example shot --
//! DIRECTORY`, one PPM for each thing worth a look.  The files in them are
//! made for it, in a directory of its own.

use files::place::Place;
use files::text;
use files::window::Files;
use meecho_toolkit::*;
use std::io::Write;
use std::path::{Path, PathBuf};

#[path = "../tests/stage/mod.rs"]
mod stage;
use stage::Stage;

fn save(s: &mut Stage, file: &Path) {
    let (w, h) = stage::SIZE;
    let px = s.picture();
    let mut out = std::io::BufWriter::new(std::fs::File::create(file).unwrap());
    write!(out, "P6 {w} {h} 255\n").unwrap();
    px.iter().for_each(|p| out.write_all(&p.to_be_bytes()[1..]).unwrap());
}

fn put(p: PathBuf, what: impl AsRef<[u8]>) {
    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
    std::fs::write(p, what).unwrap();
}

/// Something to look at.
fn fill(d: &Path) {
    for f in ["Документы", "Загрузки", "Музыка", "Проекты/meecho"] {
        std::fs::create_dir_all(d.join(f)).unwrap();
    }
    put(d.join("Документы/план.txt"), "1. Ядро\n2. Экран\n3. Окна\n");
    put(d.join("Документы/отчёт.md"), "# Отчёт\n");
    let text = "MEECHO для обычных ПК\n\nЧто уже есть:\n  - микроядро на x86_64\n  - экранный сервер и окна\n  - проводник\n\nWhat is read here comes through a\nprocess of its own: a file that breaks\nits reader does not break the window.\n";
    put(d.join("заметки.txt"), text);
    put(d.join("hello.c"), "#include <stdio.h>\n\nint main(void)\n{\n\tprintf(\"hello\\n\");\n\treturn 0;\n}\n");
    put(d.join(".profile"), "PATH=/bin\n");
    put(d.join("данные.bin"), [0u8, 1, 2, 3, 0x4d, 0x45, 0x45, 0x43, 0x48, 0x4f, 0xff, 0xfe].repeat(40));
    let mut p = image::RgbImage::new(900, 600);
    for (x, y, px) in p.enumerate_pixels_mut() {
        // A hill and the sun over it.
        let (fx, fy) = (x as f32 / 900.0, y as f32 / 600.0);
        let hill = 0.62 + 0.12 * (fx * 7.0).sin() + 0.05 * (fx * 17.0).cos();
        let sun = ((fx - 0.7) * 1.5).hypot(fy - 0.28) < 0.1;
        let c = if fy > hill { [40.0, 90.0 - 40.0 * fy, 80.0] } else if sun { [255.0, 220.0, 140.0] } else { [60.0 + 160.0 * fy, 90.0 + 90.0 * fy, 170.0 - 30.0 * fy] };
        *px = image::Rgb(c.map(|v: f32| v as u8));
    }
    p.save(d.join("закат.png")).unwrap();
}

fn main() {
    // Helpers are the program again, which here is this one.
    if std::env::args().nth(1).is_some_and(|a| a == files::worker::NAME) {
        let _ = files::worker::main();
        return;
    }
    let out = PathBuf::from(std::env::args_os().nth(1).expect("a directory"));
    text::speak(std::env::args().nth(2).is_some_and(|l| l == "en"));
    let d = std::env::temp_dir().join("files-shot/meecho");
    let _ = std::fs::remove_dir_all(&d);
    fill(&d);
    unsafe { std::env::set_var("HOME", &d) };
    let mut s = Stage::new(Files::new(Place::Folder(d.clone())));
    let line = |n: i32| 48 + 1 + 30 + 28 * n + 14;
    s.click(400, line(4), 1, 1);
    save(&mut s, &out.join("1-text.ppm"));
    s.click(400, line(6), 1, 1);
    save(&mut s, &out.join("2-picture.ppm"));
    s.click(400, line(5), 1, 1);
    save(&mut s, &out.join("3-bytes.ppm"));
    s.click(400, line(0), 2, 1);
    save(&mut s, &out.join("4-menu.ppm"));
    s.key(key::ESCAPE, 0);
    s.click(400, line(6), 1, 1);
    s.key(key::F2, 0);
    save(&mut s, &out.join("5-rename.ppm"));
    s.key(key::ESCAPE, 0);
    s.click(400, 560, 2, 1);
    save(&mut s, &out.join("6-menu-empty.ppm"));
    s.key(key::ESCAPE, 0);
    // The same name twice, and an archive.
    s.click(400, line(7), 1, 1);
    s.key(key::A, mods::CTRL);
    s.key(key::C, mods::CTRL);
    put(d.join("Документы/заметки.txt"), "старые\n");
    put(d.join("Документы/hello.c"), "main(){}\n");
    s.click(400, line(0), 1, 1);
    s.click(400, line(7), 1, 1);
    s.press(400, line(4), 1, 1, mods::CTRL);
    s.key(key::C, mods::CTRL);
    s.click(400, line(0), 1, 1);
    s.click(400, line(0), 1, 2);
    s.key(key::V, mods::CTRL);
    save(&mut s, &out.join("7-taken.ppm"));
    s.key(key::ESCAPE, 0);
    s.key(key::BACKSPACE, 0);
    s.click(400, line(3), 1, 1);
    s.press(400, line(7), 1, 1, mods::SHIFT);
    s.app.ask_to_pack();
    s.rest();
    save(&mut s, &out.join("8-pack.ppm"));
    s.key(key::ENTER, 0);
    s.key(key::ENTER, 0);
    s.click(400, line(6), 1, 1);
    save(&mut s, &out.join("9-archive.ppm"));
    s.key(key::BACKSPACE, 0);
    s.click(400, line(1), 1, 1);
    s.key(key::DELETE, 0);
    s.click(400, line(4), 1, 1);
    s.key(key::DELETE, 0);
    s.click(100, 49 + 28 * 5 + 14, 1, 1);
    s.click(400, line(0), 1, 1);
    save(&mut s, &out.join("a-trash.ppm"));
    let _ = std::fs::remove_dir_all(&d);
}
