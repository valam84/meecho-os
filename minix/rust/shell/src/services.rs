//! The system's services: which has been started anew, and which is gone.  A
//! look at what the system says of each now, once in a while, misses nothing:
//! the counters tell what has been in between.

use std::collections::HashMap;
use std::path::{Path, PathBuf};

/// A service that is not there for so many looks is gone; for one it may be
/// between two lives.
const GONE: u32 = 3;

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum News {
    Restarted { name: String, pid: i32, times: u32 },
    Stopped { name: String },
}

struct Service {
    endpoint: i32,
    restarts: u32,
    missing: u32,
}

pub struct Services {
    place: PathBuf,
    known: Option<HashMap<String, Service>>,
}

impl Default for Services {
    fn default() -> Services {
        Services::at("/proc/service".as_ref())
    }
}

impl Services {
    pub fn at(place: &Path) -> Services {
        Services { place: place.into(), known: None }
    }

    pub fn look(&mut self) -> Vec<News> {
        let mut news = Vec::new();
        let Ok(dir) = std::fs::read_dir(&self.place) else { return news };
        let mut there = HashMap::new();
        for e in dir.flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            // One that ends just now has nothing to say.
            let Ok(text) = std::fs::read_to_string(e.path()) else { continue };
            let get = |key: &str| {
                let line = text.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(':'));
                line.and_then(|v| v.trim().parse::<i32>().ok())
            };
            if let (Some(endpoint), Some(restarts)) = (get("endpoint"), get("restarts")) {
                there.insert(name, (endpoint, restarts.max(0) as u32, get("pid").unwrap_or(0)));
            }
        }
        let first = self.known.is_none();
        let known = self.known.get_or_insert_with(HashMap::new);
        for (name, &(endpoint, restarts, pid)) in &there {
            let new = Service { endpoint, restarts, missing: 0 };
            if let Some(old) = known.insert(name.clone(), new) {
                if old.endpoint != endpoint || old.restarts != restarts {
                    news.push(News::Restarted { name: name.clone(), pid, times: restarts });
                }
            }
        }
        known.retain(|name, s| {
            if there.contains_key(name) {
                return true;
            }
            s.missing += 1;
            if s.missing == GONE && !first {
                news.push(News::Stopped { name: name.clone() });
            }
            s.missing < GONE
        });
        news
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_restart_is_told_once_and_a_stop_after_a_while() {
        let dir = std::env::temp_dir().join(format!("services-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let say = |name: &str, endpoint, restarts| {
            let text = format!("filename: {name}\nendpoint: {endpoint}\npid:      77\nrestarts: {restarts}\n");
            std::fs::write(dir.join(name), text).unwrap();
        };
        let mut s = Services::at(&dir);
        say("lwip", 100, 0);
        say("uds", 101, 0);
        assert_eq!(s.look(), []);
        assert_eq!(s.look(), []);
        say("lwip", 200, 1);
        say("new", 5, 0);
        assert_eq!(s.look(), [News::Restarted { name: "lwip".into(), pid: 77, times: 1 }]);
        assert_eq!(s.look(), []);
        std::fs::remove_file(dir.join("uds")).unwrap();
        assert_eq!(s.look(), []);
        assert_eq!(s.look(), []);
        assert_eq!(s.look(), [News::Stopped { name: "uds".into() }]);
        assert_eq!(s.look(), []);
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
