//! The display protocol: what a program and the display server say to each
//! other over a Unix stream socket.
//!
//! Every message is 32 bytes, little-endian, in both directions:
//!
//! ```text
//!  0  u16  kind       which message; events have bit 7 set
//!  2  u16  0          must be sent as zero, is ignored by the reader
//!  4  u32  id         the surface or the buffer it is about
//!  8  u64  time       microseconds of CLOCK_MONOTONIC, or a sequence number
//! 16  i32  a[4]       the rest, by kind
//! ```
//!
//! One size means that neither side has to allocate, to look for the end of a
//! message or to keep half of a parsed one: a read is cut into 32-byte pieces
//! and a piece is an enum, by value.
//!
//! **Versions.**  The first message of a client is `Hello` with the version it
//! speaks, and the server's answer is `Welcome` with its own.  A different
//! `MAJOR` is refused.  Within one, kinds and trailing fields are only added:
//! a client ignores an event it does not know (`Event::decode` gives `None`),
//! and does not send what a server with a smaller `MINOR` does not know, for
//! an unknown request is an error.
//!
//! **Surfaces and buffers.**  A client names its surfaces and buffers itself.
//! A buffer is a `memfd_create(2)` object sent along with `CreateBuffer`
//! (SCM_RIGHTS) and sealed against shrinking, so that the server never touches
//! memory that has gone.  The client draws into a buffer, tells what has
//! changed with `Damage`, in the buffer's pixels, and shows it with `Commit`.
//! From then until `Released` the server may read it at any moment.
//! `Shown` tells that a commit has reached the screen and when: a client that
//! animates draws its next frame then, and never faster than the screen.
//!
//! **Windows.**  A surface is what is inside of a window; the frame around it,
//! its title and its shadow are the server's, and so are moving it, its size
//! and its place among the others.  `Resize` asks for a size and has a serial
//! number; the client draws a buffer of that size, and its commit says which
//! `Resize` it has obeyed.  The next one comes only then, so a slow client is
//! asked for the last size, not for all of them.  `Close` is a wish: the
//! client destroys the surface, or asks its user first.
//!
//! **Hanging and falling.**  A `Ping` is to be answered with a `Pong`; without
//! an answer the server tells the user that the program hangs.  If the
//! connection ends without `Error` or `Bye`, the server has fallen and will be
//! back: a client connects again and makes its surfaces anew, under the same
//! names, and they come back to their places.
//!
//! **The shell.**  Only the process started by the keeper may become the
//! `Shell`. The server checks the socket credentials. The panel, the
//! menu and the notes on the screen are its surfaces, which have no frame and
//! which it puts where it likes (`Place`).  It hears of all windows (`Window`,
//! `WindowTitle`, `WindowGone`), may do to them what the user can (`Act`), and
//! gets the keys with Super that the server has no use for (`ShellKey`).
//! Without a shell everything else works as it did.
//!
//! **The clipboard.**  The server keeps one text for all programs, `CLIP_MAX`
//! bytes at most.  `Copy` gives it a new one, in a `memfd_create(2)` object
//! sent along; `Paste` brings an empty object of the client's own, which the
//! server writes the text into before it says `Pasted`.  Both need the user:
//! the surface has the keyboard, and a key or a button has just been pressed
//! for it.  A press is good for one `Copy` and one `Paste`.  Without that a
//! `Copy` does nothing and a `Paste` gets no text; neither is a fault, for the
//! user may have gone elsewhere meanwhile.  `Clip` tells the surface with the
//! keyboard whether there is a text and that it is another one, not what it
//! says.
//!
//! **The scale.**  How many points a pixel is, for the whole desktop: 100, 125,
//! 150 or 200 percent.  `Welcome` tells it and `Scale` that the user has
//! chosen another one, which only the shell can ask for (`SetScale`).  A client
//! that has heard `Scale` draws in the new one from then on; the size that goes
//! with it follows as a `Resize`, also for a surface whose size is fixed.
//!
//! **Rest.**  After some time without input the screen goes dark; how long, the
//! shell says (`SetRest`), and until it does the screen stays as it is.  In the
//! dark no frame is shown, so no `Shown` comes, as for a window that is put
//! away.  The key or the button that ends it is for nobody.
//!
//! **Input.**  Events are for the surface they name and carry the time at
//! which the device gave them.  The keyboard belongs to the surface that was
//! clicked or shown last, the wheel to the one under the pointer.  When `Focus` is
//! lost all keys count as released, and no `Key` tells so.  While a button is
//! held the pointer stays with the surface it was pressed on.
#![no_std]

