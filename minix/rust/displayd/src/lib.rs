//! The display server without the system around it: everything here takes
//! values and gives values, so `cargo test` runs it on any machine.
//! `main.rs` connects it to the screen, the input devices and the sockets.

pub mod desk;
pub mod keys;
pub mod picture;
pub mod pointer;
pub mod queue;

/// The system's colours.
pub mod palette {
    include!(concat!(env!("OUT_DIR"), "/palette.rs"));
}
