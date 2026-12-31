//! The display server without the system around it: everything here takes
//! values and gives values, so `cargo test` runs it on any machine.
//! `main.rs` connects it to the screen, the input devices and the sockets.

mod clip;
pub mod desk;
pub mod keys;
pub mod layout;
pub use meecho_motion as motion;
pub mod paint;
pub mod picture;
pub mod pointer;
pub mod queue;
pub mod rest;
pub mod window;
pub mod incoming;
