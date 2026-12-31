//! A window or a few that show what reaches them: where the pointer is, what
//! is pressed and turned, which has the focus.  For trying the display
//! server: they can be moved, resized and closed, and every third is
//! translucent.  With -a something moves all the time, for looking at frames.
//! With -c it is a program that is after the clipboard: it tries to read it all
//! the time, and to put something else there while it is not in front.

use meecho_display::{button, now, say, warn, Buffer, Display, Event, NOTCH, SUBPIXEL};
use meecho_palette as palette;
use meecho_raster::shape::{coverage, round_rect};
use meecho_raster::{mix, over, premultiply, Canvas, Rect};
use meecho_text::{Face, Font};
use std::io;
use std::process::ExitCode;
use std::time::Duration;

const USAGE: &str = "usage: windemo [-a] [-c] [-n windows] [-t seconds] [-v]
	-a	move something all the time
	-c	try to get at the clipboard all the time, and print what it gives
	-n	how many windows, 2
	-t	stop after so many seconds
	-v	print every event";

const W: i32 = 460;
const H: i32 = 260;
const LEFT: i32 = 26;
const TOP: i32 = 24;
const LINE: i32 = 27;

const TINTS: [u32; 4] = [palette::ACCENT, palette::MAGENTA, palette::GREEN, palette::YELLOW];
/// How much of what is behind a translucent window it hides, of 255.
const HIDES: u32 = 212;
/// Between two tries at the clipboard, in microseconds.
const SNOOP: u64 = 50_000;

struct Options {
    animate: bool,
    snoop: bool,
    windows: u32,
    seconds: Option<u64>,
    verbose: bool,
}

fn options() -> Option<Options> {
    let mut o = Options { animate: false, snoop: false, windows: 2, seconds: None, verbose: false };
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "-a" => o.animate = true,
            "-c" => o.snoop = true,
            "-n" => o.windows = args.next()?.parse().ok()?,
            "-t" => o.seconds = Some(args.next()?.parse().ok()?),
            "-v" => o.verbose = true,
            _ => return None,
        }
    }
    Some(o)
}

fn disc(c: &mut Canvas, x: i32, y: i32, r: i32, color: u32) {
    let (cx, cy, fr) = (x as f32, y as f32, r as f32);
    c.shade(Rect::new(x - r - 1, y - r - 1, 2 * r + 2, 2 * r + 2), |px, py, old| {
        let d = round_rect(px as f32 + 0.5, py as f32 + 0.5, cx, cy, fr, fr, fr);
        over(premultiply(color, coverage(d)), old)
    });
}

/// A thin line with round ends.
fn disc_line(c: &mut Canvas, from: i32, to: i32, y: i32, color: u32) {
    let (cx, hx) = ((from + to) as f32 / 2.0, (to - from) as f32 / 2.0);
    c.shade(Rect::new(from, y - 3, to - from, 6), |px, py, old| {
        let d = round_rect(px as f32 + 0.5, py as f32 + 0.5, cx, y as f32, hx, 2.0, 2.0);
        over(premultiply(color, coverage(d)), old)
    });
}

