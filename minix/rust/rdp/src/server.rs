// SPDX-License-Identifier: BSD-2-Clause
//! Single-session RDP listener. Nothing on the display side is opened before NLA.
use crate::desktop::{Desktop, HEIGHT, WIDTH};
use anyhow::{Context, Result, bail, ensure};
use ironrdp::{
    connector::{ConnectorError, ConnectorErrorKind, sspi::generator::NetworkRequest},
    core::{MonotonicInstant, WriteBuf, encode_vec},
    graphics::rdp6::{BgrAChannels, BitmapStreamEncoder},
    pdu::{
        bitmap::{BitmapData, BitmapUpdateData, Compression},
        fast_path::UpdateCode,
        geometry::InclusiveRectangle,
        nego::SecurityProtocol,
        rdp::{capability_sets as cap, client_info::Credentials},
    },
};
use ironrdp_acceptor::{self as auth, Acceptor, DesktopSize};
use ironrdp_async::{self as net, bytes::BytesMut};
use ironrdp_blocking::Framed;
use ironrdp_server_session::{
    ServerActiveStageBuilder, ServerActiveStageOutput as Output, UpdateFragmenter,
};
use meecho_raster::Rect;
use meecho_sys::{PollFd, wait};
use rustls::{ServerConfig, ServerConnection, StreamOwned};
use std::os::fd::AsFd;
use std::{
    fs::File,
    future::{Future, Ready, ready},
    io::{self, BufReader, Read, Write},
    net::{SocketAddr, TcpListener, TcpStream},
    os::unix::fs::{MetadataExt, OpenOptionsExt},
    sync::Arc,
    task::{Poll, Waker},
    time::{Duration, Instant},
};
use x509_cert::der::Decode;
use zeroize::Zeroizing;

type Transport = StreamOwned<ServerConnection, Socket>;

/// How long a stranger may take to log in, all steps together.
const LOGIN: Duration = Duration::from_secs(30);

/// The connection, with a deadline until the login is over. A timeout of
/// each read alone is not enough: a peer that sends a byte now and then
/// would hold the only session, and the retained desktop, for ever.
struct Socket {
    tcp: TcpStream,
    deadline: Option<Instant>,
}
impl Socket {
    fn left(&self, most: u64) -> io::Result<()> {
        let Some(deadline) = self.deadline else {
            return Ok(());
        };
        let left = deadline.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err(io::ErrorKind::TimedOut.into());
        }
        let left = Some(left.min(Duration::from_secs(most)));
        self.tcp.set_read_timeout(left)?;
        self.tcp.set_write_timeout(left)
    }
}
impl Read for Socket {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.left(10)?;
        self.tcp.read(buf)
    }
}
impl Write for Socket {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.left(5)?;
        self.tcp.write(buf)
    }
    fn flush(&mut self) -> io::Result<()> {
        self.tcp.flush()
    }
}

// IronRDP's acceptor uses futures. On MEECHO each operation completes on this
// same thread with socket timeouts. No kqueue or thread pool is required.
struct Blocking<T>(T);
impl<T> net::StreamWrapper for Blocking<T> {
    type InnerStream = T;
    fn from_inner(inner: T) -> Self {
        Self(inner)
    }
    fn into_inner(self) -> T {
        self.0
    }
    fn get_inner(&self) -> &T {
        &self.0
    }
    fn get_inner_mut(&mut self) -> &mut T {
        &mut self.0
    }
}
impl<T: Read> net::FramedRead for Blocking<T> {
    type ReadFut<'a>
        = Ready<io::Result<usize>>
    where
        T: 'a;
    fn read<'a>(&'a mut self, buf: &'a mut BytesMut) -> Self::ReadFut<'a> {
        if buf.len() > 1024 * 1024 {
            return ready(Err(io::ErrorKind::InvalidData.into()));
        }
        let mut chunk = [0; 4096];
        ready(
            self.0
                .read(&mut chunk)
                .inspect(|&n| buf.extend_from_slice(&chunk[..n])),
        )
    }
}
impl<T: Write> net::FramedWrite for Blocking<T> {
    type WriteAllFut<'a>
        = Ready<io::Result<()>>
    where
        T: 'a;
    fn write_all<'a>(&'a mut self, b: &'a [u8]) -> Self::WriteAllFut<'a> {
        ready(self.0.write_all(b).and_then(|_| self.0.flush()))
    }
}
struct Local;
impl net::NetworkClient for Local {
    async fn send(&mut self, _: &NetworkRequest) -> auth::ConnectorResult<Vec<u8>> {
        Err(ConnectorError::new(
            "Only local accounts",
            ConnectorErrorKind::General,
        ))
    }
}
fn finish<T>(f: impl Future<Output = auth::ConnectorResult<T>>) -> Result<T> {
    match std::pin::pin!(f).poll(&mut std::task::Context::from_waker(Waker::noop())) {
        Poll::Ready(r) => Ok(r?),
        Poll::Pending => bail!("Unexpected asynchronous operation"),
    }
}

