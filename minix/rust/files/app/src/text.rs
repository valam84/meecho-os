//! Two languages, by LC_ALL, LC_MESSAGES or LANG, whichever is set first.
//! With none of them the window is Russian and the commands are English: the
//! console's font has no Cyrillic letters.

use crate::texts::TEXTS;
use rf_core::format;
use std::sync::OnceLock;

static ENGLISH: OnceLock<bool> = OnceLock::new();

pub fn init(otherwise_english: bool) {
    let lang = ["LC_ALL", "LC_MESSAGES", "LANG"].iter().find_map(|v| std::env::var(v).ok().filter(|v| !v.is_empty()));
    speak(match lang {
        Some(l) if l.starts_with("en") => true,
        Some(l) if l.starts_with("ru") => false,
        _ => otherwise_english,
    });
}

/// The first call counts.
pub fn speak(english: bool) {
    if ENGLISH.set(english).is_err() {
        return;
    }
    rf_core::tr::set_translator(translate);
    format::set_english(english);
    format::set_units(if english { None } else { format::units_for("ru") });
    format::set_date_style(if english { format::DateStyle::Universal } else { format::DateStyle::Local });
}

fn is_english() -> bool {
    *ENGLISH.get().unwrap_or(&false)
}

pub fn t(english: &'static str, russian: &'static str) -> &'static str {
    if is_english() { english } else { russian }
}

/// rustyfiles' own texts.
fn translate(key: &'static str) -> &'static str {
    match TEXTS.binary_search_by(|e| e.0.as_bytes().cmp(key.as_bytes())) {
        Ok(i) => t(TEXTS[i].1, TEXTS[i].2),
        Err(_) => key,
    }
}

/// Why the system would not.
pub fn reason(e: &std::io::Error) -> String {
    let known = match e.raw_os_error() {
        Some(libc::ENOENT) => t("not there", "не найдено"),
        Some(libc::EACCES | libc::EPERM) => t("not allowed", "нет прав"),
        Some(libc::EEXIST) => t("the name is taken", "имя занято"),
        Some(libc::ENOTDIR) => t("not a folder", "это не папка"),
        Some(libc::EISDIR) => t("this is a folder", "это папка"),
        Some(libc::ENOSPC) => t("the disk is full", "на диске нет места"),
        Some(libc::EROFS) => t("the disk is read-only", "диск только для чтения"),
        Some(libc::ENOTEMPTY) => t("the folder is not empty", "папка не пуста"),
        Some(libc::EBUSY) => t("in use", "занято"),
        Some(libc::ENAMETOOLONG) => t("the name is too long", "имя слишком длинное"),
        Some(libc::EIO) => t("the disk does not read or write", "ошибка чтения или записи диска"),
        _ => return e.to_string(),
    };
    known.into()
}

/// "1 файл", "2 файла", "5 файлов".
pub fn count(n: usize, english: [&str; 2], russian: [&str; 3]) -> String {
    let word = if is_english() {
        english[usize::from(n != 1)]
    } else {
        match (n % 10, n % 100) {
            (_, 11..=14) => russian[2],
            (1, _) => russian[0],
            (2..=4, _) => russian[1],
            _ => russian[2],
        }
    };
    format!("{n} {word}")
}

pub fn items(n: usize) -> String {
    count(n, ["item", "items"], ["объект", "объекта", "объектов"])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_table_is_in_order_and_whole() {
        assert!(TEXTS.windows(2).all(|w| w[0].0.as_bytes() < w[1].0.as_bytes()));
        for (key, en, ru) in TEXTS {
            // What is filled in must be in each language.
            for hole in key.split('{').skip(1).filter_map(|s| s.split_once('}')).map(|s| format!("{{{}}}", s.0)) {
                assert!(en.contains(&hole) && ru.contains(&hole), "{key}: {hole}");
            }
        }
    }

    #[test]
    fn numbers_have_their_words() {
        speak(false);
        let all: Vec<String> = [1, 2, 5, 11, 12, 21, 22, 111].iter().map(|n| items(*n)).collect();
        assert_eq!(
            all.join(", "),
            "1 объект, 2 объекта, 5 объектов, 11 объектов, 12 объектов, 21 объект, 22 объекта, 111 объектов"
        );
    }
}