pub const MAGIC: u32 = u32::from_le_bytes(*b"MEEC");
pub const MAJOR: u32 = 1;
/// 1 has titles, limits, serials of sizes, `Ping`, `Close` and `Bye`.
/// 2 adds the shell. 3 authenticates it and limits resources per process.
/// Neither changes the size of messages. Object names are connection-local.
/// 4 adds the clipboard. 5 adds the scale. 6 adds the rest timer.
/// 7 adds SetCursor. Older clients get the arrow over their content.
pub const MINOR: u32 = 7;

/// Bytes of a message.
pub const SIZE: usize = 32;
pub type Wire = [u8; SIZE];

/// Where the server listens unless `MEECHO_DISPLAY` says otherwise.
pub const SOCKET: &str = "/var/run/display";
pub const SOCKET_ENV: &str = "MEECHO_DISPLAY";

/// Pixels are 32-bit words, 0xAARRGGBB; the numbers are DRM's.
pub const FORMAT_XRGB8888: u32 = 0x3432_5258;
/// With alpha, the colours already multiplied by it.
pub const FORMAT_ARGB8888: u32 = 0x3432_5241;

/// Modifiers, a set of bits.
pub mod mods {
    pub const SHIFT: u32 = 1;
    pub const CTRL: u32 = 2;
    pub const ALT: u32 = 4;
    pub const SUPER: u32 = 8;
    pub const CAPS_LOCK: u32 = 16;
    pub const NUM_LOCK: u32 = 32;
    /// The user has chosen the second of the two keyboard layouts, the same
    /// for all programs.  What the layouts are is the client's.
    pub const SECOND_LAYOUT: u32 = 64;
}

pub mod button {
    pub const LEFT: u32 = 1;
    pub const RIGHT: u32 = 2;
    pub const MIDDLE: u32 = 3;
}

/// Pointer positions are in 1/256 of a pixel.
pub const SUBPIXEL: i32 = 256;
/// A notch of a wheel; a finer device sends parts of it.
pub const NOTCH: i32 = 120;

/// Why the server hangs up.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Fault {
    /// No `Hello`, a second one, or another major version.
    Version = 1,
    /// A request the server does not know.
    Request = 2,
    /// A surface or buffer that is not there, or is there already.
    Object = 3,
    /// A size, a format or a descriptor that cannot be a buffer.
    Buffer = 4,
    /// More surfaces or buffers than a client may have.
    Limit = 5,
    /// Something for the shell alone, or a second shell.
    Shell = 6,
}

impl Fault {
    pub fn from_code(code: u32) -> Option<Fault> {
        [Fault::Version, Fault::Request, Fault::Object, Fault::Buffer, Fault::Limit, Fault::Shell]
            .into_iter()
            .find(|f| *f as u32 == code)
    }
}

/// What a surface of the shell is.  All of them lie above the windows, in this
/// order.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
#[repr(u32)]
pub enum Role {
    /// Along the upper or lower edge; windows leave that place to it.
    Panel = 1,
    /// Has the keyboard as soon as it is there, and until the user clicks
    /// elsewhere.
    Menu = 2,
    /// Only to be looked at and clicked.
    Note = 3,
}

impl Role {
    fn from_code(code: u32) -> Option<Role> {
        [Role::Panel, Role::Menu, Role::Note].into_iter().find(|r| *r as u32 == code)
    }
}

/// What the shell does to a window for the user.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Action {
    /// Up, seen, and with the keyboard.
    Activate = 1,
    Minimise = 2,
    Close = 3,
    /// As large as the screen, or back.
    Maximise = 4,
}

impl Action {
    fn from_code(code: u32) -> Option<Action> {
        use Action::*;
        [Activate, Minimise, Close, Maximise].into_iter().find(|a| *a as u32 == code)
    }
}

/// How a window is, a set of bits.
pub mod state {
    pub const ACTIVE: u32 = 1;
    pub const MINIMISED: u32 = 2;
    pub const MAXIMISED: u32 = 4;
    /// It does not answer.
    pub const HUNG: u32 = 8;
}

