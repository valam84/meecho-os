//! `shell`: the desktop's panel, menu and notes.  `shell notify TEXT [MORE]`:
//! tell the user something.
//!
//! The first process only watches over a second one, which is the shell: if
//! it falls, or hangs and the display server ends it, there is another.

use meecho_display::{now, warn, Display};
use std::io;
use std::process::{Command, ExitCode};
use std::time::Duration;

const KEPT: &str = "--kept";
/// So many falls within so many microseconds, and it is given up.
const FALLS: usize = 5;
const WITHIN: u64 = 30_000_000;
/// The display server may be starting just now.
const PATIENCE: u64 = 10_000_000;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    let r = match args[..] {
        [] => return keep(),
        [KEPT] => shell::screen::run(),
        ["notify", about] => notify(about, ""),
        ["notify", about, more] => notify(about, more),
        _ => {
            warn!("usage: shell [notify text [more]]");
            return ExitCode::from(2);
        }
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("shell: {e}");
            ExitCode::FAILURE
        }
    }
}

fn notify(about: &str, more: &str) -> io::Result<()> {
    Display::connect()?.tell(about, more)
}

fn keep() -> ExitCode {
    let until = now() + PATIENCE;
    while let Err(e) = Display::connect() {
        if now() > until {
            warn!("shell: {e}");
            return ExitCode::FAILURE;
        }
        std::thread::sleep(Duration::from_millis(100));
    }
    let name = std::env::args_os().next().unwrap_or("shell".into());
    let mut falls: Vec<u64> = Vec::new();
    loop {
        let status = match Command::new(&name).arg(KEPT).status() {
            Ok(s) => s,
            Err(e) => {
                warn!("shell: {e}");
                return ExitCode::FAILURE;
            }
        };
        // One that ends with a code has said why, and would again.
        if let Some(code) = status.code() {
            return ExitCode::from(code as u8);
        }
        let t = now();
        falls.retain(|f| t - f < WITHIN);
        falls.push(t);
        if falls.len() >= FALLS {
            warn!("shell: it has fallen {FALLS} times ({status}), that is enough");
            return ExitCode::FAILURE;
        }
    }
}
