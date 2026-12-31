// SPDX-License-Identifier: BSD-2-Clause
mod desktop;
#[cfg(target_vendor = "meecho")]
mod entropy;
#[cfg(test)]
mod itest;
mod launcher;
mod profile;
mod protocol;
mod server;
mod view;
use anyhow::{Context, Result, ensure};
use std::io::{Read, Write};
use zeroize::Zeroizing;

fn progress(stage: u8) {
    let mut pipe = std::io::stdout().lock();
    let _ = pipe.write_all(&[stage]).and_then(|_| pipe.flush());
}

fn session() -> Result<()> {
    let mut data = Zeroizing::new(String::new());
    std::io::stdin().take(2049).read_to_string(&mut data)?;
    let (line, password) = data.split_once('\n').context("missing profile")?;
    let p = profile::Profile::parse(line)?;
    ensure!(
        password.len() <= 512 && !password.contains(char::is_control),
        "invalid input"
    );
    let secret = Zeroizing::new(password.to_owned());
    drop(data);
    let mut remote = protocol::connect(&p, secret, progress)?;
    progress(b'V');
    view::run(&p.name, &mut remote)?;
    progress(b'X');
    Ok(())
}

fn main() -> Result<()> {
    match std::env::args().nth(1).as_deref() {
        Some("--serve") => server::serve(false)?,
        Some("--host") => server::serve(true)?,
        Some("--session") => {
            if session().is_err() {
                std::process::exit(1)
            }
        }
        None => meecho_toolkit::run(&mut launcher::Launcher::new(), (920, 566))?,
        _ => anyhow::bail!("usage: rdp"),
    }
    Ok(())
}
