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

	# The windows: 460x280, the first 96 up and left of the middle, the
	# second 48 further down and right (Desk::create_surface).
	x1, y1 = (w - 460) // 2 - 96, (h - 280) // 2 - 96
	m.key("ctrl-alt-backspace")
	m.wait(r"^# ?$")
	m.type("displayd -v 2>d& sleep 3; windemo -v>w&\n")
	m.expect(w // 2, h // 2)
	body = x1 + 300, y1 + 220
	bare = m.color(*body)
	m.until("no windows", lambda: m.color(*body) != bare)
	time.sleep(.5)
	m.move(-3000, -3000)
	m.move(x1 + 100, y1 + 30)
	time.sleep(.3)
	m.key("a", "shift-b")
	time.sleep(.2)
	m.mon("mouse_move 0 0 1")
	m.mon("mouse_button 1")
	time.sleep(.3)
	m.shot("window-1")
	m.mon("mouse_button 0")
	m.move(460, 200)
	time.sleep(.3)
	m.key("c")
	time.sleep(.3)
	m.shot("window-2")
	m.move(-3000, -3000)
	m.key("d")
	time.sleep(.3)
	yield "two windows"

	# The keyboard is the server's: the way to the shell is out of it.
	m.key("ctrl-alt-backspace")
	time.sleep(1)
	m.type("\n")		# the clients' last words are after the prompt
	m.wait(r"^# ?$")
	m.type("clear; cat d; jobs\n")
	t = m.wait(r"^displayd: from input to the screen .*")
	m.shot("report")
	print(re.search(r"^displayd: .* frames[\s\S]*times", t, re.M).group(0))
	yield "Ctrl-Alt-Backspace gives the console back"

	m.type("clear; grep -v Pointer w\n")
	t = m.wait(r"mods: \d+ \}\n# ?$")
	m.shot("events")
	got = [(int(s), k, rest) for k, s, rest in re.findall(
	    r"(Focus|Button|Wheel|Key) \{ surface: (\d), time: \d+, "
	    r"([^}]*)\}", t)]
	focus, heard = 0, []
	for n, kind, rest in got:
		if kind == "Focus":
			focus = n if "gained: true" in rest else 0
			continue
		if n != focus:
			raise RuntimeError("not to the focus:\n" + t)
		heard.append((n, kind, re.sub(r", mods.*|, x:.*| $", "", rest)
		    + ("+" if "mods: 1" in rest else "")))
	key = "key: %d, pressed: %s"
	want = [(1, "Key", key % (458756, "true")),
	    (1, "Key", key % (458756, "false")),
	    (1, "Key", key % (458977, "true") + "+"),
	    (1, "Key", key % (458757, "true") + "+"),
	    (1, "Key", key % (458757, "false") + "+"),
	    (1, "Key", key % (458977, "false")),
	    (1, "Wheel", "dx: 0, dy: 120"),
	    (1, "Button", "button: 1, pressed: true"),
	    (1, "Button", "button: 1, pressed: false"),
	    (2, "Key", key % (458758, "true")),
	    (2, "Key", key % (458758, "false")),
	    # Over the background it stays with the last one passed.
	    (1, "Key", key % (458759, "true")),
	    (1, "Key", key % (458759, "false"))]
	# Then Ctrl and Alt, on their way to the server's own key.
	if heard[:len(want)] != want or len(heard) != len(want) + 2:
		raise RuntimeError("other events:\n%s\n%s" % (heard, t))
	times = [int(v) for v in re.findall(r"time: (\d+)", t)]
	if times != sorted(times):
		raise RuntimeError("out of order:\n" + t)
	yield "keys, wheel and buttons to the window under the pointer"

	m.type("clear; displayd -v -t 25 2>d & "
	    "sleep 3; windemo & P=$!; sleep 6; kill -9 $P; wait\n")
	m.until("no windows", lambda: m.color(*body) not in (bare, "1d2330"))
	m.expect(w // 2, h // 2, 20)
	yield "a client killed: its windows go and nothing else"

	m.wait(r"^# ?$", 40)
	m.type("clear; displayd & sleep 3; kill -9 $!; echo back\n")
	m.wait(r"^back$", 20)
	yield "the server killed: the console is back"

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
