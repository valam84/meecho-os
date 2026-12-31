// SPDX-License-Identifier: BSD-2-Clause
//! One TLS transport and one decoder per remote desktop, owned by the worker.
use crate::profile::{Profile, SIZES};
use anyhow::{Context, Result, bail, ensure};
use ironrdp::{
    connector::{
        self, ClientConnector, Credentials, DesktopSize, Sequence,
        connection_activation::{ConnectionActivationFactory, ConnectionActivationState},
        sspi,
    },
    core::WriteBuf,
    graphics::image_processing::PixelFormat,
    pdu::{
        gcc,
        nego::SecurityProtocol,
        rdp::{capability_sets::MajorPlatformType, client_info::CompressionType},
    },
    session::{ActiveStage, ActiveStageBuilder, ActiveStageOutput as Output, image::DecodedImage},
};
use ironrdp_blocking as wire;
use meecho_raster::Rect;
use rustls::{ClientConfig, ClientConnection, RootCertStore, StreamOwned};
use std::{
    fs::File,
    io::{self, BufReader, Write},
    net::{TcpStream, ToSocketAddrs},
    os::fd::AsFd,
    time::{Duration, Instant},
};
use x509_cert::der::Decode;
use zeroize::Zeroizing;

type Transport = StreamOwned<ClientConnection, TcpStream>;

// The client connects only to the selected PC. Do not follow referrals or
// issue network requests to a KDC supplied by a remote peer.
struct NoReferral;
impl sspi::network_client::NetworkClient for NoReferral {
    fn send(&self, _: &sspi::generator::NetworkRequest) -> sspi::Result<Vec<u8>> {
        Err(sspi::Error::new(
            sspi::ErrorKind::UnsupportedFunction,
            "External KDC unavailable",
        ))
    }
}

#[allow(deprecated)]
fn settings(p: &Profile, secret: String) -> connector::Config {
    let (width, height) = SIZES[p.size];
    let (domain, user) = p
        .user
        .split_once('\\')
        .map_or((None, p.user.as_str()), |(d, u)| (Some(d.to_string()), u));
    connector::Config {
        client_name: "MEECHO".into(),
        client_build: 0,
        platform: MajorPlatformType::UNIX,
        credentials: Credentials::UsernamePassword {
            username: user.into(),
            password: secret,
        },
        domain,
        autologon: !p.login_screen,
        enable_credssp: !p.login_screen,
        enable_tls: p.login_screen,
        enable_standard_rdp_security: false,
        desktop_size: DesktopSize { width, height },
        desktop_scale_factor: 0,
        desktop_orientation: None,
        desktop_physical_size: None,
        monitor_layout: None,
        device_scale_factor: None,
        monitor_extended_layout: None,
        keyboard_type: gcc::KeyboardType::IBM_ENHANCED,
        keyboard_functional_keys_count: 12,
        keyboard_subtype: 0,
        keyboard_layout: 0x409,
        ime_file_name: String::new(),
        enable_server_pointer: false,
        pointer_software_rendering: false,
        relative_mouse_input: false,
        connection_type: gcc::ConnectionType::BroadbandHigh,
        rdp_version: gcc::RdpVersion::V5_PLUS,
        compression_type: Some(CompressionType::Rdp61),
        bitmap: None,
        performance_flags: Default::default(),
        enable_audio_capture: false,
        enable_audio_playback: false,
        redirect_multiple_audio_devices: false,
        audio_playback_mode: None,
        remote_application_mode: false,
        rail_support_level: ironrdp::pdu::rdp::capability_sets::RailSupportLevel::empty(),
        timezone_info: Default::default(),
        dynamic_time_zone: None,
        license_cache: None,
        support_dyn_vc_gfx_protocol: false,
        multitransport_flags: None,
        hardware_id: None,
        alternate_shell: String::new(),
        client_dir: String::new(),
        work_dir: String::new(),
        dig_product_id: String::new(),
        request_data: None,
    }
}