/// Since minor 7. The shape belongs to one surface, never to the frame.
/// The discriminants are wire values. Append new shapes at the end.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u32)]
pub enum Cursor {
    #[default]
    Arrow = 0,
    Wide = 1,
    High = 2,
    Falling = 3,
    Rising = 4,
    Text = 5,
    Cross = 6,
    Wait = 7,
    Hand = 8,
    Move = 9,
    Forbidden = 10,
    Up = 11,
    Help = 12,
    Working = 13,
    Hidden = 14,
}

impl Cursor {
    pub const ALL: [Self; 15] = [
        Self::Arrow, Self::Wide, Self::High, Self::Falling, Self::Rising,
        Self::Text, Self::Cross, Self::Wait, Self::Hand, Self::Move, Self::Forbidden,
        Self::Up, Self::Help, Self::Working, Self::Hidden,
    ];
}

/// From a client.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Request {
    Hello { magic: u32, major: u32, minor: u32 },
    /// The server chooses the place; the size is the one the client wants.
    CreateSurface { surface: u32, width: u32, height: u32 },
    DestroySurface { surface: u32 },
    /// One descriptor comes with it.  `stride` is in bytes.
    CreateBuffer { buffer: u32, width: u32, height: u32, stride: u32, format: u32 },
    DestroyBuffer { buffer: u32 },
    /// Changed since the last `Commit`; a commit without any is all new.
    Damage { surface: u32, x: i32, y: i32, width: i32, height: i32 },
    /// `seq` comes back in `Shown`; `resize` is the serial of the last
    /// `Resize` that the buffer's size answers, 0 if there was none.
    Commit { surface: u32, buffer: u32, seq: u64, resize: u32 },
    /// A piece of the window's title, UTF-8, that begins at byte `at` of
    /// `len`.  It is the title when the last piece has come.
    Title { surface: u32, at: u32, len: u32, text: [u8; TITLE_PIECE] },
    /// The sizes that make sense; a maximum of 0 is none.  A surface whose
    /// two sizes are the same is never asked to change.
    Limits { surface: u32, min_width: u32, min_height: u32, max_width: u32, max_height: u32 },
    Pong { serial: u32 },
    /// Ask for the shell role. This request carries no proof of identity.
    Shell,
    /// What a surface of the shell is and where, before its first commit; and
    /// later, that it moves there.
    Place { surface: u32, role: Role, x: i32, y: i32 },
    /// A window by the server's number for it.  One that has gone is no fault.
    Act { window: u32, action: Action },
    /// The other keyboard layout, for all programs.
    NextLayout,
    /// The end of the whole desktop.
    Quit,
    /// A piece of something for the user to know, as `Title` is: the first
    /// line is what it is about, the rest says more.  Any client may.
    Tell { at: u32, len: u32, text: [u8; TITLE_PIECE] },
    /// The user has copied the text, UTF-8, at the start of the object whose
    /// descriptor comes with this.
    Copy { surface: u32, len: u32 },
    /// The user wants the text here: `size` bytes that the server may write to
    /// come with this.  Always answered with `Pasted`.
    Paste { surface: u32, serial: u32, size: u32 },
    /// The shell's: everything in this scale from now on.
    SetScale { percent: u32 },
    /// The shell's: dark after so many seconds without input; 0: never.
    SetRest { seconds: u32 },
    /// Change the pointer over the content of this client's surface.
    SetCursor { surface: u32, shape: Cursor },
}

/// The most bytes that the clipboard holds.
pub const CLIP_MAX: usize = 1 << 20;

/// Bytes of a title in one message, and the most it may have.
pub const TITLE_PIECE: usize = 16;
pub const TITLE_MAX: usize = 256;

