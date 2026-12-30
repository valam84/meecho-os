//! What is on the screen and who hears of what: surfaces, their buffers, the
//! pointer and the focus.  Input and requests go in; damage, pixels and
//! events for the clients come out.

use crate::keys::{usage, KeySet, Keyboard};
use crate::picture::{self, Picture};
use crate::pointer::Action;
use crate::queue::Queue;
use meecho_display_proto::{
    self as proto, mods, Event, Fault, Request, FORMAT_ARGB8888, FORMAT_XRGB8888, NOTCH, SUBPIXEL,
};
use meecho_raster::{Canvas, Damage, Image, Rect};

/// The largest side of a buffer, and how many things a client may have.
const MAX_SIDE: u32 = 8192;
const MAX_BUFFERS: usize = 64;
const MAX_SURFACES: usize = 64;

/// The key page of a Key event.
const KEY_PAGE: u32 = 7 << 16;

/// The memory of a buffer.  Somebody else may write to it at any moment.
pub trait Memory {
    /// At least the length that was asked for, for as long as this lives.
    fn pixels(&self) -> *const u32;
}

struct Buffer<M> {
    id: u32,
    width: i32,
    height: i32,
    stride: usize,
    alpha: bool,
    memory: M,
}

impl<M: Memory> Buffer<M> {
    fn image(&self) -> Image {
        // SAFETY: create_buffer() has checked the size against the memory's
        // with the one who mapped it, and the image does not outlive a call.
        unsafe {
            Image::from_raw(self.memory.pixels(), self.width, self.height, self.stride, self.alpha)
        }
    }
}

/// A client's slot in `Desk::clients`.
pub type ClientId = usize;

struct Client<M> {
    greeted: bool,
    out: Queue,
    buffers: Vec<Buffer<M>>,
}

struct Surface {
    client: ClientId,
    id: u32,
    x: i32,
    y: i32,
    /// The buffer on the screen, an index into the client's; None until the
    /// first commit.
    buffer: Option<u32>,
    /// Its size.
    width: i32,
    height: i32,
    /// Told by Damage, not committed yet.
    pending: Damage,
    /// Committed; to be answered with Shown.
    commit: Option<Commit>,
}

#[derive(Clone, Copy)]
struct Commit {
    seq: u64,
    /// The frame it went out with, 0 until there is one.
    frame: u64,
}

impl Surface {
    fn place(&self) -> Rect {
        Rect::new(self.x, self.y, self.width, self.height)
    }

    fn is(&self, client: ClientId, id: u32) -> bool {
        self.client == client && self.id == id
    }
}

/// A surface, by its owner and its name: indices move, this does not.
type Name = (ClientId, u32);

pub struct Desk<M> {
    width: i32,
    height: i32,
    refresh: u32,
    background: Picture,
    cursor: Picture,
    hot: (i32, i32),
    clients: Vec<Option<Client<M>>>,
    /// Bottom to top.
    surfaces: Vec<Surface>,
    damage: Damage,
    /// Where the next surface goes.
    cascade: i32,

