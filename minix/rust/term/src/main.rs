//! `term`: a shell in a window; `term -e COMMAND`: a command in one, and the
//! window stays until it has been read.

use meecho_toolkit::{run, warn};
use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let command = match args.iter().map(String::as_str).collect::<Vec<_>>()[..] {
        [] => None,
        ["-e", ..] if args.len() > 1 => Some(args[1..].join(" ")),
        _ => {
            warn!("usage: term [-e command]");
            return ExitCode::from(2);
        }
    };
    // A hundred by thirty letters.
    match run(&mut term::Term::new(command.as_deref()), (922, 616)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("term: {e}");
            ExitCode::FAILURE
        }
    }
}
