//! A window or a few that show what reaches them: where the pointer is, what
//! is pressed and turned, which has the focus.  For trying the display
//! server; with -a something moves all the time, for looking at frames.

use meecho_display::{button, now, Buffer, Display, Event, NOTCH, SUBPIXEL};
use meecho_raster::shape::{coverage, round_rect};
use meecho_raster::{over, premultiply, Canvas, Image, Rect};
use std::io;
use std::process::ExitCode;
use std::time::Duration;

const USAGE: &str = "usage: windemo [-a] [-n windows] [-t seconds] [-v]
	-a	move something all the time
	-n	how many windows, 2
	-t	stop after so many seconds
	-v	print every event";

const FONT: &[u8; 95 * 16] = include!(concat!(env!("OUT_DIR"), "/font.rs"));

const W: i32 = 460;
const H: i32 = 280;
const BAR: i32 = 36;

const BODY: u32 = 0x283142;
const EDGE: u32 = 0x3b4559;
const TEXT: u32 = 0xdfe6f0;
const QUIET: u32 = 0x8a95a9;
const FOCUS: u32 = 0x7fc8ff;
const TINTS: [u32; 4] = [0x7fc8ff, 0xc9aaff, 0x94d69b, 0xffcf75];

struct Options {
    animate: bool,
    windows: u32,
    seconds: Option<u64>,
    verbose: bool,
}

fn options() -> Option<Options> {
    let mut o = Options { animate: false, windows: 2, seconds: None, verbose: false };
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "-a" => o.animate = true,
            "-n" => o.windows = args.next()?.parse().ok()?,
            "-t" => o.seconds = Some(args.next()?.parse().ok()?),
            "-v" => o.verbose = true,
            _ => return None,
        }
    }
    Some(o)
}

/// Text in the console's font, with its corner at (x, y).
fn text(c: &mut Canvas, x: i32, y: i32, color: u32, s: &str) {
    for (i, ch) in s.bytes().enumerate() {
        let glyph = &FONT[(ch.clamp(32, 126) - 32) as usize * 16..][..16];
        let left = x + i as i32 * 8;
        c.shade(Rect::new(left, y, 8, 16), |px, py, old| {
            let on = glyph[(py - y) as usize] & 0x80 >> (px - left) != 0;
            if on { 0xff00_0000 | color } else { old }
        });
    }
}

fn disc(c: &mut Canvas, x: i32, y: i32, r: i32, color: u32) {
    let (cx, cy, fr) = (x as f32, y as f32, r as f32);
    c.shade(Rect::new(x - r - 1, y - r - 1, 2 * r + 2, 2 * r + 2), |px, py, old| {
        let d = round_rect(px as f32 + 0.5, py as f32 + 0.5, cx, cy, fr, fr, fr);
        over(premultiply(color, coverage(d)), old)
    });
}

/// The window without what changes in it.
fn frame(n: u32, focused: bool) -> Vec<u32> {
    let mut v = vec![0; (W * H) as usize];
    let mut c = Canvas::new(&mut v, W, H, W as usize).expect("the size it was made with");
    let (hw, hh) = (W as f32 / 2.0, H as f32 / 2.0);
    let edge = if focused { FOCUS } else { EDGE };
    let tint = TINTS[n as usize % TINTS.len()];
    c.shade(c.bounds(), |x, y, _| {
        let d = round_rect(x as f32 + 0.5, y as f32 + 0.5, hw, hh, hw, hh, 12.0);
        let body = if y < BAR { meecho_raster::mix(BODY, tint, 40) } else { BODY };
        over(premultiply(body, coverage(d + 1.5) * 244 / 255), premultiply(edge, coverage(d)))
    });
    disc(&mut c, 22, BAR / 2, 6, tint);
    text(&mut c, 38, 10, if focused { TEXT } else { QUIET }, &format!("Window {n}"));
    v
}

struct Window {
    id: u32,
    buffers: [Buffer; 2],
    /// Not focused, focused.
    frames: [Vec<u32>; 2],
    focused: bool,
    pointer: Option<(i32, i32)>,
    pressed: bool,
    lines: [String; 4],
    ball: i32,
    /// Something has changed since the last commit.
    stale: bool,
    /// Committed and not shown yet: the next frame would come too early.
    waiting: bool,
    seq: u64,
    shown: u64,
}

impl Window {
    fn new(d: &mut Display, id: u32) -> io::Result<Window> {
        d.create_surface(id, W as u32, H as u32)?;
        let mut buffer = |n| d.create_buffer(id * 2 + n, W as u32, H as u32, true);
        Ok(Window {
            id,
            buffers: [buffer(0)?, buffer(1)?],
            frames: [frame(id, false), frame(id, true)],
            focused: false,
            pointer: None,
            pressed: false,
            lines: ["pointer", "button", "wheel", "key"].map(|s| format!("{s:8} -")),
            ball: 0,
            stale: true,
            waiting: false,
            seq: 0,
            shown: 0,
        })
    }