    x: i32,
    y: i32,
    cursor_shown: bool,
    buttons: u32,
    /// The surface that has the pointer: under it, or held by a button.
    pointer: Option<Name>,
    focus: Option<Name>,
    keyboard: Keyboard,
    /// The keys whose press the focus has seen: their release is its too.
    delivered: KeySet,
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
        let (cursor, hot) = picture::pointer(height);
        let mut damage = Damage::default();
        damage.add(Rect::new(0, 0, width, height));
        Desk {
            width,
            height,
            refresh,
            background: picture::background(width, height),
            cursor,
            hot,
            clients: Vec::new(),
            surfaces: Vec::new(),
            damage,
            cascade: 0,
            x: width / 2,
            y: height / 2,
            cursor_shown: true,
            buttons: 0,
            pointer: None,
            focus: None,
            keyboard: Keyboard::default(),
            delivered: KeySet::default(),
        }
    }

    pub fn width(&self) -> i32 {
        self.width
    }

    pub fn height(&self) -> i32 {
        self.height
    }

    // The clients.

    pub fn connect(&mut self) -> ClientId {
        let client = Client { greeted: false, out: Queue::default(), buffers: Vec::new() };
        match self.clients.iter().position(Option::is_none) {
            Some(free) => {
                self.clients[free] = Some(client);
                free
            }
            None => {
                self.clients.push(Some(client));
                self.clients.len() - 1
            }
        }
    }

    /// Everything the client had goes from the screen.
    pub fn disconnect(&mut self, client: ClientId, now: u64) {
        while let Some(i) = self.surfaces.iter().position(|s| s.client == client) {
            self.remove_surface(i, now);
        }
        if let Some(slot) = self.clients.get_mut(client) {
            *slot = None;
        }
    }

    pub fn queue(&mut self, client: ClientId) -> Option<&mut Queue> {
        self.clients.get_mut(client)?.as_mut().map(|c| &mut c.out)
    }

    fn tell(&mut self, client: ClientId, e: Event) {
        if let Some(q) = self.queue(client) {
            q.push(e);
        }
    }

    /// Do what a client asks.  `import` makes the memory of a new buffer, of
    /// so many bytes, from what came along with the request.  A fault is told
    /// to the client, and the caller hangs up.
    pub fn request(
        &mut self,
        client: ClientId,
        r: Option<Request>,
        now: u64,
        import: impl FnOnce(usize) -> Option<M>,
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
        import: impl FnOnce(usize) -> Option<M>,
    ) -> Result<(), (Fault, u32)> {
        let Some(c) = self.clients.get_mut(client).and_then(Option::as_mut) else { return Ok(()) };
        let r = r.ok_or((Fault::Request, 0))?;
        if let Request::Hello { magic, major, .. } = r {
            if c.greeted || magic != proto::MAGIC || major != proto::MAJOR {
                return Err((Fault::Version, 0));
            }
            c.greeted = true;
            c.out.push(Event::Welcome {
                major: proto::MAJOR,
                minor: proto::MINOR,
                width: self.width as u32,
                height: self.height as u32,
                refresh: self.refresh,
            });
            return Ok(());
        }
        if !c.greeted {
            return Err((Fault::Version, 0));
        }
        let surface = |id: u32| {
            self.surfaces.iter().position(|s| s.is(client, id)).ok_or((Fault::Object, id))
        };

        match r {
            Request::Hello { .. } => {}
            Request::CreateSurface { surface: id, width, height } => {
                if surface(id).is_ok() {
                    return Err((Fault::Object, id));
                }
                if self.surfaces.iter().filter(|s| s.client == client).count() >= MAX_SURFACES {
                    return Err((Fault::Limit, id));
                }
                self.create_surface(client, id, width, height);
            }
            Request::DestroySurface { surface: id } => {
                let i = surface(id)?;
                self.remove_surface(i, now);
            }
            Request::CreateBuffer { buffer: id, width, height, stride, format } => {
                if c.buffers.iter().any(|b| b.id == id) {
                    return Err((Fault::Object, id));
                }
                if c.buffers.len() >= MAX_BUFFERS {
                    return Err((Fault::Limit, id));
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
                let memory = import(stride as usize * height as usize).ok_or((Fault::Buffer, id))?;
                c.buffers.push(Buffer {
                    id,
                    width: width as i32,
                    height: height as i32,
                    stride: stride as usize / 4,
                    alpha: format == FORMAT_ARGB8888,
                    memory,
                });
            }
            Request::DestroyBuffer { buffer: id } => {
                // One that is on the screen cannot be missed there.
                let shown = |s: &Surface| s.client == client && s.buffer == Some(id);
                let i = c.buffers.iter().position(|b| b.id == id).ok_or((Fault::Object, id))?;
                if self.surfaces.iter().any(shown) {
                    return Err((Fault::Object, id));
                }
                c.buffers.swap_remove(i);
            }
            Request::Damage { surface: id, x, y, width, height } => {
                let i = surface(id)?;
                self.surfaces[i].pending.add(
                    Rect::new(x, y, width, height)
                        .intersect(&Rect::new(0, 0, MAX_SIDE as i32, MAX_SIDE as i32)),
                );
            }
            Request::Commit { surface: id, buffer, seq } => {
                let i = surface(id)?;
                let b = c.buffers.iter().find(|b| b.id == buffer).ok_or((Fault::Object, buffer))?;
                let (width, height) = (b.width, b.height);
                self.commit(i, buffer, width, height, seq, now);
            }
        }
        Ok(())
    }

    fn create_surface(&mut self, client: ClientId, id: u32, width: u32, height: u32) {
        let (w, h) = (width.min(MAX_SIDE) as i32, height.min(MAX_SIDE) as i32);
        // Around the middle, each a step further, so that all can be reached.
        let step = self.cascade % 8 * 48 - 96;
        self.cascade += 1;
        let within = |pos: i32, size: i32, screen: i32| pos.min(screen - size).max(0);
        self.surfaces.push(Surface {
            client,
            id,
            x: within((self.width - w) / 2 + step, w, self.width),
            y: within((self.height - h) / 2 + step, h, self.height),
            buffer: None,
            width: 0,
            height: 0,
            pending: Damage::default(),
            commit: None,
        });
    }

    fn remove_surface(&mut self, i: usize, now: u64) {
        let s = self.surfaces.remove(i);
        self.damage_screen(s.place());
        let name = Some((s.client, s.id));
        if self.focus == name {
            self.focus = None;
            self.delivered = KeySet::default();
        }
        if self.pointer == name {
            self.pointer = None;
        }
        if let Some(buffer) = s.buffer {
            self.tell(s.client, Event::Released { buffer });
        }
        self.look_under_pointer(now);
    }

    fn commit(&mut self, i: usize, buffer: u32, width: i32, height: i32, seq: u64, now: u64) {
        let s = &mut self.surfaces[i];
        let before = s.place();
        let old = s.buffer.replace(buffer);
        let same_size = old.is_some() && (s.width, s.height) == (width, height);
        (s.width, s.height) = (width, height);
        s.commit = Some(Commit { seq, frame: 0 });
        let (client, place, pending) = (s.client, s.place(), std::mem::take(&mut s.pending));

        if same_size && !pending.is_empty() {
            for r in pending.rects() {
                self.damage_screen(r.moved(place.x, place.y).intersect(&place));
            }
        } else {
            self.damage_screen(before);
            self.damage_screen(place);
        }
        // Frames are put together between two requests, never during one: the
        // old buffer is not being read.
        if let Some(old) = old.filter(|o| *o != buffer) {
            self.tell(client, Event::Released { buffer: old });
        }
        if !same_size {
            self.look_under_pointer(now);
        }
    }

    // Input.

    pub fn pointer_action(&mut self, time: u64, action: Action) {
        match action {
            Action::Motion { dx, dy } => self.motion(time, dx, dy),
            Action::Wheel(notches) => {
                if let Some((client, surface)) = self.pointer {
                    let dy = notches.saturating_mul(NOTCH);
                    self.tell(client, Event::Wheel { surface, time, dx: 0, dy });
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
        self.look_under_pointer(time);
        // The way the hand went, also where the screen's edge stops the arrow.
        let (dx, dy) = (dx.saturating_mul(SUBPIXEL), dy.saturating_mul(SUBPIXEL));
        self.tell_position(time, dx, dy);
    }

    fn tell_position(&mut self, time: u64, dx: i32, dy: i32) {
        if let Some((client, surface)) = self.pointer {
            let (x, y) = self.pointer_on(client, surface);
            self.tell(client, Event::PointerMove { surface, time, x, y, dx, dy });
        }
    }

    /// Where the pointer is on a surface, in parts of a pixel.
    fn pointer_on(&self, client: ClientId, surface: u32) -> (i32, i32) {
        let s = self.surfaces.iter().find(|s| s.is(client, surface));
        s.map_or((0, 0), |s| ((self.x - s.x) * SUBPIXEL, (self.y - s.y) * SUBPIXEL))
    }

    fn button(&mut self, time: u64, button: u32, pressed: bool) {
        let bit = 1u32.checked_shl(button - 1).unwrap_or(0);
        if (self.buttons & bit != 0) == pressed {
            return;
        }
        self.buttons ^= bit;
        if let Some((client, surface)) = self.pointer {
            let (x, y) = self.pointer_on(client, surface);
            self.tell(client, Event::Button { surface, time, button, pressed, x, y });
            if pressed {
                self.raise(client, surface);
            }
        }
        if self.buttons == 0 {
            self.look_under_pointer(time);
        }
    }

    fn raise(&mut self, client: ClientId, id: u32) {
        let Some(i) = self.surfaces.iter().position(|s| s.is(client, id)) else { return };
        if i + 1 < self.surfaces.len() {
            let s = self.surfaces.remove(i);
            self.damage_screen(s.place());
            self.surfaces.push(s);
        }
    }

    /// The pointer, a surface or the order of them has moved: who has the
    /// pointer now?  Nobody new while a button is held.
    fn look_under_pointer(&mut self, time: u64) {
        if self.buttons != 0 && self.pointer.is_some() {
            return;
        }
        let under = self.surfaces.iter().rev().find(|s| s.place().has(self.x, self.y));
        let under = under.map(|s| (s.client, s.id));
        // A press on the background, dragged over a surface, is not for it.
        if under == self.pointer || self.buttons != 0 {
            return;
        }
        if let Some((client, surface)) = self.pointer {
            self.tell(client, Event::PointerLeave { surface, time });
        }
        self.pointer = under;
        if under.is_some() {
            self.set_focus(under, time);
            self.tell_position(time, 0, 0);
        }
    }

    fn set_focus(&mut self, to: Option<Name>, time: u64) {
        if self.focus == to {
            return;
        }
        let mods = self.keyboard.mods();
        if let Some((client, surface)) = self.focus {
            self.tell(client, Event::Focus { surface, time, gained: false, mods });
        }
        self.focus = to;
        self.delivered = KeySet::default();
        if let Some((client, surface)) = to {
            self.tell(client, Event::Focus { surface, time, gained: true, mods });
        }
    }

    pub fn key(&mut self, time: u64, key: u16, pressed: bool) -> Command {
        if !self.keyboard.change(key, pressed) {
            return Command::None;
        }
        let mods = self.keyboard.mods();
        const WAY_OUT: u32 = mods::CTRL | mods::ALT;
        if pressed && key == usage::BACKSPACE && mods & WAY_OUT == WAY_OUT {
            return Command::Quit;
        }
        if let Some((client, surface)) = self.focus {
            let mine = if pressed { self.delivered.insert(key) } else { self.delivered.remove(key) };
            if mine {
                let key = KEY_PAGE | key as u32;
                self.tell(client, Event::Key { surface, time, key, pressed, mods });
            }
        }
        Command::None
    }

    /// The modifiers that hold, the locks among them.
    pub fn mods(&self) -> u32 {
        self.keyboard.mods()
    }

    // The picture.

    fn damage_screen(&mut self, r: Rect) {
        self.damage.add(r.intersect(&Rect::new(0, 0, self.width, self.height)));
    }

    fn cursor_place(&self) -> Rect {
        self.cursor.image().bounds().moved(self.x - self.hot.0, self.y - self.hot.1)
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
        !self.damage.is_empty()
            || self.surfaces.iter().any(|s| s.commit.is_some_and(|c| c.frame == 0))
    }

    /// Draw what has changed into the frame that is on the screen, and say
    /// where that was.  `frame` is the number `shown` will be called with.
    pub fn compose(&mut self, canvas: &mut Canvas, frame: u64) -> Damage {
        let damage = std::mem::take(&mut self.damage);
        for r in damage.rects() {
            self.compose_rect(canvas, *r);
        }
        for c in self.surfaces.iter_mut().filter_map(|s| s.commit.as_mut()) {
            if c.frame == 0 {
                c.frame = frame;
            }
        }
        damage
    }

    fn compose_rect(&self, canvas: &mut Canvas, r: Rect) {
        let images = || {
            self.surfaces.iter().filter_map(|s| {
                let c = self.clients.get(s.client)?.as_ref()?;
                let b = c.buffers.iter().find(|b| Some(b.id) == s.buffer)?;
                Some((s, b.image()))
            })
        };
        // What lies under a surface that hides all of it is not drawn.
        let covers = |(s, i): (&Surface, Image)| i.is_opaque() && s.place().contains(&r);
        let bottom = images().enumerate().filter(|(_, si)| covers(*si)).last().map(|(n, _)| n);
        if bottom.is_none() {
            canvas.draw(&self.background.image(), 0, 0, r);
        }
        for (s, image) in images().skip(bottom.unwrap_or(0)) {
            canvas.draw(&image, s.x, s.y, r);
        }
        if self.cursor_shown {
            let at = self.cursor_place();
            canvas.draw(&self.cursor.image(), at.x, at.y, r);
        }
    }

    /// Frame `frame` has reached the screen, at `time`.
    pub fn shown(&mut self, frame: u64, time: u64, period: u32) {
        for i in 0..self.surfaces.len() {
            let s = &mut self.surfaces[i];
            let Some(c) = s.commit.filter(|c| c.frame != 0 && c.frame <= frame) else { continue };
            s.commit = None;
            let (client, surface) = (s.client, s.id);
            self.tell(client, Event::Shown { surface, seq: c.seq, time, period });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Plain(Vec<u32>);
    impl Memory for Plain {
        fn pixels(&self) -> *const u32 {
            self.0.as_ptr()
        }
    }

    const W: i32 = 640;
    const H: i32 = 480;

    struct Stand {
        desk: Desk<Plain>,
        frame: Vec<u32>,
        n: u64,
    }

    impl Stand {
        fn new() -> Stand {
            let mut s = Stand {
                desk: Desk::new(W, H, 0),
                frame: vec![0; (W * H) as usize],
                n: 0,
            };
            s.show();
            s
        }

        fn ask(&mut self, c: ClientId, r: Request) -> Result<(), Fault> {
            self.desk.request(c, Some(r), 5, |len| Some(Plain(vec![0xff00_0000 | len as u32; len / 4])))
        }

        /// A greeted client with a surface 1 of one colour, and its buffer 1.
        fn window(&mut self, w: u32, h: u32, format: u32) -> ClientId {
            let c = self.desk.connect();
            self.ask(c, Request::Hello { magic: proto::MAGIC, major: 1, minor: 9 }).unwrap();
            self.ask(c, Request::CreateSurface { surface: 1, width: w, height: h }).unwrap();
            self.buffer(c, 1, w, h, format);
            self.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 10 }).unwrap();
            c
        }

        fn buffer(&mut self, c: ClientId, buffer: u32, w: u32, h: u32, format: u32) {
            let stride = w * 4;
            self.ask(c, Request::CreateBuffer { buffer, width: w, height: h, stride, format }).unwrap();
        }

        /// Compose, and check that drawing only the damage has given what
        /// drawing everything gives.
        fn show(&mut self) -> Damage {
            self.n += 1;
            let mut canvas = Canvas::new(&mut self.frame, W, H, W as usize).unwrap();
            let d = self.desk.compose(&mut canvas, self.n);
            let mut whole = vec![0; (W * H) as usize];
            let mut canvas = Canvas::new(&mut whole, W, H, W as usize).unwrap();
            self.desk.compose_rect(&mut canvas, Rect::new(0, 0, W, H));
            assert!(whole == self.frame, "damage was missed");
            d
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
            self.desk.surfaces.iter().find(|s| s.client == c).unwrap().place()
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
        assert_eq!(s.desk.surfaces.last().unwrap().client, a, "a click raises");
        s.desk.pointer_action(8, Action::Button { button: 1, pressed: false });
        s.show();
        // Smaller: what was under it comes back.
        s.buffer(a, 2, 50, 40, FORMAT_XRGB8888);
        s.ask(a, Request::Commit { surface: 1, buffer: 2, seq: 11 }).unwrap();
        s.show();
        s.desk.disconnect(b, 9);
        s.show();
        s.ask(a, Request::DestroySurface { surface: 1 }).unwrap();
        s.show();
        assert!(s.desk.surfaces.is_empty());
        assert!(s.events(a).contains(&Event::Released { buffer: 2 }));
    }

    #[test]
    fn shown_comes_after_the_frame() {
        let mut s = Stand::new();
        let c = s.window(100, 100, FORMAT_XRGB8888);
        s.events(c);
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
        s.ask(c, Request::Damage { surface: 1, x: 90, y: 90, width: 500, height: 5 }).unwrap();
        s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 11 }).unwrap();
        let r = s.at(c);
        assert_eq!(s.show().rects(), [Rect::new(r.x + 90, r.y + 90, 10, 5)]);
    }

    #[test]
    fn the_focus_is_under_the_pointer() {
        let mut s = Stand::new();
        s.go(0, 0);
        let a = s.window(200, 150, FORMAT_XRGB8888);
        let b = s.window(200, 150, FORMAT_XRGB8888);
        let (ra, rb) = (s.at(a), s.at(b));
        s.desk.key(1, 4, true);
        s.desk.key(1, 4, false);
        s.events(a);
        s.events(b);

        s.go(ra.x + 3, ra.y + 4);
        assert_eq!(
            s.events(a),
            [
                Event::Focus { surface: 1, time: 7, gained: true, mods: 0 },
                Event::PointerMove {
                    surface: 1,
                    time: 7,
                    x: 3 * 256,
                    y: 4 * 256,
                    dx: (ra.x + 3) * 256,
                    dy: (ra.y + 4) * 256
                }
            ]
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
        assert_eq!(s.events(a), [key(0xe1, true, 1), key(4, true, 1)]);

        // To the other one with a key held: its release is for nobody.
        s.go(rb.right() - 1, rb.bottom() - 1);
        assert_eq!(
            s.events(a),
            [
                Event::PointerLeave { surface: 1, time: 7 },
                Event::Focus { surface: 1, time: 7, gained: false, mods: 1 }
            ]
        );
        assert_eq!(s.events(b)[0], Event::Focus { surface: 1, time: 7, gained: true, mods: 1 });
        s.desk.key(8, 4, false);
        assert_eq!(s.events(b), []);

        // Over the background the pointer is nobody's, the keyboard still b's.
        s.go(0, 0);
        assert_eq!(s.events(b), [Event::PointerLeave { surface: 1, time: 7 }]);
        s.desk.key(8, 5, true);
        assert_eq!(s.events(b), [key(5, true, 1)]);
        assert_eq!(s.events(a), []);
    }

    #[test]
    fn a_held_button_holds_the_pointer() {
        let mut s = Stand::new();
        let a = s.window(100, 100, FORMAT_XRGB8888);
        let r = s.at(a);
        s.go(r.x, r.y);
        s.desk.pointer_action(7, Action::Button { button: 1, pressed: true });
        s.events(a);
        s.go(0, 0);
        assert!(matches!(s.events(a)[..], [Event::PointerMove { x, .. }] if x == -r.x * 256));
        s.desk.pointer_action(7, Action::Button { button: 1, pressed: false });
        assert!(matches!(
            s.events(a)[..],
            [Event::Button { pressed: false, .. }, Event::PointerLeave { .. }]
        ));
        // Pressed on the background, moved over it: not its button.
        s.desk.pointer_action(7, Action::Button { button: 1, pressed: true });
        s.go(r.x, r.y);
        assert_eq!(s.events(a), []);
        s.desk.pointer_action(7, Action::Button { button: 1, pressed: false });
        assert!(matches!(s.events(a)[..], [Event::PointerMove { .. }]));
        // The holder goes away with the button down.
        s.desk.pointer_action(7, Action::Button { button: 1, pressed: true });
        s.desk.disconnect(a, 9);
        s.go(5, 5);
        s.desk.pointer_action(7, Action::Button { button: 1, pressed: false });
        s.desk.key(8, 4, true);
        s.show();
    }

    #[test]
    fn faults() {
        let mut s = Stand::new();
        let c = s.desk.connect();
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
        assert_eq!(s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 0 }), Err(Fault::Object));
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
        assert_eq!(s.ask(c, Request::Commit { surface: 1, buffer: 1, seq: 0 }), Ok(()));
        assert_eq!(s.ask(c, Request::DestroyBuffer { buffer: 1 }), Err(Fault::Object), "in use");
        assert_eq!(s.desk.request(c, None, 0, |_| None), Err(Fault::Request));
        let lost = s.desk.request(c, Some(buffer(1, 1, 4, 0)), 0, |_| None);
        assert_eq!(lost, Err(Fault::Object));
        s.show();
        s.desk.disconnect(c, 0);
        assert_eq!(s.desk.connect(), c, "the place is used again");
        s.show();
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
