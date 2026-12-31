//! `edit`: a text file in a window; `edit PATH`: this one, which need not be
//! there yet.

use meecho_toolkit::{run, warn};
use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let mut app = edit::Edit::default();
    match &args[..] {
        [] => {}
        [path] => app.open(path.as_ref()),
        _ => {
            warn!("usage: edit [path]");
            return ExitCode::from(2);
        }
    }
    match run(&mut app, (900, 640)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            // Do not take what was written along.
            app.rescue();
            warn!("edit: {e}");
            ExitCode::FAILURE
        }
    }
}