/// From the server.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Event {
    /// `refresh` is in thousandths of a hertz, 0 if nobody knows.  `scale` is
    /// in percent, 0 from a server that has none.
    Welcome { major: u32, minor: u32, width: u32, height: u32, refresh: u32, scale: u32 },
    /// The last thing a client hears.
    Error { fault: u32, object: u32 },
    /// The size the surface should have; it has it when the client commits it.
    Resize { surface: u32, width: u32, height: u32, serial: u32 },
    Released { buffer: u32 },
    /// `period` is what a frame lasts, in microseconds.
    Shown { surface: u32, seq: u64, time: u64, period: u32 },
    Focus { surface: u32, time: u64, gained: bool, mods: u32 },
    /// Where the pointer is on the surface, and how far it has moved.  The
    /// first one tells that it has come.
    PointerMove { surface: u32, time: u64, x: i32, y: i32, dx: i32, dy: i32 },
    PointerLeave { surface: u32, time: u64 },
    Button { surface: u32, time: u64, button: u32, pressed: bool, x: i32, y: i32 },
    /// In 1/120 of a notch: `dy` > 0 away from the user, `dx` > 0 to the right.
    Wheel { surface: u32, time: u64, dx: i32, dy: i32 },
    /// `key` is the USB HID usage: page << 16 | code.  Layouts are the
    /// client's.
    Key { surface: u32, time: u64, key: u32, pressed: bool, mods: u32 },
    /// Are you there?
    Ping { serial: u32 },
    /// The user wants the window gone.
    Close { surface: u32 },
    /// The server stops and will not be back.
    Bye,

    // For the shell.
    /// There is a window, or its `state` has changed.
    Window { window: u32, pid: i32, state: u32 },
    WindowTitle { window: u32, at: u32, len: u32, text: [u8; TITLE_PIECE] },
    WindowGone { window: u32 },
    /// The keyboard layout and the locks, of `mods`, have changed.
    Locks { mods: u32 },
    /// A key with Super; or Super itself, pressed and let go alone.
    ShellKey { time: u64, key: u32, mods: u32 },
    /// The user goes round the windows with Alt-Tab and is at this one; 0:
    /// that is over.
    Switch { window: u32 },
    /// What a client's `Tell` said.
    Told { pid: i32, at: u32, len: u32, text: [u8; TITLE_PIECE] },

    /// The number of the text in the clipboard; 0: there is none.
    Clip { version: u32 },
    /// So many bytes have been written for the `Paste` of this number: the
    /// text `version`.  None if there is no text or it is not to be had now.
    Pasted { serial: u32, len: u32, version: u32 },
    /// The user has chosen another scale.
    Scale { percent: u32 },
}

struct Raw {
    kind: u16,
    id: u32,
    time: u64,
    a: [i32; 4],
}

impl Raw {
    fn put(self) -> Wire {
        let mut w = [0; SIZE];
        w[0..2].copy_from_slice(&self.kind.to_le_bytes());
        w[4..8].copy_from_slice(&self.id.to_le_bytes());
        w[8..16].copy_from_slice(&self.time.to_le_bytes());
        for (i, v) in self.a.iter().enumerate() {
            w[16 + i * 4..20 + i * 4].copy_from_slice(&v.to_le_bytes());
        }
        w
    }

    fn get(w: &Wire) -> Raw {
        let u32_at = |i: usize| u32::from_le_bytes([w[i], w[i + 1], w[i + 2], w[i + 3]]);
        Raw {
            kind: u16::from_le_bytes([w[0], w[1]]),
            id: u32_at(4),
            time: u32_at(8) as u64 | (u32_at(12) as u64) << 32,
            a: [16, 20, 24, 28].map(|i| u32_at(i) as i32),
        }
    }
}

const HELLO: u16 = 0x01;
const CREATE_SURFACE: u16 = 0x02;
const DESTROY_SURFACE: u16 = 0x03;
const CREATE_BUFFER: u16 = 0x04;
const DESTROY_BUFFER: u16 = 0x05;
const DAMAGE: u16 = 0x06;
const COMMIT: u16 = 0x07;
const TITLE: u16 = 0x08;
const LIMITS: u16 = 0x09;
const PONG: u16 = 0x0a;
const SHELL: u16 = 0x0b;
const PLACE: u16 = 0x0c;
const ACT: u16 = 0x0d;
const NEXT_LAYOUT: u16 = 0x0e;
const QUIT: u16 = 0x0f;
const TELL: u16 = 0x10;
const COPY: u16 = 0x11;
const PASTE: u16 = 0x12;
const SET_SCALE: u16 = 0x13;
const SET_REST: u16 = 0x14;
const SET_CURSOR: u16 = 0x15;

const WELCOME: u16 = 0x81;
const ERROR: u16 = 0x82;
const RESIZE: u16 = 0x83;
const RELEASED: u16 = 0x84;
const SHOWN: u16 = 0x85;
const FOCUS: u16 = 0x86;
const POINTER_MOVE: u16 = 0x87;
const POINTER_LEAVE: u16 = 0x88;
const BUTTON: u16 = 0x89;
const WHEEL: u16 = 0x8a;
const KEY: u16 = 0x8b;
const PING: u16 = 0x8c;
const CLOSE: u16 = 0x8d;
const BYE: u16 = 0x8e;
// 0x90 to 0x9f are kept for touch and gestures.
const WINDOW: u16 = 0xa0;
const WINDOW_TITLE: u16 = 0xa1;
const WINDOW_GONE: u16 = 0xa2;
const LOCKS: u16 = 0xa3;
const SHELL_KEY: u16 = 0xa4;
const SWITCH: u16 = 0xa5;
const TOLD: u16 = 0xa6;
const CLIP: u16 = 0xb0;
const PASTED: u16 = 0xb1;
const SCALE: u16 = 0xb2;

