// SPDX-License-Identifier: BSD-2-Clause
//! One virtual displayd desk per authenticated session. It never opens the
//! physical framebuffer, keyboard, mouse or the local desktop's socket.
use displayd::{
    desk::{Command, Desk},
    incoming::{Incoming, Mapped},
    pointer::Action,
};
use ironrdp_server_session::{KeyboardEvent as Key, MouseButton, MouseEvent as Mouse};
use meecho_display_proto::{NOTCH, SOCKET_ENV, button};
use meecho_raster::{Canvas, Damage, Rect};
use meecho_sys::{PollFd, now, socket, wait};
use std::{
    fs, io,
    os::{
        fd::AsFd,
        unix::{
            fs::DirBuilderExt,
            net::{UnixListener, UnixStream},
        },
    },
    path::PathBuf,
    process::{Child, Stdio},
    time::Duration,
};

pub const WIDTH: u16 = 1280;
pub const HEIGHT: u16 = 720;

struct Peer {
    stream: UnixStream,
    input: Incoming,
}
struct Directory(PathBuf);
impl Drop for Directory {
    fn drop(&mut self) {
        let _ = fs::remove_file(self.0.join("display"));
        let _ = fs::remove_dir(&self.0);
    }
}

pub struct Desktop {
    pub pixels: Vec<u32>,
    desk: Desk<Mapped>,
    frame: u64,
    pointer: (i32, i32),
    scroll: i32,
    keys: [bool; 232],
    buttons: [bool; 4],
    peers: Vec<Option<Peer>>,
    listener: UnixListener,
    shell: Option<Child>,
    _directory: Directory,
    stop: bool,
}
impl Drop for Desktop {
    fn drop(&mut self) {
        if let Some(child) = &mut self.shell {
            let _ = child.kill();
            let _ = child.wait();
        }
    }
}
impl Desktop {
    pub fn open() -> io::Result<Self> {
        let path = PathBuf::from(format!("/tmp/rdp-{}-{}", std::process::id(), now()));
        fs::DirBuilder::new().mode(0o700).create(&path)?;
        let directory = Directory(path);
        let socket_path = directory.0.join("display");
        let listener = UnixListener::bind(&socket_path)?;
        listener.set_nonblocking(true)?;
        let mut desk = Desk::new(WIDTH.into(), HEIGHT.into(), 30000);
        let shell = if cfg!(test) {
            None
        } else {
            let shell = std::process::Command::new("/usr/bin/shell")
                .arg("--kept")
                .env(SOCKET_ENV, socket_path)
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()?;
            desk.expect_shell(Some(socket::Peer {
                pid: shell.id() as i32,
                uid: socket::effective_uid(),
            }));
            Some(shell)
        };
        Ok(Self {
            pixels: vec![0; WIDTH as usize * HEIGHT as usize],
            desk,
            frame: 0,
            pointer: ((WIDTH / 2).into(), (HEIGHT / 2).into()),
            scroll: 0,
            keys: [false; 232],
            buttons: [false; 4],
            peers: Vec::new(),
            listener,
            shell,
            _directory: directory,
            stop: false,
        })
    }

    pub fn quit(&self) -> bool {
        self.stop || self.desk.quits()
    }

