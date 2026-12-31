use meecho_toolkit::{run, warn};
use std::process::ExitCode;

fn main() -> ExitCode {
    let path = std::env::args_os().nth(1).unwrap_or("/".into());
    match run(&mut uidemo::Demo::new(path.as_ref()), (1000, 620)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("uidemo: {e}");
            ExitCode::FAILURE
        }
    }
}