fn private(path: &str) -> Result<File> {
    let f = File::options()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)?;
    let m = f.metadata()?;
    ensure!(
        m.is_file()
            && m.uid() == meecho_sys::socket::effective_uid()
            && m.mode() & 0o077 == 0
            && m.len() <= 65536,
        "Expected an owner-only file"
    );
    Ok(f)
}
struct Config {
    tls: Arc<ServerConfig>,
    public_key: Vec<u8>,
    user: String,
    password: Zeroizing<String>,
}
impl Config {
    #[allow(deprecated)]
    fn load(cert: &str, key: &str, account: &str) -> Result<Self> {
        let mut reader = BufReader::new(File::open(cert)?);
        let chain = rustls_pemfile::certs(&mut reader).collect::<io::Result<Vec<_>>>()?;
        let public_key =
            x509_cert::Certificate::from_der(chain.first().context("Missing certificate")?)?
                .tbs_certificate()
                .subject_public_key_info()
                .subject_public_key
                .as_bytes()
                .context("Bad certificate")?
                .to_vec();
        let key = rustls_pemfile::private_key(&mut BufReader::new(private(key)?))?
            .context("Expected PEM private key")?;
        let tls =
            ServerConfig::builder_with_provider(rustls::crypto::ring::default_provider().into())
                .with_safe_default_protocol_versions()?
                .with_no_client_auth()
                .with_single_cert(chain, key)?;
        let mut data = Zeroizing::new(String::new());
        private(account)?.take(1025).read_to_string(&mut data)?;
        let (name, password) = data
            .trim_end_matches('\n')
            .split_once('\n')
            .context("Expected login and secret on separate lines")?;
        ensure!(
            (1..=64).contains(&name.len())
                && name
                    .bytes()
                    .all(|c| c.is_ascii_alphanumeric() || b"-_.".contains(&c))
                && (20..=512).contains(&password.len())
                && !password.contains(char::is_control),
            "Invalid account file"
        );
        Ok(Self {
            tls: Arc::new(tls),
            public_key,
            user: name.into(),
            password: Zeroizing::new(password.to_owned()),
        })
    }
}
fn capabilities() -> Vec<cap::CapabilitySet> {
    use cap::{CapabilitySet as C, InputFlags as F};
    vec![
        C::General(cap::General {
            extra_flags: cap::GeneralExtraFlags::FASTPATH_OUTPUT_SUPPORTED,
            refresh_rect_support: true,
            suppress_output_support: true,
            ..Default::default()
        }),
        C::Bitmap(cap::Bitmap {
            pref_bits_per_pix: 32,
            desktop_width: WIDTH,
            desktop_height: HEIGHT,
            desktop_resize_flag: false,
            drawing_flags: cap::BitmapDrawingFlags::empty(),
        }),
        C::Order(cap::Order::new(
            cap::OrderFlags::empty(),
            cap::OrderSupportExFlags::empty(),
            0,
            0,
        )),
        C::Pointer(cap::Pointer {
            color_pointer_cache_size: 32,
            pointer_cache_size: 32,
        }),
        C::Input(cap::Input {
            input_flags: F::SCANCODES | F::FASTPATH_INPUT | F::FASTPATH_INPUT_2,
            keyboard_layout: 0,
            keyboard_type: None,
            keyboard_subtype: 0,
            keyboard_function_key: 12,
            keyboard_ime_filename: String::new(),
        }),
    ]
}
fn accept(tcp: TcpStream, cfg: &Config) -> Result<(Framed<Transport>, auth::AcceptorResult)> {
    // BSD accept may inherit O_NONBLOCK from the listener. TLS and NLA use
    // blocking reads with timeouts until the handshake is complete.
    tcp.set_nonblocking(false)?;
    tcp.set_nodelay(true)?;
    let peer = tcp.peer_addr()?.ip().to_string();
    let mut seq = Acceptor::new(
        SecurityProtocol::HYBRID | SecurityProtocol::HYBRID_EX,
        DesktopSize {
            width: WIDTH,
            height: HEIGHT,
        },
        capabilities(),
        Some(Credentials {
            username: cfg.user.clone(),
            password: cfg.password.to_string(),
            domain: None,
        }),
    );
    let mut raw = net::Framed::<Blocking<Socket>>::new(Socket {
        tcp,
        deadline: Some(Instant::now() + LOGIN),
    });
    let mut buf = WriteBuf::new();
    for _ in 0..4 {
        if seq.reached_security_upgrade().is_some() {
            break;
        }
        finish(net::single_sequence_step(&mut raw, &mut seq, &mut buf))?;
    }
    let (tcp, rest) = raw.into_inner();
    ensure!(
        rest.is_empty() && seq.reached_security_upgrade().is_some(),
        "Expected TLS"
    );
    let mut tls = Transport::new(ServerConnection::new(cfg.tls.clone())?, tcp);
    while tls.conn.is_handshaking() {
        tls.conn.complete_io(&mut tls.sock)?;
    }
    seq.mark_security_upgrade_as_done();
    ensure!(seq.should_perform_credssp(), "NLA required");
    let mut framed = net::Framed::<Blocking<Transport>>::new(tls);
    finish(auth::accept_credssp(
        &mut framed,
        &mut seq,
        &mut Local,
        peer.into(),
        cfg.public_key.clone(),
        None,
    ))?;
    let (framed, result) = finish(auth::accept_finalize(framed, &mut seq))?;
    let (mut tls, rest) = framed.into_inner();
    tls.sock.deadline = None;
    tls.sock
        .tcp
        .set_write_timeout(Some(Duration::from_secs(5)))?;
    tls.sock.tcp.set_nonblocking(true)?;
    Ok((Framed::new_with_leftover(tls, rest), result))
}

