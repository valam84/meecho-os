//! The font of the console, sys/dev/wsfont/spleen8x16.h, as an array: 95
//! glyphs from the space on, sixteen bytes each.

const FONT: &str = "../../../sys/dev/wsfont/spleen8x16.h";

fn main() {
    println!("cargo:rerun-if-changed={FONT}");
    println!("cargo:rerun-if-changed=build.rs");
    let text = String::from_utf8_lossy(&std::fs::read(FONT).expect(FONT)).into_owned();
    let data = text.split("_data[] = {").nth(1).expect("the glyphs");
    let bytes: Vec<u8> = data
        .split("0x")
        .skip(1)
        .filter_map(|h| u8::from_str_radix(h.get(..2)?, 16).ok())
        .take(95 * 16)
        .collect();
    assert_eq!(bytes.len(), 95 * 16);
    let dir = std::env::var("OUT_DIR").unwrap();
    std::fs::write(dir + "/font.rs", format!("&{bytes:?}")).unwrap();
}
