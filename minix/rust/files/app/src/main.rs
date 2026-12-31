use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    files::text::init();
    match args.first().and_then(|a| a.to_str()) {
        Some(files::worker::NAME) => files::worker::main(),
        Some(a) if files::cli::is_command(a) => files::cli::main(&args),
        _ => files::window::main(args.first()),
    }
}
