//! What is on the screen and who hears of what: windows, their buffers, the
//! pointer and the focus.  Input and requests go in; damage, pixels and
//! events for the clients come out.

use crate::clip::Clip;
use crate::keys::{usage, KeySet, Keyboard};
use crate::layout::{Saved, MAX_SAVED};
use crate::motion::Spring;
use crate::paint::{self, Button, Can, Decor, Frame, Label, Look};
use crate::picture::{self, Picture, Shape};
use crate::pointer::Action;
use crate::queue::Queue;
use crate::rest::Rest;
pub use crate::window::Memory;
use crate::window::{least, Buffer, Commit, Fill, Window};
use meecho_display_proto::{
    self as proto, button, mods, state, Event, Fault, Request, Role, FORMAT_ARGB8888,
    FORMAT_XRGB8888, NOTCH, SUBPIXEL,
};
use meecho_raster::{Canvas, Damage, Rect, Scale};
use meecho_sys::socket::Peer;
use std::rc::{Rc, Weak};

/// Limits span all connections from one process. Leave room in OPEN_MAX
/// for the server, devices, another accept and one recvmsg batch.
const MAX_CONNECTIONS: usize = 8;
const MAX_CLIENTS: usize = 96;
const MAX_BYTES: usize = 128 * 1024 * 1024;
const MAX_SIDE: u32 = 8192;
const MAX_BUFFERS: usize = 64;
const MAX_SURFACES: usize = 64;

/// The key page of a Key event.
const KEY_PAGE: u32 = 7 << 16;

/// How far outside of its edge a window can be taken hold of, how long a
/// corner is along its sides, and how much of the bar's top is an edge.
const GRIP: i32 = 7;
const CORNER: i32 = 18;
const LIP: i32 = 4;
/// Two clicks on a bar are one double click: in microseconds and pixels.
const DOUBLE_TIME: u64 = 400_000;
const DOUBLE_WAY: i32 = 5;
/// How far a window that fills the screen has to be pulled to come loose.
const PULL: i32 = 10;
/// How much of a bar must stay where it can be reached.
const REACHABLE: i32 = 90;

/// How long a client may take to answer, and how often it is asked while
/// there is input for it.
const PATIENCE: u64 = 3_000_000;
const ASK: u64 = 1_000_000;
/// How long the places of windows from before a fall are kept for them.
const KEEP: u64 = 30_000_000;
/// The longest wait for the dark, in seconds.
const MAX_REST: u32 = 24 * 60 * 60;

/// The sides of a window, a set of bits.
const LEFT: u8 = 1;
const RIGHT: u8 = 2;
const TOP: u8 = 4;
const BOTTOM: u8 = 8;

/// Damage this large is worth cutting into what a window hides and the rest.
const WORTH_CUTTING: i64 = 64 * 64;

/// Text comes in order. True when the last piece has arrived.
fn gather(into: &mut Vec<u8>, at: usize, len: usize, piece: &[u8]) -> Result<bool, Fault> {
    if at == 0 {
        into.clear();
    }
    if at != into.len() || at >= len.max(1) || len > proto::TITLE_MAX {
        return Err(Fault::Request);
    }
    into.extend_from_slice(&piece[..piece.len().min(len - at)]);
    Ok(into.len() == len)
}

/// Text cut into such pieces; an empty one is one piece.
fn pieces(text: &[u8]) -> impl Iterator<Item = (u32, [u8; proto::TITLE_PIECE])> + '_ {
    (0..text.len().max(1)).step_by(proto::TITLE_PIECE).map(|at| {
        let part = &text[at..text.len().min(at + proto::TITLE_PIECE)];
        let mut piece = [0; proto::TITLE_PIECE];
        piece[..part.len()].copy_from_slice(part);
        (at as u32, piece)
    })
}

/// Where a window goes in another scale: around the same middle, as large as it
/// was in points, and all of it to be seen if there is room.
fn rescaled(r: Rect, from: Scale, to: Scale, work: Rect) -> Rect {
    let room = paint::room(work);
    let size = |v: i32, room: i32, min: i32| to.px(from.points(v)).min(room).max(min);
    let (w, h) = (size(r.w, room.0, least().0), size(r.h, room.1, least().1));
    let within = |v: i32, low: i32, high: i32| v.min(high).max(low);
    let left = work.x + paint::EDGE;
    let top = work.y + paint::bar_height();
    let x = within(r.x + (r.w - w) / 2, left, work.right() - paint::EDGE - w);
    let y = within(r.y + (r.h - h) / 2, top, work.bottom() - paint::EDGE - h);
    Rect::new(x, y, w, h)
}

/// A client's slot in `Desk::clients`.
pub type ClientId = usize;

struct Client<M> {
    peer: Peer,
    shell_candidate: bool,
    greeted: bool,
    minor: u32,
    out: Queue,
    buffers: Vec<Rc<Buffer<M>>>,
    /// Asked with the last Ping at this time and not answered yet.
    asked: Option<u64>,
    last_ask: u64,
    serial: u32,
    hung: bool,
    /// The pieces of a `Tell` that have come so far.
    telling: Vec<u8>,
}

/// A surface, by its owner and its name: indices move, this does not.
type Name = (ClientId, u32);

/// What is under the pointer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Part {
    Content,
    Bar,
    Button(Button),
    Edge(u8),
}

/// What the pointer holds from the first button's press to the last one's
/// release.
#[derive(Clone, Copy)]
enum Grab {
    None,
    /// Nothing, or something that cannot be moved.
    Ground,
    /// The client of `pointer` hears of everything.
    Client,
    Button(Name, Button),
    /// From where the pointer was, and where the window; loose once it moves.
    Move { name: Name, from: (i32, i32), place: Rect, loose: bool },
    Size { name: Name, from: (i32, i32), place: Rect, sides: u8 },
}

pub struct Desk<M> {
    width: i32,
    height: i32,
    refresh: u32,
    decor: Decor,
    cursors: [(Picture, (i32, i32)); Shape::ALL.len()],
    clients: Vec<Option<Client<M>>>,
    /// The keeper's child, never a name supplied over the display protocol.
    shell_process: Option<Peer>,
    /// A buffer may outlive its name and even its connection during a fade.
    /// Count each mapping once, until its last reference goes.
    mappings: Vec<(i32, usize, Weak<Buffer<M>>)>,
    /// Bottom to top.
    windows: Vec<Window<M>>,
    damage: Damage,
    /// Where the next window goes.
    cascade: i32,
    /// The places that windows had before the server fell, and until when
    /// they are kept.
    saved: Vec<Saved>,
    saved_until: u64,
    /// Windows have moved since `layout` was last called.
    rearranged: bool,
    /// The user has chosen since `new_scale` was last called.
    rescaled: bool,
    rest: Rest,
    /// The key that has ended the dark, until it is let go.
    waker: Option<u16>,

    x: i32,
    y: i32,
    cursor_shown: bool,
    shape: Shape,
    buttons: u32,
    grab: Grab,
    /// The surface that has the pointer: under it, or held by a button.
    pointer: Option<Name>,
    /// The title bar button under the pointer.
    hot: Option<(Name, Button)>,
    /// The last press on a bar.
    click: Option<(Name, u64, i32, i32)>,
    /// Where the window in hand would go, and how visible that is.
    zone: Fill,
    zone_place: Rect,
    zone_fade: Option<Spring>,
    zone_opacity: u32,

    focus: Option<Name>,
    keyboard: Keyboard,
    clip: Clip,
    /// The keys whose press the focus has seen: their release is its too.
    delivered: KeySet,
    /// The order of the windows, top first, when Alt-Tab began, and which of
    /// them it has come to.
    /// The last: it had been put away before.
    cycle: Option<(Vec<Name>, usize, bool)>,
    /// The client that is the shell, and what it has yet to hear.
    shell: Option<ClientId>,
    gone: Vec<u32>,
    told_locks: Option<u32>,
    /// The last window's number.
    number: u32,
    quit: bool,
    /// Clients that the user wants gone and that cannot be asked.
    doomed: Vec<ClientId>,
}

/// What a key asks of the server itself.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Command {
    None,
    /// Ctrl-Alt-Backspace: the way out when nothing else works.
    Quit,
}

impl<M: Memory> Desk<M> {
    pub fn new(width: i32, height: i32, refresh: u32) -> Desk<M> {
        let shapes = Shape::ALL;
        let mut damage = Damage::default();
        damage.add(Rect::new(0, 0, width, height));
        Desk {
            width,
            height,
            refresh,
            decor: Decor::new(width, height),
            cursors: shapes.map(|s| picture::pointer(s, height)),
            clients: Vec::new(),
            shell_process: None,
            mappings: Vec::new(),
            windows: Vec::new(),
            damage,
            cascade: 0,
            saved: Vec::new(),
            saved_until: 0,
            rearranged: false,
            rescaled: false,
            rest: Rest::default(),
            waker: None,
            x: width / 2,
            y: height / 2,
            cursor_shown: true,
            shape: Shape::Arrow,
            buttons: 0,
            grab: Grab::None,
            pointer: None,
            hot: None,
            click: None,
            zone: Fill::None,
            zone_place: Rect::default(),
            zone_fade: None,
            zone_opacity: 0,
            focus: None,
            keyboard: Keyboard::default(),
            clip: Clip::default(),
            delivered: KeySet::default(),
            cycle: None,
            shell: None,
            gone: Vec::new(),
            told_locks: None,
            number: 0,
            quit: false,
            doomed: Vec::new(),
        }
    }

    pub fn width(&self) -> i32 {
        self.width
    }

    pub fn height(&self) -> i32 {
        self.height
    }

    // The clients.

    pub fn has_shell(&self) -> bool {
        self.shell.is_some()
    }

    /// Called only when there is no registered shell. An old socket never
    /// acquires authority just because its pid was reused by a new child.
    pub fn expect_shell(&mut self, process: Option<Peer>) {
        self.shell_process = process;
        for c in self.clients.iter_mut().flatten() {
            c.shell_candidate &= Some(c.peer) == process;
        }
    }

    pub fn connect(&mut self, peer: Peer) -> Option<ClientId> {
        let clients = self.clients.iter().flatten();
        if clients.clone().count() >= MAX_CLIENTS
            || clients.filter(|c| c.peer.pid == peer.pid).count() >= MAX_CONNECTIONS
        {
            return None;
        }
        let client = Client {
            peer,
            shell_candidate: self.shell_process == Some(peer),
            greeted: false,
            minor: 0,
            out: Queue::default(),
            buffers: Vec::new(),
            asked: None,
            last_ask: 0,
            serial: 0,
            hung: false,
            telling: Vec::new(),
        };
        Some(match self.clients.iter().position(Option::is_none) {
            Some(free) => {
                self.clients[free] = Some(client);
                free
            }
            None => {
                self.clients.push(Some(client));
                self.clients.len() - 1
            }
        })
    }

    /// Everything the client had goes from the screen.
    pub fn disconnect(&mut self, client: ClientId, now: u64) {
        if self.shell == Some(client) {
            self.shell = None;
            self.shell_changes();
        }
        self.doomed.retain(|id| *id != client);
        while let Some(i) = self.windows.iter().position(|w| w.client == Some(client)) {
            self.remove_window(i, now);
        }
        if let Some(slot) = self.clients.get_mut(client) {
            *slot = None;
        }
    }

    pub fn queue(&mut self, client: ClientId) -> Option<&mut Queue> {
        self.client(client).map(|c| &mut c.out)
    }

    fn client(&mut self, client: ClientId) -> Option<&mut Client<M>> {
        self.clients.get_mut(client)?.as_mut()
    }

    fn tell(&mut self, client: ClientId, e: Event) {
        if let Some(q) = self.queue(client) {
            q.push(e);
        }
    }

    /// The server stops: nobody is to wait for it.
    pub fn say_bye(&mut self) {
        for c in self.clients.iter_mut().flatten().filter(|c| c.minor >= 1) {
            c.out.push(Event::Bye);
        }
    }

    /// Does it still listen?  Asked when there is something for it to hear.
    fn ask_client(&mut self, client: ClientId, now: u64) {
        let Some(c) = self.client(client) else { return };
        if c.minor >= 1 && c.asked.is_none() && now >= c.last_ask + ASK {
            c.serial = c.serial.wrapping_add(1);
            (c.asked, c.last_ask) = (Some(now), now);
            let serial = c.serial;
            c.out.push(Event::Ping { serial });
        }
    }

    /// A client whose end the user has asked for and that cannot be asked
    /// itself: it is to be killed.
    pub fn take_doomed(&mut self) -> Option<ClientId> {
        self.doomed.pop()
    }

    /// The shell has come or gone: windows can be put away only where there
    /// is something to bring them back with.
    fn shell_changes(&mut self) {
        (self.gone, self.told_locks) = (Vec::new(), None);
        for i in 0..self.windows.len() {
            self.windows[i].told = None;
            self.letter(i);
            if self.windows[i].is_window() {
                self.damage_screen(paint::bar(self.windows[i].drawn));
            }
        }
    }

    /// Tell the shell what has changed since it was told last, as much as it
    /// has room for.
    pub fn brief(&mut self) {
        /// A window and its title take no more than this.
        const MOST: usize = 2 + proto::TITLE_MAX / proto::TITLE_PIECE;
        let Some(shell) = self.shell else { return };
        let Some(out) = self.clients[shell].as_ref().map(|c| &c.out) else { return };
        let mut room = out.room().saturating_sub(MOST);
        let mut news = Vec::new();
        let n = self.gone.len().min(room);
        room -= n;
        news.extend(self.gone.drain(..n).map(|window| Event::WindowGone { window }));
        for i in 0..self.windows.len() {
            if room < MOST {
                break;
            }
            let w = &self.windows[i];
            let Some(client) = w.client.filter(|_| w.is_window() && w.there()) else { continue };
            let Some(c) = &self.clients[client] else { continue };
            let bit = |on: bool, bit: u32| if on { bit } else { 0 };
            let now = bit(self.focus == Some((client, w.id)), state::ACTIVE)
                | bit(w.minimised, state::MINIMISED)
                | bit(w.fill == Fill::Screen, state::MAXIMISED)
                | bit(c.hung, state::HUNG);
            let before = news.len();
            let pid = c.peer.pid;
            let w = &mut self.windows[i];
            if w.told.as_ref().is_none_or(|t| t.0 != now) {
                news.push(Event::Window { window: w.number, pid, state: now });
            }
            if w.told.as_ref().is_none_or(|t| t.1 != w.title) {
                let len = w.title.len() as u32;
                news.extend(pieces(w.title.as_bytes()).map(|(at, text)| Event::WindowTitle {
                    window: w.number,
                    at,
                    len,
                    text,
                }));
            }
            if news.len() > before {
                room -= news.len() - before;
                w.told = Some((now, w.title.clone()));
            }
        }
        let locks = self.keyboard.mods() & (mods::CAPS_LOCK | mods::NUM_LOCK | mods::SECOND_LAYOUT);
        if self.told_locks != Some(locks) {
            self.told_locks = Some(locks);
            news.push(Event::Locks { mods: locks });
        }
        news.into_iter().for_each(|e| self.tell(shell, e));
    }

    /// The shell has asked for the end of everything.
    pub fn quits(&self) -> bool {
        self.quit
    }

    fn set_hung(&mut self, client: ClientId, hung: bool) {
        let Some(c) = self.client(client) else { return };
        if c.hung == hung {
            return;
        }
        c.hung = hung;
        if hung && self.shell == Some(client) {
            // Whoever started it starts another.
            self.doomed.push(client);
        }
        for i in 0..self.windows.len() {
            if self.windows[i].client == Some(client) {
                self.letter(i);
                self.damage_screen(self.windows[i].extent());
            }
        }
    }

    /// Do what a client asks.  `import` makes memory of so many bytes from what
    /// came along with the request; true: it is to be written to, else only to
    /// be read.  A fault is told to the client, and the caller hangs up.
    pub fn request(
        &mut self,
        client: ClientId,
        r: Option<Request>,
        now: u64,
        import: impl FnOnce(usize, bool) -> Option<M>,
    ) -> Result<(), Fault> {
        self.obey(client, r, now, import).map_err(|(fault, object)| {
            self.tell(client, Event::Error { fault: fault as u32, object });
            fault
        })
    }

