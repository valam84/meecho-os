//! The system's colours, 0xRRGGBB, taken from minix/share/style/palette when
//! this is built.
#![no_std]

include!(concat!(env!("OUT_DIR"), "/palette.rs"));
