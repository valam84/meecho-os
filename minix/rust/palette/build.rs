//! The colours, from the one place they are written: minix/share/style/palette.

use std::collections::HashMap;
use std::fmt::Write;

const PALETTE: &str = "../../share/style/palette";
const WANTED: [&str; 14] =
    ["ink_deep", "ink", "surface", "green", "yellow", "line", "dim", "muted", "text", "bright", "accent",
    "accent_deep", "red", "magenta"];

fn main() {
    println!("cargo:rerun-if-changed={PALETTE}");
    println!("cargo:rerun-if-changed=build.rs");
    let text = std::fs::read_to_string(PALETTE).expect(PALETTE);
    let mut colors: HashMap<&str, u32> = HashMap::new();
    for line in text.lines() {
        let mut words = line.split_whitespace();
        let (Some(name), Some(value)) = (words.next(), words.next()) else { continue };
        if name.starts_with('#') {
            continue;
        }
        let v = match colors.get(value) {
            Some(v) => *v,
            None => u32::from_str_radix(value, 16).unwrap_or_else(|_| panic!("{line}")),
        };
        colors.insert(name, v);
    }
    let mut out = String::new();
    for name in WANTED {
        writeln!(out, "pub const {}: u32 = 0x{:06x};", name.to_uppercase(), colors[name]).unwrap();
    }
    let ansi: Vec<String> = (0..16).map(|i| format!("0x{:06x}", colors[format!("ansi{i}").as_str()])).collect();
    writeln!(out, "/// Of terminals: eight and the same brighter.").unwrap();
    writeln!(out, "pub const ANSI: [u32; 16] = [{}];", ansi.join(", ")).unwrap();
    let dir = std::env::var("OUT_DIR").unwrap();
    std::fs::write(dir + "/palette.rs", out).unwrap();
}