/// A piece of text, and where it belongs.
fn piece(kind: u16, id: u32, at: u32, len: u32, text: [u8; TITLE_PIECE]) -> Wire {
    let word = |i| i32::from_le_bytes([text[i], text[i + 1], text[i + 2], text[i + 3]]);
    Raw { kind, id, time: at as u64 | (len as u64) << 32, a: [0, 4, 8, 12].map(word) }.put()
}

fn text_of(w: &Wire) -> [u8; TITLE_PIECE] {
    let mut text = [0; TITLE_PIECE];
    text.copy_from_slice(&w[16..16 + TITLE_PIECE]);
    text
}

impl Request {
    /// These carry a descriptor each, with their first byte, and no other
    /// request does.  A socket read may end part way through the kind: every
    /// kind below 256 is told by its first byte.
    pub fn carries_fd(bytes: &[u8]) -> bool {
        let is = |kind: u16| kind.to_le_bytes().starts_with(&bytes[..bytes.len().min(2)]);
        !bytes.is_empty() && [CREATE_BUFFER, COPY, PASTE].into_iter().any(is)
    }

    pub fn encode(&self) -> Wire {
        let raw = |kind, id, time, a| Raw { kind, id, time, a }.put();
        match *self {
            Request::Hello { magic, major, minor } => {
                raw(HELLO, magic, 0, [major as i32, minor as i32, 0, 0])
            }
            Request::CreateSurface { surface, width, height } => {
                raw(CREATE_SURFACE, surface, 0, [width as i32, height as i32, 0, 0])
            }
            Request::DestroySurface { surface } => raw(DESTROY_SURFACE, surface, 0, [0; 4]),
            Request::CreateBuffer { buffer, width, height, stride, format } => raw(
                CREATE_BUFFER,
                buffer,
                0,
                [width as i32, height as i32, stride as i32, format as i32],
            ),
            Request::DestroyBuffer { buffer } => raw(DESTROY_BUFFER, buffer, 0, [0; 4]),
            Request::Damage { surface, x, y, width, height } => {
                raw(DAMAGE, surface, 0, [x, y, width, height])
            }
            Request::Commit { surface, buffer, seq, resize } => {
                raw(COMMIT, surface, seq, [buffer as i32, resize as i32, 0, 0])
            }
            Request::Title { surface, at, len, text } => piece(TITLE, surface, at, len, text),
            Request::Limits { surface, min_width, min_height, max_width, max_height } => raw(
                LIMITS,
                surface,
                0,
                [min_width, min_height, max_width, max_height].map(|v| v as i32),
            ),
            Request::Pong { serial } => raw(PONG, serial, 0, [0; 4]),
            Request::Shell => raw(SHELL, 0, 0, [0; 4]),
            Request::Place { surface, role, x, y } => raw(PLACE, surface, 0, [role as i32, x, y, 0]),
            Request::Act { window, action } => raw(ACT, window, 0, [action as i32, 0, 0, 0]),
            Request::NextLayout => raw(NEXT_LAYOUT, 0, 0, [0; 4]),
            Request::Quit => raw(QUIT, 0, 0, [0; 4]),
            Request::Tell { at, len, text } => piece(TELL, 0, at, len, text),
            Request::Copy { surface, len } => raw(COPY, surface, 0, [len as i32, 0, 0, 0]),
            Request::Paste { surface, serial, size } => {
                raw(PASTE, surface, 0, [serial as i32, size as i32, 0, 0])
            }
            Request::SetScale { percent } => raw(SET_SCALE, 0, 0, [percent as i32, 0, 0, 0]),
            Request::SetCursor { surface, shape } => raw(SET_CURSOR, surface, 0, [shape as i32, 0, 0, 0]),
            Request::SetRest { seconds } => raw(SET_REST, 0, 0, [seconds as i32, 0, 0, 0]),
        }
    }