    fn obey(
        &mut self,
        client: ClientId,
        r: Option<Request>,
        now: u64,
        import: impl FnOnce(usize, bool) -> Option<M>,
    ) -> Result<(), (Fault, u32)> {
        let Some(c) = self.clients.get_mut(client).and_then(Option::as_mut) else { return Ok(()) };
        let r = r.ok_or((Fault::Request, 0))?;
        if let Request::Hello { magic, major, minor } = r {
            if c.greeted || magic != proto::MAGIC || major != proto::MAJOR {
                return Err((Fault::Version, 0));
            }
            (c.greeted, c.minor) = (true, minor);
            c.out.push(Event::Welcome {
                major: proto::MAJOR,
                minor: proto::MINOR,
                width: self.width as u32,
                height: self.height as u32,
                refresh: self.refresh,
                scale: paint::scale().percent(),
            });
            return Ok(());
        }
        if !c.greeted {
            return Err((Fault::Version, 0));
        }
        let window = |id: u32| {
            self.windows.iter().position(|w| w.is(client, id)).ok_or((Fault::Object, id))
        };

        match r {
            Request::Hello { .. } => {}
            Request::CreateSurface { surface: id, width, height } => {
                if id == 0 || window(id).is_ok() {
                    return Err((Fault::Object, id));
                }
                if !(1..=MAX_SIDE).contains(&width) || !(1..=MAX_SIDE).contains(&height) {
                    return Err((Fault::Request, id));
                }
                let has = self.windows.iter().filter(|w| w.owner == c.peer.pid).count();
                if has >= MAX_SURFACES || self.number == u32::MAX {
                    return Err((Fault::Limit, id));
                }
                self.create_window(client, id, width, height);
            }
            Request::DestroySurface { surface: id } => {
                let i = window(id)?;
                self.remove_window(i, now);
            }
            Request::CreateBuffer { buffer: id, width, height, stride, format } => {
                if id == 0 || c.buffers.iter().any(|b| b.id == id) {
                    return Err((Fault::Object, id));
                }
                let side = 1..=MAX_SIDE;
                if !side.contains(&width)
                    || !side.contains(&height)
                    || stride % 4 != 0
                    || stride < width * 4
                    || stride > MAX_SIDE * 8
                    || ![FORMAT_XRGB8888, FORMAT_ARGB8888].contains(&format)
                {
                    return Err((Fault::Buffer, id));
                }
                let len = (stride as usize).checked_mul(height as usize).ok_or((Fault::Buffer, id))?;
                let bytes = len.next_multiple_of(4096);
                self.mappings.retain(|(_, _, b)| b.strong_count() != 0);
                let mine = self.mappings.iter().filter(|(pid, ..)| *pid == c.peer.pid);
                if mine.clone().count() >= MAX_BUFFERS
                    || mine.map(|(_, size, _)| size).sum::<usize>() + bytes > MAX_BYTES
                {
                    return Err((Fault::Limit, id));
                }
                let memory = import(len, false).ok_or((Fault::Buffer, id))?;
                let buffer = Rc::new(Buffer {
                    id,
                    width: width as i32,
                    height: height as i32,
                    stride: stride as usize / 4,
                    alpha: format == FORMAT_ARGB8888,
                    memory,
                });
                self.mappings.push((c.peer.pid, bytes, Rc::downgrade(&buffer)));
                c.buffers.push(buffer);
            }
            Request::DestroyBuffer { buffer: id } => {
                // One that is on the screen cannot be missed there.
                let i = c.buffers.iter().position(|b| b.id == id).ok_or((Fault::Object, id))?;
                let shown = |w: &Window<M>| {
                    w.client == Some(client) && w.buffer.as_ref().is_some_and(|b| b.id == id)
                };
                if self.windows.iter().any(shown) {
                    return Err((Fault::Object, id));
                }
                c.buffers.swap_remove(i);
            }
            Request::Damage { surface: id, x, y, width, height } => {
                let i = window(id)?;
                if width <= 0 || height <= 0 {
                    return Err((Fault::Request, id));
                }
                self.windows[i].pending.add(
                    Rect::new(x, y, width, height)
                        .intersect(&Rect::new(0, 0, MAX_SIDE as i32, MAX_SIDE as i32)),
                );
            }
            Request::Commit { surface: id, buffer, seq, resize } => {
                let i = window(id)?;
                let b = c.buffers.iter().find(|b| b.id == buffer).ok_or((Fault::Object, buffer))?;
                let b = b.clone();
                self.commit(i, b, seq, resize, now);
            }
            Request::Title { surface: id, at, len, text } => {
                let i = window(id)?;
                self.title(i, at as usize, len as usize, &text).map_err(|fault| (fault, id))?;
            }
            Request::Limits { surface: id, min_width, min_height, max_width, max_height } => {
                let i = window(id)?;
                let side = |v: u32, none: i32| if v == 0 { none } else { v.min(MAX_SIDE) as i32 };
                let w = &mut self.windows[i];
                w.min = (side(min_width, 0).max(least().0), side(min_height, 0).max(least().1));
                w.max = (side(max_width, i32::MAX), side(max_height, i32::MAX));
                w.max = (w.max.0.max(w.min.0), w.max.1.max(w.min.1));
                self.letter(i);
                self.damage_screen(self.windows[i].extent());
            }
            Request::Pong { serial } => {
                if c.serial == serial {
                    c.asked = None;
                    self.set_hung(client, false);
                }
            }
            Request::Shell => {
                if !c.shell_candidate || self.shell.is_some() {
                    return Err((Fault::Shell, 0));
                }
                self.shell = Some(client);
                self.shell_changes();
            }
            // What has come along is taken in any case: it is not to be there
            // for the next request.
            Request::Copy { surface, len } => {
                let len = len as usize;
                if !(1..=proto::CLIP_MAX).contains(&len) {
                    return Err((Fault::Buffer, surface));
                }
                let memory = import(len, false).ok_or((Fault::Buffer, surface))?;
                window(surface)?;
                if self.focus == Some((client, surface)) && self.clip.may_copy((client, surface), now) {
                    let mut text = vec![0; len];
                    // SAFETY: import() has given at least `len` bytes, and the
                    // copy is ours alone: its owner may write there still.
                    unsafe { memory.pixels().cast::<u8>().copy_to_nonoverlapping(text.as_mut_ptr(), len) };
                    if self.clip.set(text) {
                        self.tell_clip();
                    }
                }
            }
            Request::Paste { surface, serial, size } => {
                let size = size as usize;
                if !(1..=proto::CLIP_MAX).contains(&size) {
                    return Err((Fault::Buffer, surface));
                }
                let memory = import(size, true).ok_or((Fault::Buffer, surface))?;
                window(surface)?;
                let mut len = 0;
                if self.focus == Some((client, surface)) && self.clip.may_paste((client, surface), now) {
                    let text = self.clip.text();
                    if text.len() <= size {
                        len = text.len();
                        // SAFETY: import() has given `size` bytes to write to.
                        unsafe { memory.pixels().cast::<u8>().cast_mut().copy_from_nonoverlapping(text.as_ptr(), len) };
                    }
                }
                let version = if len == 0 { 0 } else { self.clip.version() };
                self.tell(client, Event::Pasted { serial, len: len as u32, version });
            }
            Request::Tell { at, len, text } => {
                if gather(&mut c.telling, at as usize, len as usize, &text).map_err(|f| (f, 0))? {
                    let (said, pid) = (std::mem::take(&mut c.telling), c.peer.pid);
                    let shell = self.shell.and_then(|s| self.clients.get_mut(s)?.as_mut());
                    // Too much at once is not worth ending the shell for.
                    if let Some(s) = shell.filter(|s| s.out.room() > MAX_SURFACES + said.len()) {
                        for (at, text) in pieces(&said) {
                            s.out.push(Event::Told { pid, at, len, text });
                        }
                    }
                }
            }
            Request::SetCursor { surface, shape } => {
                let i = window(surface)?;
                self.windows[i].cursor = shape;
                if self.pointer == Some((client, surface)) {
                    self.set_shape(shape);
                }
            }
            _ if self.shell != Some(client) => return Err((Fault::Shell, 0)),
            Request::Place { surface: id, role, x, y } => {
                let i = window(id)?;
                self.place_role(i, role, x, y, now);
            }
            Request::Act { window: number, action } => {
                let i = self.windows.iter().position(|w| w.number == number && w.there());
                if let Some(i) = i.filter(|i| self.windows[*i].is_window()) {
                    self.act(i, action, now);
                }
            }
            Request::NextLayout => self.keyboard.next_layout(),
            Request::SetScale { percent } => {
                let scale = Scale::from_percent(percent).ok_or((Fault::Request, percent))?;
                self.set_scale(scale, now);
            }
            Request::SetRest { seconds } => {
                if seconds > MAX_REST {
                    return Err((Fault::Request, seconds));
                }
                self.rest.set(seconds, now);
            }
            Request::Quit => self.quit = true,
        }
        Ok(())
    }

    /// Keep the wire bound even after decoding: replacing invalid UTF-8
    /// could triple the space needed in the shell's event queue.
    fn title(&mut self, i: usize, at: usize, len: usize, text: &[u8]) -> Result<(), Fault> {
        let w = &mut self.windows[i];
        if gather(&mut w.spelled, at, len, text)? {
            let title = std::str::from_utf8(&w.spelled).map_err(|_| Fault::Request)?;
            w.title = title.chars().filter(|c| !c.is_control()).collect();
            w.spelled = Vec::new();
            self.letter(i);
            self.damage_screen(self.windows[i].extent());
        }
        Ok(())
    }

    /// The label again, if the title or the room for it has changed.
    fn letter(&mut self, i: usize) {
        let w = &mut self.windows[i];
        let hung = w.client.is_some_and(|c| {
            self.clients.get(c).and_then(Option::as_ref).is_some_and(|c| c.hung)
        });
        let can = Can { maximise: w.can_resize(), minimise: self.shell.is_some() };
        let buttons = can.buttons();
        if hung {
            let title = format!("{} (не отвечает)", w.title);
            self.decor.letter(&mut w.label, &title, w.drawn.w, buttons);
        } else {
            self.decor.letter(&mut w.label, &w.title, w.drawn.w, buttons);
        }
    }

    // The windows.

    fn screen(&self) -> Rect {
        Rect::new(0, 0, self.width, self.height)
    }

    fn create_window(&mut self, client: ClientId, id: u32, width: u32, height: u32) {
        let (w, h) = (width.min(MAX_SIDE) as i32, height.min(MAX_SIDE) as i32);
        let (w, h) = (w.max(least().0), h.max(least().1));
        // Around the middle, each a step further, so that all can be reached.
        let step = self.cascade % 8 * 48 - 96;
        self.cascade = (self.cascade + 1) % 8;
        let within = |pos: i32, size: i32, room: i32| pos.min(room - size).max(0);
        let work = self.work();
        let requested = (w, h);
        let scaled = self.shell != Some(client) && paint::scale() != Scale::Normal;
        let (w, h) = if scaled {
            let room = paint::room(work);
            (w.min(room.0.max(least().0)), h.min(room.1.max(least().1)))
        } else {
            requested
        };
        let whole = h + paint::bar_height();
        let edge = if scaled { paint::EDGE } else { 0 };
        let place = paint::filling(Rect::new(
            work.x + edge + within((work.w - w) / 2 + step - edge, w, work.w - 2 * edge),
            work.y + within((work.h - whole) / 2 + step, whole, work.h - edge),
            w,
            whole,
        ));
        let pid = self.client(client).map_or(0, |c| c.peer.pid);
        self.number += 1;
        let mut new = Window::new(client, pid, id, self.number, place);
        // If the frame did not fit, ask for the smaller content on first commit.
        new.asked = requested;
        let old = self.saved.iter().position(|s| s.pid == pid && s.surface == id);
        let mut at = self.top_of(0);
        if let Some(old) = old {
            let s = self.saved.remove(old);
            new.returns = Some(s.rank);
            (new.fill, new.minimised) = (s.fill, s.minimised);
            new.restore = s.restore;
            new.put(s.place);
            if s.focused {
                new.wants_focus = true;
            }
            // Under those that were above it.
            let above = |w: &Window<M>| !w.is_window() || w.returns.is_none_or(|r| r > s.rank);
            at = self.windows.iter().position(above).unwrap_or(at);
        }
        self.windows.insert(at, new);
    }

    /// Where a window has to be to lie on top of its layer.
    fn top_of(&self, layer: u32) -> usize {
        self.windows.iter().position(|w| w.layer() > layer).unwrap_or(self.windows.len())
    }

    /// The part of the screen that panels leave to the windows.
    fn work(&self) -> Rect {
        let (mut top, mut bottom) = (0, self.height);
        for w in self.windows.iter().filter(|w| w.role == Some(Role::Panel) && w.there()) {
            if w.place.y <= 0 {
                top = top.max(w.place.bottom());
            } else {
                bottom = bottom.min(w.place.y);
            }
        }
        Rect::new(0, top, self.width, (bottom - top).max(0))
    }

    /// The room for windows has changed: those that fill it still do.
    fn refit(&mut self, now: u64) {
        for i in 0..self.windows.len() {
            let w = &self.windows[i];
            let to = if w.fill == Fill::None { self.reachable(w.place) } else { self.place_for(w.fill) };
            if w.is_window() && to != w.place {
                let before = w.extent();
                let w = &mut self.windows[i];
                w.send(to, now);
                let after = w.extent();
                self.damage_screen(before);
                self.damage_screen(after);
                self.ask_size(i);
                self.rearranged = true;
            }
        }
    }

    /// Everything in another scale.  The clients hear of it first and of their
    /// new sizes then; the shell makes its surfaces anew by itself.
    fn set_scale(&mut self, scale: Scale, now: u64) {
        let old = paint::scale();
        if scale == old {
            return;
        }
        // Nothing that is under way has its size any more.
        if self.zone != Fill::None {
            self.aim_at(Fill::None, now);
        }
        if let Grab::Button(..) | Grab::Move { .. } | Grab::Size { .. } = self.grab {
            self.grab = Grab::Ground;
        }
        (self.hot, self.click) = (None, None);
        paint::set_scale(scale);
        self.decor.rescale();
        let shapes = Shape::ALL;
        self.cursors = shapes.map(|s| picture::pointer(s, self.height));
        for id in 0..self.clients.len() {
            if self.clients[id].as_ref().is_some_and(|c| c.greeted && c.minor >= 5) {
                self.tell(id, Event::Scale { percent: scale.percent() });
            }
        }
        // The panel will be back in its new height in a moment.
        let work = self.work();
        let thick = |v: i32| scale.px(old.points(v));
        let (top, bottom) = (thick(work.y), self.height - thick(self.height - work.bottom()));
        let work = Rect::new(0, top, self.width, bottom - top);
        for i in 0..self.windows.len() {
            let w = &mut self.windows[i];
            w.label = Label::default();
            let knows = w.client.and_then(|c| self.clients[c].as_ref()).is_some_and(|c| c.minor >= 5);
            if w.is_window() && knows {
                let fit = |v: i32| if v == i32::MAX { v } else { scale.px(old.points(v)).min(MAX_SIDE as i32) };
                w.min = (fit(w.min.0).max(least().0), fit(w.min.1).max(least().1));
                w.max = (fit(w.max.0), fit(w.max.1));
                let floats = if w.fill == Fill::None { w.place } else { w.restore };
                let (from, was) = match w.before {
                    Some((from, was, put)) if put == floats => (from, was),
                    _ => (old, floats),
                };
                let to = if from == scale { was } else { rescaled(was, from, scale, work) };
                w.before = Some((from, was, to));
                w.restore = to;
                if w.fill == Fill::None {
                    w.send(to, now);
                    self.ask_size(i);
                }
            }
            self.letter(i);
        }
        self.refit(now);
        (self.rearranged, self.rescaled) = (true, true);
        self.damage_screen(self.screen());
        self.look_under_pointer(now);
    }

    /// The scale, if the user has chosen one since the last call.
    pub fn new_scale(&mut self) -> Option<Scale> {
        std::mem::take(&mut self.rescaled).then(paint::scale)
    }

    /// Make a surface a part of the shell, or move one that is.
    fn place_role(&mut self, i: usize, role: Role, x: i32, y: i32, now: u64) {
        let side = MAX_SIDE as i32;
        let w = &mut self.windows[i];
        let to = Rect::new(x.clamp(-side, side), y.clamp(-side, side), w.place.w, w.place.h);
        if w.buffer.is_some() {
            if w.is_window() {
                return;
            }
            let before = w.extent();
            w.send(to, now);
            let after = w.extent();
            self.damage_screen(before);
            self.damage_screen(after);
            return;
        }
        if w.is_window() {
            self.cascade = (self.cascade + 7) % 8;
        }
        let mut w = self.windows.remove(i);
        w.role = Some(role);
        w.put(to);
        self.windows.insert(self.top_of(role as u32), w);
    }

    fn act(&mut self, i: usize, action: proto::Action, now: u64) {
        let Some(client) = self.windows[i].client else { return };
        let name = (client, self.windows[i].id);
        match action {
            proto::Action::Activate => self.choose(name, now),
            proto::Action::Minimise => self.minimise(i, now),
            proto::Action::Close => self.close(name, now),
            proto::Action::Maximise => self.toggle(i, now),
        }
        self.look_under_pointer(now);
    }

    /// Put a window away: behind all others, and out of sight.
    fn minimise(&mut self, i: usize, now: u64) {
        let mut w = self.windows.remove(i);
        w.minimise(true, now);
        let name = w.client.map(|c| (c, w.id));
        self.damage_screen(w.extent());
        self.windows.insert(0, w);
        self.rearranged = true;
        if self.focus == name {
            self.focus_top(now);
        }
        self.look_under_pointer(now);
    }

    /// The keyboard is for the window on top.
    fn focus_top(&mut self, now: u64) {
        let next = self.windows.iter().rev().find(|w| w.live() && w.is_window());
        self.set_focus(next.and_then(|w| Some((w.client?, w.id))), now);
    }