// Bottom-up planar RDP6 tiles. Even a noisy tile fits a single FastPath update.
#[derive(Default)]
struct Tiles {
    pixels: Vec<u8>,
    compressed: Vec<u8>,
    packet: Vec<u8>,
}
impl Tiles {
    fn send(&mut self, frame: &[u32], r: Rect, out: &mut impl Write) -> Result<()> {
        let r = r.intersect(&Rect::new(0, 0, WIDTH.into(), HEIGHT.into()));
        if r.is_empty() {
            return Ok(());
        }
        let right = (r.right() + 3) & !3;
        self.compressed.resize(16320, 0);
        for y in (r.y..r.bottom()).step_by(32) {
            let h = (r.bottom() - y).min(32);
            for x in (r.x & !3..right).step_by(128) {
                let w = (right - x).min(128);
                self.pixels.clear();
                for row in (y..y + h).rev() {
                    let at = (row * i32::from(WIDTH) + x) as usize;
                    for p in &frame[at..at + w as usize] {
                        self.pixels.extend_from_slice(&p.to_le_bytes());
                    }
                }
                let mut encoder = BitmapStreamEncoder::new(w as usize, h as usize);
                let n = encoder
                    .encode_bitmap::<BgrAChannels>(&self.pixels, &mut self.compressed, true)
                    .or_else(|_| {
                        encoder.encode_bitmap::<BgrAChannels>(
                            &self.pixels,
                            &mut self.compressed,
                            false,
                        )
                    })?;
                let tile = BitmapData {
                    rectangle: InclusiveRectangle {
                        left: x as u16,
                        top: y as u16,
                        right: (x + w - 1) as u16,
                        bottom: (y + h - 1) as u16,
                    },
                    width: w as u16,
                    height: h as u16,
                    bits_per_pixel: 32,
                    compression_flags: Compression::BITMAP_COMPRESSION
                        | Compression::NO_BITMAP_COMPRESSION_HDR,
                    compressed_data_header: None,
                    bitmap_data: &self.compressed[..n],
                };
                let bytes = encode_vec(&BitmapUpdateData {
                    rectangles: vec![tile],
                })?;
                let mut fragments = UpdateFragmenter::new(UpdateCode::Bitmap, bytes);
                self.packet.resize(fragments.size_hint(), 0);
                while let Some(n) = fragments.next(&mut self.packet) {
                    out.write_all(&self.packet[..n])?;
                }
            }
        }
        Ok(())
    }
}