#[allow(deprecated)] // ring has a freestanding x86_64 build for MEECHO.
fn tls(stream: TcpStream, host: &str) -> Result<(Transport, Vec<u8>)> {
    let ca = std::env::var_os("MEECHO_RDP_CA").unwrap_or_else(|| {
        if cfg!(target_os = "netbsd") {
            "/etc/openssl/cert.pem"
        } else {
            "/etc/ssl/certs/ca-certificates.crt"
        }
        .into()
    });
    let mut roots = RootCertStore::empty();
    let mut pem = BufReader::new(File::open(ca)?);
    for cert in rustls_pemfile::certs(&mut pem) {
        roots.add(cert?)?;
    }
    ensure!(!roots.is_empty(), "Empty CA store");
    let mut cfg =
        ClientConfig::builder_with_provider(rustls::crypto::ring::default_provider().into())
            .with_safe_default_protocol_versions()?
            .with_root_certificates(roots)
            .with_no_client_auth();
    // TLS session resumption is not compatible with every CredSSP endpoint.
    cfg.resumption = rustls::client::Resumption::disabled();
    let conn = ClientConnection::new(cfg.into(), host.to_owned().try_into()?)?;
    let mut stream = StreamOwned::new(conn, stream);
    while stream.conn.is_handshaking() {
        stream.conn.complete_io(&mut stream.sock)?;
    }
    let der = stream
        .conn
        .peer_certificates()
        .and_then(|c| c.first())
        .context("No peer certificate")?;
    let cert = x509_cert::Certificate::from_der(der)?;
    let key = cert
        .tbs_certificate()
        .subject_public_key_info()
        .subject_public_key
        .as_bytes()
        .context("Invalid subject key")?
        .to_vec();
    Ok((stream, key))
}

fn screen(size: DesktopSize) -> Result<DecodedImage> {
    let (w, h) = (size.width, size.height);
    ensure!(
        w > 0 && h > 0 && w <= 4096 && h <= 4096 && u32::from(w) * u32::from(h) <= 4096 * 2160,
        "Unsupported desktop size"
    );
    Ok(DecodedImage::new(PixelFormat::BgrA32, w, h))
}

pub struct Remote {
    framed: wire::Framed<Transport>,
    stage: ActiveStage,
    activation: ConnectionActivationFactory,
    pub image: DecodedImage,
    pub damage: Option<Rect>,
    pub done: bool,
}

pub fn connect(
    p: &Profile,
    mut secret: Zeroizing<String>,
    mut status: impl FnMut(u8),
) -> Result<Remote> {
    p.validate()?;
    ensure!(
        !p.login_screen || secret.is_empty(),
        "No password in interactive TLS mode"
    );
    let (host, port) = p.endpoint()?;
    status(b'D');
    let addresses = (&*host, port).to_socket_addrs()?;
    let mut socket = None;
    for addr in addresses.take(4) {
        if let Ok(s) = TcpStream::connect_timeout(&addr, Duration::from_secs(6)) {
            socket = Some(s);
            break;
        }
    }
    let s = socket.context("TCP connect")?;
    s.set_nodelay(true)?;
    s.set_read_timeout(Some(Duration::from_secs(15)))?;
    s.set_write_timeout(Some(Duration::from_secs(5)))?;
    let mut handshake =
        ClientConnector::new(settings(p, std::mem::take(&mut secret)), s.local_addr()?);
    let mut raw = wire::Framed::new(s);
    status(b'N');
    let upgrade = wire::connect_begin(&mut raw, &mut handshake)?;
    let connector::ClientConnectorState::EnhancedSecurityUpgrade { selected_protocol } =
        &handshake.state
    else {
        bail!("TLS required")
    };
    ensure!(
        if p.login_screen {
            *selected_protocol == SecurityProtocol::SSL
        } else {
            selected_protocol.intersects(SecurityProtocol::HYBRID | SecurityProtocol::HYBRID_EX)
        },
        "Unexpected RDP security mode"
    );
    let (tcp, extra) = raw.into_inner();
    ensure!(extra.is_empty(), "Data before TLS handshake");
    status(b'T');
    let (secure, key) = tls(tcp, &host)?;
    let upgraded = wire::mark_as_upgraded(upgrade, &mut handshake);
    ensure!(
        p.login_screen || handshake.should_perform_credssp(),
        "NLA required"
    );
    let mut framed = wire::Framed::new(secure);
    status(b'A');
    let session = wire::connect_finalize(
        upgraded,
        handshake,
        &mut framed,
        &mut NoReferral,
        host.into(),
        key,
        None,
    )?
    .into_connected()?;
    let image = screen(session.desktop_size)?;
    let stage = ActiveStageBuilder {
        static_channels: session.static_channels,
        user_channel_id: session.user_channel_id,
        io_channel_id: session.io_channel_id,
        share_id: session.share_id,
        message_channel_id: session.message_channel_id,
        compression_type: session.compression_type,
        enable_server_pointer: session.enable_server_pointer,
        pointer_software_rendering: session.pointer_software_rendering,
    }
    .build();
    framed.get_inner().0.sock.set_nonblocking(true)?;
    Ok(Remote {
        framed,
        stage,
        image,
        activation: session.activation_factory,
        damage: None,
        done: false,
    })
}

