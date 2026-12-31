//! The file manager of MEECHO.  What it does with files is rustyfiles' (the
//! crates beside this one); here are the window, the commands and what lies
//! between.
//!
//! Whatever may take long, or reads what a stranger has made (archives,
//! pictures), is done by a second process, this program again: `helper` is
//! the window's end of it, `worker` the other, `wire` what they say.  The
//! commands (`cli`) do the same jobs without a second process.

pub mod cli;
pub mod helper;
pub mod job;
pub mod look;
pub mod place;
pub mod text;
mod texts;
mod view;
pub mod window;
pub mod wire;
pub mod worker;
