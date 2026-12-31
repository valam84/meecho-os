//! The toolkit of MEECHO's own programs: text, buttons, lists, fields, menus
//! and dialogs in the system's colours, drawn by the processor and only where
//! something has changed.
//!
//! Window sizes and widget coordinates are points at 100%. How large a
//! point is, the display server says, and it may change while the program
//! runs: the window is drawn anew and the program notices nothing. With
//! `MEECHO_SCALE=125`, `150` or `200` the server begins at that; the display
//! protocol and damage use surface pixels.
//!
//! A program has its data and one function that says what is in its window:
//!
//! ```no_run
//! use meecho_toolkit::{run, theme, App, Ui};
//!
//! #[derive(Default)]
//! struct Counter(u32);
//!
//! impl App for Counter {
//!     fn title(&self) -> String {
//!         format!("Counted {}", self.0)
//!     }
//!
//!     fn ui(&mut self, ui: &mut Ui) {
//!         let mut r = ui.area().inset(theme::MARGIN);
//!         if ui.button("more", r.cut_top(theme::CONTROL), "One more") {
//!             self.0 += 1;
//!         }
//!     }
//! }
//!
//! run(&mut Counter::default(), (320, 200)).unwrap();
//! ```
//!
//! The function runs for every event and once more before anything is drawn,
//! so it must be quick and must not wait.  What takes long is another
//! process, whose pipe `App::watch` names.  `uidemo` shows everything there
//! is.

pub mod edit;
pub mod icon;
pub mod keymap;
mod list;
mod pane;
mod scene;
pub mod theme;
mod ui;
mod widgets;
mod window;

pub use edit::Field;
pub use icon::Icon;
pub use keymap::key;
pub use list::{Cell, Column, List, Listed};
pub use meecho_display::{mods, now, say, warn};
pub use meecho_raster::{Canvas, Damage, Rect, Scale};
pub use pane::{Pane, Say};
pub use scene::{Picture, Style};
pub use ui::{Align, Id, Input, Key, Touch, Ui};
pub use widgets::{Answer, Edited, Item, Scroll, Weight};
pub use window::{run, scale_of, App};