    fn draw(&mut self, d: &mut Display, animate: bool) -> io::Result<()> {
        if !self.stale || self.waiting {
            return Ok(());
        }
        let Some(b) = self.buffers.iter_mut().find(|b| !b.is_busy()) else { return Ok(()) };
        let mut c = Canvas::new(b.pixels(), W, H, W as usize).expect("the size it was made with");
        let base = &self.frames[self.focused as usize];
        let base = Image::new(base, W, H, false).expect("the size it was made with");
        c.draw(&base, 0, 0, c.bounds());
        for (i, l) in self.lines.iter().enumerate() {
            text(&mut c, 24, BAR + 20 + i as i32 * 24, TEXT, l);
        }
        if animate {
            // There and back again, a pixel or two at a time.
            let way = W - 80;
            let at = (self.ball % (2 * way) - way).abs();
            disc(&mut c, 40 + at, H - 40, 14, TINTS[self.id as usize % TINTS.len()]);
            self.ball += 4;
        }
        if let Some((x, y)) = self.pointer {
            disc(&mut c, x, y, if self.pressed { 14 } else { 7 }, FOCUS);
        }
        self.seq += 1;
        d.commit(self.id, b, self.seq)?;
        self.stale = animate;
        self.waiting = true;
        Ok(())
    }

    fn event(&mut self, e: Event) {
        self.stale |= !matches!(e, Event::Shown { .. });
        match e {
            Event::Shown { seq, .. } => {
                self.shown += 1;
                self.waiting = seq < self.seq;
            }
            Event::Focus { gained, .. } => self.focused = gained,
            Event::PointerMove { x, y, .. } => {
                let (x, y) = (x.div_euclid(SUBPIXEL), y.div_euclid(SUBPIXEL));
                self.pointer = Some((x, y));
                self.lines[0] = format!("pointer  {x}, {y}");
            }
            Event::PointerLeave { .. } => {
                self.pointer = None;
                self.lines[0] = "pointer  -".into();
            }
            Event::Button { button: b, pressed, .. } => {
                self.pressed = pressed;
                let name = match b {
                    button::LEFT => "left",
                    button::RIGHT => "right",
                    button::MIDDLE => "middle",
                    _ => "another",
                };
                self.lines[1] = format!("button   {name} {}", if pressed { "down" } else { "up" });
            }
            Event::Wheel { dy, .. } => {
                self.lines[2] = format!("wheel    {:+}", dy / NOTCH);
            }
            Event::Key { key, pressed, mods, .. } => {
                let how = if pressed { "down" } else { "up" };
                self.lines[3] = format!("key      {} {how}, modifiers {mods}", key_name(key));
            }
            _ => {}
        }
    }
}

/// What is printed on the key of an American keyboard, or its number.
fn key_name(key: u32) -> String {
    const PLAIN: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890";
    match key.checked_sub(7 << 16 | 4).and_then(|i| PLAIN.get(i as usize)) {
        Some(c) => (*c as char).to_string(),
        None => format!("{key:#x}"),
    }
}

fn surface_of(e: &Event) -> Option<u32> {
    match *e {
        Event::Resize { surface, .. }
        | Event::Shown { surface, .. }
        | Event::Focus { surface, .. }
        | Event::PointerMove { surface, .. }
        | Event::PointerLeave { surface, .. }
        | Event::Button { surface, .. }
        | Event::Wheel { surface, .. }
        | Event::Key { surface, .. } => Some(surface),
        _ => None,
    }
}

fn run(o: &Options) -> io::Result<()> {
    let mut d = Display::connect()?;
    let screen = d.screen();
    println!("windemo: a screen of {}x{}", screen.width, screen.height);
    let mut windows = (1..=o.windows).map(|id| Window::new(&mut d, id)).collect::<Result<Vec<_>, _>>()?;
    let start = now();
    let until = o.seconds.map(|s| start + s * 1_000_000);
    let (mut last, mut gaps) = (0, Vec::new());
    loop {
        for w in &mut windows {
            w.draw(&mut d, o.animate)?;
        }
        let t = now();
        let left = until.map(|u| u.saturating_sub(t));
        if left == Some(0) {
            break;
        }
        // Everything that has come, then one drawing.
        let mut limit = left.map(Duration::from_micros);
        while let Some(e) = d.next(limit)? {
            limit = Some(Duration::ZERO);
            match e {
                Event::Released { buffer } => {
                    windows.iter_mut().flat_map(|w| &mut w.buffers).for_each(|b| b.release(buffer));
                }
                Event::Shown { surface: 1, time, .. } => {
                    if last != 0 {
                        gaps.push(time - last);
                    }
                    last = time;
                }
                Event::Shown { .. } => {}
                e if o.verbose => println!("{} {e:?}", now()),
                _ => {}
            }
            if let Some(w) = windows.iter_mut().find(|w| Some(w.id) == surface_of(&e)) {
                w.event(e);
            }
        }
    }
    gaps.sort_unstable();
    if let (true, Some(worst)) = (o.animate, gaps.last()) {
        let at = |p: usize| gaps[(gaps.len() - 1) * p / 100];
        println!(
            "windemo: {} frames in {} s; between two of them {} us, one in ten above {}, worst {}",
            gaps.len() + 1,
            (now() - start) / 1_000_000,
            at(50),
            at(90),
            worst
        );
    }
    Ok(())
}

fn main() -> ExitCode {
    let Some(o) = options() else {
        eprintln!("{USAGE}");
        return ExitCode::from(2);
    };
    match run(&o) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("windemo: {e}");
            ExitCode::FAILURE
        }
    }
}
