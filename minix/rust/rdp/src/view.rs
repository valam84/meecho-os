// SPDX-License-Identifier: BSD-2-Clause
use crate::protocol::Remote;
use anyhow::{Result, ensure};
use ironrdp::input::{
    Database, MouseButton, MousePosition, Operation as Op, Scancode, WheelRotations,
};
use meecho_display::{Buffer, Display, Event, SUBPIXEL, button, mods};
use meecho_raster::Rect;
use std::{os::fd::AsFd, time::Duration};

/// Image and pointer share a transform. Never send a click from a letterbox.
#[derive(Clone, Copy, PartialEq, Debug)]
struct View {
    frame: Rect,
    remote: (i32, i32),
    dest: Rect,
}
impl View {
    fn new((w, h): (i32, i32), remote: (i32, i32)) -> Self {
        let (rw, rh) = remote;
        let (dw, dh) = if w * rh < h * rw {
            (w, (rh * w / rw).max(1))
        } else {
            ((rw * h / rh).max(1), h)
        };
        Self {
            frame: Rect::new(0, 0, w, h),
            remote,
            dest: Rect::new((w - dw) / 2, (h - dh) / 2, dw, dh),
        }
    }
    fn pointer(self, x: i32, y: i32, grab: bool) -> Option<MousePosition> {
        let (x, y) = (x.div_euclid(SUBPIXEL), y.div_euclid(SUBPIXEL));
        let d = self.dest;
        if !grab && !d.has(x, y) {
            return None;
        }
        Some(MousePosition {
            x: ((x - d.x).clamp(0, d.w - 1) * self.remote.0 / d.w) as u16,
            y: ((y - d.y).clamp(0, d.h - 1) * self.remote.1 / d.h) as u16,
        })
    }
    fn mapped(self, r: Rect) -> Rect {
        let (w, h) = self.remote;
        let r = r.intersect(&Rect::new(0, 0, w, h));
        if r.is_empty() {
            return r;
        }
        let d = self.dest;
        let (x, y) = (r.x * d.w / w, r.y * d.h / h);
        Rect::new(
            d.x + x,
            d.y + y,
            (r.right() * d.w + w - 1) / w - x,
            (r.bottom() * d.h + h - 1) / h - y,
        )
    }
    fn draw(self, dst: &mut [u32], src: &[u8], dirty: Rect) {
        let d = self.dest;
        let (w, h) = self.remote;
        let r = d.intersect(&dirty);
        if dirty == self.frame && d != dirty {
            dst.fill(0xff0a101b);
        }
        if r.is_empty() {
            return;
        }
        for y in r.y..r.bottom() {
            let row = ((y - d.y) * h / d.h * w * 4) as usize;
            let at = (y * self.frame.w + r.x) as usize;
            let pixels = &mut dst[at..at + r.w as usize];
            let start = r.x - d.x;
            if d.w == w {
                let left = row + start as usize * 4;
                for (pixel, bgra) in pixels.iter_mut().zip(src[left..].as_chunks::<4>().0) {
                    *pixel = u32::from_le_bytes(*bgra) | 0xff000000;
                }
            } else {
                for (x, pixel) in (start..start + r.w).zip(pixels) {
                    let i = row + (x * w / d.w) as usize * 4;
                    *pixel = u32::from_le_bytes(src[i..i + 4].try_into().unwrap()) | 0xff000000;
                }
            }
        }
    }
}

struct Page {
    buf: Buffer,
    stale: Rect,
}
struct Window {
    display: Display,
    view: View,
    pages: Vec<Page>,
    pending: Rect,
    seq: u64,
}

