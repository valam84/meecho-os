//! Rust's standard library on MEECHO, asked for what the graphics stack and
//! ordinary programs lean on.  One line per check; the last says how many
//! failed.  Built and run by port/test/rust/run.sh.

use std::collections::HashMap;
use std::io::{self, BufRead, BufReader, Read, Seek, SeekFrom, Write};
use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::os::unix::net::{UnixDatagram, UnixListener, UnixStream};
use std::os::unix::process::ExitStatusExt;
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use std::{env, fs, thread};

type Res = Result<(), String>;

macro_rules! same {
    ($a:expr, $b:expr) => {
        match (&$a, &$b) {
            (a, b) if a != b => {
                return Err(format!("line {}: {:?}, wanted {:?}", line!(), a, b));
            }
            _ => {}
        }
    };
}

fn e<T: std::fmt::Display>(x: T) -> String {
    x.to_string()
}

fn dir() -> PathBuf {
    env::temp_dir().join(format!("stdtest.{}", std::process::id()))
}

fn args_env() -> Res {
    same!(env::args().nth(1).as_deref(), Some("a b"));
    same!(env::var("STDTEST").as_deref(), Ok("yes"));
    same!(env::var_os("NO_SUCH_THING"), None);
    Ok(())
}

fn alloc() -> Res {
    let mut m = HashMap::new();
    for i in 0..20000u64 {
        m.insert(i, vec![i as u8; (i % 97) as usize]);
    }
    let n: usize = m.values().map(|v| v.len()).sum();
    same!(n, (0..20000usize).map(|i| i % 97).sum::<usize>());
    #[repr(align(4096))]
    struct Page([u8; 4096]);
    let p = Box::new(Page([7; 4096]));
    same!(&*p as *const Page as usize % 4096, 0);
    same!(p.0[4095], 7);
    Ok(())
}

fn float() -> Res {
    same!(format!("{:.6} {:e}", 2f64.sqrt(), 1.5e300), "1.414214 1.5e300");
    same!("0.1".parse::<f64>().map_err(e)?.sin(), 0.09983341664682815);
    Ok(())
}

fn files() -> Res {
    let d = dir();
    fs::create_dir(&d).map_err(e)?;
    let p = d.join("имя файла");
    let mut f = fs::File::options()
        .read(true)
        .write(true)
        .create_new(true)
        .open(&p)
        .map_err(e)?;
    f.write_all(b"one\ntwo\nthree\n").map_err(e)?;
    f.seek(SeekFrom::Start(4)).map_err(e)?;
    let mut s = String::new();
    f.read_to_string(&mut s).map_err(e)?;
    same!(s, "two\nthree\n");
    f.set_len(3).map_err(e)?;
    let m = f.metadata().map_err(e)?;
    same!((m.len(), m.is_file(), m.nlink(), m.uid()), (3, true, 1, 0));
    let age = SystemTime::now().duration_since(m.modified().map_err(e)?);
    same!(age.map_err(e)?.as_secs() < 5, true);
    fs::set_permissions(&p, fs::Permissions::from_mode(0o640)).map_err(e)?;
    same!(fs::metadata(&p).map_err(e)?.mode() & 0o7777, 0o640);
    fs::hard_link(&p, d.join("b")).map_err(e)?;
    std::os::unix::fs::symlink("b", d.join("c")).map_err(e)?;
    same!(fs::read_link(d.join("c")).map_err(e)?, PathBuf::from("b"));
    same!(fs::read(d.join("c")).map_err(e)?, b"one");
    same!(fs::copy(&p, d.join("d")).map_err(e)?, 3);
    fs::rename(d.join("d"), d.join("e")).map_err(e)?;
    fs::create_dir_all(d.join("x/y/z")).map_err(e)?;
    fs::write(d.join("x/y/f"), "q").map_err(e)?;
    let mut names: Vec<_> = fs::read_dir(&d)
        .map_err(e)?
        .map(|x| {
            let x = x.unwrap();
            let t = x.file_type().unwrap();
            let k = if t.is_dir() { "/" } else if t.is_symlink() { "@" } else { "" };
            x.file_name().into_string().unwrap() + k
        })
        .collect();
    names.sort();
    same!(names, ["b", "c@", "e", "x/", "имя файла"]);
    same!(d.join("x/../c").canonicalize().map_err(e)?.ends_with("b"), true);
    fs::remove_dir_all(&d).map_err(e)?;
    same!(d.exists(), false);
    same!(fs::File::open(&p).unwrap_err().kind(), io::ErrorKind::NotFound);
    Ok(())
}