// There is one immutable account per listener. Only a successful, fresh
// CredSSP exchange for that account may reach the retained desktop.
struct Session<'a> {
    config: &'a Config,
    desktop: Option<Desktop>,
}
impl<'a> Session<'a> {
    fn new(config: &'a Config) -> Self {
        Self {
            config,
            desktop: None,
        }
    }
    fn connect(&mut self, tcp: TcpStream, managed: bool) -> Result<()> {
        let (wire, connected) = accept(tcp, self.config)?;
        if managed && stopped()? {
            return Ok(());
        }
        if self.desktop.is_none() {
            self.desktop = Some(Desktop::open()?);
        }
        let desk = self.desktop.as_mut().unwrap();
        if managed {
            crate::progress(b'C');
        }
        let result = run(wire, connected, desk, managed);
        desk.detach();
        if desk.quit() {
            self.desktop = None;
        }
        result
    }
    fn wait(&mut self, listener: &TcpListener, managed: bool) -> io::Result<bool> {
        if let Some(desk) = &mut self.desktop {
            if managed {
                crate::progress(b'P');
            }
            loop {
                if managed && stopped()? {
                    return Ok(false);
                }
                desk.draw(false);
                let ready = desk.service(listener, Duration::from_millis(33))?;
                if desk.quit() {
                    self.desktop = None;
                    break;
                }
                if ready {
                    return Ok(true);
                }
            }
        }
        if managed {
            crate::progress(b'L');
        }
        let mut fds = vec![PollFd::new(listener.as_fd(), true, false)];
        if managed {
            fds.push(PollFd::new(io::stdin().as_fd(), true, false));
        }
        loop {
            wait(&mut fds, None)?;
            if managed && fds[1].readable() {
                return Ok(false);
            }
            if fds[0].readable() {
                return Ok(true);
            }
        }
    }
}