    fn remove_window(&mut self, i: usize, now: u64) {
        let look = self.look(&self.windows[i]);
        let last = (look.active, look.hung);
        let w = &mut self.windows[i];
        let Some(client) = w.client else { return };
        let name = Some((client, w.id));
        w.last = last;
        if w.told.is_some() {
            self.gone.push(w.number);
        }
        let panel = w.role == Some(Role::Panel);
        let buffer = w.buffer.as_ref().map(|b| b.id);
        if buffer.is_some() && !w.is_away() {
            w.vanish(now);
            let extent = w.extent();
            self.damage_screen(extent);
        } else {
            self.windows.remove(i);
        }
        self.rearranged = true;
        if self.click.map(|c| c.0) == name {
            self.click = None;
        }
        if self.cycle.as_ref().is_some_and(|(order, ..)| order.iter().any(|n| Some(*n) == name)) {
            self.cycle = None;
            self.tell_shell(Event::Switch { window: 0 });
        }
        if self.pointer == name {
            self.pointer = None;
        }
        if self.hot.map(|h| h.0) == name {
            self.hot = None;
        }
        self.grab = match self.grab {
            Grab::Client if self.pointer.is_none() => Grab::Ground,
            Grab::Button(n, _) | Grab::Move { name: n, .. } | Grab::Size { name: n, .. }
                if Some(n) == name =>
            {
                self.aim_at(Fill::None, now);
                Grab::Ground
            }
            g => g,
        };
        if let Some(buffer) = buffer {
            self.tell(client, Event::Released { buffer });
        }
        if self.focus == name {
            self.focus = None;
            self.delivered = KeySet::default();
            self.focus_top(now);
        }
        if panel {
            self.refit(now);
        }
        self.look_under_pointer(now);
    }

    fn commit(&mut self, i: usize, b: Rc<Buffer<M>>, seq: u64, resize: u32, now: u64) {
        let held = matches!(self.grab, Grab::Size { name, .. } if self.windows[i].is(name.0, name.1));
        let w = &mut self.windows[i];
        let Some(client) = w.client else { return };
        let (first, extent) = (w.buffer.is_none(), w.extent());
        let size = (b.width, b.height);
        let old = w.buffer.replace(b);
        let same_size = old.as_ref().is_some_and(|o| (o.width, o.height) == size);
        w.commit = Some(Commit { seq, frame: 0 });
        w.obeyed = resize;
        let pending = std::mem::take(&mut w.pending);

        // Nobody else is about to change its size: it has the client's.
        let settled = !first && w.obeyed == w.serial && w.asked == (w.place.w, w.place.h);
        let fresh = first && w.returns.is_none();
        let size = (size.0.max(least().0), size.1.max(least().1));
        if w.fill == Fill::None && !held && size != w.asked && (fresh || settled) {
            w.asked = size;
            w.put(Rect::new(w.place.x, w.place.y, size.0, size.1));
            self.rearranged = true;
        }
        let w = &mut self.windows[i];
        let (id, returns, wants_focus) = (w.id, w.returns.is_some(), w.wants_focus);
        if first {
            if returns {
                w.asked = size;
                w.step(now);
            } else {
                w.appear(now);
            }
        }
        if same_size && !pending.is_empty() {
            let d = w.drawn;
            for r in pending.rects() {
                self.damage_screen(r.moved(d.x, d.y).intersect(&d));
            }
        } else {
            let after = w.extent();
            self.damage_screen(extent);
            self.damage_screen(after);
        }
        // Frames are put together between two requests, never during one: the
        // old buffer is not being read.
        if let Some(old) = old.filter(|o| !Rc::ptr_eq(o, self.windows[i].buffer.as_ref().unwrap_or(o))) {
            self.tell(client, Event::Released { buffer: old.id });
        }
        self.letter(i);
        self.ask_size(i);
        if first {
            self.rearranged = true;
            let role = self.windows[i].role;
            if role == Some(Role::Panel) {
                self.refit(now);
            }
            let takes = role.is_none() || role == Some(Role::Menu);
            if takes && (!returns || wants_focus) && !self.windows[i].minimised {
                self.set_focus(Some((client, id)), now);
            }
        }
        if first || !same_size {
            self.look_under_pointer(now);
        }
    }

    /// Ask the client for the size the window has, once it has done what it
    /// was asked for last.
    fn ask_size(&mut self, i: usize) {
        let w = &mut self.windows[i];
        let size = (w.place.w, w.place.h);
        let Some(client) = w.client else { return };
        if size == w.asked || w.obeyed != w.serial || w.buffer.is_none() {
            return;
        }
        w.asked = size;
        w.serial = w.serial.wrapping_add(1).max(1);
        let (width, height) = (size.0 as u32, size.1 as u32);
        let e = Event::Resize { surface: w.id, width, height, serial: w.serial };
        self.tell(client, e);
    }

    fn find(&self, name: Name) -> Option<usize> {
        self.windows.iter().position(|w| w.is(name.0, name.1))
    }

    fn raise(&mut self, name: Name) {
        let Some(i) = self.find(name) else { return };
        let layer = self.windows[i].layer();
        if i + 1 < self.top_of(layer) {
            let w = self.windows.remove(i);
            self.damage_screen(w.extent());
            self.windows.insert(self.top_of(layer), w);
            self.rearranged = true;
        }
    }

    /// Up, and the keyboard is its.
    fn choose(&mut self, name: Name, now: u64) {
        let Some(i) = self.find(name) else { return };
        if matches!(self.windows[i].role, Some(Role::Panel | Role::Note)) {
            return;
        }
        if self.windows[i].minimised {
            self.windows[i].minimise(false, now);
            self.rearranged = true;
        }
        self.raise(name);
        self.set_focus(Some(name), now);
    }

    fn place_for(&self, fill: Fill) -> Rect {
        let mut work = self.work();
        let left = work.w / 2;
        paint::filling(match fill {
            Fill::Left => work.cut_left(left),
            Fill::Right => work.cut_right(work.w - left),
            _ => work,
        })
    }

    /// Whether it may be made to fill this.
    fn can_fill(&self, i: usize, fill: Fill) -> bool {
        let (w, p) = (&self.windows[i], self.place_for(fill));
        self.can_resize(i) && w.allowed(p.w, p.h) == (p.w, p.h)
    }

    fn can_resize(&self, i: usize) -> bool {
        let w = &self.windows[i];
        let minor = w.client.and_then(|c| self.clients.get(c)?.as_ref()).map_or(0, |c| c.minor);
        minor >= 1 && w.is_window() && w.can_resize()
    }

    fn can(&self, i: usize) -> Can {
        Can { maximise: self.can_resize(i), minimise: self.shell.is_some() }
    }

    /// Fill the screen or a side of it, or go back to where it was.
    fn set_fill(&mut self, i: usize, fill: Fill, now: u64) {
        if self.windows[i].fill == fill || (fill != Fill::None && !self.can_fill(i, fill)) {
            return;
        }
        let place = self.place_for(fill);
        let w = &mut self.windows[i];
        let before = w.extent();
        if w.fill == Fill::None {
            w.restore = w.place;
        }
        w.fill = fill;
        let to = if fill == Fill::None { w.restore } else { place };
        w.send(to, now);
        let after = w.extent();
        self.damage_screen(before);
        self.damage_screen(after);
        self.rearranged = true;
        self.ask_size(i);
        self.look_under_pointer(now);
    }

    fn close(&mut self, name: Name, now: u64) {
        let Some(c) = self.client(name.0) else { return };
        if c.hung || c.minor == 0 {
            self.doomed.push(name.0);
            return;
        }
        self.tell(name.0, Event::Close { surface: name.1 });
        self.ask_client(name.0, now);
    }

    // Input.

    /// Somebody is there.  True if the screen was dark: a press is then for
    /// nobody.
    fn stir(&mut self, time: u64) -> bool {
        let shade = self.rest.stir(time);
        if shade > 0 {
            self.damage_screen(self.screen());
        }
        shade == 255
    }

    /// The machine has slept and somebody has woken it.  The time in between
    /// counts for nobody: the programs stood as well.
    pub fn wake(&mut self, now: u64) {
        self.stir(now);
        for c in self.clients.iter_mut().flatten() {
            c.asked = c.asked.map(|_| now);
        }
    }

    pub fn is_dark(&self) -> bool {
        self.rest.is_dark()
    }

    /// Seconds without input until the screen goes dark.
    pub fn rest(&self) -> u32 {
        self.rest.seconds()
    }

    pub fn set_rest(&mut self, seconds: u32, now: u64) {
        self.rest.set(seconds.min(MAX_REST), now);
    }

    pub fn pointer_action(&mut self, time: u64, action: Action) {
        let was_dark = self.stir(time);
        match action {
            Action::Wheel(_) | Action::Button { pressed: true, .. } if was_dark => {}
            Action::Motion { dx, dy } => self.motion(time, dx, dy),
            Action::Wheel(notches) => {
                self.look_under_pointer(time);
                if let Some((client, surface)) = self.pointer {
                    let dy = notches.saturating_mul(NOTCH);
                    self.tell(client, Event::Wheel { surface, time, dx: 0, dy });
                    self.ask_client(client, time);
                }
            }
            Action::Button { button, pressed } => self.button(time, button, pressed),
        }
    }

    fn motion(&mut self, time: u64, dx: i32, dy: i32) {
        let x = self.x.saturating_add(dx).clamp(0, self.width - 1);
        let y = self.y.saturating_add(dy).clamp(0, self.height - 1);
        if (x, y) != (self.x, self.y) {
            self.damage_cursor();
            (self.x, self.y) = (x, y);
            self.damage_cursor();
        }
        match self.grab {
            Grab::Move { name, from, place, loose } => self.drag(time, name, from, place, loose),
            Grab::Size { name, from, place, sides } => self.stretch(name, from, place, sides),
            _ => self.look_under_pointer(time),
        }
        // The way the hand went, also where the screen's edge stops the arrow.
        let (dx, dy) = (dx.saturating_mul(SUBPIXEL), dy.saturating_mul(SUBPIXEL));
        self.tell_position(time, dx, dy);
    }

    /// Move a window by its bar.
    fn drag(&mut self, now: u64, name: Name, from: (i32, i32), place: Rect, loose: bool) {
        let Some(i) = self.find(name) else { return };
        let (dx, dy) = (self.x - from.0, self.y - from.1);
        let w = &mut self.windows[i];
        let mut place = place;
        if !loose {
            if w.fill != Fill::None {
                if dx.abs().max(dy.abs()) < PULL {
                    return;
                }
                // It gets its own size back, under the hand where it was held.
                let part = (from.0 - place.x) as f32 / place.w.max(1) as f32;
                let r = w.restore;
                let left = from.0 - (part * r.w as f32) as i32;
                place = Rect::new(left, place.y, r.w, r.h);
                w.fill = Fill::None;
            } else if (dx, dy) == (0, 0) {
                return;
            }
            self.grab = Grab::Move { name, from, place, loose: true };
        }
        let (dx, dy) = (self.x - from.0, self.y - from.1);
        let to = self.reachable(place.moved(dx, dy));
        self.move_to(i, to);
        self.ask_size(i);
        // The pointer against a side of the screen: that side is meant.
        let zone = match () {
            _ if self.y <= self.work().y => Fill::Screen,
            _ if self.x <= 0 => Fill::Left,
            _ if self.x >= self.width - 1 => Fill::Right,
            _ => Fill::None,
        };
        let zone = if self.can_fill(i, zone) { zone } else { Fill::None };
        self.aim_at(zone, now);
    }

    fn move_to(&mut self, i: usize, to: Rect) {
        let w = &mut self.windows[i];
        let before = w.extent();
        w.put(to);
        let after = w.extent();
        if before != after {
            self.damage_screen(before);
            self.damage_screen(after);
            if before.w != after.w {
                self.letter(i);
            }
            self.rearranged = true;
        }
    }

    /// Never where it could not be taken hold of again.
    fn reachable(&self, p: Rect) -> Rect {
        let x = p.x.clamp(REACHABLE - p.w, (self.width - REACHABLE).max(REACHABLE - p.w));
        let work = self.work();
        let top = work.y + paint::bar_height();
        let y = p.y.clamp(top, (work.bottom() - 8).max(top));
        Rect::new(x, y, p.w, p.h)
    }

    /// Show where the window in hand would go.
    fn aim_at(&mut self, zone: Fill, now: u64) {
        if zone == self.zone {
            return;
        }
        self.zone = zone;
        self.damage_screen(self.zone_place);
        if zone != Fill::None {
            let place = self.place_for(zone);
            self.zone_place = paint::outer(place, Frame::Flat);
            self.damage_screen(self.zone_place);
        }
        let to = if zone == Fill::None { 0.0 } else { 1.0 };
        match &mut self.zone_fade {
            Some(f) => f.aim(to, now),
            None => self.zone_fade = Some(Spring::new(1.0 - to, to, now)),
        }
    }

    /// Change a window's size by its edge or corner.
    fn stretch(&mut self, name: Name, from: (i32, i32), p: Rect, sides: u8) {
        let Some(i) = self.find(name) else { return };
        let (dx, dy) = (self.x - from.0, self.y - from.1);
        let grow = |d: i32, low: u8, high: u8| {
            if sides & low != 0 {
                -d
            } else if sides & high != 0 {
                d
            } else {
                0
            }
        };
        // The bar stays on the screen, whichever way it is pulled.
        let top = if sides & TOP != 0 { dy.max(self.work().y + paint::bar_height() - p.y) } else { dy };
        let (w, h) = (p.w + grow(dx, LEFT, RIGHT), p.h + grow(top, TOP, BOTTOM));
        let limit = if paint::scale() == Scale::Normal {
            (MAX_SIDE as i32, MAX_SIDE as i32)
        } else {
            paint::room(self.work())
        };
        let (w, h) = self.windows[i].allowed(w.min(limit.0), h.min(limit.1));
        let x = if sides & LEFT != 0 { p.right() - w } else { p.x };
        let y = if sides & TOP != 0 { p.bottom() - h } else { p.y };
        self.windows[i].fill = Fill::None;
        self.move_to(i, Rect::new(x, y, w, h));
        self.ask_size(i);
    }

    fn tell_position(&mut self, time: u64, dx: i32, dy: i32) {
        if let Some((client, surface)) = self.pointer {
            let (x, y) = self.pointer_on(client, surface);
            self.tell(client, Event::PointerMove { surface, time, x, y, dx, dy });
        }
    }

    /// Where the pointer is on a surface, in parts of a pixel.
    fn pointer_on(&self, client: ClientId, surface: u32) -> (i32, i32) {
        self.find((client, surface)).map_or((0, 0), |i| {
            let p = self.windows[i].place;
            ((self.x - p.x) * SUBPIXEL, (self.y - p.y) * SUBPIXEL)
        })
    }

    fn button(&mut self, time: u64, button: u32, pressed: bool) {
        let Some(bit) = button.checked_sub(1).and_then(|n| 1u32.checked_shl(n)) else { return };
        if (self.buttons & bit != 0) == pressed {
            return;
        }
        let first = self.buttons == 0;
        self.buttons ^= bit;
        if first {
            // Never inherit a stale pointer after a client moved or resized.
            self.look_under_pointer(time);
            self.take_hold(time, button);
        }
        if let (Grab::Client, Some((client, surface))) = (self.grab, self.pointer) {
            let (x, y) = self.pointer_on(client, surface);
            if pressed {
                self.note_press((client, surface), time);
            }
            self.tell(client, Event::Button { surface, time, button, pressed, x, y });
            self.ask_client(client, time);
        }
        if self.buttons == 0 {
            self.let_go(time);
        }
    }

    /// The first button goes down.
    fn take_hold(&mut self, time: u64, button: u32) {
        self.grab = Grab::Ground;
        let last = self.click.take();
        self.keyboard.use_mods();
        let under = self.under();
        // Beside a menu: it loses the keyboard, and goes.  A note is not
        // beside anything.
        let menu = self.focus.and_then(|n| self.find(n)).filter(|i| !self.windows[*i].is_window());
        let beside = |m| under.is_none_or(|u| u.0 != m && self.windows[u.0].role != Some(Role::Note));
        if menu.is_some_and(beside) {
            self.focus_top(time);
        }
        let Some((i, part)) = under else { return };
        let w = &self.windows[i];
        let Some(client) = w.client else { return };
        let name = (client, w.id);
        let place = w.place;
        self.choose(name, time);
        let Some(i) = self.find(name) else { return };
        if !self.windows[i].is_window() {
            return self.grab = Grab::Client;
        }
        let from = (self.x, self.y);
        let grip = Grab::Move { name, from, place, loose: false };
        if self.keyboard.mods() & mods::SUPER != 0 {
            // Anywhere on the window will do.
            if button == button::LEFT {
                self.grab = grip;
            } else if button == button::RIGHT && self.can_resize(i) {
                let near = |at: i32, start: i32, len: i32, low, high| {
                    if at < start + len / 2 { low } else { high }
                };
                let sides = near(self.x, place.x, place.w, LEFT, RIGHT)
                    | near(self.y, place.y, place.h, TOP, BOTTOM);
                self.grab = Grab::Size { name, from, place, sides };
            }
        } else {
            match part {
                Part::Content => return self.grab = Grab::Client,
                _ if button != button::LEFT => {}
                Part::Button(b) => {
                    self.grab = Grab::Button(name, b);
                    self.damage_buttons(name);
                }
                Part::Edge(sides) => self.grab = Grab::Size { name, from, place, sides },
                Part::Bar => {
                    let twice = last.is_some_and(|(n, t, x, y)| {
                        n == name
                            && time.saturating_sub(t) < DOUBLE_TIME
                            && (self.x - x).abs().max((self.y - y).abs()) < DOUBLE_WAY
                    });
                    if twice {
                        self.toggle(i, time);
                    } else {
                        self.click = Some((name, time, self.x, self.y));
                        self.grab = grip;
                    }
                }
            }
        }
        self.look_under_pointer(time);
    }

