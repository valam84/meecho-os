use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let command = args.first().and_then(|a| a.to_str()).is_some_and(files::cli::is_command);
    files::text::init(command);
    match args.first().and_then(|a| a.to_str()) {
        Some(files::worker::NAME) => files::worker::main(),
        _ if command => files::cli::main(&args),
        _ => files::window::main(args.first()),
    }
}