impl Remote {
    pub fn socket(&self) -> &TcpStream {
        &self.framed.get_inner().0.sock
    }
    pub fn size(&self) -> (i32, i32) {
        (self.image.width().into(), self.image.height().into())
    }
    fn reactivate(&mut self) -> Result<()> {
        let mut seq = self.activation.create();
        let mut buf = WriteBuf::new();
        self.socket().set_nonblocking(false)?;
        for _ in 0..64 {
            if let ConnectionActivationState::Finalized {
                desktop_size,
                share_id,
                enable_server_pointer,
                pointer_software_rendering,
                static_channel_chunk_size,
                ..
            } = seq.connection_activation_state()
            {
                ensure!(
                    self.stage.reactivate(
                        seq.io_channel_id(),
                        seq.user_channel_id(),
                        share_id,
                        enable_server_pointer,
                        pointer_software_rendering,
                        static_channel_chunk_size
                    ),
                    "Invalid activation"
                );
                self.image = screen(desktop_size)?;
                let (w, h) = self.size();
                self.damage = Some(Rect::new(0, 0, w, h));
                self.socket().set_nonblocking(true)?;
                return Ok(());
            }
            buf.clear();
            let reply = match seq.next_pdu_hint() {
                Some(hint) => {
                    let packet = self.framed.read_by_hint(hint)?;
                    seq.step(&packet, self.framed.last_read_at(), &mut buf)?
                }
                None => seq.step_no_input(&mut buf)?,
            };
            if let Some(n) = reply.size() {
                self.framed.write_all(&buf[..n])?;
            }
        }
        bail!("Too many activation steps")
    }

    fn output(&mut self, outputs: Vec<Output>) -> Result<()> {
        for out in outputs {
            match out {
                Output::ResponseFrame(frame) => {
                    // Never retry a partially accepted TLS record. A stalled peer
                    // has a bounded write timeout, in this session process only.
                    self.socket().set_nonblocking(false)?;
                    self.framed.write_all(&frame)?;
                    self.framed.get_inner_mut().0.flush()?;
                    self.socket().set_nonblocking(true)?;
                }
                Output::GraphicsUpdate(r) => {
                    let d = Rect::new(
                        r.left.into(),
                        r.top.into(),
                        i32::from(r.right) - i32::from(r.left) + 1,
                        i32::from(r.bottom) - i32::from(r.top) + 1,
                    );
                    self.damage = Some(self.damage.map_or(d, |old| old.union(&d)));
                }
                Output::Terminate(_) => {
                    self.done = true;
                    break;
                }
                Output::DeactivateAll => self.reactivate()?,
                _ => {}
            }
        }
        Ok(())
    }
    // Limit each batch so a busy peer cannot starve local input or painting.
    pub fn pump(&mut self) -> Result<bool> {
        for _ in 0..48 {
            let (action, data) = match self.framed.read_pdu() {
                Ok(p) => p,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => return Ok(false),
                Err(e) => return Err(e.into()),
            };
            let outputs =
                self.stage
                    .process(&mut self.image, action, &data, self.framed.last_read_at())?;
            self.output(outputs)?;
            if self.done {
                return Ok(false);
            }
        }
        Ok(true)
    }
    pub fn input(
        &mut self,
        events: &[ironrdp::pdu::input::fast_path::FastPathInputEvent],
    ) -> Result<()> {
        let out = self.stage.process_fastpath_input(&mut self.image, events)?;
        self.output(out)
    }
    // Allow the server to answer ShutdownRequest. IronRDP generates the
    // disconnect ultimatum on ShutdownDenied. Never restart activation or
    // wait indefinitely for a peer that ignores the shutdown request.
    fn shutdown(&mut self) -> Result<()> {
        self.output(self.stage.graceful_shutdown()?)?;
        let deadline = Instant::now() + Duration::from_millis(300);
        while Instant::now() < deadline {
            let (action, data) = match self.framed.read_pdu() {
                Ok(pdu) => pdu,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                    let mut fds = [meecho_sys::PollFd::new(self.socket().as_fd(), true, false)];
                    meecho_sys::wait(
                        &mut fds,
                        Some(deadline.saturating_duration_since(Instant::now())),
                    )?;
                    continue;
                }
                Err(e) => return Err(e.into()),
            };
            // Once our ultimatum is sent, drain the peer's final packets
            // until EOF so closing the socket does not reset the TLS stream.
            if self.done {
                continue;
            }
            let outputs =
                self.stage
                    .process(&mut self.image, action, &data, self.framed.last_read_at())?;
            if outputs.iter().any(|o| matches!(o, Output::Terminate(_))) {
                self.output(outputs)?;
            }
        }
        Ok(())
    }
    pub fn close(&mut self) {
        let _ = self.shutdown();
        let stream = self.framed.get_inner_mut().0;
        stream.conn.send_close_notify();
        let _ = stream.flush();
    }
}
