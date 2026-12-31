//! Receiving display client requests, shared by physical and virtual desktops.
use crate::desk::{ClientId, Desk, Memory};
use meecho_display_proto::{self as proto, Request, SIZE};
use meecho_sys::{mem::{Mapping, Shared}, socket};
use std::collections::VecDeque;
use std::io;
use std::os::fd::OwnedFd;
use std::os::unix::net::UnixStream;

/// A client's buffer, mapped.
pub struct Mapped(Mapping);

impl Memory for Mapped {
    fn pixels(&self) -> *const u32 {
        self.0.as_ptr().cast()
    }
}

#[derive(Debug)]
pub struct Incoming {
    buf: [u8; SIZE * 64],
    have: usize,
    /// At most one descriptor can survive a read: a partial request's.
    fds: VecDeque<OwnedFd>,
}

impl Incoming {
    pub fn new() -> Self {
        Self { buf: [0; SIZE * 64], have: 0, fds: VecDeque::new() }
    }

    fn process<M: Memory>(
        &mut self,
        n: usize,
        desk: &mut Desk<M>,
        id: ClientId,
        t: u64,
        import: impl Fn(OwnedFd, usize, bool) -> Option<M>,
    ) -> Result<(), proto::Fault> {
        let mut refuse = |fault| {
            if let Some(out) = desk.queue(id) {
                out.push(proto::Event::Error { fault: fault as u32, object: 0 });
            }
            Err(fault)
        };
        if n == 0 {
            return refuse(proto::Fault::Request);
        }
        self.have += n;
        let (whole, rest) = self.buf[..self.have].as_chunks::<SIZE>();
        // SCM_RIGHTS travels with the first byte. A read may group several
        // messages, but no descriptor belongs to a later batch.
        let needed = self.buf[..self.have].chunks(SIZE).filter(|w| Request::carries_fd(w)).count();
        if self.fds.len() > needed {
            return refuse(proto::Fault::Limit);
        }
        if self.fds.len() < needed {
            return refuse(proto::Fault::Buffer);
        }
        for w in whole {
            desk.request(id, Request::decode(w), t, |len, write| {
                import(self.fds.pop_front()?, len, write)
            })?;
        }
        let (rest, done) = (rest.len(), self.have - rest.len());
        self.buf.copy_within(done.., 0);
        self.have = rest;
        Ok(())
    }
}

impl Default for Incoming {
    fn default() -> Self { Self::new() }
}

impl Incoming {
    /// One bounded read. A broken request ends only this connection.
    pub fn receive(&mut self, stream: &UnixStream, desk: &mut Desk<Mapped>, id: ClientId, time: u64)
        -> io::Result<()> {
        let n = match socket::receive(stream, &mut self.buf[self.have..], &mut self.fds) {
            Ok(0) if self.have == 0 => return Err(io::ErrorKind::UnexpectedEof.into()),
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return Ok(()),
            other => other?,
        };
        self.process(n, desk, id, time, |fd, len, write| {
            let memory = if write { Shared::import_writable(fd, len) } else { Shared::import(fd, len) };
            memory.ok().map(Mapped)
        })
            .map_err(|fault| io::Error::new(io::ErrorKind::InvalidData, format!("{fault:?} fault")))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use meecho_raster::Canvas;
    use proto::{Event, Fault};
    use std::io::Read;

    struct Pixel(u32);

    impl Memory for Pixel {
        fn pixels(&self) -> *const u32 {
            &self.0
        }
    }

    fn greet(desk: &mut Desk<Pixel>, pid: i32) -> ClientId {
        let id = desk.connect(socket::Peer { pid, uid: 100 }).unwrap();
        let hello = Request::Hello { magic: proto::MAGIC, major: 1, minor: 3 };
        desk.request(id, Some(hello), 0, |_, _| None).unwrap();
        desk.queue(id).unwrap().advance(SIZE);
        id
    }

    fn buffer() -> proto::Wire {
        Request::CreateBuffer {
            buffer: 1, width: 16, height: 16, stride: 64, format: proto::FORMAT_XRGB8888,
        }.encode()
    }

    #[test]
    fn surplus_descriptors_and_short_messages_die_with_their_sender() {
        let mut desk = Desk::<Pixel>::new(320, 240, 0);
        let good = greet(&mut desk, 10);
        let mut frame = vec![0; 320 * 240];
        let surface = Request::CreateSurface { surface: 1, width: 200, height: 100 };
        desk.request(good, Some(surface), 0, |_, _| None).unwrap();
        let pixel = Request::CreateBuffer {
            buffer: 1, width: 1, height: 1, stride: 4, format: proto::FORMAT_XRGB8888,
        };
        desk.request(good, Some(pixel), 0, |_, _| Some(Pixel(0xff123456))).unwrap();
        for (n, count, why) in [
            (SIZE, 2, Fault::Limit),
            (1, 16, Fault::Limit),
            (SIZE, 0, Fault::Buffer),
            (SIZE - 1, 1, Fault::Request),
        ] {
            let bad = greet(&mut desk, 20);
            let (mut reader, writer) = UnixStream::pair().unwrap();
            reader.set_nonblocking(true).unwrap();
            let mut input = Incoming::new();
            input.buf[..n].copy_from_slice(&buffer()[..n]);
            input.fds.extend((0..count).map(|_| OwnedFd::from(writer.try_clone().unwrap())));
            drop(writer);
            let never = |_, _, _| panic!("must not import");
            let mut result = input.process(n, &mut desk, bad, 0, never);
            if result.is_ok() {
                assert_eq!(input.have, SIZE - 1);
                result = input.process(0, &mut desk, bad, 0, never);
            }
            assert_eq!(result, Err(why));
            let event = Event::decode(desk.queue(bad).unwrap().bytes().try_into().unwrap());
            assert_eq!(event, Some(Event::Error { fault: why as u32, object: 0 }));
            desk.disconnect(bad, 0);
            drop(input);
            assert_eq!(reader.read(&mut [0]).unwrap(), 0, "all descriptors closed");
            let seq = n as u64;
            let commit = Request::Commit { surface: 1, buffer: 1, seq, resize: 0 };
            desk.request(good, Some(commit), 0, |_, _| None).unwrap();
            desk.compose(&mut Canvas::new(&mut frame, 320, 240, 320).unwrap(), seq);
            desk.shown(seq, 0, 16_667);
            let queue = desk.queue(good).unwrap();
            let (all, _) = queue.bytes().as_chunks::<SIZE>();
            assert!(all.iter().any(|w| matches!(Event::decode(w), Some(Event::Shown { seq: s, .. }) if seq == s)));
            queue.advance(queue.bytes().len());
        }
    }

    #[test]
    fn a_split_buffer_request_uses_its_descriptor_only_when_complete() {
        let mut desk = Desk::<Pixel>::new(320, 240, 0);
        let c = greet(&mut desk, 10);
        let mut input = Incoming::new();
        let (_, writer) = UnixStream::pair().unwrap();
        input.fds.push_back(writer.into());
        let wire = buffer();
        for (i, byte) in wire.into_iter().enumerate() {
            input.buf[i] = byte;
            let result = input.process(1, &mut desk, c, 0, |_, len, _| {
                assert_eq!(len, 1024);
                None // Simulate refusal of an unsealed or undersized mapping.
            });
            if i + 1 < SIZE {
                assert_eq!(result, Ok(()));
                assert_eq!(input.fds.len(), 1);
            } else {
                assert_eq!(result, Err(Fault::Buffer));
                assert!(input.fds.is_empty());
            }
        }
    }
}
