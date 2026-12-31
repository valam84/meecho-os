//! The window without a display: someone who clicks and types, and what is
//! to be seen then.

use files::window::Files;
use meecho_toolkit::*;

pub const SIZE: (i32, i32) = (1040, 640);

pub struct Stage {
    ui: Ui,
    pub app: Files,
    state: Input,
}

#[allow(dead_code)]
impl Stage {
    pub fn new(app: Files) -> Stage {
        let mut s = Stage { ui: Ui::default(), app, state: Input { now: 1_000_000, focused: true, ..Input::default() } };
        s.rest();
        s
    }

    fn pass(&mut self, i: Input) {
        let app = &mut self.app;
        self.ui.pass(i, SIZE, |ui| app.ui(ui));
        self.state.now += 16_000;
    }

    /// Lets time go by and the helpers finish.
    pub fn rest(&mut self) {
        for _ in 0..3 {
            self.state.now += 1_000_000;
            self.pass(self.state);
            self.app.settle();
        }
        self.pass(self.state);
    }

    pub fn key(&mut self, key: u32, mods: u32) {
        self.pass(Input { key: Some(Key { key, mods, char: None }), mods, ..self.state });
        self.rest();
    }

    pub fn text(&mut self, text: &str) {
        for c in text.chars() {
            self.pass(Input { key: Some(Key { key: 0, mods: 0, char: Some(c) }), ..self.state });
        }
        self.pass(self.state);
    }

    pub fn click(&mut self, x: i32, y: i32, button: u32, n: u32) {
        self.press(x, y, button, n, 0);
        self.rest();
    }

    pub fn press(&mut self, x: i32, y: i32, button: u32, n: u32, mods: u32) {
        self.state.pointer = Some((x, y));
        self.pass(Input { mods, ..self.state });
        self.pass(Input { pressed: Some((button, n)), mods, ..self.state });
        self.pass(Input { released: Some(button), mods, ..self.state });
    }

    /// The middle of a line of the list.
    pub fn line(n: usize) -> i32 {
        48 + 1 + 30 + 28 * n as i32 + 14
    }

    pub fn picture(&mut self) -> Vec<u32> {
        let (w, h) = SIZE;
        self.ui.compare(&mut Damage::default());
        let mut px = vec![0u32; (w * h) as usize];
        self.ui.paint(&mut Canvas::new(&mut px, w, h, w as usize).unwrap(), Rect::new(0, 0, w, h));
        px
    }
}
