//! The keyboard: which keys are down, and what they make of the modifiers.

use meecho_display_proto::mods;

/// USB HID usages of the keyboard page.
pub mod usage {
    pub const BACKSPACE: u16 = 0x2a;
    pub const CAPS_LOCK: u16 = 0x39;
    pub const NUM_LOCK: u16 = 0x53;
    pub const TAB: u16 = 0x2b;
    pub const F4: u16 = 0x3d;
    pub const RIGHT: u16 = 0x4f;
    pub const LEFT: u16 = 0x50;
    pub const DOWN: u16 = 0x51;
    pub const UP: u16 = 0x52;
    pub const SPACE: u16 = 0x2c;
    pub const M: u16 = 0x10;
    pub const LEFT_CTRL: u16 = 0xe0;
    pub const LEFT_GUI: u16 = 0xe3;
    pub const RIGHT_GUI: u16 = 0xe7;
}

/// A bit for each of the 256 usages there are.
#[derive(Clone, Copy, Default)]
pub struct KeySet([u64; 4]);

impl KeySet {
    /// False if it was there already, or cannot be.
    pub fn insert(&mut self, key: u16) -> bool {
        let Some(w) = self.0.get_mut(key as usize / 64) else { return false };
        let new = *w & 1 << (key % 64) == 0;
        *w |= 1 << (key % 64);
        new
    }

    pub fn remove(&mut self, key: u16) -> bool {
        let Some(w) = self.0.get_mut(key as usize / 64) else { return false };
        let was = *w & 1 << (key % 64) != 0;
        *w &= !(1 << (key % 64));
        was
    }

    pub fn has(&self, key: u16) -> bool {
        self.0.get(key as usize / 64).is_some_and(|w| w & 1 << (key % 64) != 0)
    }
}

fn is_super(key: u16) -> bool {
    key == usage::LEFT_GUI || key == usage::RIGHT_GUI
}

#[derive(Default)]
pub struct Keyboard {
    down: KeySet,
    locks: u32,
    /// Alt and Shift are down together and nothing else has been pressed:
    /// letting go changes the layout.
    switching: bool,
    /// Super is down and nothing else has been pressed since.
    alone: bool,
    tapped: bool,
}

impl Keyboard {
    /// False if this tells nothing new: a keyboard that repeats by itself.
    pub fn change(&mut self, key: u16, pressed: bool) -> bool {
        self.tapped = false;
        if !pressed {
            self.tapped = std::mem::take(&mut self.alone) && is_super(key);
            if std::mem::take(&mut self.switching) {
                self.next_layout();
            }
            return self.down.remove(key);
        }
        if !self.down.insert(key) {
            return false;
        }
        self.alone = is_super(key) && self.mods() & (mods::ALT | mods::SHIFT | mods::CTRL) == 0;
        self.switching = (usage::LEFT_CTRL..=usage::RIGHT_GUI).contains(&key)
            && self.mods() & (mods::ALT | mods::SHIFT | mods::CTRL | mods::SUPER) == mods::ALT | mods::SHIFT;
        match key {
            usage::CAPS_LOCK => self.locks ^= mods::CAPS_LOCK,
            usage::NUM_LOCK => self.locks ^= mods::NUM_LOCK,
            _ => {}
        }
        true
    }

    /// The key that has just been let go was Super, by itself.
    pub fn is_tap(&self) -> bool {
        self.tapped
    }

    /// The mouse has been used while Super was down.
    pub fn use_mods(&mut self) {
        self.alone = false;
    }

    pub fn next_layout(&mut self) {
        self.locks ^= mods::SECOND_LAYOUT;
    }

    pub fn mods(&self) -> u32 {
        // Ctrl, Shift, Alt, GUI, left and then right.
        let bits = [mods::CTRL, mods::SHIFT, mods::ALT, mods::SUPER];
        (usage::LEFT_CTRL..=usage::RIGHT_GUI)
            .filter(|k| self.down.has(*k))
            .fold(self.locks, |m, k| m | bits[(k - usage::LEFT_CTRL) as usize % 4])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn modifiers() {
        let mut k = Keyboard::default();
        assert!(k.change(0xe1, true) && k.change(0xe5, true));
        assert_eq!(k.mods(), mods::SHIFT);
        k.change(0xe1, false);
        assert_eq!(k.mods(), mods::SHIFT);
        k.change(0xe5, false);
        k.change(usage::CAPS_LOCK, true);
        assert!(!k.change(usage::CAPS_LOCK, true));
        k.change(usage::CAPS_LOCK, false);
        assert_eq!(k.mods(), mods::CAPS_LOCK);
        k.change(usage::CAPS_LOCK, true);
        k.change(0xe2, true);
        k.change(0xe4, true);
        assert_eq!(k.mods(), mods::ALT | mods::CTRL);
        assert!(!k.change(300, true) && !k.change(4, false));
    }

    #[test]
    fn super_alone() {
        let mut k = Keyboard::default();
        k.change(usage::LEFT_GUI, true);
        k.change(usage::LEFT_GUI, false);
        assert!(k.is_tap());
        k.change(usage::LEFT_GUI, true);
        k.change(4, true);
        k.change(4, false);
        assert!(!k.is_tap());
        k.change(usage::LEFT_GUI, false);
        assert!(!k.is_tap());
        k.change(usage::RIGHT_GUI, true);
        k.use_mods();
        k.change(usage::RIGHT_GUI, false);
        assert!(!k.is_tap());
    }

    #[test]
    fn alt_and_shift_change_the_layout() {
        let mut k = Keyboard::default();
        let mut tap = |keys: &[u16]| {
            keys.iter().for_each(|key| assert!(k.change(*key, true)));
            keys.iter().rev().for_each(|key| assert!(k.change(*key, false)));
            k.mods()
        };
        assert_eq!(tap(&[0xe2, 0xe1]), mods::SECOND_LAYOUT);
        assert_eq!(tap(&[0xe2, 0xe1, usage::TAB]), mods::SECOND_LAYOUT, "Alt-Shift-Tab is another");
        assert_eq!(tap(&[0xe0, 0xe2, 0xe1]), mods::SECOND_LAYOUT);
        assert_eq!(tap(&[0xe1, 0xe2]), 0);
    }
}