    /// `None`: not a request of this version.
    pub fn decode(w: &Wire) -> Option<Request> {
        let Raw { kind, id, time, a } = Raw::get(w);
        let [a0, a1, a2, a3] = a.map(|v| v as u32);
        Some(match kind {
            HELLO => Request::Hello { magic: id, major: a0, minor: a1 },
            CREATE_SURFACE => Request::CreateSurface { surface: id, width: a0, height: a1 },
            DESTROY_SURFACE => Request::DestroySurface { surface: id },
            CREATE_BUFFER => {
                Request::CreateBuffer { buffer: id, width: a0, height: a1, stride: a2, format: a3 }
            }
            DESTROY_BUFFER => Request::DestroyBuffer { buffer: id },
            DAMAGE => Request::Damage { surface: id, x: a[0], y: a[1], width: a[2], height: a[3] },
            COMMIT => Request::Commit { surface: id, buffer: a0, seq: time, resize: a1 },
            TITLE => {
                let (at, len) = (time as u32, (time >> 32) as u32);
                Request::Title { surface: id, at, len, text: text_of(w) }
            }
            LIMITS => Request::Limits {
                surface: id,
                min_width: a0,
                min_height: a1,
                max_width: a2,
                max_height: a3,
            },
            PONG => Request::Pong { serial: id },
            SHELL => Request::Shell,
            PLACE => Request::Place { surface: id, role: Role::from_code(a0)?, x: a[1], y: a[2] },
            ACT => Request::Act { window: id, action: Action::from_code(a0)? },
            NEXT_LAYOUT => Request::NextLayout,
            QUIT => Request::Quit,
            TELL => Request::Tell { at: time as u32, len: (time >> 32) as u32, text: text_of(w) },
            COPY => Request::Copy { surface: id, len: a0 },
            PASTE => Request::Paste { surface: id, serial: a0, size: a1 },
            SET_SCALE => Request::SetScale { percent: a0 },
            SET_CURSOR => Request::SetCursor { surface: id, shape: *Cursor::ALL.get(a0 as usize)? },
            SET_REST => Request::SetRest { seconds: a0 },
            _ => return None,
        })
    }
}

impl Event {
    pub fn encode(&self) -> Wire {
        let raw = |kind, id, time, a| Raw { kind, id, time, a }.put();
        match *self {
            Event::Welcome { major, minor, width, height, refresh, scale } => raw(
                WELCOME,
                0,
                refresh as u64 | (scale as u64) << 32,
                [major as i32, minor as i32, width as i32, height as i32],
            ),
            Event::Error { fault, object } => raw(ERROR, object, 0, [fault as i32, 0, 0, 0]),
            Event::Resize { surface, width, height, serial } => {
                raw(RESIZE, surface, 0, [width as i32, height as i32, serial as i32, 0])
            }
            Event::Released { buffer } => raw(RELEASED, buffer, 0, [0; 4]),
            Event::Shown { surface, seq, time, period } => {
                raw(SHOWN, surface, time, [seq as i32, (seq >> 32) as i32, period as i32, 0])
            }
            Event::Focus { surface, time, gained, mods } => {
                raw(FOCUS, surface, time, [gained as i32, mods as i32, 0, 0])
            }
            Event::PointerMove { surface, time, x, y, dx, dy } => {
                raw(POINTER_MOVE, surface, time, [x, y, dx, dy])
            }
            Event::PointerLeave { surface, time } => raw(POINTER_LEAVE, surface, time, [0; 4]),
            Event::Button { surface, time, button, pressed, x, y } => {
                raw(BUTTON, surface, time, [button as i32, pressed as i32, x, y])
            }
            Event::Wheel { surface, time, dx, dy } => raw(WHEEL, surface, time, [dx, dy, 0, 0]),
            Event::Key { surface, time, key, pressed, mods } => {
                raw(KEY, surface, time, [key as i32, pressed as i32, mods as i32, 0])
            }
            Event::Ping { serial } => raw(PING, serial, 0, [0; 4]),
            Event::Close { surface } => raw(CLOSE, surface, 0, [0; 4]),
            Event::Bye => raw(BYE, 0, 0, [0; 4]),
            Event::Window { window, pid, state } => raw(WINDOW, window, 0, [pid, state as i32, 0, 0]),
            Event::WindowTitle { window, at, len, text } => piece(WINDOW_TITLE, window, at, len, text),
            Event::WindowGone { window } => raw(WINDOW_GONE, window, 0, [0; 4]),
            Event::Locks { mods } => raw(LOCKS, 0, 0, [mods as i32, 0, 0, 0]),
            Event::ShellKey { time, key, mods } => {
                raw(SHELL_KEY, 0, time, [key as i32, mods as i32, 0, 0])
            }
            Event::Switch { window } => raw(SWITCH, window, 0, [0; 4]),
            Event::Told { pid, at, len, text } => piece(TOLD, pid as u32, at, len, text),
            Event::Clip { version } => raw(CLIP, version, 0, [0; 4]),
            Event::Pasted { serial, len, version } => {
                raw(PASTED, version, 0, [serial as i32, len as i32, 0, 0])
            }
            Event::Scale { percent } => raw(SCALE, 0, 0, [percent as i32, 0, 0, 0]),
        }
    }

