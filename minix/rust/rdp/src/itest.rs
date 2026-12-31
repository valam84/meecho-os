use super::*;
#[test]
#[ignore = "requires a local TLS-only xrdp login screen and MEECHO_RDP_CA"]
fn xrdp() -> anyhow::Result<()> {
    let p = profile::Profile {
        address: "127.0.0.1:33990".into(),
        name: "Test".into(),
        login_screen: true,
        ..Default::default()
    };
    let mut conn = protocol::connect(&p, Default::default(), |_| {})?;
    let until = std::time::Instant::now() + std::time::Duration::from_secs(10);
    while std::time::Instant::now() < until && !conn.done {
        conn.pump()?;
        if conn.damage.is_some()
            && conn
                .image
                .data()
                .as_chunks::<4>()
                .0
                .iter()
                .any(|p| p[0] != p[2])
        {
            conn.close();
            return Ok(());
        }
        std::thread::sleep(std::time::Duration::from_millis(10));
    }
    anyhow::bail!("no login screen");
}

#[test]
#[ignore = "requires local TLS-only xrdp and MEECHO_RDP_CA pointing to an unrelated CA"]
fn untrusted() {
    let p = profile::Profile {
        address: "127.0.0.1:33990".into(),
        name: "Test".into(),
        login_screen: true,
        ..Default::default()
    };
    let mut last = 0;
    let result = protocol::connect(&p, Default::default(), |stage| last = stage);
    assert_eq!(last, b'T');
    assert!(
        result
            .err()
            .is_some_and(|e| e.to_string().contains("UnknownIssuer"))
    );
}
