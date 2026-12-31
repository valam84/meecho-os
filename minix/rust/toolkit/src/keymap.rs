//! What a key means: the American layout and the Russian one of a PC.

use meecho_display::mods;

/// Keys by their USB HID usage, page and all.
pub mod key {
    pub const A: u32 = 0x7_0004;
    pub const C: u32 = 0x7_0006;
    pub const E: u32 = 0x7_0008;
    pub const F: u32 = 0x7_0009;
    pub const H: u32 = 0x7_000b;
    pub const L: u32 = 0x7_000f;
    pub const N: u32 = 0x7_0011;
    pub const O: u32 = 0x7_0012;
    pub const Q: u32 = 0x7_0014;
    pub const R: u32 = 0x7_0015;
    pub const S: u32 = 0x7_0016;
    pub const T: u32 = 0x7_0017;
    pub const V: u32 = 0x7_0019;
    pub const W: u32 = 0x7_001a;
    pub const X: u32 = 0x7_001b;
    pub const Y: u32 = 0x7_001c;
    pub const Z: u32 = 0x7_001d;
    /// And up to 9 after it.
    pub const ONE: u32 = 0x7_001e;
    pub const ENTER: u32 = 0x7_0028;
    pub const ESCAPE: u32 = 0x7_0029;
    pub const BACKSPACE: u32 = 0x7_002a;
    pub const TAB: u32 = 0x7_002b;
    pub const SPACE: u32 = 0x7_002c;
    pub const MINUS: u32 = 0x7_002d;
    pub const PLUS: u32 = 0x7_002e;
    pub const PAD_MINUS: u32 = 0x7_0056;
    pub const PAD_PLUS: u32 = 0x7_0057;
    pub const F1: u32 = 0x7_003a;
    pub const F2: u32 = 0x7_003b;
    pub const F3: u32 = 0x7_003c;
    pub const F5: u32 = 0x7_003e;
    pub const F10: u32 = 0x7_0043;
    pub const INSERT: u32 = 0x7_0049;
    pub const HOME: u32 = 0x7_004a;
    pub const PAGE_UP: u32 = 0x7_004b;
    pub const DELETE: u32 = 0x7_004c;
    pub const END: u32 = 0x7_004d;
    pub const PAGE_DOWN: u32 = 0x7_004e;
    pub const RIGHT: u32 = 0x7_004f;
    pub const LEFT: u32 = 0x7_0050;
    pub const DOWN: u32 = 0x7_0051;
    pub const UP: u32 = 0x7_0052;
    pub const SUPER: u32 = 0x7_00e3;
    pub const MENU: u32 = 0x7_0065;
}

/// Of the usages 0x04 to 0x38; those without a character have a blank.
const FIRST: u32 = 0x04;
const US: [&str; 2] = [
    "abcdefghijklmnopqrstuvwxyz1234567890     -=[]\\ ;'`,./",
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()     _+{}| :\"~<>?",
];
const RU: [&str; 2] = [
    "фисвуапршолдьтщзйкыегмцчня1234567890     -=хъ\\ жэёбю.",
    "ФИСВУАПРШОЛДЬТЩЗЙКЫЕГМЦЧНЯ!\"№;%:?*()     _+ХЪ/ ЖЭЁБЮ,",
];
/// From 0x54: the keypad with Num Lock.
const PAD: &str = "/*-+\n1234567890.";

/// The character that a key writes.
pub fn char_of(key: u32, m: u32) -> Option<char> {
    if m & (mods::CTRL | mods::ALT | mods::SUPER) != 0 || key >> 16 != 7 {
        return None;
    }
    let code = key & 0xffff;
    if code == key::SPACE & 0xffff {
        return Some(' ');
    }
    if (0x54..=0x63).contains(&code) {
        // Five of them are the same with and without the lock.
        let c = PAD.chars().nth(code as usize - 0x54)?;
        return (c != '\n' && (code < 0x59 || m & mods::NUM_LOCK != 0)).then_some(c);
    }
    let shift = m & mods::SHIFT != 0;
    let pick = |shift: bool| {
        let table = if m & mods::SECOND_LAYOUT != 0 { &RU } else { &US };
        table[shift as usize].chars().nth(code.checked_sub(FIRST)? as usize)
    };
    // Caps Lock is for letters alone.
    let letter = pick(false)?.is_alphabetic();
    pick(shift != (letter && m & mods::CAPS_LOCK != 0)).filter(|c| *c != ' ')
}

/// The keypad's keys as the ones they stand for.
pub fn plain(key: u32, m: u32) -> u32 {
    if key == 0x7_0058 {
        return key::ENTER;
    }
    if m & mods::NUM_LOCK != 0 {
        return key;
    }
    match key {
        0x7_0059 => key::END,
        0x7_005a => key::DOWN,
        0x7_005b => key::PAGE_DOWN,
        0x7_005c => key::LEFT,
        0x7_005e => key::RIGHT,
        0x7_005f => key::HOME,
        0x7_0060 => key::UP,
        0x7_0061 => key::PAGE_UP,
        0x7_0062 => key::INSERT,
        0x7_0063 => key::DELETE,
        k => k,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn letters_and_signs() {
        let ru = mods::SECOND_LAYOUT;
        for (key, m, c) in [
            (0x04, 0, 'a'),
            (0x04, mods::SHIFT, 'A'),
            (0x04, mods::CAPS_LOCK, 'A'),
            (0x04, mods::CAPS_LOCK | mods::SHIFT, 'a'),
            (0x1e, mods::CAPS_LOCK, '1'),
            (0x20, ru | mods::SHIFT, '№'),
            (0x1d, ru, 'я'),
            (0x14, ru, 'й'),
            (0x35, ru | mods::CAPS_LOCK, 'Ё'),
            (0x36, ru, 'б'),
            (0x38, ru, '.'),
            (0x38, 0, '/'),
            (0x31, 0, '\\'),
            (0x33, 0, ';'),
            (0x2c, ru, ' '),
            (0x59, mods::NUM_LOCK, '1'),
            (0x57, 0, '+'),
        ] {
            assert_eq!(char_of(0x7_0000 | key, m), Some(c), "{key:x} {m}");
        }
        for (key, m) in [(0x04, mods::CTRL), (0x28, 0), (0x2a, 0), (0x32, 0), (0x59, 0), (0x58, 0), (0xe1, 0), (0x4f, 0)] {
            assert_eq!(char_of(0x7_0000 | key, m), None, "{key:x}");
        }
        assert!(US.iter().chain(&RU).all(|t| t.chars().count() == 0x39 - 4));
    }
}