    /// The last button has come up.
    fn let_go(&mut self, time: u64) {
        match std::mem::replace(&mut self.grab, Grab::None) {
            Grab::Button(name, b) => {
                self.damage_buttons(name);
                if self.hot == Some((name, b)) {
                    match (b, self.find(name)) {
                        (Button::Close, _) => self.close(name, time),
                        (Button::Maximise, Some(i)) => self.toggle(i, time),
                        (Button::Minimise, Some(i)) => self.minimise(i, time),
                        _ => {}
                    }
                }
            }
            Grab::Move { name, place, .. } => {
                let zone = self.zone;
                self.aim_at(Fill::None, time);
                if let (Some(i), true) = (self.find(name), zone != Fill::None) {
                    // Back from there it goes to where it was picked up.
                    self.set_fill(i, zone, time);
                    self.windows[i].restore = self.reachable(place);
                }
            }
            _ => {}
        }
        self.look_under_pointer(time);
    }

    fn toggle(&mut self, i: usize, now: u64) {
        let full = self.windows[i].fill == Fill::Screen;
        self.set_fill(i, if full { Fill::None } else { Fill::Screen }, now);
    }

    /// What of which window is at the pointer?
    fn under(&self) -> Option<(usize, Part)> {
        let (x, y) = (self.x, self.y);
        let (lip, grip, corner) = (paint::px(LIP), paint::px(GRIP), paint::px(CORNER));
        for (i, w) in self.windows.iter().enumerate().rev().filter(|(_, w)| w.live()) {
            let frame = if w.fill == Fill::None { Frame::Window } else { Frame::Flat };
            let (p, o) = (w.place, paint::outer(w.place, frame));
            if p.has(x, y) {
                return Some((i, Part::Content));
            }
            if !w.is_window() {
                continue;
            }
            let can = self.can_resize(i);
            if let Some(b) = paint::button_at(p, self.can(i), x, y).filter(|_| y >= o.y + lip) {
                return Some((i, Part::Button(b)));
            }
            if can && w.fill == Fill::None {
                let near = Rect::new(o.x - grip, o.y - grip, o.w + 2 * grip, o.h + 2 * grip);
                let bar = Rect::new(o.x + 2, o.y + lip, o.w - 4, paint::bar_height() - lip);
                if near.has(x, y) && !bar.has(x, y) {
                    let side = |at: i32, start: i32, end: i32, long: i32, low, high| {
                        if at < start + long {
                            low
                        } else if at >= end - long {
                            high
                        } else {
                            0
                        }
                    };
                    let (beside, above) = (x < o.x + 1 || x >= o.right() - 1, y < o.y + lip || y >= o.bottom() - 1);
                    let sides = side(x, o.x, o.right(), if above { corner } else { 1 }, LEFT, RIGHT)
                        | side(y, o.y, o.bottom(), if beside { corner } else { lip }, TOP, BOTTOM);
                    return Some((i, Part::Edge(sides)));
                }
            }
            if o.has(x, y) {
                return Some((i, Part::Bar));
            }
        }
        None
    }

    /// The pointer, a window or the order of them has moved: who has the
    /// pointer now?  Nobody new while a button is held.
    fn look_under_pointer(&mut self, time: u64) {
        let under = match self.grab {
            Grab::Client => return,
            Grab::None | Grab::Button(..) => self.under(),
            _ => None,
        };
        let named = under.and_then(|(i, part)| Some(((self.windows[i].client?, self.windows[i].id), part)));
        let hot = match (named, self.grab) {
            (Some((n, Part::Button(b))), Grab::Button(held, which)) => {
                ((n, b) == (held, which)).then_some((n, b))
            }
            (Some((n, Part::Button(b))), _) => Some((n, b)),
            _ => None,
        };
        if hot != self.hot {
            let old = std::mem::replace(&mut self.hot, hot);
            old.into_iter().chain(hot).for_each(|(n, _)| self.damage_buttons(n));
        }
        let sides = match (self.grab, named) {
            (Grab::Size { sides, .. }, _) | (Grab::None, Some((_, Part::Edge(sides)))) => sides,
            _ => 0,
        };
        self.set_shape(match sides {
            0 => match (self.grab, under) {
                (Grab::None, Some((i, Part::Content))) => self.windows[i].cursor,
                _ => Shape::Arrow,
            },
            LEFT | RIGHT => Shape::Wide,
            TOP | BOTTOM => Shape::High,
            s if s == LEFT | TOP || s == RIGHT | BOTTOM => Shape::Falling,
            _ => Shape::Rising,
        });

        let to = match (self.grab, named) {
            (Grab::None, Some((n, Part::Content))) => Some(n),
            _ => None,
        };
        if to == self.pointer {
            return;
        }
        if let Some((client, surface)) = self.pointer {
            self.tell(client, Event::PointerLeave { surface, time });
        }
        self.pointer = to;
        self.tell_position(time, 0, 0);
    }

    fn set_focus(&mut self, to: Option<Name>, time: u64) {
        if self.focus == to {
            return;
        }
        let mods = self.keyboard.mods();
        if let Some((client, surface)) = self.focus {
            self.tell(client, Event::Focus { surface, time, gained: false, mods });
        }
        for name in [self.focus, to].into_iter().flatten() {
            let Some(i) = self.find(name) else { continue };
            // The frame and the shadow, not the content.
            let w = &self.windows[i];
            let (content, extent) = (w.drawn, w.extent());
            let mut inside = Rect::new(content.x, content.y, content.w, content.h - paint::px(CORNER));
            if !w.is_window() {
                // It has no bar: its corners are the content's.
                inside.cut_top(paint::px(CORNER));
            }
            for r in paint::around(extent, inside) {
                self.damage_screen(r);
            }
        }
        self.focus = to;
        self.rearranged = true;
        self.delivered = KeySet::default();
        self.clip.forget_press();
        if let Some((client, surface)) = to {
            self.tell(client, Event::Focus { surface, time, gained: true, mods });
            self.tell_clip();
        }
    }

    pub fn key(&mut self, time: u64, key: u16, pressed: bool) -> Command {
        if self.stir(time) && pressed {
            self.waker = Some(key);
        }
        if self.waker == Some(key) {
            self.waker = self.waker.filter(|_| pressed);
            return Command::None;
        }
        if !self.keyboard.change(key, pressed) {
            return Command::None;
        }
        let mods = self.keyboard.mods();
        if mods & mods::ALT == 0 && self.cycle.take().is_some() {
            self.tell_shell(Event::Switch { window: 0 });
        }
        if self.keyboard.is_tap() {
            self.tell_shell(Event::ShellKey { time, key: KEY_PAGE | key as u32, mods });
        }
        const WAY_OUT: u32 = mods::CTRL | mods::ALT;
        if pressed && key == usage::BACKSPACE && mods & WAY_OUT == WAY_OUT {
            return Command::Quit;
        }
        if pressed && self.shortcut(time, key, mods) {
            return Command::None;
        }
        let others = mods & (mods::CTRL | mods::ALT | mods::SUPER);
        if pressed && others == mods::SUPER && self.shell.is_some() && key < usage::LEFT_CTRL {
            self.tell_shell(Event::ShellKey { time, key: KEY_PAGE | key as u32, mods });
            return Command::None;
        }
        if let Some((client, surface)) = self.focus {
            let mine = if pressed { self.delivered.insert(key) } else { self.delivered.remove(key) };
            if mine {
                // Ctrl alone asks for nothing yet.
                if pressed && !(usage::LEFT_CTRL..=usage::RIGHT_GUI).contains(&key) {
                    self.note_press((client, surface), time);
                }
                let key = KEY_PAGE | key as u32;
                self.tell(client, Event::Key { surface, time, key, pressed, mods });
                self.ask_client(client, time);
            }
        }
        Command::None
    }

    /// The user has pressed something for the client: what it does with the
    /// clipboard now is the user's wish, if it has the keyboard as well.
    fn note_press(&mut self, name: Name, time: u64) {
        if self.focus == Some(name) {
            self.clip.pressed(name, time);
        }
    }

    /// Tell the one with the keyboard which text there is.
    fn tell_clip(&mut self) {
        let version = self.clip.version();
        let Some((client, _)) = self.focus else { return };
        if let Some(c) = self.client(client).filter(|c| c.minor >= 4) {
            c.out.push(Event::Clip { version });
        }
    }

    /// The text in the clipboard, if it has changed since the last call.
    pub fn new_clip(&mut self) -> Option<&[u8]> {
        self.clip.news()
    }

    /// What it was before the server fell.
    pub fn expect_clip(&mut self, text: Vec<u8>) {
        self.clip.set(text);
        self.clip.news();
    }

    fn tell_shell(&mut self, e: Event) {
        if let Some(shell) = self.shell {
            self.tell(shell, e);
        }
    }

    /// The keys that are about windows.  True: nobody else hears of it.
    fn shortcut(&mut self, time: u64, key: u16, mods: u32) -> bool {
        let held = mods & (mods::CTRL | mods::ALT | mods::SUPER);
        if held == mods::ALT && key == usage::TAB {
            self.next_window(time, mods & mods::SHIFT != 0);
            return true;
        }
        if held == mods::SUPER && key == usage::SPACE {
            self.keyboard.next_layout();
            return true;
        }
        let Some(name) = self.focus else { return false };
        let Some(i) = self.find(name).filter(|i| self.windows[*i].is_window()) else { return false };
        if held == mods::ALT && key == usage::F4 {
            self.close(name, time);
            return true;
        }
        if held != mods::SUPER {
            return false;
        }
        let down = key == usage::DOWN && self.windows[i].fill == Fill::None;
        if (down || key == usage::M) && self.shell.is_some() {
            self.minimise(i, time);
            return true;
        }
        let fill = match (key, self.windows[i].fill) {
            (usage::UP, _) => Fill::Screen,
            (usage::DOWN, _) => Fill::None,
            // The other way out of a side is back, not across the screen.
            (usage::LEFT, Fill::Right) | (usage::RIGHT, Fill::Left) => Fill::None,
            (usage::LEFT, _) => Fill::Left,
            (usage::RIGHT, _) => Fill::Right,
            _ => return false,
        };
        self.set_fill(i, fill, time);
        true
    }

    /// Alt-Tab: the one used before this, then the one before that.
    fn next_window(&mut self, time: u64, back: bool) {
        let live = self.windows.iter().rev().filter(|w| w.there() && w.is_window());
        let all: Vec<Name> = live.filter_map(|w| Some((w.client?, w.id))).collect();
        if all.is_empty() {
            return;
        }
        let known = |(order, ..): &(Vec<Name>, usize, bool)| {
            order.len() == all.len() && order.iter().all(|n| all.contains(n))
        };
        let begun = self.cycle.take().filter(known);
        // With none of them in front, the first is the one to go to first.
        let first = if self.focus == Some(all[0]) { 0 } else { all.len() - 1 };
        let first = if back && first != 0 { 0 } else { first };
        let (order, at, put_away) = begun.unwrap_or((all, first, false));
        if let Some(i) = self.find(order[at]).filter(|_| put_away) {
            self.minimise(i, time);
        }
        let n = order.len();
        let at = if back { at + n - 1 } else { at + 1 } % n;
        // What was brought up on the way goes back to its place.
        for name in order.iter().rev() {
            self.raise(*name);
        }
        let name = order[at];
        let there = self.find(name).map(|i| (self.windows[i].number, self.windows[i].minimised));
        let (number, away) = there.unwrap_or_default();
        self.cycle = Some((order, at, away));
        self.tell_shell(Event::Switch { window: number });
        self.choose(name, time);
        self.look_under_pointer(time);
    }

    /// The modifiers that hold, the locks among them.
    pub fn mods(&self) -> u32 {
        self.keyboard.mods()
    }

    // Time.

    /// Bring everything that moves to where it is at `now`, and see who has
    /// not answered.
    pub fn tick(&mut self, now: u64) {
        if self.rest.tick(now) {
            self.damage_screen(self.screen());
        }
        let mut i = 0;
        while i < self.windows.len() {
            let w = &mut self.windows[i];
            if !w.moves() {
                i += 1;
                continue;
            }
            let (before, opacity) = (w.extent(), w.opacity);
            let stays = w.step(now);
            let after = w.extent();
            if before != after || opacity != w.opacity || !w.moves() {
                self.damage_screen(before);
                self.damage_screen(after);
            }
            if stays {
                if before.w != after.w {
                    self.letter(i);
                }
                i += 1;
            } else {
                self.windows.remove(i);
            }
        }
        if let Some(f) = self.zone_fade {
            let mut much = (f.at(now).clamp(0.0, 1.0) * 255.0) as u32;
            if f.rests(0.01, now) {
                self.zone_fade = None;
                much = if self.zone == Fill::None { 0 } else { 255 };
            }
            if much != self.zone_opacity {
                self.zone_opacity = much;
                self.damage_screen(self.zone_place);
            }
        }
        for id in 0..self.clients.len() {
            let late = |c: &Client<M>| c.asked.is_some_and(|t| now >= t + PATIENCE);
            if self.clients[id].as_ref().is_some_and(late) {
                self.set_hung(id, true);
            }
        }
        if !self.saved.is_empty() && now >= self.saved_until {
            self.saved.clear();
            self.rearranged = true;
        }
    }

    /// Something moves by itself: a frame is wanted at every beat.
    pub fn moves(&self) -> bool {
        self.rest.moves() || self.zone_fade.is_some() || self.windows.iter().any(Window::moves)
    }

    /// When `tick` has something to find out, if nothing moves.
    pub fn deadline(&self) -> Option<u64> {
        let waiting = self.clients.iter().flatten().filter(|c| !c.hung);
        let answer = waiting.filter_map(|c| c.asked).map(|t| t + PATIENCE).min();
        let known = answer.into_iter().chain(self.rest.deadline());
        known.chain((!self.saved.is_empty()).then_some(self.saved_until)).min()
    }

    // The places of the windows, for the server that comes after a fall.

    /// The windows as they are, if that has changed since the last call.
    pub fn layout(&mut self) -> Option<Vec<Saved>> {
        if !std::mem::take(&mut self.rearranged) {
            return None;
        }
        let live = self.windows.iter().filter(|w| w.there() && w.is_window()).enumerate();
        let mut all: Vec<Saved> = live
            .filter_map(|(rank, w)| {
                let client = w.client?;
                Some(Saved {
                    pid: self.clients.get(client)?.as_ref()?.peer.pid,
                    surface: w.id,
                    rank: rank as u32,
                    fill: w.fill,
                    focused: self.focus == Some((client, w.id)),
                    minimised: w.minimised,
                    place: w.place,
                    restore: if w.fill == Fill::None { w.place } else { w.restore },
                })
            })
            .collect();
        // Those that have not come back yet may fall with us once more.
        all.extend(&self.saved);
        all.truncate(MAX_SAVED);
        Some(all)
    }

    /// Where windows were that will come back.  What makes no sense on this
    /// screen is put right.
    pub fn expect(&mut self, saved: Vec<Saved>, now: u64) {
        let sane = |r: Rect| {
            let side = |v: i32, min: i32| v.clamp(min, MAX_SIDE as i32);
            self.reachable(Rect::new(r.x, r.y, side(r.w, least().0), side(r.h, least().1)))
        };
        self.saved = saved
            .into_iter()
            .map(|s| {
                let place = if s.fill == Fill::None { sane(s.place) } else { self.place_for(s.fill) };
                Saved { place, restore: sane(s.restore), ..s }
            })
            .collect();
        self.saved_until = now + KEEP;
    }

    // The picture.

    fn damage_screen(&mut self, r: Rect) {
        self.damage.add(r.intersect(&Rect::new(0, 0, self.width, self.height)));
    }

    fn damage_buttons(&mut self, name: Name) {
        if let Some(i) = self.find(name) {
            self.damage_screen(paint::bar(self.windows[i].drawn));
        }
    }

    fn cursor(&self) -> &(Picture, (i32, i32)) {
        &self.cursors[self.shape as usize]
    }

    fn cursor_place(&self) -> Rect {
        let (picture, hot) = self.cursor();
        picture.image().bounds().moved(self.x - hot.0, self.y - hot.1)
    }

    fn set_shape(&mut self, shape: Shape) {
        if shape != self.shape {
            self.damage_cursor();
            self.shape = shape;
            self.damage_cursor();
        }
    }

    fn damage_cursor(&mut self) {
        if self.cursor_shown {
            self.damage_screen(self.cursor_place());
        }
    }

    /// Without a mouse there is nothing for an arrow to do.
    pub fn show_cursor(&mut self, shown: bool) {
        if shown != self.cursor_shown {
            self.cursor_shown = true;
            self.damage_cursor();
            self.cursor_shown = shown;
        }
    }

    /// Something has changed on the screen, or somebody waits for a frame
    /// that changes nothing.
    pub fn wants_frame(&self) -> bool {
        if self.rest.sleeps() {
            return false;
        }
        !self.damage.is_empty()
            || self.windows.iter().any(|w| !w.minimised && w.commit.is_some_and(|c| c.frame == 0))
    }