// A new transport gets its own compression state, channels and full frame.
fn run(
    mut wire: Framed<Transport>,
    mut connected: auth::AcceptorResult,
    desk: &mut Desktop,
    managed: bool,
) -> Result<()> {
    let mut stage = ServerActiveStageBuilder::new(
        connected.static_channels.take().context("channels")?,
        connected.user_channel_id,
        connected.io_channel_id,
    )
    .build();
    let mut tiles = Tiles::default();
    let mut redraw = true;
    let mut suppressed = false;
    let mut next = Instant::now();
    loop {
        let mut pending = true;
        for _ in 0..48 {
            let (action, packet) = match wire.read_pdu() {
                Ok(frame) => frame,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                    pending = false;
                    break;
                }
                Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(()),
                Err(e) => return Err(e.into()),
            };
            for out in stage.process(
                action,
                &packet,
                MonotonicInstant::from_millis(meecho_sys::now() / 1000),
            )? {
                match out {
                    Output::Disconnect => return Ok(()),
                    Output::Mouse(e) => desk.mouse(e),
                    Output::Keyboard(e) => desk.keyboard(e),
                    Output::DisplaySuppressed(v) => {
                        suppressed = v;
                        redraw = true;
                    }
                    Output::Redraw(_) => redraw = true,
                    Output::ResponseFrame(frame) => {
                        let tls = wire.get_inner_mut().0;
                        tls.sock.tcp.set_nonblocking(false)?;
                        tls.write_all(&frame)?;
                        tls.sock.tcp.set_nonblocking(true)?;
                    }
                    _ => {}
                }
            }
        }
        if desk.quit() || (managed && stopped()?) {
            return Ok(());
        }
        if next <= Instant::now() {
            next = Instant::now() + Duration::from_millis(33);
            let damage = desk.draw(redraw);
            if !suppressed && !damage.is_empty() {
                let tls = wire.get_inner_mut().0;
                tls.sock.tcp.set_nonblocking(false)?;
                let mut out = io::BufWriter::with_capacity(32768, tls);
                for &r in damage.rects() {
                    tiles.send(&desk.pixels, r, &mut out)?;
                }
                out.flush()?;
                out.get_ref().sock.tcp.set_nonblocking(true)?;
                redraw = false;
            }
        }
        let wait = if pending {
            Duration::ZERO
        } else {
            next.saturating_duration_since(Instant::now())
        };
        desk.service(&wire.get_inner().0.sock.tcp, wait)?;
    }
}

fn stopped() -> io::Result<bool> {
    let mut pipe = [PollFd::new(io::stdin().as_fd(), true, false)];
    wait(&mut pipe, Some(Duration::ZERO))?;
    Ok(pipe[0].readable())
}