impl Window {
    fn open(title: &str, remote: (i32, i32)) -> Result<Self> {
        let mut display = Display::connect()?;
        let screen = display.screen();
        let width = (remote.0 as u32).min(screen.width.saturating_sub(36).max(1));
        let height = (remote.1 as u32).min(screen.height.saturating_sub(120).max(1));
        display.create_surface(1, width, height)?;
        display.set_limits(
            1,
            (320, 180),
            (screen.width.min(4096), screen.height.min(2160)),
        )?;
        display.set_title(1, &format!("{title} · RDP"))?;
        let view = View::new((width as i32, height as i32), remote);
        Ok(Self {
            display,
            view,
            pages: vec![],
            pending: view.frame,
            seq: 0,
        })
    }
    fn resize(&mut self, size: (i32, i32), remote: (i32, i32)) -> Result<()> {
        ensure!(
            (1..=4096).contains(&size.0) && (1..=2160).contains(&size.1),
            "Invalid window size"
        );
        self.view = View::new(size, remote);
        self.invalidate(self.view.frame);
        Ok(())
    }
    fn invalidate(&mut self, r: Rect) {
        self.pending = self.pending.union(&r);
        for p in &mut self.pages {
            p.stale = p.stale.union(&r);
        }
    }
    fn show(&mut self, remote: &mut Remote) -> Result<()> {
        if self.view.remote != remote.size() {
            self.resize((self.view.frame.w, self.view.frame.h), remote.size())?;
        }
        if let Some(r) = remote.damage.take() {
            self.invalidate(self.view.mapped(r));
        }
        let full = self.view.frame;
        let same = |p: &Page| p.buf.width() == full.w as u32 && p.buf.height() == full.h as u32;
        while let Some(i) = self.pages.iter().position(|p| !same(p) && !p.buf.is_busy()) {
            self.display.destroy_buffer(self.pages.swap_remove(i).buf)?;
        }
        if self.pending.is_empty() {
            return Ok(());
        }
        if !self.pages.iter().any(|p| !p.buf.is_busy()) {
            if self.pages.len() >= 3 || self.pages.iter().filter(|p| same(p)).count() >= 2 {
                return Ok(());
            }
            let buf = self
                .display
                .new_buffer(full.w as u32, full.h as u32, false)?;
            self.pages.push(Page { buf, stale: full });
        }
        let Some(page) = self.pages.iter_mut().find(|p| !p.buf.is_busy()) else {
            return Ok(());
        };
        // Each back buffer missed a different set of updates since its last commit.
        self.view.draw(
            page.buf.pixels(),
            remote.image.data(),
            std::mem::take(&mut page.stale),
        );
        let r = std::mem::take(&mut self.pending);
        self.display.damage(1, r.x, r.y, r.w, r.h)?;
        self.seq += 1;
        self.display.commit(1, &mut page.buf, self.seq)?;
        Ok(())
    }
}

// USB HID keyboard page to set 1 scan codes. Extended keys carry the E0 prefix.
pub(crate) fn scan(key: u32) -> Option<Scancode> {
    if key >> 16 != 7 {
        return None;
    }
    let code = match key & 0xffff {
        n @ 4..=29 => [
            30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47,
            17, 45, 21, 44,
        ][n as usize - 4],
        n @ 30..=39 => (n - 28) as u16,
        n @ 40..=57 => [
            28, 1, 14, 15, 57, 12, 13, 26, 27, 43, 43, 39, 40, 41, 51, 52, 53, 58,
        ][n as usize - 40],
        n @ 58..=67 => (n + 1) as u16,
        68 => 87,
        69 => 88,
        70 => 0xe037,
        71 => 70,
        n @ 73..=82 => [
            0xe052, 0xe047, 0xe049, 0xe053, 0xe04f, 0xe051, 0xe04d, 0xe04b, 0xe050, 0xe048,
        ][n as usize - 73],
        n @ 83..=99 => [
            69, 0xe035, 55, 74, 78, 0xe01c, 79, 80, 81, 75, 76, 77, 71, 72, 73, 82, 83,
        ][n as usize - 83],
        100 => 86,
        101 => 0xe05d,
        n @ 224..=231 => [29, 42, 56, 0xe05b, 0xe01d, 54, 0xe038, 0xe05c][n as usize - 224],
        _ => return None,
    };
    Some(code.into())
}

#[derive(Default)]
struct Input {
    db: Database,
    inside: bool,
    secure_attention: bool,
}
impl Input {
    fn handle(&mut self, e: Event, view: View, out: &mut Vec<Op>) {
        match e {
            Event::PointerMove { x, y, .. } => {
                let grab = self.db.mouse_buttons_state().any();
                let point = view.pointer(x, y, grab);
                self.inside = point.is_some();
                if let Some(p) = point {
                    if matches!(out.last(), Some(Op::MouseMove(_))) {
                        out.pop();
                    }
                    out.push(Op::MouseMove(p));
                }
            }
            Event::PointerLeave { .. } => self.inside = false,
            Event::Button {
                x,
                y,
                button,
                pressed,
                ..
            } => {
                let b = match button {
                    button::LEFT => MouseButton::Left,
                    button::RIGHT => MouseButton::Right,
                    button::MIDDLE => MouseButton::Middle,
                    _ => return,
                };
                if let Some(p) = view.pointer(x, y, !pressed) {
                    out.push(Op::MouseMove(p));
                    out.push(if pressed {
                        Op::MouseButtonPressed(b)
                    } else {
                        Op::MouseButtonReleased(b)
                    });
                }
            }
            Event::Wheel { dx, dy, .. } if self.inside => {
                for (v, amount) in [(false, dx), (true, dy)] {
                    if amount != 0 {
                        out.push(Op::WheelRotations(WheelRotations {
                            is_vertical: v,
                            rotation_units: amount.clamp(-255, 255) as i16,
                        }));
                    }
                }
            }
            Event::Key {
                key, pressed, mods, ..
            } => {
                let Some(mut code) = scan(key) else { return };
                if key == 0x7004d {
                    if pressed {
                        self.secure_attention =
                            mods & (mods::CTRL | mods::ALT) == mods::CTRL | mods::ALT;
                    }
                    if self.secure_attention {
                        code = 0xe053u16.into();
                    }
                    if !pressed {
                        self.secure_attention = false;
                    }
                }
                out.push(if pressed {
                    Op::KeyPressed(code)
                } else {
                    Op::KeyReleased(code)
                });
            }
            _ => {}
        }
    }
}

