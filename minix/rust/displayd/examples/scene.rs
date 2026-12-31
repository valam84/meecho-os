//! The server's own drawing without a server, for looking at and for timing:
//! "scene FILE.ppm [N]" draws three windows, one of them translucent, then
//! moves the middle one N times and says what a frame of that costs.

use displayd::desk::{Desk, Memory};
use displayd::pointer::Action;
use meecho_display_proto::{self as proto, Request};
use meecho_raster::{premultiply, Canvas};
use std::time::Instant;

struct Plain(Vec<u32>);

impl Memory for Plain {
    fn pixels(&self) -> *const u32 {
        self.0.as_ptr()
    }
}

const W: i32 = 1920;
const H: i32 = 1080;

fn main() {
    let file = std::env::args().nth(1).expect("scene FILE [N]");
    let n: u32 = std::env::args().nth(2).map_or(0, |n| n.parse().expect("a number"));
    let mut desk = Desk::<Plain>::new(W, H, 0);
    let mut frame = vec![0u32; (W * H) as usize];
    let c = desk.connect(meecho_sys::socket::Peer { pid: 2, uid: 100 }).unwrap();
    let ask = |desk: &mut Desk<Plain>, r, color| {
        desk.request(c, Some(r), 0, |len, _| Some(Plain(vec![color; len / 4]))).expect("a good request")
    };
    ask(&mut desk, Request::Hello { magic: proto::MAGIC, major: 1, minor: 1 }, 0);
    for (id, w, h, alpha) in [(1, 900, 560, 255), (2, 900, 560, 255), (3, 620, 400, 190)] {
        let format = if alpha == 255 { proto::FORMAT_XRGB8888 } else { proto::FORMAT_ARGB8888 };
        let color = premultiply(0x1d2330 + id * 0x040404, alpha);
        ask(&mut desk, Request::CreateSurface { surface: id, width: w, height: h }, 0);
        let title = b"Window \xd0\x9e\xd0\xba\xd0\xbd\xd0\xbe";
        let mut text = [0; 16];
        text[..title.len()].copy_from_slice(title);
        ask(&mut desk, Request::Title { surface: id, at: 0, len: title.len() as u32, text }, 0);
        let r = Request::CreateBuffer { buffer: id, width: w, height: h, stride: w * 4, format };
        ask(&mut desk, r, color);
        ask(&mut desk, Request::Commit { surface: id, buffer: id, seq: 1, resize: 0 }, 0);
    }
    let mut show = |desk: &mut Desk<Plain>, t| {
        desk.tick(t);
        let mut canvas = Canvas::new(&mut frame, W, H, W as usize).expect("a size");
        desk.compose(&mut canvas, 1).rects().iter().map(|r| r.area()).sum::<i64>()
    };
    for t in 0..100 {
        show(&mut desk, t * 20_000);
    }
    // The middle one by its bar.
    let go = |desk: &mut Desk<Plain>, dx, dy| {
        desk.pointer_action(0, Action::Motion { dx, dy });
    };
    go(&mut desk, -240, -335);
    desk.pointer_action(0, Action::Button { button: 1, pressed: true });
    let (start, mut pixels) = (Instant::now(), 0);
    for i in 0..n {
        go(&mut desk, if i % 40 < 20 { 7 } else { -7 }, 3 - (i % 2) as i32 * 6);
        pixels += show(&mut desk, 3_000_000);
    }
    if n > 0 {
        let us = start.elapsed().as_micros() as u32 / n;
        println!("{us} us for a frame of {} pixels", pixels / n as i64);
    }
    desk.pointer_action(0, Action::Button { button: 1, pressed: false });
    show(&mut desk, 3_000_000);
    let mut out = format!("P6\n{W} {H}\n255\n").into_bytes();
    out.extend(frame.iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8]));
    std::fs::write(file, out).expect("the file");
}