fn process() -> Res {
    let o = Command::new("sh")
        .args(["-c", "echo out $X; echo err >&2; pwd; exit 3"])
        .env("X", "5")
        .current_dir("/usr")
        .output()
        .map_err(e)?;
    same!(o.status.code(), Some(3));
    same!(String::from_utf8_lossy(&o.stdout), "out 5\n/usr\n");
    same!(o.stderr, b"err\n");
    let mut c = Command::new("cat")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(e)?;
    c.stdin.take().unwrap().write_all(b"through\n").map_err(e)?;
    let mut s = String::new();
    BufReader::new(c.stdout.take().unwrap()).read_line(&mut s).map_err(e)?;
    same!(s, "through\n");
    same!(c.wait().map_err(e)?.success(), true);
    let mut c = Command::new("sleep").arg("60").spawn().map_err(e)?;
    c.kill().map_err(e)?;
    same!(c.wait().map_err(e)?.signal(), Some(9));
    let none = Command::new("/no/such/program").spawn();
    same!(none.unwrap_err().kind(), io::ErrorKind::NotFound);
    Ok(())
}

fn sockets() -> Res {
    let p = env::temp_dir().join(format!("stdtest.s{}", std::process::id()));
    let l = UnixListener::bind(&p).map_err(e)?;
    let mut a = UnixStream::connect(&p).map_err(e)?;
    let (mut b, _) = l.accept().map_err(e)?;
    a.write_all(b"ping").map_err(e)?;
    let mut buf = [0; 4];
    b.read_exact(&mut buf).map_err(e)?;
    same!(&buf, b"ping");
    b.set_nonblocking(true).map_err(e)?;
    same!(b.read(&mut buf).unwrap_err().kind(), io::ErrorKind::WouldBlock);
    drop(a);
    same!(b.read(&mut buf).map_err(e)?, 0);
    same!(b.write(&buf).unwrap_err().kind(), io::ErrorKind::BrokenPipe);
    fs::remove_file(&p).map_err(e)?;
    // No pair() of datagram sockets: the system's uds has none.
    let y = UnixDatagram::bind(&p).map_err(e)?;
    UnixDatagram::unbound().map_err(e)?.send_to(b"abc", &p).map_err(e)?;
    same!(y.recv(&mut buf).map_err(e)?, 3);
    fs::remove_file(&p).map_err(e)?;
    let l = std::net::TcpListener::bind("127.0.0.1:0").map_err(e)?;
    let mut a = std::net::TcpStream::connect(l.local_addr().map_err(e)?).map_err(e)?;
    let (mut b, _) = l.accept().map_err(e)?;
    a.set_nodelay(true).map_err(e)?;
    a.write_all(b"tcp!").map_err(e)?;
    b.read_exact(&mut buf).map_err(e)?;
    same!(&buf, b"tcp!");
    Ok(())
}

fn time() -> Res {
    let t = Instant::now();
    thread::sleep(Duration::from_millis(200));
    let d = t.elapsed();
    same!((190..400).contains(&d.as_millis()), true);
    same!(SystemTime::now().duration_since(UNIX_EPOCH).is_ok(), true);
    let mut last = Instant::now();
    let (from, mut steps) = (last, 0);
    while from.elapsed() < Duration::from_millis(50) {
        let now = Instant::now();
        same!(now >= last, true);
        steps += (now > last) as u32;
        last = now;
    }
    println!("      the clock moved {steps} times in 50 ms");
    Ok(())
}

fn sync() -> Res {
    use std::sync::{Condvar, LazyLock, Mutex, RwLock, mpsc};
    static L: LazyLock<Mutex<u32>> = LazyLock::new(|| Mutex::new(5));
    *L.lock().unwrap() += 1;
    same!(*L.lock().unwrap(), 6);
    same!(*RwLock::new(3).read().unwrap(), 3);
    let (c, t) = (Condvar::new(), Instant::now());
    let g = L.lock().unwrap();
    let r = c.wait_timeout(g, Duration::from_millis(100)).unwrap();
    same!((r.1.timed_out(), t.elapsed().as_millis() >= 80), (true, true));
    let (tx, rx) = mpsc::channel();
    tx.send(1).unwrap();
    same!(rx.recv(), Ok(1));
    Ok(())
}

