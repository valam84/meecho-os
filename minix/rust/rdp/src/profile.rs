// SPDX-License-Identifier: BSD-2-Clause
use anyhow::{Context, Result, ensure};
use std::{fs, io::Write, net::IpAddr, os::unix::fs::OpenOptionsExt, path::Path};

pub const SIZES: [(u16, u16); 3] = [(1280, 720), (1600, 900), (1920, 1080)];
pub const LIMIT: usize = 48;

// No credentials in the saved record. The optional account name is a login hint.
#[derive(Clone, Default, Debug, PartialEq)]
pub struct Profile {
    pub name: String,
    pub address: String,
    pub user: String,
    pub size: usize,
    pub login_screen: bool,
}

impl Profile {
    pub fn endpoint(&self) -> Result<(String, u16)> {
        let s = self.address.trim();
        ensure!(!s.is_empty() && s.len() <= 253, "Укажите адрес компьютера");
        if let Ok(ip) = s.parse::<IpAddr>() {
            return Ok((ip.to_string(), 3389));
        }
        let (host, port) = if let Some((h, p)) = s.rsplit_once(':') {
            let port = p
                .parse::<u16>()
                .ok()
                .filter(|p| *p != 0)
                .context("Проверьте порт")?;
            (h, port)
        } else {
            (s, 3389)
        };
        let host = host
            .strip_prefix('[')
            .and_then(|h| h.strip_suffix(']'))
            .unwrap_or(host);
        rustls::pki_types::ServerName::try_from(host).context("Проверьте адрес компьютера")?;
        Ok((host.to_owned(), port))
    }

    pub fn validate(&self) -> Result<()> {
        self.endpoint()?;
        ensure!(
            self.size < SIZES.len()
                && !self.name.trim().is_empty()
                && self.name.len() <= 96
                && self.user.len() <= 160
                && [&self.address, &self.user, &self.name]
                    .iter()
                    .all(|s| !s.contains(char::is_control)),
            "Проверьте название и учётную запись"
        );
        Ok(())
    }

    pub fn encode(&self) -> String {
        format!(
            "{}\t{}\t{}\t{}\t{}",
            self.name, self.address, self.user, self.size, self.login_screen
        )
    }
    pub fn parse(line: &str) -> Result<Self> {
        let parts: Vec<_> = line.split('\t').collect();
        ensure!(parts.len() == 5, "Повреждён профиль");
        let p = Self {
            name: parts[0].into(),
            address: parts[1].into(),
            user: parts[2].into(),
            size: parts[3].parse()?,
            login_screen: parts[4].parse()?,
        };
        p.validate()?;
        Ok(p)
    }
}

pub fn load(path: &Path) -> Result<Vec<Profile>> {
    use std::io::Read;
    let file = match fs::File::open(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Vec::new()),
        other => other?,
    };
    let mut data = String::new();
    file.take(32769).read_to_string(&mut data)?;
    ensure!(
        data.len() <= 32768 && data.lines().count() <= LIMIT,
        "Слишком большой файл профилей"
    );
    data.lines().map(Profile::parse).collect()
}

pub fn save(path: &Path, profiles: &[Profile]) -> Result<()> {
    ensure!(profiles.len() <= LIMIT, "Слишком много компьютеров");
    for p in profiles {
        p.validate()?;
    }
    let tmp = path.with_extension(format!("tmp-{}", std::process::id()));
    let mut file = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(&tmp)?;
    let result = (|| -> Result<()> {
        for p in profiles {
            writeln!(file, "{}", p.encode())?;
        }
        file.sync_all()?;
        drop(file);
        fs::rename(&tmp, path)?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_file(&tmp);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    fn pc(address: &str) -> Profile {
        Profile {
            address: address.into(),
            name: "Дом".into(),
            ..Default::default()
        }
    }
    #[test]
    fn endpoints() {
        for (s, h, p) in [
            ("a.example", "a.example", 3389),
            ("127.0.0.1:3391", "127.0.0.1", 3391),
            ("[::1]:3393", "::1", 3393),
            ("::1", "::1", 3389),
        ] {
            assert_eq!(pc(s).endpoint().unwrap(), (h.into(), p));
        }
        for s in [
            "",
            "evil\t:123",
            "a.example:0",
            "a.example:99999",
            "http://a.example",
            "a.example\n",
        ] {
            assert!(pc(s).validate().is_err());
        }
    }
    #[test]
    fn saved_records_are_private_and_bounded() {
        use std::os::unix::fs::MetadataExt;
        let path = std::env::temp_dir().join(format!(
            "meecho-rdp-test-{}-{}",
            std::process::id(),
            meecho_sys::now()
        ));
        let list = vec![pc("a.example"), pc("b.example")];
        save(&path, &list).unwrap();
        assert_eq!(fs::metadata(&path).unwrap().mode() & 0o777, 0o600);
        assert!(save(&path, &vec![pc("c.example"); LIMIT + 1]).is_err());
        assert_eq!(load(&path).unwrap(), list);
        fs::remove_file(path).unwrap();
        assert!(Profile::parse("a\tb\tc\t999\tfalse").is_err());
        assert!(Profile::parse("a\tb\tc\t1\tfalse\textra").is_err());
    }
}