pub fn serve(managed: bool) -> Result<()> {
    let args: Vec<_> = std::env::args().skip(2).collect();
    let [bind, cert, key, account] = args.as_slice() else {
        bail!("usage: rdp --serve IP:PORT CERT.pem KEY.pem ACCOUNT")
    };
    ensure!(
        meecho_sys::socket::effective_uid() != 0,
        "Run as a dedicated, unprivileged desktop user"
    );
    let addr = bind.parse::<SocketAddr>()?;
    ensure!(
        !addr.ip().is_unspecified() && addr.port() != 0,
        "Choose a specific interface and port"
    );
    let cfg = Config::load(cert, key, account)?;
    if managed {
        crate::progress(b'B');
    }
    let listener = TcpListener::bind(addr)?;
    listener.set_nonblocking(true)?;
    if !managed {
        eprintln!("RDP listening on {}", listener.local_addr()?);
    }
    let mut session = Session::new(&cfg);
    while session.wait(&listener, managed)? {
        let tcp = match listener.accept() {
            Ok((tcp, _)) => tcp,
            Err(e)
                if matches!(
                    e.kind(),
                    io::ErrorKind::WouldBlock | io::ErrorKind::ConnectionAborted
                ) =>
            {
                continue;
            }
            Err(e) => return Err(e.into()),
        };
        if session.connect(tcp, managed).is_err() {
            if managed {
                crate::progress(b'F');
                let mut pipe = [PollFd::new(io::stdin().as_fd(), true, false)];
                wait(&mut pipe, Some(Duration::from_secs(2)))?;
                if pipe[0].readable() {
                    return Ok(());
                }
            } else {
                eprintln!("RDP connection refused or interrupted");
                std::thread::sleep(Duration::from_secs(2));
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{profile::Profile, protocol};
    use ironrdp::input::{Database, MousePosition, Operation};
    #[test]
    fn a_slow_stranger_is_cut_off() -> Result<()> {
        let listener = TcpListener::bind("127.0.0.1:0")?;
        let mut peer = TcpStream::connect(listener.local_addr()?)?;
        let start = Instant::now();
        let mut socket = Socket {
            tcp: listener.accept()?.0,
            deadline: Some(start + Duration::from_millis(400)),
        };
        let drip = std::thread::spawn(move || {
            while peer.write_all(b"x").is_ok() && start.elapsed() < Duration::from_secs(5) {
                std::thread::sleep(Duration::from_millis(50));
            }
        });
        let mut byte = [0];
        while socket.read(&mut byte).is_ok_and(|n| n == 1) {}
        assert!(start.elapsed() < Duration::from_secs(2));
        drop(socket);
        drip.join().unwrap();
        Ok(())
    }
    #[test]
    #[ignore = "MEECHO_RDP_CA and RDP_FIXTURES with test.pem, test.key and account"]
    fn round_trip() -> Result<()> {
        let dir = std::env::var("RDP_FIXTURES")?;
        let cfg = Config::load(
            &format!("{dir}/test.pem"),
            &format!("{dir}/test.key"),
            &format!("{dir}/account"),
        )?;
        let listener = TcpListener::bind("127.0.0.1:0")?;
        let mut profile = Profile {
            name: "Loopback".into(),
            address: listener.local_addr()?.to_string(),
            user: cfg.user.clone(),
            ..Default::default()
        };
        let secret = cfg.password.clone();
        let server = std::thread::spawn(move || -> Result<()> {
            let mut session = Session::new(&cfg);
            for _ in 0..2 {
                assert!(session.connect(listener.accept()?.0, false).is_err());
                assert!(session.desktop.is_none());
            }
            // Normal close, a rejected login, TCP loss and a final clean close.
            for connection in 0..4 {
                assert!(session.wait(&listener, false)?);
                let (socket, _) = listener.accept()?;
                socket.set_nonblocking(true)?; // inherited on BSD
                let result = session.connect(socket, false);
                if connection == 1 {
                    assert!(result.is_err());
                } else if connection != 2 {
                    result?;
                }
                assert!(session.desktop.is_some());
            }
            Ok(())
        });
        profile.login_screen = true;
        assert!(protocol::connect(&profile, Default::default(), |_| {}).is_err());
        profile.login_screen = false;
        assert!(protocol::connect(&profile, Default::default(), |_| {}).is_err());
        let mut expected = Desktop::open()?;
        for round in 0..3 {
            if round == 1 {
                assert!(protocol::connect(&profile, Default::default(), |_| {}).is_err());
            }
            let mut s = protocol::connect(&profile, secret.clone(), |_| {})?;
            let until = Instant::now() + Duration::from_secs(10);
            let mut moved = false;
            let mut cursor = false;
            let (x, y) = (82 + round * 30, 61 + round * 10);
            while Instant::now() < until && !s.done {
                s.pump()?;
                if let Some(r) = s.damage.take() {
                    if !moved && r.bottom() >= HEIGHT as i32 && r.right() >= WIDTH as i32 {
                        expected.draw(true);
                        let mismatch = s
                            .image
                            .data()
                            .as_chunks::<4>()
                            .0
                            .iter()
                            .zip(expected.pixels.iter())
                            .position(|(bgra, p)| {
                                u32::from_le_bytes(*bgra) & 0xffffff != p & 0xffffff
                            });
                        // The first tile of the last row already reaches
                        // both edges: the others may be still to come.
                        if mismatch.is_some() {
                            continue;
                        }
                        expected.mouse(ironrdp_server_session::MouseEvent::Move { x, y });
                        let ops = [Operation::MouseMove(MousePosition { x, y })];
                        s.input(&Database::new().apply(ops))?;
                        moved = true;
                    } else if moved && r.has(x.into(), y.into()) {
                        cursor = true;
                        break;
                    }
                }
                std::thread::sleep(Duration::from_millis(3));
            }
            ensure!(
                moved && cursor,
                "No exact frame or no mouse update on connection {round}"
            );
            if round != 1 {
                s.close();
            }
        }
        server.join().unwrap()
    }
}