    /// Draw what has changed into the frame that is on the screen, and say
    /// where that was.  `frame` is the number `shown` will be called with.
    pub fn compose(&mut self, canvas: &mut Canvas, frame: u64) -> Damage {
        let damage = std::mem::take(&mut self.damage);
        let looks: Vec<Look> = self.windows.iter().map(|w| self.look(w)).collect();
        for r in damage.rects() {
            if !self.rest.is_dark() {
                self.compose_rect(canvas, *r, &looks);
            }
            if self.rest.shade() > 0 {
                canvas.wash(*r, self.rest.shade() << 24);
            }
        }
        drop(looks);
        self.rest.has_drawn();
        // One that nobody sees waits until somebody does.
        let seen = self.windows.iter_mut().filter(|w| !w.minimised);
        for c in seen.filter_map(|w| w.commit.as_mut()) {
            if c.frame == 0 {
                c.frame = frame;
            }
        }
        damage
    }

    fn look<'a>(&'a self, w: &'a Window<M>) -> Look<'a> {
        let name = w.client.map(|c| (c, w.id));
        let hung = w.client.and_then(|c| self.clients.get(c)?.as_ref()).is_some_and(|c| c.hung);
        let hot = self.hot.filter(|h| Some(h.0) == name).map(|h| h.1);
        Look {
            image: w.buffer.as_ref().map(|b| b.image()),
            content: w.drawn,
            label: &w.label,
            frame: w.frame(),
            active: if name.is_some() { self.focus == name } else { w.last.0 },
            hung: hung || w.last.1,
            maximised: w.fill == Fill::Screen,
            can: Can { maximise: w.can_resize(), minimise: self.shell.is_some() },
            hot: hot.map(|b| (b, matches!(self.grab, Grab::Button(..)))),
            opacity: if w.buffer.is_some() { w.opacity } else { 0 },
        }
    }

    /// Everything inside `r`.  A window that hides a good part of it parts it:
    /// what is behind is drawn only where it can be seen.
    fn compose_rect(&self, canvas: &mut Canvas, r: Rect, looks: &[Look]) {
        let mut bottom = None;
        for (i, l) in looks.iter().enumerate().rev() {
            let hides = Decor::opaque(l).intersect(&r);
            if hides == r {
                bottom = Some(i);
                break;
            }
            if hides.area() >= WORTH_CUTTING {
                for part in paint::around(r, hides) {
                    self.compose_rect(canvas, part, looks);
                }
                return self.compose_rect(canvas, hides, looks);
            }
        }
        if bottom.is_none() {
            canvas.draw(&self.decor.background.image(), 0, 0, r);
        }
        let above = bottom.unwrap_or(0);
        let hand = self.windows.iter().rposition(Window::is_window);
        if hand.is_none() {
            self.compose_zone(canvas, r);
        }
        for (i, l) in looks.iter().enumerate().skip(above) {
            // The light lies under the window that the hand holds.
            if Some(i) == hand {
                self.compose_zone(canvas, r);
            }
            self.decor.window(canvas, l, r);
        }
        if self.cursor_shown {
            let at = self.cursor_place();
            canvas.draw(&self.cursor().0.image(), at.x, at.y, r);
        }
    }

    fn compose_zone(&self, canvas: &mut Canvas, r: Rect) {
        if self.zone_opacity > 0 {
            paint::preview(canvas, self.zone_place, r, self.zone_opacity);
        }
    }

    /// Frame `frame` has reached the screen, at `time`.
    pub fn shown(&mut self, frame: u64, time: u64, period: u32) {
        for i in 0..self.windows.len() {
            let w = &mut self.windows[i];
            let Some(c) = w.commit.filter(|c| c.frame != 0 && c.frame <= frame) else { continue };
            w.commit = None;
            if let Some(client) = w.client {
                let surface = w.id;
                self.tell(client, Event::Shown { surface, seq: c.seq, time, period });
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    /// Shared, for the test to look into what was written there.
    #[derive(Clone)]
    struct Plain(Rc<Vec<Cell<u32>>>);
    impl Memory for Plain {
        fn pixels(&self) -> *const u32 {
            self.0.as_ptr().cast()
        }
    }

    fn plain(word: u32, len: usize) -> Plain {
        Plain(Rc::new(vec![Cell::new(word); len.div_ceil(4)]))
    }

    const W: i32 = 640;
    const H: i32 = 480;
    const PID: i32 = 42;

    struct Stand {
        desk: Desk<Plain>,
        frame: Vec<u32>,
        n: u64,
        now: u64,
    }

    impl Stand {
        fn new() -> Stand {
            let mut s = Stand {
                desk: Desk::new(W, H, 0),
                frame: vec![0; (W * H) as usize],
                n: 0,
                now: 5,
            };
            s.show();
            s
        }

        fn connect(&mut self, pid: i32) -> ClientId {
            self.desk.connect(Peer { pid, uid: 100 }).unwrap()
        }

        fn ask(&mut self, c: ClientId, r: Request) -> Result<(), Fault> {
            self.desk.request(c, Some(r), 5, |len, _| Some(plain(0xff00_0000 | len as u32, len)))
        }

        /// A greeted client with a surface 1 of one colour, and its buffer 1.
        fn window(&mut self, w: u32, h: u32, format: u32) -> ClientId {
            let c = self.connect(PID);
            self.ask(c, Request::Hello { magic: proto::MAGIC, major: 1, minor: 9 }).unwrap();
            self.ask(c, Request::CreateSurface { surface: 1, width: w, height: h }).unwrap();
            self.buffer(c, 1, w, h, format);
            self.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 10, resize: 0 }).unwrap();
            self.settle();
            c
        }

        fn buffer(&mut self, c: ClientId, buffer: u32, w: u32, h: u32, format: u32) {
            let stride = w * 4;
            self.ask(c, Request::CreateBuffer { buffer, width: w, height: h, stride, format }).unwrap();
        }

        /// Compose, and check that drawing only the damage, cut to pieces,
        /// has given what drawing everything from bottom to top gives.
        fn show_at(&mut self, now: u64) -> Damage {
            self.n += 1;
            self.now = now;
            self.desk.tick(now);
            let mut canvas = Canvas::new(&mut self.frame, W, H, W as usize).unwrap();
            let d = self.desk.compose(&mut canvas, self.n);
            let mut whole = vec![0; (W * H) as usize];
            let mut canvas = Canvas::new(&mut whole, W, H, W as usize).unwrap();
            let all = Rect::new(0, 0, W, H);
            let desk = &self.desk;
            canvas.draw(&desk.decor.background.image(), 0, 0, all);
            if !desk.windows.iter().any(Window::is_window) {
                desk.compose_zone(&mut canvas, all);
            }
            for (i, w) in desk.windows.iter().enumerate() {
                if Some(i) == desk.windows.iter().rposition(Window::is_window) {
                    desk.compose_zone(&mut canvas, all);
                }
                desk.decor.window(&mut canvas, &desk.look(w), all);
            }
            let at = desk.cursor_place();
            canvas.draw(&desk.cursor().0.image(), at.x, at.y, all);
            let bad = whole.iter().zip(&self.frame).position(|(a, b)| a != b);
            let bad = bad.map(|i| (i as i32 % W, i as i32 / W));
            assert_eq!(bad, None, "damage was missed");
            d
        }

        fn show(&mut self) -> Damage {
            self.show_at(self.now)
        }

        /// Every frame until nothing moves any more.
        fn settle(&mut self) {
            let end = self.now + 2_000_000;
            self.show();
            while self.desk.moves() {
                assert!(self.now < end, "it never rests");
                self.show_at(self.now + 20_000);
            }
        }

        fn press(&mut self, button: u32, pressed: bool) {
            self.desk.pointer_action(self.now, Action::Button { button, pressed });
            self.show();
        }

        /// Take hold at one place and let go at another, by way of a third.
        fn pull(&mut self, button: u32, from: (i32, i32), to: (i32, i32)) {
            self.go(from.0, from.1);
            self.press(button, true);
            self.go((from.0 + to.0) / 2, (from.1 + to.1) / 2);
            self.show();
            self.go(to.0, to.1);
            self.show();
            self.press(button, false);
        }

        fn top(&self) -> ClientId {
            self.desk.windows.last().unwrap().client.unwrap()
        }

        /// Obey the last Resize there was.
        fn obey(&mut self, c: ClientId, buffer: u32) -> (u32, u32) {
            let all = self.events(c);
            let last = all.iter().rev().find_map(|e| match *e {
                Event::Resize { width, height, serial, .. } => Some((width, height, serial)),
                _ => None,
            });
            let (w, h, resize) = last.expect("a Resize");
            self.buffer(c, buffer, w, h, FORMAT_XRGB8888);
            self.ask(c, Request::Commit { surface: 1, buffer, seq: 1, resize }).unwrap();
            (w, h)
        }

        fn events(&mut self, c: ClientId) -> Vec<Event> {
            let q = self.desk.queue(c).unwrap();
            let mut all = Vec::new();
            while !q.is_empty() {
                all.extend_from_slice(q.bytes());
                q.advance(q.bytes().len());
            }
            all.chunks_exact(32).map(|w| Event::decode(w.try_into().unwrap()).unwrap()).collect()
        }

        fn go(&mut self, x: i32, y: i32) {
            let (dx, dy) = (x - self.desk.x, y - self.desk.y);
            self.desk.pointer_action(7, Action::Motion { dx, dy });
        }

        fn at(&self, c: ClientId) -> Rect {
            self.desk.windows.iter().find(|w| w.client == Some(c)).unwrap().place
        }
    }

    #[test]
    fn the_cursor_costs_only_itself() {
        let mut s = Stand::new();
        assert!(!s.desk.wants_frame());
        s.go(100, 100);
        s.show();
        s.go(110, 105);
        let d = s.show();
        let area: i64 = d.rects().iter().map(Rect::area).sum();
        assert!(area > 0 && area < 3000, "{area}");
        // Pushed on into the corner, it stays; nothing is drawn.
        s.go(0, 0);
        s.show();
        s.go(-50, -50);
        assert!(!s.desk.wants_frame());
        assert_eq!((s.desk.x, s.desk.y), (0, 0));
    }

    #[test]
    fn windows_come_overlap_and_go() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let b = s.window(200, 150, FORMAT_ARGB8888);
        s.show();
        for (x, y) in [(150, 140), (300, 300), (320, 240), (639, 479)] {
            s.go(x, y);
            s.show();
        }
        let r = s.at(a);
        s.go(r.x + 1, r.y + 1);
        s.desk.pointer_action(8, Action::Button { button: 1, pressed: true });
        assert_eq!(s.top(), a, "a click raises");
        s.desk.pointer_action(8, Action::Button { button: 1, pressed: false });
        s.show();
        // Smaller: what was under it comes back.
        s.buffer(a, 2, 50, 40, FORMAT_XRGB8888);
        s.ask(a, Request::Commit { surface: 1, buffer: 2, seq: 11, resize: 0 }).unwrap();
        s.show();
        s.desk.disconnect(b, 9);
        s.show();
        s.ask(a, Request::DestroySurface { surface: 1 }).unwrap();
        s.show();
        assert!(s.desk.windows.is_empty());
        assert!(s.events(a).contains(&Event::Released { buffer: 2 }));
    }

