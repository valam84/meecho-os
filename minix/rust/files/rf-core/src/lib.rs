//! The modules of rustyfiles' rf-core that the file manager uses, from
//! external/mit/rustyfiles.

macro_rules! from_dist {
    ($($m:ident $f:literal),* $(,)?) => {
        $(#[path = $f] pub mod $m;)*
    };
}
from_dist! {
    entry "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/entry.rs",
    format "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/format.rs",
    freedesktop_trash "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/freedesktop_trash.rs",
    namefilter "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/namefilter.rs",
    rename "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/rename.rs",
    sort "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/sort.rs",
    sortkeys "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/sortkeys.rs",
    textload "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/textload.rs",
    tr "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/tr.rs",
    transfer "../../../../../external/mit/rustyfiles/dist/crates/rf-core/src/transfer.rs",
}

pub use entry::{Entry, EntryKind, attrs};
pub use sort::{SortDir, SortKey, SortSpec, SortThen};
