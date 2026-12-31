#!/usr/bin/env python3
"""The display server (minix/rust) on a PC in QEMU, 1920x1080, by hand.

The machine is qemu-screen.py's: started by GRUB, no serial port, a PS/2
keyboard and mouse.  What the server shows is compared, pixel by pixel, with
what the same code draws on the host; what its clients hear is read from
their own output.

	qemu-display.py [-s shots-dir] [-k] [case]

Case: uefi-1080 (the default) or another of qemu-screen.py's.
"""
import argparse
import importlib.util
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("WORK_DIR", os.path.expanduser(
    os.environ.get("OBJ", "~/obj-amd64") + "/work-display"))
spec = importlib.util.spec_from_file_location("screen",
    HERE + "/qemu-screen.py")
screen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(screen)
suite, WORK = screen.suite, screen.WORK

BODY = "283142"		# of windemo's opaque windows
# USB usages, on their page.
KEY = {c: 7 << 16 | 4 + i for i, c in enumerate("abcdefghijklmnopqrstuvwxyz")}
KEY.update(shift=7 << 16 | 0xe1, alt=7 << 16 | 0xe2)


def make_disk():
	os.makedirs(WORK, exist_ok=True)
	suite.make_image(suite.base_proto)
	subprocess.check_call(["bash", suite.SRC +
	    "/releasetools/amd64_diskimage.sh", WORK + "disk.img"],
	    env=dict(os.environ, WORK_DIR=WORK, GRUB_TIMEOUT="0"),
	    stdout=subprocess.DEVNULL)


def make_picture():
	env = {k: v for k, v in os.environ.items() if k != "CARGO_TARGET_DIR"}
	target = suite.OBJ + "minix/rust/host"
	subprocess.check_call(["cargo", "build", "-q", "--release",
	    "--example", "picture", "--target-dir", target],
	    cwd=suite.SRC + "/minix/rust/displayd", env=env)
	return target + "/release/examples/picture"