    #[test]
    fn shown_comes_after_the_frame() {
        let mut s = Stand::new();
        let c = s.window(180, 100, FORMAT_XRGB8888);
        s.desk.shown(s.n, 999, 16_667);
        s.events(c);
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 10, resize: 0 }).unwrap();
        s.desk.shown(99, 1000, 16_667);
        assert_eq!(s.events(c), [], "it was not in any frame yet");
        s.show();
        s.desk.shown(s.n, 2000, 16_667);
        assert_eq!(
            s.events(c),
            [Event::Shown { surface: 1, seq: 10, time: 2000, period: 16_667 }]
        );
        s.desk.shown(s.n, 3000, 16_667);
        assert_eq!(s.events(c), []);
        // A commit that changes little damages little.
        s.ask(c, Request::Damage { surface: 1, x: 170, y: 90, width: 500, height: 5 }).unwrap();
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 11, resize: 0 }).unwrap();
        let r = s.at(c);
        assert_eq!(s.show().rects(), [Rect::new(r.x + 170, r.y + 90, 10, 5)]);
    }

    #[test]
    fn the_keyboard_belongs_to_the_window_chosen() {
        let mut s = Stand::new();
        s.go(0, 0);
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let b = s.window(200, 150, FORMAT_XRGB8888);
        let (ra, rb) = (s.at(a), s.at(b));
        let gained = |e: &[Event]| {
            let all: Vec<bool> = e
                .iter()
                .filter_map(|e| match e {
                    Event::Focus { gained, .. } => Some(*gained),
                    _ => None,
                })
                .collect();
            all
        };
        assert_eq!(gained(&s.events(a)), [true, false], "until b came");
        assert_eq!(gained(&s.events(b)), [true]);

        // Passing over a, the wheel is a's and the keys are b's.
        s.go(ra.x + 3, ra.y + 4);
        let (dx, dy) = ((ra.x + 3) * 256, (ra.y + 4) * 256);
        assert_eq!(
            s.events(a),
            [Event::PointerMove { surface: 1, time: 7, x: 3 * 256, y: 4 * 256, dx, dy }]
        );
        s.desk.key(8, 0xe1, true);
        s.desk.key(8, 4, true);
        let key = |key: u32, pressed, mods| Event::Key {
            surface: 1,
            time: 8,
            key: KEY_PAGE | key,
            pressed,
            mods,
        };
        let keys = |e: Vec<Event>| -> Vec<Event> {
            e.into_iter().filter(|e| matches!(e, Event::Key { .. })).collect()
        };
        assert_eq!(keys(s.events(b)), [key(0xe1, true, 1), key(4, true, 1)]);
        s.desk.pointer_action(8, Action::Wheel(1));
        assert_eq!(s.events(a), [Event::Wheel { surface: 1, time: 8, dx: 0, dy: NOTCH }]);

        // A click with a key held: its release is for nobody.
        s.press(1, true);
        s.press(1, false);
        assert!(matches!(s.events(a)[0], Event::Focus { gained: true, mods: 1, .. }));
        s.desk.key(8, 4, false);
        assert_eq!(keys(s.events(a)), []);
        assert_eq!(gained(&s.events(b)), [false]);

        // Over the background the keys stay with a; with a gone, they are b's.
        s.go(0, 0);
        s.desk.key(8, 5, true);
        assert_eq!(keys(s.events(a)), [key(5, true, 1)]);
        s.desk.disconnect(a, 9);
        s.settle();
        assert_eq!(gained(&s.events(b)), [true]);
        assert_eq!(s.at(b), rb);
    }

    #[test]
    fn a_held_button_holds_the_pointer() {
        let mut s = Stand::new();
        let a = s.window(180, 100, FORMAT_XRGB8888);
        let r = s.at(a);
        s.go(r.x, r.y);
        s.press(1, true);
        s.events(a);
        s.go(0, 0);
        assert!(matches!(s.events(a)[..], [Event::PointerMove { x, .. }] if x == -r.x * 256));
        s.press(1, false);
        assert!(matches!(
            s.events(a)[..],
            [Event::Button { pressed: false, .. }, Event::PointerLeave { .. }]
        ));
        // Pressed on the background, moved over it: not its button.
        s.press(1, true);
        s.go(r.x, r.y);
        assert_eq!(s.events(a), []);
        s.press(1, false);
        assert!(matches!(s.events(a)[..], [Event::PointerMove { .. }]));
        // The holder goes away with the button down.
        s.press(1, true);
        s.desk.disconnect(a, 9);
        s.go(5, 5);
        s.press(1, false);
        s.desk.key(8, 4, true);
        s.settle();
    }

    #[test]
    fn windows_are_moved_by_their_bars() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let r = s.at(a);
        s.events(a);
        s.pull(1, (r.x + 50, r.y - 10), (r.x + 90, r.y + 20));
        assert_eq!(s.at(a), r.moved(40, 30));
        // From inside, with Super; the client hears nothing of the button.
        s.desk.key(9, 0xe3, true);
        s.pull(1, (r.x + 60, r.y + 60), (r.x + 20, r.y + 30));
        s.desk.key(9, 0xe3, false);
        assert_eq!(s.at(a), r);
        assert!(!s.events(a).iter().any(|e| matches!(e, Event::Button { .. })));
        // Never so far that it could not be fetched back.
        s.pull(1, (r.x + 10, r.y - 10), (W - 2, H - 1));
        let p = s.at(a);
        assert!(p.x <= W - REACHABLE && p.y <= H - 8, "{p:?}");
        s.settle();
    }

    #[test]
    fn client_cursor_is_scoped_to_its_content() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let r = s.at(a);
        s.go(r.x + 30, r.y + 30);
        assert_eq!(s.desk.shape, Shape::Arrow);
        let text = Request::SetCursor { surface: 1, shape: Shape::Text };
        s.ask(a, text).unwrap();
        assert_eq!(s.desk.shape, Shape::Text);
        s.show();
        s.go(r.right() + 3, r.bottom() + 3);
        assert_eq!(s.desk.shape, Shape::Falling);
        s.ask(a, Request::SetCursor { surface: 1, shape: Shape::Hand }).unwrap();
        assert_eq!(s.desk.shape, Shape::Falling);
        s.go(r.x + 30, r.y + 30);
        assert_eq!(s.desk.shape, Shape::Hand);
        let b = s.connect(PID + 1);
        s.ask(b, Request::Hello { magic: proto::MAGIC, major: 1, minor: 7 }).unwrap();
        assert_eq!(s.ask(b, text), Err(Fault::Object));
        s.ask(a, Request::DestroySurface { surface: 1 }).unwrap();
        assert_eq!(s.desk.shape, Shape::Arrow);
        s.show();
    }

    #[test]
    fn edges_change_the_size_and_a_slow_client_is_asked_once() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let r = s.at(a);
        s.events(a);
        s.go(r.right() + 3, r.bottom() + 3);
        assert_eq!(s.desk.shape, Shape::Falling);
        s.press(1, true);
        for i in 1..=10 {
            s.go(r.right() + 3 + i * 4, r.bottom() + 3 + i * 2);
            s.show();
        }
        let asked = s.events(a);
        assert_eq!(asked.len(), 1, "{asked:?}");
        assert_eq!(asked[0], Event::Resize { surface: 1, width: 204, height: 152, serial: 1 });
        s.press(1, false);
        assert_eq!(s.at(a), Rect::new(r.x, r.y, 240, 170));
        // It does what it was asked for first, then is asked for the last.
        s.buffer(a, 2, 204, 152, FORMAT_XRGB8888);
        s.ask(a, Request::Commit { surface: 1, buffer: 2, seq: 1, resize: 1 }).unwrap();
        assert_eq!(s.at(a).w, 240, "the frame does not go back");
        assert_eq!(s.obey(a, 3), (240, 170));
        s.show();
        assert_eq!(s.at(a), Rect::new(r.x, r.y, 240, 170));
        // By itself the client takes another size, and gets it.
        s.buffer(a, 4, 230, 160, FORMAT_XRGB8888);
        s.ask(a, Request::Commit { surface: 1, buffer: 4, seq: 2, resize: 2 }).unwrap();
        assert_eq!(s.at(a), Rect::new(r.x, r.y, 230, 160));

        // The left edge: the right one stays, down to the least size.
        let r = s.at(a);
        let limits =
            Request::Limits { surface: 1, min_width: 190, min_height: 0, max_width: 300, max_height: 0 };
        s.ask(a, limits).unwrap();
        s.pull(1, (r.x - 4, r.y + 80), (r.x + 200, r.y + 80));
        assert_eq!((s.at(a).w, s.at(a).right()), (190, r.right()));
        s.go(0, 0);
        assert_eq!(s.desk.shape, Shape::Arrow);
        // And one of a fixed size has no edges to pull.
        let fixed =
            Request::Limits { surface: 1, min_width: 190, min_height: 160, max_width: 190, max_height: 160 };
        s.ask(a, fixed).unwrap();
        s.go(r.right() + 3, r.y + 50);
        assert_eq!(s.desk.shape, Shape::Arrow);
        s.settle();
    }

    #[test]
    fn a_double_click_fills_the_screen_and_a_pull_brings_it_back() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let r = s.at(a);
        s.events(a);
        let twice = |s: &mut Stand| {
            for _ in 0..2 {
                s.press(1, true);
                s.press(1, false);
            }
        };
        s.go(r.x + 50, r.y - 10);
        twice(&mut s);
        assert_eq!(s.obey(a, 2), (W as u32, (H - paint::BAR) as u32));
        s.settle();
        assert_eq!(s.at(a), Rect::new(0, paint::BAR, W, H - paint::BAR));
        s.go(200, 10);
        twice(&mut s);
        s.settle();
        assert_eq!(s.at(a), r);
        s.obey(a, 3);
        s.settle();

        // To the left side with the keyboard, off it with the hand.
        s.desk.key(9, 0xe3, true);
        s.desk.key(9, usage::LEFT, true);
        s.desk.key(9, 0xe3, false);
        s.obey(a, 4);
        s.settle();
        assert_eq!(s.at(a), Rect::new(0, paint::BAR, W / 2, H - paint::BAR));
        s.pull(1, (W / 4, 5), (W / 2, 200));
        let p = s.at(a);
        assert_eq!((p.w, p.h), (r.w, r.h));
        assert!((p.x + p.w / 2 - W / 2).abs() <= 2, "held where it was held: {p:?}");
        s.obey(a, 5);

        // Dropped at the top, it fills the screen again; the light goes out.
        let p = s.at(a);
        s.pull(1, (p.x + 30, p.y - 10), (300, 0));
        s.settle();
        assert_eq!(s.desk.windows[0].fill, Fill::Screen);
        assert_eq!(s.desk.zone_opacity, 0);
        s.obey(a, 6);
        s.desk.key(9, 0xe3, true);
        s.desk.key(9, usage::DOWN, true);
        s.settle();
        assert_eq!(s.at(a), p, "back to where it was picked up");
    }

    #[test]
    fn alt_tab_goes_round() {
        let mut s = Stand::new();
        let all = [0; 3].map(|_| s.window(200, 150, FORMAT_XRGB8888));
        let tab = |s: &mut Stand| {
            s.desk.key(9, usage::TAB, true);
            s.desk.key(9, usage::TAB, false);
            s.show();
            assert_eq!(s.desk.focus, Some((s.top(), 1)));
            s.top()
        };
        s.desk.key(9, 0xe2, true);
        assert_eq!(tab(&mut s), all[1]);
        s.desk.key(9, 0xe2, false);
        s.desk.key(9, 0xe2, true);
        assert_eq!(tab(&mut s), all[2], "the one before");
        assert_eq!(tab(&mut s), all[0]);
        assert_eq!(tab(&mut s), all[1]);
        // On the way nothing was mixed up: the others are as they were.
        let order: Vec<_> = s.desk.windows.iter().map(|w| w.client.unwrap()).collect();
        assert_eq!(order, [all[0], all[2], all[1]]);
        s.desk.disconnect(all[0], 9);
        tab(&mut s);
        let heard = s.events(all[1]);
        assert!(!heard.iter().any(|e| matches!(e, Event::Key { key, .. } if key & 0xff == 0x2b)));
    }

    #[test]
    fn close_is_asked_for_and_a_client_that_hangs_is_doomed() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let text = |t: &[u8]| {
            let mut piece = [0; proto::TITLE_PIECE];
            piece[..t.len()].copy_from_slice(t);
            piece
        };
        let title = "Проба окна, a title";
        for (i, t) in title.as_bytes().chunks(16).enumerate() {
            let (at, len) = (i as u32 * 16, title.len() as u32);
            s.ask(a, Request::Title { surface: 1, at, len, text: text(t) }).unwrap();
        }
        assert_eq!(s.desk.windows[0].title, title);
        s.show();
        s.events(a);
        let b = paint::button(s.at(a), Button::Close, Can::default());
        let middle = (b.x + b.w / 2, b.y + b.h / 2);
        // Let go beside it: nothing.
        s.pull(1, middle, (10, 10));
        assert_eq!(s.events(a), []);
        s.now = 2_000_000;
        s.pull(1, middle, middle);
        let heard = s.events(a);
        assert!(heard.contains(&Event::Close { surface: 1 }), "{heard:?}");
        let serial = heard.iter().find_map(|e| match e {
            Event::Ping { serial } => Some(*serial),
            _ => None,
        });
        let serial = serial.expect("a question");
        assert_eq!(s.desk.deadline(), Some(2_000_000 + PATIENCE));
        assert_eq!(s.desk.take_doomed(), None);

        s.show_at(2_000_000 + PATIENCE);
        assert!(s.desk.look(&s.desk.windows[0]).hung);
        assert!(s.desk.windows[0].label.text().ends_with("(не отвечает)"));
        // It can still be moved; and then it answers after all.
        s.pull(1, (b.x - 40, b.y + 10), (b.x - 70, b.y + 40));
        s.ask(a, Request::Pong { serial }).unwrap();
        s.show();
        assert!(!s.desk.look(&s.desk.windows[0]).hung);

        s.now += 5_000_000;
        s.desk.key(s.now, 4, true);
        s.show_at(s.now + PATIENCE);
        s.desk.key(9, 0xe2, true);
        s.desk.key(9, usage::F4, true);
        assert_eq!(s.desk.take_doomed(), Some(a));
        s.desk.disconnect(a, s.now);
        s.settle();
        assert!(s.desk.windows.is_empty());
    }

    #[test]
    fn after_a_fall_the_windows_come_back() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let r = s.at(a);
        s.pull(1, (r.x + 50, r.y - 10), (r.x - 40, r.y + 60));
        let buffer = |s: &mut Stand, c, surface, id| {
            s.buffer(c, id, 180, 90, FORMAT_XRGB8888);
            s.ask(c, Request::CreateSurface { surface, width: 180, height: 90 }).unwrap();
            s.ask(c, Request::Commit { surface, buffer: id, seq: 1, resize: 0 }).unwrap();
        };
        buffer(&mut s, a, 2, 7);
        buffer(&mut s, a, 3, 8);
        s.settle();
        s.desk.choose((a, 2), 9);
        s.desk.key(9, 0xe3, true);
        s.desk.key(9, usage::RIGHT, true);
        s.settle();
        let saved = s.desk.layout().expect("it has changed");
        assert!(s.desk.layout().is_none());
        assert_eq!(saved.len(), 3);
        let before: Vec<_> = s.desk.windows.iter().map(|w| (w.id, w.place, w.fill)).collect();

        let mut t = Stand::new();
        t.desk.expect(saved, 9);
        let c = t.connect(PID);
        t.ask(c, Request::Hello { magic: proto::MAGIC, major: 1, minor: 1 }).unwrap();
        // In another order than they lie in, and one of a stranger.
        for (surface, id) in [(2, 1), (3, 2), (1, 3)] {
            buffer(&mut t, c, surface, id);
        }
        let stranger = t.connect(PID + 1);
        t.ask(stranger, Request::Hello { magic: proto::MAGIC, major: 1, minor: 1 }).unwrap();
        buffer(&mut t, stranger, 9, 1);
        t.settle();
        let after: Vec<_> = t.desk.windows.iter().map(|w| (w.id, w.place, w.fill)).collect();
        assert_eq!(after[..3], before[..]);
        assert_eq!(after[3].0, 9);
        let gained = |e: &Event| matches!(e, Event::Focus { gained: true, surface: 2, .. });
        assert!(t.events(c).iter().any(gained));
        // Whose place was larger than its buffer is asked again.
        assert_eq!(t.desk.windows[2].serial, 1);
        t.show_at(KEEP * 2);
        assert_eq!(t.desk.saved, []);
    }

    impl Stand {
        /// The shell with a panel 40 high below: surface 1, buffer 1.
        fn shell(&mut self) -> ClientId {
            self.desk.expect_shell(Some(Peer { pid: PID + 7, uid: 100 }));
            let c = self.connect(PID + 7);
            self.ask(c, Request::Hello { magic: proto::MAGIC, major: 1, minor: 2 }).unwrap();
            self.ask(c, Request::Shell).unwrap();
            self.part(c, 1, Role::Panel, Rect::new(0, H - 40, W, 40));
            c
        }

        fn part(&mut self, c: ClientId, id: u32, role: Role, r: Rect) {
            let (width, height) = (r.w as u32, r.h as u32);
            self.ask(c, Request::CreateSurface { surface: id, width, height }).unwrap();
            self.ask(c, Request::Place { surface: id, role, x: r.x, y: r.y }).unwrap();
            self.buffer(c, id, width, height, FORMAT_ARGB8888);
            self.ask(c, Request::Commit { surface: id, buffer: id, seq: 1, resize: 0 }).unwrap();
            self.settle();
        }

        fn news(&mut self, c: ClientId) -> Vec<Event> {
            self.desk.brief();
            self.events(c)
        }

        fn tap(&mut self, held: u16, key: u16) {
            for (k, p) in [(held, true), (key, true), (key, false), (held, false)] {
                self.desk.key(self.now, k, p);
            }
            self.settle();
        }

        fn active(&self) -> Option<ClientId> {
            self.desk.focus.map(|f| f.0)
        }
    }

    #[test]
    fn the_panel_keeps_its_place() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        s.desk.set_fill(0, Fill::Screen, s.now);
        s.settle();
        assert_eq!(s.at(a).bottom(), H);
        let shell = s.shell();
        assert_eq!((s.at(a).bottom(), s.active()), (H - 40, Some(a)), "and no keyboard for it");
        s.obey(a, 2);
        s.settle();
        // It is above, whatever is clicked, and is not to be dragged about.
        let b = s.window(300, 390, FORMAT_XRGB8888);
        assert!(s.at(b).bottom() <= H - 40);
        s.pull(1, (s.at(b).x + 40, s.at(b).y - 9), (300, H - 60));
        assert_eq!(s.top(), shell);
        s.events(shell);
        s.desk.key(9, 0xe3, true);
        s.pull(1, (30, H - 20), (90, 90));
        s.desk.key(9, 0xe3, false);
        assert_eq!((s.at(shell), s.active()), (Rect::new(0, H - 40, W, 40), Some(b)));
        assert!(s.events(shell).iter().any(|e| matches!(e, Event::Button { pressed: true, .. })));
        s.desk.disconnect(shell, s.now);
        s.settle();
        assert_eq!(s.at(a).bottom(), H);
    }

    #[test]
    fn windows_are_put_away_and_come_back() {
        let mut s = Stand::new();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let b = s.window(200, 150, FORMAT_XRGB8888);
        s.tap(0xe3, usage::M);
        assert!(!s.desk.windows[1].minimised, "nothing would bring it back");
        let shell = s.shell();
        let news = s.news(shell);
        let number = |n: usize| s.desk.windows[n].number;
        let (na, nb) = (number(0), number(1));
        let window = |window, state| Event::Window { window, pid: PID, state };
        assert!(news.contains(&window(na, 0)) && news.contains(&window(nb, state::ACTIVE)));
        assert!(news.contains(&Event::Locks { mods: 0 }));
        assert_eq!(s.news(shell), []);

        s.tap(0xe3, usage::M);
        assert_eq!(s.active(), Some(a));
        assert_eq!(s.desk.windows[0].extent(), Rect::default());
        assert_eq!(s.news(shell), [window(nb, state::MINIMISED), window(na, state::ACTIVE)]);
        // It draws: nobody sees it, and it is told when somebody does.
        s.show();
        s.desk.shown(s.n, 1, 1);
        s.events(b);
        s.ask(b, Request::Commit { surface: 1, buffer: 1, seq: 77, resize: 0 }).unwrap();
        assert!(!s.desk.wants_frame());
        let act = |window, action| Request::Act { window, action };
        s.ask(shell, act(nb, proto::Action::Activate)).unwrap();
        s.settle();
        s.desk.shown(s.n, 1, 1);
        assert_eq!(s.active(), Some(b));
        assert!(s.events(b).iter().any(|e| matches!(e, Event::Shown { seq: 77, .. })));

        // The button in the bar, and Alt-Tab, which only looks at a.
        let at = paint::button(s.at(a), Button::Minimise, Can { maximise: true, minimise: true });
        s.ask(shell, act(na, proto::Action::Activate)).unwrap();
        s.pull(1, (at.x + 9, at.y + 9), (at.x + 9, at.y + 9));
        s.settle();
        assert!(s.desk.windows[0].minimised && s.desk.windows[0].is(a, 1));
        s.news(shell);
        s.desk.key(9, 0xe2, true);
        for (n, away) in [(na, false), (nb, true)] {
            s.desk.key(9, usage::TAB, true);
            s.desk.key(9, usage::TAB, false);
            s.settle();
            assert!(s.events(shell).contains(&Event::Switch { window: n }));
            let a = s.desk.find((a, 1)).unwrap();
            assert_eq!(s.desk.windows[a].minimised, away);
        }
        s.desk.key(9, 0xe2, false);
        assert_eq!(s.events(shell), [Event::Switch { window: 0 }]);

        s.ask(shell, act(na, proto::Action::Close)).unwrap();
        s.ask(shell, act(999, proto::Action::Close)).unwrap();
        assert!(s.events(a).contains(&Event::Close { surface: 1 }));
        s.desk.disconnect(a, s.now);
        assert!(s.news(shell).contains(&Event::WindowGone { window: na }));
        s.settle();
    }

    #[test]
    fn the_menu_has_the_keyboard_until_a_click_elsewhere() {
        let mut s = Stand::new();
        let shell = s.shell();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        s.events(shell);
        s.desk.key(9, 0xe3, true);
        s.desk.key(9, 0xe3, false);
        let tap = Event::ShellKey { time: 9, key: KEY_PAGE | 0xe3, mods: 0 };
        assert_eq!(s.events(shell), [tap]);
        s.part(shell, 9, Role::Panel, Rect::new(0, H - 40, W, 40));
        for beside in [(630, 5), (W / 2, H - 5), (s.at(a).right() - 3, s.at(a).y + 5)] {
            s.part(shell, 2, Role::Menu, Rect::new(4, H - 344, 200, 300));
            assert_eq!(s.active(), Some(shell));
            s.part(shell, 3, Role::Note, Rect::new(W - 210, 10, 200, 80));
            assert_eq!(s.active(), Some(shell), "a note takes nothing");
            s.go(W - 100, 50);
            s.press(1, true);
            s.press(1, false);
            assert_eq!(s.active(), Some(shell));
            s.go(beside.0, beside.1);
            s.press(1, true);
            s.press(1, false);
            assert_eq!(s.active(), Some(a));
            let e = s.events(shell);
            assert!(e.iter().any(|e| matches!(e, Event::Focus { surface: 2, gained: false, .. })));
            // A note moves out of another's way, and all of it goes.
            s.ask(shell, Request::Place { surface: 3, role: Role::Note, x: 300, y: 100 }).unwrap();
            s.settle();
            for id in [2, 3] {
                s.ask(shell, Request::DestroySurface { surface: id }).unwrap();
                s.ask(shell, Request::DestroyBuffer { buffer: id }).unwrap();
            }
            s.settle();
        }
        // Keys with Super are for the shell if the server has no use for them.
        s.events(a);
        s.tap(0xe3, 0x28);
        let key = |e: &Event| matches!(e, Event::ShellKey { key: 0x7_0028, mods: mods::SUPER, .. });
        assert!(s.events(shell).iter().any(key));
        assert!(!s.events(a).iter().any(|e| matches!(e, Event::Key { key: 0x7_0028, .. })));
    }

    #[test]
    fn there_is_one_shell_and_it_hears_what_programs_tell() {
        let mut s = Stand::new();
        let shell = s.shell();
        let a = s.window(200, 150, FORMAT_XRGB8888);
        s.news(shell);
        let text = "Готово\nФайлы скопированы".as_bytes();
        for (at, piece) in pieces(text) {
            s.ask(a, Request::Tell { at, len: text.len() as u32, text: piece }).unwrap();
        }
        let mut heard = Vec::new();
        for e in s.events(shell) {
            if let Event::Told { pid: PID, at, len, text } = e {
                gather(&mut heard, at as usize, len as usize, &text).unwrap();
            }
        }
        assert_eq!(heard, text);
        assert_eq!(s.ask(a, Request::Shell), Err(Fault::Shell));
        assert_eq!(s.ask(a, Request::Quit), Err(Fault::Shell));
        assert!(!s.desk.quits());
        s.ask(shell, Request::NextLayout).unwrap();
        assert!(s.news(shell).contains(&Event::Locks { mods: mods::SECOND_LAYOUT }));
        // One that does not answer is made way for.
        s.now += ASK;
        s.go(30, H - 10);
        s.press(1, true);
        s.show_at(s.now + PATIENCE);
        assert_eq!(s.desk.take_doomed(), Some(shell));
        s.desk.disconnect(shell, s.now);
        s.press(1, false);
        let shell = s.shell();
        s.ask(shell, Request::Quit).unwrap();
        assert!(s.desk.quits());
    }

    /// Anything, in any order, by a dice: no panic, and every frame is what
    /// it would be if all of it were drawn.
    #[test]
    fn whatever_happens() {
        let mut seed = 11u32;
        let mut dice = move |n: u32| {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12_345);
            (seed >> 16) % n
        };
        let mut s = Stand::new();
        let mut clients = Vec::new();
        let mut id = 100;
        let mut shell = None;
        for _ in 0..if cfg!(debug_assertions) { 900 } else { 9000 } {
            match dice(18) {
                14 => match shell {
                    None => shell = Some(s.shell()),
                    Some(c) if dice(4) == 0 => {
                        s.desk.disconnect(c, s.now);
                        shell = None;
                    }
                    Some(c) => {
                        let id = 2 + dice(3);
                        let role = [Role::Menu, Role::Note][id as usize % 2];
                        let r = Rect::new(dice(500) as i32, dice(300) as i32 - 20, 170, 90);
                        if s.desk.find((c, id)).is_none() {
                            s.part(c, id, role, r);
                        } else if dice(2) == 0 {
                            s.ask(c, Request::Place { surface: id, role, x: r.x, y: r.y }).unwrap();
                        } else {
                            s.ask(c, Request::DestroySurface { surface: id }).unwrap();
                            s.ask(c, Request::DestroyBuffer { buffer: id }).unwrap();
                        }
                    }
                },
                17 => {
                    if let Some(c) = shell.filter(|_| dice(4) == 0) {
                        let percent = Scale::ALL[dice(4) as usize].percent();
                        s.ask(c, Request::SetScale { percent }).unwrap();
                    }
                }
                15 if shell.is_some() => {
                    let c = shell.unwrap();
                    use proto::Action::*;
                    let action = [Activate, Minimise, Minimise, Maximise][dice(4) as usize];
                    let window = s.desk.number.saturating_sub(dice(12));
                    s.ask(c, Request::Act { window, action }).unwrap();
                    s.news(c);
                }
                0 if clients.len() < 5 => {
                    let format = if dice(3) == 0 { FORMAT_ARGB8888 } else { FORMAT_XRGB8888 };
                    let c = s.connect(PID);
                    s.ask(c, Request::Hello { magic: proto::MAGIC, major: 1, minor: [0, 1, 5, 5][dice(4) as usize] }).unwrap();
                    let (w, h) = (dice(700) + 1, dice(400) + 1);
                    s.ask(c, Request::CreateSurface { surface: 1, width: w, height: h }).unwrap();
                    s.buffer(c, 1, w, h, format);
                    s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 1, resize: 0 }).unwrap();
                    clients.push(c);
                }
                1 if clients.len() > 2 => {
                    let c = clients.swap_remove(dice(clients.len() as u32) as usize);
                    s.desk.disconnect(c, s.now);
                }
                2 | 3 if !clients.is_empty() => {
                    let c = clients[dice(clients.len() as u32) as usize];
                    for e in s.events(c) {
                        if let Event::Resize { width, height, serial, .. } = e {
                            id += 1;
                            // Now and then it does not get it quite right.
                            let w = width.saturating_sub(dice(3) / 2 * 5).max(1);
                            s.buffer(c, id, w, height, FORMAT_XRGB8888);
                            let r = Request::Commit { surface: 1, buffer: id, seq: 1, resize: serial };
                            s.ask(c, r).unwrap();
                            for old in 0..id {
                                let _ = s.ask(c, Request::DestroyBuffer { buffer: old });
                                s.events(c);
                            }
                        }
                    }
                }
                4 => {
                    let key = [0xe2, 0xe3, usage::TAB, usage::LEFT, usage::RIGHT, usage::UP, usage::DOWN]
                        [dice(7) as usize];
                    s.desk.key(s.now, key, dice(2) == 0);
                }
                5 | 6 => {
                    let action = Action::Button { button: 1 + dice(5) / 4, pressed: dice(2) == 0 };
                    s.desk.pointer_action(s.now, action);
                }
                _ => s.go(dice(W as u32) as i32, dice(H as u32) as i32),
            }
            s.show_at(s.now + dice(30_000) as u64);
            while s.desk.take_doomed().is_some() {}
        }
    }

    #[test]
    fn the_screen_rests_and_the_first_press_only_wakes_it() {
        let mut s = Stand::new();
        let shell = s.shell();
        let c = s.window(200, 100, FORMAT_XRGB8888);
        s.settle();
        s.events(c);
        // Nobody has asked for it yet.
        assert_eq!(s.desk.deadline(), None);
        s.ask(shell, Request::SetRest { seconds: 60 }).unwrap();
        s.desk.pointer_action(s.now + 10_000_000, Action::Motion { dx: 1, dy: 0 });
        let begins = s.now + 70_000_000;
        assert!((begins..begins + 20_000).contains(&s.desk.deadline().unwrap()));
        s.show();
        let bright = s.frame.clone();
        let draw = |s: &mut Stand, now| {
            s.now = now;
            s.desk.tick(now);
            let mut canvas = Canvas::new(&mut s.frame, W, H, W as usize).unwrap();
            s.n += 1;
            s.desk.compose(&mut canvas, s.n)
        };
        draw(&mut s, begins - 1);
        assert!(!s.desk.moves());
        // Darker and darker; a hand on the mouse stops it, and nothing is lost.
        draw(&mut s, begins + 700_000);
        assert!(s.desk.moves() && s.frame.iter().zip(&bright).all(|(a, b)| (a >> 8 & 255) <= (b >> 8 & 255)));
        s.desk.pointer_action(s.now, Action::Motion { dx: 0, dy: 0 });
        s.show();
        let begins = s.now + 60_000_000;
        draw(&mut s, begins + 700_000);
        draw(&mut s, begins + 2_000_000);
        assert!(s.frame.iter().all(|p| p & 0xffffff == 0));
        assert!(!s.desk.moves() && s.desk.deadline().is_none());
        // Whatever a program draws, there is no frame.
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 9, resize: 0 }).unwrap();
        assert!(!s.desk.wants_frame());
        s.events(c);
        s.desk.key(s.now, usage::DOWN, true);
        s.desk.key(s.now, usage::DOWN, true);
        s.desk.key(s.now, usage::DOWN, false);
        assert!(s.events(c).iter().all(|e| !matches!(e, Event::Key { .. })));
        assert!(s.desk.wants_frame());
        s.show();
        s.desk.key(s.now, usage::DOWN, true);
        assert!(s.events(c).iter().any(|e| matches!(e, Event::Key { .. })));
        // A click ends it too and does nothing else.
        s.ask(shell, Request::SetRest { seconds: 1 }).unwrap();
        draw(&mut s, begins + 9_000_000);
        assert!(!s.desk.wants_frame());
        s.press(1, true);
        s.press(1, false);
        assert!(s.events(c).iter().all(|e| !matches!(e, Event::Button { .. })) && !s.desk.rest.sleeps());
        s.show();
        assert_eq!(s.ask(shell, Request::SetRest { seconds: 1 << 30 }), Err(Fault::Request));
        // Dark or not, after a sleep the picture is there, and stays.
        let opened = s.now + 3_600_000_000;
        s.desk.tick(opened - 1);
        assert!(s.desk.is_dark());
        s.desk.wake(opened);
        assert!(draw(&mut s, opened + 900_000).rects().len() > 0 && !s.desk.is_dark());
        assert!(s.frame.iter().any(|p| p & 0xffffff != 0));
    }

    #[test]
    fn everything_follows_the_scale() {
        let set = |s: &mut Stand, c, percent| {
            s.ask(c, Request::SetScale { percent }).unwrap();
            s.settle();
        };
        let told = |s: &mut Stand, c| {
            let of = |e: &Event| match *e {
                Event::Scale { percent } => Some(vec![percent as i32]),
                Event::Resize { width, height, .. } => Some(vec![width as i32, height as i32]),
                _ => None,
            };
            s.events(c).iter().filter_map(of).collect::<Vec<_>>()
        };
        let mut s = Stand::new();
        let (a, b) = (s.window(200, 150, FORMAT_XRGB8888), s.window(301, 201, FORMAT_XRGB8888));
        let old = s.connect(PID);
        s.ask(old, Request::Hello { magic: proto::MAGIC, major: 1, minor: 4 }).unwrap();
        s.ask(old, Request::CreateSurface { surface: 1, width: 180, height: 90 }).unwrap();
        s.buffer(old, 1, 180, 90, FORMAT_XRGB8888);
        s.ask(old, Request::Commit { surface: 1, buffer: 1, seq: 1, resize: 0 }).unwrap();
        let shell = s.shell();
        // Of a fixed size, and as large as the screen.
        let fixed = Request::Limits { surface: 1, min_width: 200, min_height: 150, max_width: 200, max_height: 150 };
        s.ask(a, fixed).unwrap();
        let i = s.desk.find((b, 1)).unwrap();
        let (first, free) = (s.at(a), s.at(b));
        s.desk.set_fill(i, Fill::Screen, s.now);
        s.obey(b, 2);
        s.settle();
        [a, b, old].into_iter().for_each(|c| drop(s.events(c)));

        assert_eq!(s.desk.new_scale(), None);
        set(&mut s, shell, 150);
        assert_eq!(s.desk.new_scale(), Some(Scale::Larger));
        // Not the same news twice.
        set(&mut s, shell, 150);
        assert_eq!(s.desk.new_scale(), None);
        assert_eq!(told(&mut s, a), [vec![150], vec![300, 225]]);
        assert_eq!(told(&mut s, old), Vec::<Vec<i32>>::new());
        assert_eq!((s.at(old).w, s.at(old).h), (180, 90));
        // The panel is still the old one, the bar is not.
        assert_eq!(told(&mut s, b), [vec![150], vec![W, H - 40 - 51]]);
        assert_eq!(s.at(b), Rect::new(0, 51, W, H - 40 - 51));
        let to = s.at(a);
        assert!((to.x + to.w / 2 - first.x - first.w / 2).abs() <= 1, "{first:?} {to:?}");
        // The new panel: the old goes when it is there.
        s.part(shell, 2, Role::Panel, Rect::new(0, H - 60, W, 60));
        assert_eq!(s.at(b).bottom(), H - 60);
        s.ask(shell, Request::DestroySurface { surface: 1 }).unwrap();
        s.settle();
        assert_eq!(s.at(b).bottom(), H - 60);

        // Too large for the screen: as much as there is.  And back.
        set(&mut s, shell, 200);
        let r = s.at(a);
        assert_eq!((r.w, r.h), (400, 300));
        s.desk.set_fill(s.desk.find((b, 1)).unwrap(), Fill::None, s.now);
        s.settle();
        let r = s.at(b);
        assert!(r.h < 402 && r.y >= 68 && r.bottom() < H - 60 && r.right() < W && r.x > 0, "{r:?}");
        set(&mut s, shell, 125);
        set(&mut s, shell, 100);
        assert_eq!((s.at(a), s.at(b)), (first, free));
        // What the user has done meanwhile counts.
        set(&mut s, shell, 200);
        let i = s.desk.find((a, 1)).unwrap();
        let r = Rect::new(120, 90, 400, 300);
        s.desk.move_to(i, r);
        set(&mut s, shell, 100);
        assert_eq!(s.at(a), Rect::new(220, 165, 200, 150));

        assert_eq!(s.ask(a, Request::SetScale { percent: 150 }), Err(Fault::Shell));
        assert_eq!(s.ask(shell, Request::SetScale { percent: 130 }), Err(Fault::Request));
    }

    #[test]
    fn faults() {
        let mut s = Stand::new();
        let c = s.connect(PID);
        let surface = Request::CreateSurface { surface: 1, width: 10, height: 10 };
        assert_eq!(s.ask(c, surface), Err(Fault::Version));
        assert_eq!(s.events(c), [Event::Error { fault: 1, object: 0 }]);
        let hello = Request::Hello { magic: proto::MAGIC, major: 1, minor: 0 };
        assert_eq!(s.ask(c, Request::Hello { magic: 1, major: 1, minor: 0 }), Err(Fault::Version));
        assert_eq!(s.ask(c, Request::Hello { magic: proto::MAGIC, major: 2, minor: 0 }), Err(Fault::Version));
        assert_eq!(s.ask(c, hello), Ok(()));
        assert_eq!(s.ask(c, hello), Err(Fault::Version));
        assert_eq!(s.ask(c, surface), Ok(()));
        assert_eq!(s.ask(c, surface), Err(Fault::Object));
        assert_eq!(s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 0, resize: 0 }), Err(Fault::Object));
        assert_eq!(s.ask(c, Request::DestroyBuffer { buffer: 1 }), Err(Fault::Object));
        let buffer = |width, height, stride, format| Request::CreateBuffer {
            buffer: 1,
            width,
            height,
            stride,
            format,
        };
        for (w, h, stride, format) in [
            (0, 1, 4, FORMAT_XRGB8888),
            (10, 10, 39, FORMAT_XRGB8888),
            (10, 10, 36, FORMAT_XRGB8888),
            (u32::MAX, 1, 4, FORMAT_XRGB8888),
            (10, 10, 40, 0),
            (10, 10, u32::MAX - 3, FORMAT_XRGB8888),
        ] {
            assert_eq!(s.ask(c, buffer(w, h, stride, format)), Err(Fault::Buffer));
        }
        assert_eq!(s.ask(c, buffer(10, 10, 40, FORMAT_XRGB8888)), Ok(()));
        assert_eq!(s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 0, resize: 0 }), Ok(()));
        assert_eq!(s.ask(c, Request::DestroyBuffer { buffer: 1 }), Err(Fault::Object), "in use");
        assert_eq!(s.desk.request(c, None, 0, |_, _| None), Err(Fault::Request));
        let lost = s.desk.request(c, Some(buffer(1, 1, 4, 0)), 0, |_, _| None);
        assert_eq!(lost, Err(Fault::Object));
        s.show();
        s.desk.disconnect(c, 0);
        assert_eq!(s.connect(PID), c, "the place is used again");
        s.show();
    }

    const OTHER: Peer = Peer { pid: PID + 1, uid: 100 };

    impl Stand {
        fn guest(&mut self, peer: Peer) -> ClientId {
            let c = self.desk.connect(peer).unwrap();
            self.ask(c, Request::Hello { magic: proto::MAGIC, major: 1, minor: 3 }).unwrap();
            self.events(c);
            c
        }

        fn still_works(&mut self, good: ClientId) {
            assert!(!self.desk.quits());
            assert!(!self.events(good).iter().any(|e| matches!(e, Event::Close { .. } | Event::Error { .. })));
            self.ask(good, Request::Commit { surface: 1, buffer: 1, seq: 87, resize: 0 }).unwrap();
            self.show();
            self.desk.shown(self.n, self.now, 16_667);
            assert!(self.events(good).iter().any(|e| matches!(e, Event::Shown { seq: 87, .. })));
        }

        fn refuse(&mut self, c: ClientId, request: Request, fault: Fault, good: ClientId) {
            assert_eq!(self.ask(c, request), Err(fault));
            assert!(matches!(self.events(c).last(), Some(Event::Error { fault: f, .. }) if *f == fault as u32));
            self.desk.disconnect(c, self.now);
            self.still_works(good);
        }
    }

    #[test]
    fn only_the_keepers_child_can_be_shell_even_after_a_crash() {
        let mut s = Stand::new();
        let good = s.window(220, 140, FORMAT_XRGB8888);
        let first = s.guest(OTHER);
        s.refuse(first, Request::Shell, Fault::Shell, good);
        let child = Peer { pid: PID + 7, uid: OTHER.uid };
        let stale = s.guest(child);
        s.desk.expect_shell(Some(child));
        s.refuse(stale, Request::Shell, Fault::Shell, good);
        for peer in [OTHER, Peer { uid: 0, ..child }, Peer { uid: 101, ..child }] {
            let c = s.guest(peer);
            s.refuse(c, Request::Shell, Fault::Shell, good);
        }
        let shell = s.guest(child);
        s.ask(shell, Request::Shell).unwrap();
        assert!(s.news(shell).iter().any(|e| matches!(e, Event::Window { .. })));
        s.desk.disconnect(shell, s.now);
        let next = Peer { pid: child.pid + 1, ..child };
        s.desk.expect_shell(Some(next));
        let old = s.guest(child);
        s.refuse(old, Request::Shell, Fault::Shell, good);
        let shell = s.guest(next);
        s.ask(shell, Request::Shell).unwrap();
        assert!(s.news(shell).iter().any(|e| matches!(e, Event::Window { .. })));
        s.still_works(good);
    }

    #[test]
    fn a_window_number_grants_neither_control_nor_global_input() {
        let mut s = Stand::new();
        let good = s.window(220, 140, FORMAT_XRGB8888);
        let window = s.desk.windows[0].number;
        let shell = s.shell();
        let before = s.at(good);
        for r in [
            Request::Act { window, action: proto::Action::Close },
            Request::Act { window, action: proto::Action::Minimise },
            Request::Act { window, action: proto::Action::Activate },
            Request::Place { surface: 1, role: Role::Menu, x: 0, y: 0 },
            Request::Place { surface: 2, role: Role::Panel, x: 0, y: 0 },
            Request::NextLayout,
            Request::SetScale { percent: 150 },
            Request::SetRest { seconds: 1 },
            Request::Quit,
        ] {
            let c = s.guest(OTHER);
            s.ask(c, Request::CreateSurface { surface: 2, width: 200, height: 100 }).unwrap();
            s.refuse(c, r, Fault::Shell, good);
            assert_eq!((s.at(good), s.active()), (before, Some(good)));
        }
        let listener = s.guest(OTHER);
        s.tap(usage::LEFT_GUI, 0x28);
        assert!(s.news(listener).is_empty());
        assert!(s.news(shell).iter().any(|e| matches!(e, Event::ShellKey { .. })));
        s.refuse(listener, Request::Shell, Fault::Shell, good);
    }

    #[test]
    fn objects_are_private_even_on_another_connection_of_the_same_process() {
        let mut s = Stand::new();
        let good = s.window(200, 100, FORMAT_XRGB8888);
        let original = s.desk.windows[0].buffer.clone().unwrap();
        for peer in [OTHER, Peer { pid: PID, ..OTHER }] {
            for request in [
                Request::DestroySurface { surface: 1 },
                Request::DestroyBuffer { buffer: 1 },
                Request::Damage { surface: 1, x: 0, y: 0, width: 20, height: 10 },
                Request::Title { surface: 1, at: 0, len: 1, text: [65; 16] },
                Request::Commit { surface: 1, buffer: 2, seq: 2, resize: 0 },
                Request::Commit { surface: 2, buffer: 1, seq: 3, resize: 0 },
                Request::DestroySurface { surface: u32::MAX },
            ] {
                let c = s.guest(peer);
                s.ask(c, Request::CreateSurface { surface: 2, width: 180, height: 90 }).unwrap();
                s.buffer(c, 2, 180, 90, FORMAT_XRGB8888);
                s.refuse(c, request, Fault::Object, good);
                assert!(Rc::ptr_eq(&original, s.desk.windows[0].buffer.as_ref().unwrap()));
            }
        }
        let c = s.guest(OTHER);
        s.ask(c, Request::CreateSurface { surface: 1, width: 180, height: 90 }).unwrap();
        s.buffer(c, 1, 180, 90, FORMAT_XRGB8888);
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 4, resize: 0 }).unwrap();
        let i = s.desk.find((c, 1)).unwrap();
        assert!(!Rc::ptr_eq(&original, s.desk.windows[i].buffer.as_ref().unwrap()));
        s.still_works(good);
    }

    #[test]
    fn a_grab_is_not_inherited_by_a_reused_connection_slot() {
        let mut s = Stand::new();
        let good = s.window(220, 140, FORMAT_XRGB8888);
        let c = s.guest(OTHER);
        s.ask(c, Request::CreateSurface { surface: 1, width: 220, height: 140 }).unwrap();
        s.buffer(c, 1, 220, 140, FORMAT_XRGB8888);
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 1, resize: 0 }).unwrap();
        let (a, b) = (s.at(good), s.at(c));
        s.go(b.x + 60, b.y + 40);
        s.press(1, true);
        s.events(good);
        s.go(a.x + 1, a.y + 1);
        s.desk.pointer_action(8, Action::Wheel(1));
        s.desk.key(8, 4, true);
        assert!(s.events(good).is_empty());
        let events = s.events(c);
        assert!(events.iter().any(|e| matches!(e, Event::Wheel { .. })));
        assert!(events.iter().any(|e| matches!(e, Event::Key { pressed: true, .. })));
        s.desk.disconnect(c, s.now);
        let listener = s.guest(OTHER);
        assert_eq!(listener, c);
        s.press(1, false);
        s.desk.key(9, 4, false);
        s.desk.key(9, 5, true);
        s.desk.pointer_action(9, Action::Wheel(1));
        assert!(s.events(listener).is_empty());
        let events = s.events(good);
        assert!(events.iter().any(|e| matches!(e, Event::Wheel { .. })));
        assert!(events.iter().any(|e| matches!(e, Event::Key { pressed: true, .. })));
        assert!(!events.iter().any(|e| matches!(e, Event::Key { pressed: false, .. })));
        s.still_works(good);
    }

    fn buffer_request(buffer: u32, width: u32, height: u32, stride: u32) -> Request {
        Request::CreateBuffer { buffer, width, height, stride, format: FORMAT_XRGB8888 }
    }

    #[test]
    fn limits_span_connections_and_are_reclaimed() {
        let mut s = Stand::new();
        let good = s.window(200, 100, FORMAT_XRGB8888);
        let c = s.guest(OTHER);
        let surface = |surface| Request::CreateSurface { surface, width: 200, height: 100 };
        for i in 1..=MAX_SURFACES {
            s.ask(c, surface(i as u32)).unwrap();
        }
        let other = s.guest(OTHER);
        s.refuse(other, surface(1), Fault::Limit, good);
        for i in 1..=MAX_BUFFERS {
            s.ask(c, buffer_request(i as u32, 1, 1, 4)).unwrap();
        }
        let other = s.guest(OTHER);
        s.refuse(other, buffer_request(1, 1, 1, 4), Fault::Limit, good);
        s.desk.disconnect(c, s.now);
        let connections: Vec<_> = (0..MAX_CONNECTIONS).map(|_| s.guest(OTHER)).collect();
        assert!(s.desk.connect(OTHER).is_none());
        s.still_works(good);
        s.desk.disconnect(connections[0], s.now);
        let again = s.guest(OTHER);
        s.ask(again, surface(1)).unwrap();
        s.buffer(again, 1, 200, 100, FORMAT_XRGB8888);
    }

    #[test]
    fn memory_includes_padding_pages_and_fading_windows() {
        let mut s = Stand::new();
        let good = s.window(200, 100, FORMAT_XRGB8888);
        let c = s.guest(OTHER);
        // A real zeroed mapping, never painted, with most of each row padding.
        let full = buffer_request(1, 1, (MAX_BYTES / 65536) as u32, 65536);
        s.desk.request(c, Some(full), 5, |len, _| Some(plain(0, len))).unwrap();
        let other = s.guest(OTHER);
        s.refuse(other, buffer_request(1, 1, 1, 4), Fault::Limit, good);
        s.ask(c, Request::DestroyBuffer { buffer: 1 }).unwrap();
        s.ask(c, Request::CreateSurface { surface: 1, width: 200, height: 100 }).unwrap();
        s.buffer(c, 1, 200, 100, FORMAT_XRGB8888);
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 1, resize: 0 }).unwrap();
        s.settle();
        s.desk.disconnect(c, s.now);
        let other = s.guest(OTHER);
        s.refuse(other, full, Fault::Limit, good);
        s.settle();
        let other = s.guest(OTHER);
        assert_eq!(s.desk.request(other, Some(full), 5, |_, _| None), Err(Fault::Buffer));
        s.still_works(good);
    }

    #[test]
    fn bad_sizes_names_and_title_fragments_fault_only_the_sender() {
        let mut s = Stand::new();
        let good = s.window(200, 100, FORMAT_XRGB8888);
        for (r, fault) in [
            (Request::CreateSurface { surface: 2, width: 0, height: 1 }, Fault::Request),
            (Request::CreateSurface { surface: 2, width: 1, height: u32::MAX }, Fault::Request),
            (Request::CreateSurface { surface: 0, width: 1, height: 1 }, Fault::Object),
            (buffer_request(0, 1, 1, 4), Fault::Object),
            (buffer_request(1, 1, u32::MAX, u32::MAX), Fault::Buffer),
            (Request::Damage { surface: 1, x: 0, y: 0, width: -1, height: 2 }, Fault::Request),
            (Request::Title { surface: 1, at: u32::MAX, len: 1, text: [0; 16] }, Fault::Request),
            (Request::Title { surface: 1, at: 0, len: 16, text: [255; 16] }, Fault::Request),
            (Request::Tell { at: 0, len: u32::MAX, text: [0; 16] }, Fault::Request),
        ] {
            let c = s.guest(OTHER);
            s.ask(c, Request::CreateSurface { surface: 1, width: 1, height: 1 }).unwrap();
            s.refuse(c, r, fault, good);
        }
    }

    impl Stand {
        fn copy(&mut self, c: ClientId, text: &[u8], now: u64) -> Result<(), Fault> {
            let m = plain(0, text.len());
            for (i, b) in text.iter().enumerate() {
                let w = &m.0[i / 4];
                w.set(w.get() | (*b as u32) << (i % 4 * 8));
            }
            let mut taken = false;
            let r = Request::Copy { surface: 1, len: text.len() as u32 };
            let r = self.desk.request(c, Some(r), now, |_, write| {
                assert!(!write);
                taken = true;
                Some(m)
            });
            assert!(taken || r.is_err(), "what came along is left for the next request");
            r
        }

        /// The text, or None: nothing was to be had.
        fn paste(&mut self, c: ClientId, size: u32, now: u64) -> Option<String> {
            self.events(c);
            let m = plain(0, size as usize);
            let r = Request::Paste { surface: 1, serial: 5, size };
            let given = m.clone();
            self.desk.request(c, Some(r), now, |_, write| write.then_some(given)).unwrap();
            let bytes: Vec<u8> = m.0.iter().flat_map(|w| w.get().to_le_bytes()).collect();
            match self.events(c)[..] {
                [Event::Pasted { serial: 5, len: 0, version: 0 }] => {
                    assert!(bytes.iter().all(|b| *b == 0), "told of nothing and given it");
                    None
                }
                [Event::Pasted { serial: 5, len, version }] if version != 0 => {
                    let (text, rest) = bytes.split_at(len as usize);
                    assert!(rest.iter().all(|b| *b == 0));
                    Some(String::from_utf8(text.to_vec()).unwrap())
                }
                ref e => panic!("{e:?}"),
            }
        }

        fn type_at(&mut self, key: u16, now: u64) {
            self.desk.key(now, key, true);
            self.desk.key(now, key, false);
        }
    }

    const V: u16 = 0x19;

    #[test]
    fn a_copy_is_pasted_elsewhere() {
        let mut s = Stand::new();
        let a = s.window(200, 100, FORMAT_XRGB8888);
        s.type_at(V, 1_000);
        s.events(a);
        s.copy(a, "жук".as_bytes(), 2_000).unwrap();
        assert_eq!(s.events(a), [Event::Clip { version: 1 }]);
        assert_eq!(s.desk.new_clip(), Some("жук".as_bytes()));
        assert_eq!(s.desk.new_clip(), None);
        s.desk.disconnect(a, 3_000);
        let b = s.window(200, 100, FORMAT_XRGB8888);
        assert!(s.events(b).contains(&Event::Clip { version: 1 }), "told with the focus");
        s.type_at(V, 4_000);
        assert_eq!(s.paste(b, 4, 5_000), None, "no room for it");
        s.type_at(V, 6_000);
        assert_eq!(s.paste(b, 100, 7_000).as_deref(), Some("жук"));
    }

    #[test]
    fn the_clipboard_answers_only_to_the_user() {
        let mut s = Stand::new();
        s.desk.expect_clip(b"secret".to_vec());
        let a = s.window(200, 100, FORMAT_XRGB8888);
        let b = s.window(200, 100, FORMAT_XRGB8888);
        assert_eq!(s.top(), b);
        // The keyboard alone is not enough, and Ctrl alone is no wish.
        assert_eq!(s.paste(b, 100, 1_000), None);
        s.type_at(usage::LEFT_CTRL, 1_000);
        assert_eq!(s.paste(b, 100, 1_000), None);
        // The press is for the one, not for the other.
        s.type_at(V, 2_000);
        assert_eq!(s.paste(a, 100, 2_000), None);
        s.copy(a, b"forged", 2_000).unwrap();
        // It is good once, and not for ever.
        assert_eq!(s.paste(b, 100, 2_000).as_deref(), Some("secret"));
        assert_eq!(s.paste(b, 100, 2_000), None);
        s.type_at(V, 3_000);
        assert_eq!(s.paste(b, 100, 3_000 + 3_000_000), None);
        // It does not come back with the keyboard.
        s.type_at(V, 7_000_000);
        s.now = 7_000_000;
        s.desk.choose((a, 1), s.now);
        s.desk.choose((b, 1), s.now);
        assert_eq!(s.paste(b, 100, 7_000_000), None);
        // Keys with Super are the server's, whoever has the keyboard.
        s.desk.key(8_000_000, usage::LEFT_GUI, true);
        s.type_at(usage::UP, 8_000_000);
        s.desk.key(8_000_000, usage::LEFT_GUI, false);
        assert_eq!(s.paste(b, 100, 8_000_000), None);
        // One copy for one press.
        s.type_at(V, 9_000_000);
        s.copy(b, b"one", 9_000_000).unwrap();
        s.copy(b, b"two", 9_000_000).unwrap();
        assert_eq!(s.paste(b, 100, 9_000_000).as_deref(), Some("one"));
    }

    #[test]
    fn a_click_is_a_wish_too() {
        let mut s = Stand::new();
        s.desk.expect_clip(b"text".to_vec());
        let a = s.window(200, 100, FORMAT_XRGB8888);
        let r = s.at(a);
        s.now = 1_000;
        // On the bar it is about the window.
        s.go(r.x + 50, r.y - 10);
        s.press(button::LEFT, true);
        s.press(button::LEFT, false);
        assert_eq!(s.paste(a, 100, s.now), None);
        s.go(r.x + 50, r.y + 50);
        s.press(button::LEFT, true);
        s.press(button::LEFT, false);
        assert_eq!(s.paste(a, 100, s.now).as_deref(), Some("text"));
    }

    #[test]
    fn bad_clips() {
        let mut s = Stand::new();
        let a = s.window(200, 100, FORMAT_XRGB8888);
        s.type_at(V, 1_000);
        s.copy(a, b"\xff\xfe", 1_000).unwrap();
        assert_eq!(s.desk.new_clip(), None, "it is no text");
        let max = proto::CLIP_MAX as u32;
        for r in [
            Request::Copy { surface: 1, len: 0 },
            Request::Copy { surface: 1, len: max + 1 },
            Request::Paste { surface: 1, serial: 1, size: 0 },
            Request::Paste { surface: 1, serial: 1, size: max + 1 },
        ] {
            assert_eq!(s.ask(a, r), Err(Fault::Buffer));
        }
        assert_eq!(s.ask(a, Request::Copy { surface: 2, len: 5 }), Err(Fault::Object));
        let r = Request::Paste { surface: 1, serial: 1, size: 9 };
        assert_eq!(s.desk.request(a, Some(r), 5, |_, _| None), Err(Fault::Buffer));
    }

    #[test]
    fn the_way_out() {
        let mut s = Stand::new();
        s.desk.key(0, 0xe0, true);
        assert_eq!(s.desk.key(0, usage::BACKSPACE, true), Command::None);
        s.desk.key(0, usage::BACKSPACE, false);
        s.desk.key(0, 0xe6, true);
        assert_eq!(s.desk.key(0, usage::BACKSPACE, true), Command::Quit);
    }
}
