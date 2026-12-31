#!/usr/bin/env python3
"""Real RDP client and server in a disposable UEFI guest, with unsaved text.

With --xrdp-port and --xrdp-ca, also connect to an independent TLS-only
login screen on the host (certificate SAN IP 10.0.2.2) via an e1000.
The private disk with one-time credentials is removed even on failure.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile
import time


HERE = Path(__file__).resolve().parent


def build(display, work, args):
    suite = display.suite
    subprocess.check_call(["sh", suite.SRC + "/minix/rust/rdp/tests/fixtures.sh", work])
    subprocess.check_call([suite.CROSS + "gcc", "-O2", "-static", "-Wall",
                           "-o", work / "rdp-host", HERE / "rdp-host.c"])
    account = (work / "account").read_text().splitlines()
    (work / "session").write_text("Desk\t127.0.0.1\t%s\t0\tfalse\n%s" % tuple(account))
    files = ["test.pem", "ca.pem", "account", "test.key", "session", "rdp-host", "run-test"]
    script = """export PATH=/bin:/sbin:/usr/bin HOME=/tmp MEECHO_RDP_CA=/ca.pem
cd /tmp
/rdp-host >host.log 2>&1 &
displayd 2>display.log &
sleep 3
"""
    if args.xrdp_port:
        display.screen.CASES["uefi-1080"] += [
            "-netdev", "user,id=n", "-device", "e1000,netdev=n"]
        (work / "outside").write_text(
            "Xrdp\t10.0.2.2:%d\t\t0\ttrue\n" % args.xrdp_port)
        (work / "outside.pem").write_bytes(args.xrdp_ca.read_bytes())
        files.extend(["outside", "outside.pem"])
        script += """MEECHO_RDP_CA=/outside.pem rdp --session </outside >external 2>ext.log
sleep 2
"""
    script += """rdp --session </session >first 2>one.log
sleep 4
rdp --session </session >second 2>two.log
"""
    (work / "run-test").write_text(script)
    entries = []
    for name in files:
        uid = 1001 if name in ("test.key", "account") else 0
        mode = "755" if name == "rdp-host" else "644" if name == "test.pem" else "600"
        entries.append(f" {name} ---{mode} {uid} {uid} {work / name}\n")
    proto = suite.base_proto().splitlines(keepends=True)
    proto[3:3] = entries
    suite.base_proto = lambda: "".join(proto)
    display.make_disk()


def steps(m, external):
    m.wait(r"^login: ?$", 120)
    m.type("root\n")
    m.wait(r"^# ?$")
    m.type("sh /run-test\n")
    # At 100%, the first 1280x720 window starts here. Each following
    # window moves 48 pixels along displayd's cascade.
    x, y = 224, 101
    if external:
        m.until("no xrdp login screen", lambda: m.color(x + 20, y + 20) == "003057", 60)
        time.sleep(2)
        m.shot("xrdp")
        m.key("alt-f4")
        x, y = x + 48, y + 48

    m.until("no remote panel", lambda: m.color(x + 17, y + 698) == "7fc8ff", 75)
    m.move(-2500, -1800)
    m.move(x + 18, y + 698)
    time.sleep(.5)
    m.mon("mouse_button 1")
    time.sleep(.2)
    m.mon("mouse_button 0")
    time.sleep(.8)
    m.type("edit")
    time.sleep(.6)
    m.key("ret")
    m.until("no remote editor", lambda: m.color(x + 161, y + 715) == "7fc8ff", 30)

    def text(left, right):
        width, _, px = m.picture()
        return b"".join(px[3 * (width * (y + row) + x + left):
                           3 * (width * (y + row) + x + right)] for row in range(88, 106))

    # Compare glyphs, excluding the blinking caret and the changing panel clock.
    m.type("meecho session 43")
    m.until("no text", lambda: sum(c > 127 for c in text(148, 300)[::3]) > 350, 15)
    time.sleep(.6)
    before = text(148, 300)
    m.shot("unsaved")
    m.key("alt-f4")
    m.until("still connected", lambda: m.color(x + 161, y + 715) != "7fc8ff")
    x, y = x + 48, y + 48
    m.until("editor did not return", lambda: m.color(x + 161, y + 715) == "7fc8ff", 60)
    m.until("text did not survive", lambda: text(148, 300) == before)
    m.shot("resumed")
    m.type(" restored")
    m.until("no input after reconnect",
            lambda: sum(c > 127 for c in text(310, 386)[::3]) > 90, 15)
    if text(148, 300) != before:
        raise RuntimeError("original line was overwritten")
    m.shot("continued")
    m.key("alt-f4")
    time.sleep(2)
    m.key("ctrl-alt-backspace")
    time.sleep(2)
    m.type("cat /tmp/" + ("external /tmp/" if external else "") + "first /tmp/second; echo\n")
    m.wait(r"^" + "DNTAVRX" * (3 if external else 2) + "$", 30)
    print("ok    fresh RDP logins, same unsaved document, input after reconnect")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("-s", type=Path)
    parser.add_argument("--xrdp-port", type=int)
    parser.add_argument("--xrdp-ca", type=Path)
    args = parser.parse_args()
    if bool(args.xrdp_port) != bool(args.xrdp_ca):
        parser.error("supply both --xrdp-port and --xrdp-ca")
    shots = args.s.resolve() if args.s else None
    if shots:
        shots.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="meecho-rdp-") as tmp:
        os.environ["WORK_DIR"] = tmp
        spec = importlib.util.spec_from_file_location("display", HERE / "qemu-display.py")
        display = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(display)
        build(display, Path(tmp), args)
        m = display.Desk("uefi-1080", str(shots) if shots else None)
        try:
            steps(m, args.xrdp_port)
        except RuntimeError:
            m.shot("failed")
            raise
        finally:
            m.p.kill()
            m.p.wait()
            os.chdir(HERE)


if __name__ == "__main__":
    main()