class Desk(screen.Machine):
	def expect(self, x, y, limit=20):
		"""Wait for the empty desk with the pointer at (x, y)."""
		want = None
		end = time.time() + limit
		while True:
			w, h, px = self.picture()
			if want is None:
				ppm = subprocess.check_output([PICTURE] +
				    [str(v) for v in (w, h, x, y)])
				want = ppm[-w * h * 3:]
			if px == want:
				return
			if time.time() > end:
				self.shot("differs")
				bad = [i // 3 for i in range(0, len(px), 3)
				    if px[i:i + 3] != want[i:i + 3]]
				raise RuntimeError("%d pixels differ, the "
				    "first at %d,%d, the last at %d,%d" %
				    (len(bad), bad[0] % w, bad[0] // w,
				    bad[-1] % w, bad[-1] // w))
			time.sleep(.2)

	def move(self, dx, dy):
		"""PS/2 says no more than 255 at once, and QEMU 127."""
		while dx or dy:
			sx = max(-100, min(100, dx))
			sy = max(-100, min(100, dy))
			self.mon("mouse_move %d %d" % (sx, sy))
			dx, dy = dx - sx, dy - sy
			time.sleep(.015)

	def color(self, x, y):
		w, h, px = self.picture()
		return px[(y * w + x) * 3:(y * w + x) * 3 + 3].hex()

	def until(self, what, f, limit=15):
		end = time.time() + limit
		while not f():
			if time.time() > end:
				self.shot("failed")
				raise RuntimeError(what)
			time.sleep(.1)


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()

	m.type("clear() { printf '\\033[H\\033[J'; }\n")
	m.type("cd /tmp; displayd -v 2>d&\n")
	m.expect(w // 2, h // 2)
	m.shot("desk")
	yield "the still picture and the pointer, exactly as drawn on the host"

	m.move(300, -200)
	m.move(37, 11)
	m.expect(w // 2 + 337, h // 2 - 189)
	m.move(-3000, -3000)
	m.move(10, 20)
	m.expect(10, 20)
	m.move(3000, 3000)
	m.expect(w - 1, h - 1)
	yield "the pointer goes where the mouse says, and leaves nothing behind"

	# The windows of windemo: 460x260 of content under a bar of 34, each 48
	# further down and right (Desk::create_window).  Every third is glass.
	def content(n):
		step = (n - 1) * 48 - 96
		return [(w - 460) // 2 + step, (h - 294) // 2 + step + 34]

	m.key("ctrl-alt-backspace")
	m.wait(r"^# ?$")
	m.type("on() { while ! grep -q \"key: $1, p.*true\" w; do sleep 1; "
	    "done; }\n")
	m.type("server() { for S in $(grep 'is process' d); do :; done; "
	    "echo $S; }\n")
	m.type("clear; displayd -v 2>d& sleep 3; windemo -n 3 -v>w & P=$!; "
	    "sleep 1; on %d; sleep 3; kill -SEGV $(server); on %d; kill -STOP $P; "
	    "wait; echo over\n" % (KEY["x"], KEY["z"]))
	at = {n: content(n) for n in (1, 2, 3)}
	body = at[1][0] + 200, at[1][1] + 8	# of the first, bare of text
	bare = m.color(*body)
	m.until("no windows", lambda: m.color(*body) == BODY)
	time.sleep(2)
	m.shot("windows")
	yield "three windows, one of glass"

	def go(x, y):
		m.move(-3000, -3000)
		m.move(x, y)
		time.sleep(.3)

	def click(n=1):
		for _ in range(n):
			m.mon("mouse_button 1")
			time.sleep(.05)
			m.mon("mouse_button 0")
			time.sleep(.05)

	def drag(x, y, dx, dy):
		go(x, y)
		m.mon("mouse_button 1")
		m.move(dx, dy)
		time.sleep(.5)
		m.mon("mouse_button 0")
		time.sleep(.5)

	m.key("a", "shift-b")		# to the last to come, the third
	go(at[1][0] + 20, at[1][1] + 200)
	m.mon("mouse_move 0 0 1")	# to the one under the pointer
	click()				# and now the keyboard is its
	m.key("c")
	m.key("alt-tab", "d")		# back to the third
	time.sleep(.5)
	yield "a click and Alt-Tab choose"

	# By its bar, from the third's shadow into the open.
	drag(at[1][0] + 200, at[1][1] - 17, -300, -120)
	at[1] = [at[1][0] - 300, at[1][1] - 120]
	m.until("not moved", lambda: m.color(at[1][0] + 200, at[1][1] + 8)
	    == BODY and m.color(at[1][0] + 440, at[1][1] + 250) == BODY)
	# By its corner.
	drag(at[1][0] + 462, at[1][1] + 262, 120, 80)
	m.until("not grown", lambda: m.color(at[1][0] + 540, at[1][1] + 300)
	    == BODY)
	m.shot("moved")
	yield "moved by the bar, grown by the corner"

	go(at[1][0] + 200, at[1][1] - 17)
	click(2)
	m.until("not over the screen", lambda: m.color(3, h - 3) == BODY and
	    m.color(w - 3, 40) == BODY)
	time.sleep(1)
	m.shot("maximised")
	go(300, 17)
	click(2)
	m.until("not back", lambda: m.color(w - 3, 40) != BODY and
	    m.color(at[1][0] + 540, at[1][1] + 300) == BODY)
	time.sleep(1)
	yield "a double click fills the screen, another gives it back"

	# The server falls; the windows come back to where they were.
	go(at[1][0] + 20, at[1][1] + 200)
	m.key("x")
	time.sleep(1.5)
	before = m.picture()
	m.until("it has not fallen", lambda: m.picture() != before, 30)
	time.sleep(5)
	m.shot("risen")
	m.until("no windows after the fall", lambda: m.color(at[1][0] + 540,
	    at[1][1] + 300) == BODY)
	go(at[1][0] + 20, at[1][1] + 200)
	m.until("not as before the fall", lambda: m.picture() == before)
	yield "the server fallen: another shows the same picture"

	# A program that has stopped: told of, moved, ended.
	m.key("z")
	time.sleep(3)
	click()
	m.until("not seen to hang", lambda: m.color(at[1][0] + 540,
	    at[1][1] + 300) not in (BODY, bare), 20)
	time.sleep(.5)
	m.shot("hangs")
	drag(at[1][0] + 200, at[1][1] - 17, 60, 60)
	at[1] = [at[1][0] + 60, at[1][1] + 60]
	m.shot("hangs-moved")
	go(at[1][0] + 580 - 4 - 19, at[1][1] - 17)
	click()
	x, y = w // 2, h // 2
	go(x, y)
	m.expect(x, y)
	yield "a program that hangs is dimmed, moved and ended"

	# The keyboard is the server's: the way to the shell is out of it.
	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.type("clear; cat d\n")
	t = m.wait(r"^displayd: from input to the screen .*")
	m.shot("report")
	print(re.search(r"^displayd: .* frames[\s\S]*times", t, re.M).group(0))
	yield "Ctrl-Alt-Backspace gives the console back"

	m.type("clear; grep -vE 'Pointer|Clip' w\n")
	time.sleep(1)
	t = m.wait(r"^# ?$")
	m.shot("events")
	got = re.findall(r"(Wheel|Button|Key) \{ surface: (\d), "
	    r"time: \d+, (.*?) \}", t)
	heard = [(int(n), kind, rest) for kind, n, rest in got]
	def key(name, down, mods=0):
		return "key: %d, pressed: %s, mods: %d" % (KEY[name],
		    str(down).lower(), mods)
	want = [(3, "Key", key("a", True)), (3, "Key", key("a", False)),
	    (3, "Key", key("shift", True, 1)), (3, "Key", key("b", True, 1)),
	    (3, "Key", key("b", False, 1)), (3, "Key", key("shift", False)),
	    (1, "Wheel", "dx: 0, dy: 120")]
	if heard[:len(want)] != want:
		raise RuntimeError("other events:\n%s\n%s" % (heard, t))
	rest = heard[len(want):]
	keys = [(n, r) for n, k, r in rest if k == "Key" and "true" in r]
	if keys[:3] != [(1, key("c", True)), (1, key("alt", True, 4)),
	    (3, key("d", True))]:
		raise RuntimeError("other keys:\n%s\n%s" % (keys, t))
	yield "keys, wheel and buttons reach the right window"

	body = content(1)[0] + 200, content(1)[1] + 8
	m.type("clear; displayd -v -t 25 2>d & "
	    "sleep 3; windemo -n 1 & P=$!; sleep 6; kill -9 $P; wait\n")
	m.until("no windows", lambda: m.color(*body) == BODY)
	m.expect(w // 2, h // 2, 20)
	yield "a client killed: its windows go and nothing else"

	m.wait(r"^# ?$", 40)
	m.type("clear; displayd & sleep 3; kill -9 $!; echo back\n")
	m.wait(r"^back$", 20)
	yield "the keeper killed: the console is back"

	m.type("clear; rm d; displayd -v 2>d & P=; for i in 1 2 3 4 5; do "
	    "while [ \"$(server)\" = \"$P\" ]; do sleep 1; done; P=$(server); "
	    "kill -SEGV $P; done; wait; cat d\n")
	m.wait(r"has fallen 5 times", 60)
	yield "five falls in a row: the console is back"

	m.type("clear; displayd -v -t 12 2>d & sleep 2; windemo -a -n 1 -t 8 "
	    ">w; wait; cat w d\n")
	t = m.wait(r"^displayd: from input to the screen .*", 40)
	m.shot("pace")
	print(re.search(r"^windemo: \d+ frames[\s\S]*times", t, re.M).group(0))
	yield "frames at a pace"


def main():
	global PICTURE
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a.add_argument("case", nargs="?", default="uefi-1080")
	a = a.parse_args()

	if a.s:
		os.makedirs(a.s, exist_ok=True)
	PICTURE = make_picture()
	if not a.k:
		make_disk()
	m = Desk(a.case, a.s)
	try:
		for name in steps(m):
			print("ok    %s" % name, flush=True)
	except RuntimeError as e:
		print("FAIL  %s" % e, flush=True)
		return 1
	finally:
		m.p.kill()
		m.p.wait()
	return 0


if __name__ == "__main__":
	sys.exit(main())
