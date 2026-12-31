//! Copy, move, delete and trash: rustyfiles' engine (ops.rs in
//! external/mit/rustyfiles) with the few types it takes from the program
//! around it.  Those are cut down from rustyfiles' rf-linux/src/platform.rs
//! (MIT, external/mit/rustyfiles/dist/LICENSE).

pub mod fastcopy {
    use std::path::PathBuf;
    use std::time::SystemTime;

    pub const VERIFYING: &str = "Verifying…";

    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum Verify {
        Off,
        Quick,
        Full,
    }

    /// A name that is taken where an item goes.
    #[derive(Debug, Clone)]
    pub struct Conflict {
        pub src: PathBuf,
        pub dst: PathBuf,
        pub src_dir: bool,
        pub dst_dir: bool,
        pub src_size: u64,
        pub dst_size: u64,
        pub src_time: Option<SystemTime>,
        pub dst_time: Option<SystemTime>,
    }

    /// `As` is "keep both" under a name the user typed.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum Resolve {
        Replace,
        Skip,
        KeepBoth,
        As(String),
    }
}

pub mod fileops {
    use crate::fastcopy::{Conflict, Resolve, Verify};
    use std::collections::HashMap;
    use std::ffi::OsString;
    use std::path::{Path, PathBuf};
    use std::sync::atomic::{AtomicBool, AtomicU64, AtomicU8, Ordering};
    use std::sync::{Arc, Mutex};

    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum Transfer {
        Copy,
        Move,
    }

    #[derive(Default)]
    pub struct ByteProgress {
        done: AtomicU64,
        total: AtomicU64,
        watch: Option<Box<dyn Fn(u64, u64) + Send + Sync>>,
    }

    impl ByteProgress {
        /// Calls `f` with the bytes done and in all whenever they change: for
        /// a program that has no other thread to look at them.
        pub fn watched(f: impl Fn(u64, u64) + Send + Sync + 'static) -> Self {
            Self { watch: Some(Box::new(f)), ..Self::default() }
        }
        pub fn set(&self, done: u64, total: u64) {
            // total first: a reader that sees the new `done` never pairs it with an older, smaller total
            self.total.store(total, Ordering::Relaxed);
            self.done.store(done.min(total), Ordering::Relaxed);
            if let Some(f) = &self.watch {
                f(done.min(total), total);
            }
        }
        pub fn get(&self) -> (u64, u64) {
            let done = self.done.load(Ordering::Relaxed);
            let total = self.total.load(Ordering::Relaxed);
            (done.min(total), total)
        }
    }

    /// New names for some items of a transfer, by their path before it (see [`Tracker::names`]).
    pub type Names = HashMap<PathBuf, OsString>;

    type OnProgress = Box<dyn Fn(u32, u32, Option<String>) + Send + Sync>;
    type Ask = Box<dyn Fn(&[Conflict]) -> Option<Vec<Resolve>> + Send + Sync>;

    /// What an operation says while it runs, and what can be said to it.
    pub struct Tracker {
        pub bytes: Arc<ByteProgress>,
        /// Items in all, items done, the name of the one at work.
        pub on_progress: OnProgress,
        pub cancel: Arc<AtomicBool>,
        /// Where each item was and is now.
        pub results: Mutex<Vec<(PathBuf, PathBuf)>>,
        pub paused: Arc<AtomicBool>,
        /// Bytes per second, 0 for no limit.
        pub limit: AtomicU64,
        pub verify: AtomicU8,
        /// Without it what is there is replaced.
        pub ask: Option<Ask>,
        pub failures: Mutex<Vec<(i32, Option<PathBuf>)>>,
        /// The names items arrive under when that is not the name they have now.
        pub names: Mutex<Names>,
    }

    impl Tracker {
        pub fn new(on_progress: OnProgress, cancel: Arc<AtomicBool>) -> Self {
            Self {
                bytes: Arc::default(),
                on_progress,
                cancel,
                results: Mutex::default(),
                paused: Arc::default(),
                limit: AtomicU64::new(0),
                verify: AtomicU8::new(0),
                ask: None,
                failures: Mutex::default(),
                names: Mutex::default(),
            }
        }
        pub fn set_verify(&self, v: Verify) {
            self.verify.store(v as u8, Ordering::Relaxed);
        }
        pub fn verify_mode(&self) -> Verify {
            match self.verify.load(Ordering::Relaxed) {
                1 => Verify::Quick,
                2 => Verify::Full,
                _ => Verify::Off,
            }
        }
        /// The name `src` arrives under: the one asked for, else its own.
        pub fn arriving_name(&self, src: &Path) -> Option<OsString> {
            let names = self.names.lock().unwrap();
            names.get(src).cloned().or_else(|| src.file_name().map(Into::into))
        }
    }
}

#[path = "../../../../../external/mit/rustyfiles/dist/crates/rf-linux/src/ops.rs"]
mod ops;
pub use ops::{delete_permanent, delete_tracked, transfer};