    /// The surface that it is for, if it is for one.
    pub fn surface(&self) -> Option<u32> {
        match *self {
            Event::Resize { surface, .. }
            | Event::Shown { surface, .. }
            | Event::Focus { surface, .. }
            | Event::PointerMove { surface, .. }
            | Event::PointerLeave { surface, .. }
            | Event::Button { surface, .. }
            | Event::Wheel { surface, .. }
            | Event::Key { surface, .. }
            | Event::Close { surface } => Some(surface),
            _ => None,
        }
    }

    /// `None`: an event of a later version, to be passed over.
    pub fn decode(w: &Wire) -> Option<Event> {
        let Raw { kind, id, time, a } = Raw::get(w);
        let [a0, a1, a2, a3] = a.map(|v| v as u32);
        Some(match kind {
            WELCOME => Event::Welcome {
                major: a0,
                minor: a1,
                width: a2,
                height: a3,
                refresh: time as u32,
                scale: (time >> 32) as u32,
            },
            ERROR => Event::Error { fault: a0, object: id },
            RESIZE => Event::Resize { surface: id, width: a0, height: a1, serial: a2 },
            RELEASED => Event::Released { buffer: id },
            SHOWN => {
                Event::Shown { surface: id, seq: a0 as u64 | (a1 as u64) << 32, time, period: a2 }
            }
            FOCUS => Event::Focus { surface: id, time, gained: a0 != 0, mods: a1 },
            POINTER_MOVE => {
                Event::PointerMove { surface: id, time, x: a[0], y: a[1], dx: a[2], dy: a[3] }
            }
            POINTER_LEAVE => Event::PointerLeave { surface: id, time },
            BUTTON => Event::Button {
                surface: id,
                time,
                button: a0,
                pressed: a1 != 0,
                x: a[2],
                y: a[3],
            },
            WHEEL => Event::Wheel { surface: id, time, dx: a[0], dy: a[1] },
            KEY => Event::Key { surface: id, time, key: a0, pressed: a1 != 0, mods: a2 },
            PING => Event::Ping { serial: id },
            CLOSE => Event::Close { surface: id },
            BYE => Event::Bye,
            WINDOW => Event::Window { window: id, pid: a[0], state: a1 },
            WINDOW_TITLE => {
                let (at, len) = (time as u32, (time >> 32) as u32);
                Event::WindowTitle { window: id, at, len, text: text_of(w) }
            }
            WINDOW_GONE => Event::WindowGone { window: id },
            LOCKS => Event::Locks { mods: a0 },
            SHELL_KEY => Event::ShellKey { time, key: a0, mods: a1 },
            SWITCH => Event::Switch { window: id },
            TOLD => {
                let (at, len) = (time as u32, (time >> 32) as u32);
                Event::Told { pid: id as i32, at, len, text: text_of(w) }
            }
            CLIP => Event::Clip { version: id },
            PASTED => Event::Pasted { serial: a0, len: a1, version: id },
            SCALE => Event::Scale { percent: a0 },
            _ => return None,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cursor_codes_are_bounded() {
        for shape in Cursor::ALL {
            let r = Request::SetCursor { surface: 3, shape };
            assert_eq!(Request::decode(&r.encode()), Some(r));
        }
        let mut bad = Request::SetCursor { surface: 3, shape: Cursor::Arrow }.encode();
        bad[16..20].fill(0xff);
        assert_eq!(Request::decode(&bad), None);
    }

    #[test]
    fn every_request_survives_the_wire() {
        let all = [
            Request::Hello { magic: MAGIC, major: 1, minor: 7 },
            Request::CreateSurface { surface: 9, width: 640, height: 480 },
            Request::DestroySurface { surface: u32::MAX },
            Request::CreateBuffer {
                buffer: 3,
                width: 1920,
                height: 1080,
                stride: 7680,
                format: FORMAT_ARGB8888,
            },
            Request::DestroyBuffer { buffer: 3 },
            Request::Damage { surface: 1, x: -5, y: 6, width: 7, height: i32::MAX },
            Request::Commit { surface: 1, buffer: 3, seq: u64::MAX - 1, resize: 7 },
            Request::Title { surface: 2, at: 16, len: 21, text: *b"0123456789abcdef" },
            Request::Limits { surface: 2, min_width: 1, min_height: 2, max_width: 3, max_height: 4 },
            Request::Pong { serial: 99 },
            Request::Shell,
            Request::Place { surface: 4, role: Role::Note, x: -1, y: 1040 },
            Request::Act { window: 6, action: Action::Maximise },
            Request::NextLayout,
            Request::Quit,
            Request::Tell { at: 32, len: 40, text: *b"0123456789abcdef" },
            Request::Copy { surface: 3, len: 77 },
            Request::Paste { surface: 3, serial: 9, size: CLIP_MAX as u32 },
            Request::SetScale { percent: 125 },
            Request::SetRest { seconds: 600 },
        ];
        for r in all {
            assert_eq!(Request::decode(&r.encode()), Some(r));
            assert_eq!(Event::decode(&r.encode()), None);
            let with = matches!(r, Request::CreateBuffer { .. } | Request::Copy { .. } | Request::Paste { .. });
            assert_eq!(Request::carries_fd(&r.encode()), with);
            assert_eq!(Request::carries_fd(&r.encode()[..1]), with, "{r:?}");
        }
    }

    #[test]
    fn every_event_survives_the_wire() {
        let (surface, time) = (7, 0x0123_4567_89ab_cdef);
        let all = [
            Event::Welcome { major: 1, minor: 0, width: 1920, height: 1080, refresh: 59_940, scale: 150 },
            Event::Error { fault: 3, object: 12 },
            Event::Resize { surface, width: 5, height: 6, serial: 8 },
            Event::Released { buffer: 2 },
            Event::Shown { surface, seq: 1 << 40 | 3, time, period: 16_667 },
            Event::Focus { surface, time, gained: true, mods: mods::ALT },
            Event::PointerMove { surface, time, x: -256, y: 512, dx: -3, dy: 4 },
            Event::PointerLeave { surface, time },
            Event::Button { surface, time, button: 1, pressed: true, x: 1, y: -2 },
            Event::Wheel { surface, time, dx: -NOTCH, dy: NOTCH },
            Event::Key { surface, time, key: 7 << 16 | 4, pressed: false, mods: 3 },
            Event::Ping { serial: 5 },
            Event::Close { surface },
            Event::Bye,
            Event::Window { window: 8, pid: 77, state: state::ACTIVE | state::HUNG },
            Event::WindowTitle { window: 8, at: 16, len: 20, text: *b"0123456789abcdef" },
            Event::WindowGone { window: 8 },
            Event::Locks { mods: mods::SECOND_LAYOUT },
            Event::ShellKey { time, key: 7 << 16 | 0xe3, mods: 0 },
            Event::Switch { window: 0 },
            Event::Told { pid: 5, at: 0, len: 3, text: *b"abc\0\0\0\0\0\0\0\0\0\0\0\0\0" },
            Event::Clip { version: 6 },
            Event::Pasted { serial: 4, len: 1000, version: 6 },
            Event::Scale { percent: 200 },
        ];
        for e in all {
            assert_eq!(Event::decode(&e.encode()), Some(e));
            assert_eq!(Request::decode(&e.encode()), None);
        }
    }

    /// The layout is a promise to programs already built: it is spelled out.
    #[test]
    fn layout() {
        let w = Event::Key { surface: 0x11, time: 0x2233, key: 0x7_0004, pressed: true, mods: 2 };
        let mut want = [0u8; SIZE];
        want[0] = 0x8b;
        want[4] = 0x11;
        want[8] = 0x33;
        want[9] = 0x22;
        want[16] = 4;
        want[18] = 7;
        want[20] = 1;
        want[24] = 2;
        assert_eq!(w.encode(), want);
    }
}