pub fn run(title: &str, remote: &mut Remote) -> Result<()> {
    let mut win = Window::open(title, remote.size())?;
    crate::progress(b'R');
    let mut input = Input::default();
    let mut ops = Vec::with_capacity(64);
    let mut poll = true;
    'session: loop {
        if poll {
            poll = remote.pump()?;
        }
        if remote.done {
            break;
        }
        win.show(remote)?;
        // Sleep on both descriptors. Even when one is continuously readable,
        // give the other a turn after a bounded batch.
        for i in 0..64 {
            let limit = if poll || i != 0 {
                Some(Duration::ZERO)
            } else {
                None
            };
            let (event, ready) = win.display.next_or(&[remote.socket().as_fd()], limit)?;
            poll |= !ready.is_empty();
            let Some(e) = event else { break };
            match e {
                Event::Close { .. } => break 'session,
                Event::Released { buffer } => {
                    for p in &mut win.pages {
                        p.buf.release(buffer);
                    }
                }
                Event::Resize { width, height, .. } => {
                    win.resize((width as i32, height as i32), remote.size())?
                }
                Event::Focus { gained: false, .. } => {
                    if !ops.is_empty() {
                        remote.input(&input.db.apply(ops.drain(..)))?;
                    }
                    remote.input(&input.db.release_all())?;
                    input.secure_attention = false;
                }
                Event::Focus {
                    gained: true, mods, ..
                } => {
                    let sync = ironrdp::input::synchronize_event(
                        false,
                        mods & mods::NUM_LOCK != 0,
                        mods & mods::CAPS_LOCK != 0,
                        false,
                    );
                    remote.input(&[sync])?;
                }
                e => input.handle(e, win.view, &mut ops),
            }
            if i == 63 {
                poll = true;
            }
        }
        if !ops.is_empty() {
            let events = input.db.apply(ops.drain(..));
            remote.input(&events)?;
        }
    }
    if !remote.done {
        remote.close();
    }
    win.display.destroy_surface(1)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn pointer_respects_bars_and_grabs() {
        let v = View::new((900, 900), (1600, 900));
        assert!(v.pointer(2, 0, false).is_none());
        assert_eq!(v.pointer(0, 0, true).unwrap().y, 0);
        let mid = v.pointer(450 * SUBPIXEL, 450 * SUBPIXEL, false).unwrap();
        assert_eq!((mid.x, mid.y), (800, 450));
        let p = v.pointer(1000 * SUBPIXEL, 1000 * SUBPIXEL, true).unwrap();
        assert!(p.x < 1600 && p.y < 900);
    }
    #[test]
    fn incremental_matches_full_render() {
        for size in [(15, 11), (7, 4), (29, 37), (30, 22)] {
            let v = View::new(size, (15, 11));
            let mut src = vec![0; 15 * 11 * 4];
            let mut dst = vec![0; (size.0 * size.1) as usize];
            v.draw(&mut dst, &src, v.frame);
            for i in 0..165 {
                src[i * 4..i * 4 + 4].copy_from_slice(&[11, 23, 37, 0]);
                v.draw(
                    &mut dst,
                    &src,
                    v.mapped(Rect::new(i as i32 % 15, i as i32 / 15, 1, 1)),
                );
                let mut full = vec![0; dst.len()];
                v.draw(&mut full, &src, v.frame);
                assert_eq!(full, dst);
            }
        }
    }
    #[test]
    fn secure_attention_pairs_press_and_release() {
        let mut input = Input::default();
        let mut out = vec![];
        let v = View::new((1280, 720), (1280, 720));
        for pressed in [true, false] {
            let mods = if pressed { mods::CTRL | mods::ALT } else { 0 };
            input.handle(
                Event::Key {
                    surface: 1,
                    time: 0,
                    key: 0x7004d,
                    pressed,
                    mods,
                },
                v,
                &mut out,
            );
        }
        assert!(
            matches!(&out[..],[Op::KeyPressed(a),Op::KeyReleased(b)] if a==b && a.as_u16()==0xe053)
        );
        assert_eq!(scan(0x70004).unwrap().as_u16(), 30);
        assert_eq!(scan(0x700e4).unwrap().as_u16(), 0xe01d);
        assert!(scan(0).is_none());
    }
}