    pub fn keyboard(&mut self, key: Key) {
        let pressed = matches!(key, Key::Pressed { .. });
        if let Key::Pressed {
            code,
            extended,
            extended1: false,
        }
        | Key::Released {
            code,
            extended,
            extended1: false,
        } = key
        {
            let id = (4..=231).find(|k| {
                crate::view::scan(0x70000 | *k).is_some_and(|s| s.as_u8() == (extended, code))
            });
            if let Some(id) = id {
                self.keys[id as usize] = pressed;
                self.stop |= self.desk.key(now(), id as u16, pressed) == Command::Quit;
            }
        }
    }
    pub fn mouse(&mut self, e: Mouse) {
        let t = now();
        if let Mouse::Move { x, y } | Mouse::Button { x, y, .. } = e {
            let (x, y) = (i32::from(x.min(WIDTH - 1)), i32::from(y.min(HEIGHT - 1)));
            self.desk.pointer_action(
                t,
                Action::Motion {
                    dx: x - self.pointer.0,
                    dy: y - self.pointer.1,
                },
            );
            self.pointer = (x, y);
        }
        match e {
            Mouse::Button {
                button, pressed, ..
            } => {
                let button = match button {
                    MouseButton::Left => button::LEFT,
                    MouseButton::Right => button::RIGHT,
                    MouseButton::Middle => button::MIDDLE,
                    _ => return,
                };
                self.buttons[button as usize] = pressed;
                self.desk
                    .pointer_action(t, Action::Button { button, pressed });
            }
            Mouse::VerticalScroll { value } => {
                self.scroll += i32::from(value);
                let steps = self.scroll / NOTCH;
                self.scroll %= NOTCH;
                if steps != 0 {
                    self.desk.pointer_action(t, Action::Wheel(steps));
                }
            }
            _ => {}
        }
    }
    // A vanished TCP peer may have left a drag, a repeating key or a
    // modifier down. Do not carry that input over to the next connection.
    pub fn detach(&mut self) {
        let t = now();
        for (key, down) in self.keys.iter_mut().enumerate() {
            if std::mem::take(down) {
                self.desk.key(t, key as u16, false);
            }
        }
        for (button, down) in self.buttons.iter_mut().enumerate() {
            if std::mem::take(down) {
                self.desk.pointer_action(
                    t,
                    Action::Button {
                        button: button as u32,
                        pressed: false,
                    },
                );
            }
        }
        self.scroll = 0;
    }
    pub fn draw(&mut self, full: bool) -> Damage {
        let time = now();
        self.desk.tick(time);
        self.desk.brief();
        let mut damage = Damage::default();
        if self.desk.wants_frame() {
            self.frame += 1;
            let mut canvas = Canvas::new(
                &mut self.pixels,
                WIDTH.into(),
                HEIGHT.into(),
                WIDTH as usize,
            )
            .unwrap();
            damage = self.desk.compose(&mut canvas, self.frame);
            self.desk.shown(self.frame, time, 33333);
        }
        if full {
            damage.clear();
            damage.add(Rect::new(0, 0, WIDTH.into(), HEIGHT.into()));
        }
        damage
    }
    fn disconnect(&mut self, id: usize) {
        self.desk.disconnect(id, now());
        self.peers[id] = None;
    }
    /// Continue to serve the shell and its applications while waiting
    /// either for RDP traffic or for a new connection on the listener.
    pub fn service(&mut self, network: &impl AsFd, timeout: Duration) -> io::Result<bool> {
        if let Some(child) = &mut self.shell
            && child.try_wait()?.is_some()
        {
            self.shell = None;
            self.stop = true;
            return Ok(false);
        }
        while let Some(id) = self.desk.take_doomed() {
            self.disconnect(id);
        }
        let mut fds = vec![
            PollFd::new(network.as_fd(), true, false),
            PollFd::new(self.listener.as_fd(), true, false),
        ];
        let mut clients = Vec::new();
        for (id, p) in self.peers.iter().enumerate() {
            if let Some(p) = p {
                let more = self.desk.queue(id).is_some_and(|q| !q.is_empty());
                fds.push(PollFd::new(p.stream.as_fd(), true, more));
                clients.push(id);
            }
        }
        wait(&mut fds, Some(timeout))?;
        for (id, fd) in clients.into_iter().zip(&fds[2..]) {
            let Some(p) = &mut self.peers[id] else {
                continue;
            };
            if fd.readable()
                && p.input
                    .receive(&p.stream, &mut self.desk, id, now())
                    .is_err()
            {
                self.disconnect(id);
                continue;
            }
            let Some(q) = self.desk.queue(id) else {
                continue;
            };
            if q.is_overrun() {
                self.disconnect(id);
                continue;
            }
            if fd.writable() && !q.is_empty() {
                match socket::send(&p.stream, q.bytes(), None) {
                    Ok(n) if n != 0 => q.advance(n),
                    Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
                    _ => self.disconnect(id),
                }
            }
        }
        if fds[1].readable() {
            for _ in 0..16 {
                let Ok((stream, _)) = self.listener.accept() else {
                    break;
                };
                let Ok(Some(peer)) = socket::trusted_peer(&stream) else {
                    continue;
                };
                if stream.set_nonblocking(true).is_err() {
                    continue;
                }
                let Some(id) = self.desk.connect(peer) else {
                    continue;
                };
                if id >= self.peers.len() {
                    self.peers.resize_with(id + 1, || None);
                }
                self.peers[id] = Some(Peer {
                    stream,
                    input: Incoming::new(),
                });
            }
        }
        Ok(fds[0].readable())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn detach_releases_modifiers_and_mouse() -> io::Result<()> {
        let mut desk = Desktop::open()?;
        desk.keyboard(Key::Pressed {
            code: 29,
            extended: false,
            extended1: false,
        });
        desk.mouse(Mouse::Button {
            x: 300,
            y: 130,
            button: MouseButton::Left,
            pressed: true,
        });
        desk.mouse(Mouse::VerticalScroll { value: 60 });
        assert_ne!(desk.desk.mods() & meecho_display_proto::mods::CTRL, 0);
        assert!(desk.buttons[button::LEFT as usize]);
        desk.detach();
        assert_eq!(desk.desk.mods() & meecho_display_proto::mods::CTRL, 0);
        assert!(!desk.buttons.iter().any(|v| *v));
        assert_eq!(desk.scroll, 0);
        assert_eq!(desk.pointer, (300, 130));
        Ok(())
    }
}