thread_local!(static T: std::cell::RefCell<Vec<u8>> = const { std::cell::RefCell::new(Vec::new()) });

fn threads() -> Res {
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::{Arc, Barrier, Condvar, Mutex, mpsc};
    same!(thread::spawn(|| 5).join().unwrap(), 5);
    let named = thread::Builder::new().name("work".into()).stack_size(1 << 20);
    let h = named.spawn(|| thread::current().name().map(String::from)).map_err(e)?;
    same!(h.join().unwrap().as_deref(), Some("work"));

    // One sleeps in the system, another goes on.
    let (mut a, b) = UnixStream::pair().map_err(e)?;
    let h = thread::spawn(move || BufReader::new(b).lines().next().unwrap().unwrap());
    thread::sleep(Duration::from_millis(50));
    a.write_all(b"awake\n").map_err(e)?;
    same!(h.join().unwrap(), "awake");

    // Everything a program of several threads leans on, at once: the heap,
    // a lock, a counter, a barrier, thread-local storage.
    let (sum, hits) = (Mutex::new(0u64), AtomicUsize::new(0));
    let gate = Barrier::new(8);
    thread::scope(|s| {
        for t in 0..8u64 {
            let (sum, hits, gate) = (&sum, &hits, &gate);
            s.spawn(move || {
                T.with_borrow_mut(|v| v.push(t as u8));
                gate.wait();
                for i in 0..500u64 {
                    let v: Vec<u64> = (0..i % 50).collect();
                    *sum.lock().unwrap() += v.iter().sum::<u64>();
                    hits.fetch_add(1, Ordering::Relaxed);
                }
                assert_eq!(T.with_borrow(|v| v.clone()), [t as u8]);
            });
        }
    });
    let one: u64 = (0..500u64).map(|i| (0..i % 50).sum::<u64>()).sum();
    same!((*sum.lock().unwrap(), hits.into_inner()), (8 * one, 4000));

    let (tx, rx) = mpsc::sync_channel(4);
    let hs: Vec<_> = (0..4)
        .map(|_| {
            let tx = tx.clone();
            thread::spawn(move || (0..200u32).for_each(|i| tx.send(i).unwrap()))
        })
        .collect();
    drop(tx);
    same!(rx.iter().map(u64::from).sum::<u64>(), 4 * 19900);
    hs.into_iter().for_each(|h| h.join().unwrap());

    let p = Arc::new((Mutex::new(false), Condvar::new()));
    let q = p.clone();
    let h = thread::spawn(move || {
        *q.0.lock().unwrap() = true;
        q.1.notify_one();
        thread::park();
    });
    drop(p.1.wait_while(p.0.lock().unwrap(), |on| !*on).unwrap());
    h.thread().unpark();
    h.join().unwrap();
    println!("      {} processors", thread::available_parallelism().map_err(e)?);
    Ok(())
}

fn tls() -> Res {
    T.with_borrow_mut(|v| v.push(9));
    same!(T.with_borrow(|v| v.clone()), [9]);
    Ok(())
}

fn panics() -> Res {
    let me = env::current_exe().or_else(|_| fs::canonicalize(env::args().next().unwrap())).map_err(e)?;
    let o = Command::new(me).arg("panic").output().map_err(e)?;
    same!(o.status.signal(), Some(6));
    let t = String::from_utf8_lossy(&o.stderr);
    same!(t.contains("panicked at") && t.contains("on purpose"), true);
    Ok(())
}

fn main() {
    if env::args().nth(1).as_deref() == Some("panic") {
        panic!("on purpose");
    }
    let all: [(&str, fn() -> Res); 11] = [
        ("arguments and environment", args_env),
        ("memory", alloc),
        ("floating point", float),
        ("files and directories", files),
        ("processes and pipes", process),
        ("sockets", sockets),
        ("clocks", time),
        ("locks and channels", sync),
        ("thread-local storage", tls),
        ("threads", threads),
        ("panic", panics),
    ];
    let mut bad = 0;
    for (name, f) in all {
        match f() {
            Ok(()) => println!("ok    {name}"),
            Err(x) => {
                bad += 1;
                println!("FAIL  {name}: {x}");
            }
        }
    }
    println!("STDTEST {} checks, {} failed", all.len(), bad);
    std::process::exit((bad != 0) as i32);
}