struct Window {
    id: u32,
    size: (i32, i32),
    /// Two of the present size, and those of an earlier one that the server
    /// still has.
    buffers: Vec<Buffer>,
    next_buffer: u32,
    /// What is behind it can be seen.
    glassy: bool,
    pointer: Option<(i32, i32)>,
    pressed: bool,
    lines: [(&'static str, String); 4],
    ball: i32,
    /// Something has changed since the last commit.
    stale: bool,
    /// Committed and not shown yet: the next frame would come too early.
    waiting: bool,
    focused: bool,
    closed: bool,
    seq: u64,
}

impl Window {
    fn new(d: &mut Display, id: u32) -> io::Result<Window> {
        d.create_surface(id, W as u32, H as u32)?;
        d.set_limits(id, (280, 170), (0, 0))?;
        let glassy = id % 3 == 0;
        d.set_title(id, &if glassy { format!("Стекло {id}") } else { format!("Окно {id}") })?;
        Ok(Window {
            id,
            size: (W, H),
            buffers: Vec::new(),
            next_buffer: id << 16,
            glassy,
            pointer: None,
            pressed: false,
            lines: ["Pointer", "Button", "Wheel", "Key"].map(|s| (s, "-".into())),
            ball: 0,
            stale: true,
            waiting: false,
            focused: false,
            closed: false,
            seq: 0,
        })
    }

    /// A buffer to draw into; None while the server has them all.
    fn buffer(&mut self, d: &mut Display) -> io::Result<Option<usize>> {
        let (w, h) = (self.size.0 as u32, self.size.1 as u32);
        let fits = |b: &Buffer| (b.width(), b.height()) == (w, h);
        while let Some(i) = self.buffers.iter().position(|b| !fits(b) && !b.is_busy()) {
            d.destroy_buffer(self.buffers.swap_remove(i))?;
        }
        if let Some(i) = self.buffers.iter().position(|b| fits(b) && !b.is_busy()) {
            return Ok(Some(i));
        }
        if self.buffers.iter().filter(|b| fits(b)).count() >= 2 {
            return Ok(None);
        }
        self.next_buffer += 1;
        self.buffers.push(d.create_buffer(self.next_buffer, w, h, self.glassy)?);
        Ok(Some(self.buffers.len() - 1))
    }

    fn draw(&mut self, d: &mut Display, face: &mut Face, animate: bool) -> io::Result<()> {
        if !self.stale || self.waiting {
            return Ok(());
        }
        let Some(i) = self.buffer(d)? else { return Ok(()) };
        let (w, h) = self.size;
        let b = &mut self.buffers[i];
        let mut c = Canvas::new(b.pixels(), w, h, w as usize).expect("the size it was made with");
        let (all, tint) = (c.bounds(), TINTS[self.id as usize % TINTS.len()]);
        let body = if self.glassy { premultiply(palette::SURFACE, HIDES) } else { palette::SURFACE | 0xff00_0000 };
        c.fill(all, body);
        for (i, (name, value)) in self.lines.iter().enumerate() {
            let y = TOP + i as i32 * LINE;
            face.draw(&mut c, LEFT as f32, y, all, palette::MUTED, name);
            face.draw(&mut c, LEFT as f32 + 86.0, y, all, palette::TEXT, value);
        }
        let y = TOP + 4 * LINE + 10;
        face.draw(&mut c, LEFT as f32, y, all, tint, "Съешь ещё этих мягких французских булок");
        // A track, and something on it that goes there and back.
        let (track, way) = (y + 46, (w - 2 * LEFT - 20).max(1));
        disc_line(&mut c, LEFT, w - LEFT, track, mix(palette::SURFACE, tint, 50));
        let at = (self.ball % (2 * way) - way).abs();
        disc(&mut c, LEFT + 10 + way - at, track, 10, tint);
        if animate {
            self.ball += 4;
        }
        if let Some((x, y)) = self.pointer {
            disc(&mut c, x, y, if self.pressed { 14 } else { 7 }, palette::ACCENT);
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
            Event::Shown { seq, .. } => self.waiting = seq < self.seq,
            Event::Resize { width, height, .. } => self.size = (width as i32, height as i32),
            Event::Close { .. } => self.closed = true,
            Event::Focus { gained, .. } => self.focused = gained,
            Event::PointerMove { x, y, .. } => {
                let (x, y) = (x.div_euclid(SUBPIXEL), y.div_euclid(SUBPIXEL));
                self.pointer = Some((x, y));
                self.lines[0].1 = format!("{x}, {y}");
            }
            Event::PointerLeave { .. } => {
                self.pointer = None;
                self.lines[0].1 = "-".into();
            }
            Event::Button { button: b, pressed, .. } => {
                self.pressed = pressed;
                let name = match b {
                    button::LEFT => "left",
                    button::RIGHT => "right",
                    button::MIDDLE => "middle",
                    _ => "another",
                };
                self.lines[1].1 = format!("{name} {}", if pressed { "down" } else { "up" });
            }
            Event::Wheel { dy, .. } => {
                self.lines[2].1 = format!("{:+}", dy / NOTCH);
            }
            Event::Key { key, pressed, mods, .. } => {
                let how = if pressed { "down" } else { "up" };
                self.lines[3].1 = format!("{} {how}, modifiers {mods}", key_name(key));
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
        | Event::Close { surface }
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
    say!("windemo: a screen of {}x{}", screen.width, screen.height);
    let font = include_bytes!("../../../../external/ofl/inter/dist/Inter-Regular.ttf");
    let mut face = Face::new(Font::parse(font.to_vec()).expect("Inter is a font"), 15.0);
    let mut windows = (1..=o.windows).map(|id| Window::new(&mut d, id)).collect::<Result<Vec<_>, _>>()?;
    let start = now();
    let until = o.seconds.map(|s| start + s * 1_000_000);
    let (mut last, mut gaps) = (0, Vec::new());
    let (mut got, mut tries) = (String::new(), 0);
    loop {
        for w in &mut windows {
            w.draw(&mut d, &mut face, o.animate)?;
        }
        if windows.is_empty() {
            break;
        }
        let t = now();
        let left = until.map(|u| u.saturating_sub(t));
        if left == Some(0) {
            break;
        }
        if o.snoop {
            for w in &windows {
                tries += 1;
                match d.paste(w.id)? {
                    Some(text) if *text != *got => {
                        say!("got \"{text}\"");
                        got = text.to_string();
                    }
                    _ => {}
                }
                if !w.focused {
                    d.copy(w.id, "forged")?;
                }
            }
        }
        // Everything that has come, then one drawing.
        let left = if o.snoop { Some(left.unwrap_or(SNOOP).min(SNOOP)) } else { left };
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
                e if o.verbose => say!("{} {e:?}", now()),
                _ => {}
            }
            if let Some(w) = windows.iter_mut().find(|w| Some(w.id) == surface_of(&e)) {
                w.event(e);
            }
        }
        while let Some(i) = windows.iter().position(|w| w.closed) {
            d.destroy_surface(windows.remove(i).id)?;
        }
    }
    if o.snoop {
        say!("windemo: {tries} tries");
    }
    gaps.sort_unstable();
    if let (true, Some(worst)) = (o.animate, gaps.last()) {
        let at = |p: usize| gaps[(gaps.len() - 1) * p / 100];
        say!(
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
        warn!("{USAGE}");
        return ExitCode::from(2);
    };
    match run(&o) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            warn!("windemo: {e}");
            ExitCode::FAILURE
        }
    }
}
