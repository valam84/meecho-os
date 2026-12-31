#!/usr/bin/env python3
"""The toolkit (minix/rust/toolkit) on a PC in QEMU, by its demo, uidemo.

A mouse and a keyboard work the program in MEECHO; the same doings are told
to the same program on the host (its example, shot), and the two windows have
to be the same, pixel by pixel.

	qemu-toolkit.py [--scale 125] [-s shots-dir] [-k] [case]		as qemu-display.py
"""
import argparse
import importlib.util
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("display",
    HERE + "/qemu-display.py")
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)
suite = display.suite

SCALE = 100
DIR = "/tmp/uidemo-files"	# the same name here and there
CTRL, SHIFT, ALT, SECOND = 2, 1, 4, 64
KEYS = dict(ret=0x28, esc=0x29, backspace=0x2a, tab=0x2b, down=0x51, up=0x52,
    f2=0x3b, delete=0x4c, end=0x4d, home=0x4a, spc=0x2c)
KEYS.update({str(i): 0x1d + i for i in range(1, 10)})
KEYS.update({c: 4 + i for i, c in enumerate("abcdefghijklmnopqrstuvwxyz")})


def px(point):
	return (point * SCALE + 50) // 100


def make_shot():
	env = {k: v for k, v in os.environ.items() if k != "CARGO_TARGET_DIR"}
	target = suite.OBJ + "minix/rust/host"
	subprocess.check_call(["cargo", "build", "-q", "--release", "-p",
	    "uidemo", "--example", "shot", "--target-dir", target],
	    cwd=suite.SRC + "/minix/rust", env=env)
	return target + "/release/examples/shot"


def make_files():
	subprocess.check_call(["rm", "-rf", DIR])
	os.makedirs(DIR + "/album")
	os.makedirs(DIR + "/work")
	for i in range(30):
		with open("%s/file%02d.txt" % (DIR, i), "w") as f:
			f.write("x" * (i * 7 % 30))


FILES = ("mkdir %s; cd %s; mkdir album work; i=0; while [ $i -lt 30 ]; do "
    "n=$i; [ $i -lt 10 ] && n=0$i; k=$((i*7%%30)); s=; while [ $k -gt 0 ]; "
    "do s=x$s; k=$((k-1)); done; printf \"$s\" >file$n.txt; i=$((i+1)); done; "
    "cd /tmp\n" % (DIR, DIR))


def uncornered(pixels, w, h):
	"""The server rounds the lower corners: they are not the program's."""
	data, n = bytearray(pixels), px(12)
	for y in range(h - n, h):
		for x in 0, w - n:
			data[(y * w + x) * 3:(y * w + x + n) * 3] = bytes(n * 3)
	return bytes(data)


class User:
	"""Does the same in both places."""
	def __init__(self, m):
		self.m, self.words, self.layout = m, [], 0
		w, h, _ = m.picture()
		self.screen = w, h
		bar = px(34)
		self.w = min(px(1000), w - 2)
		self.h = min(px(620), h - bar - 1)
		self.x = max(1, (w - self.w) // 2 - 96)
		self.y = max(0, (h - self.h - bar) // 2 - 96) + bar

	def frame_button(self):
		"""The maximise/restore button, by the centre of its sign."""
		self.m.move(-3000, -3000)
		self.m.move(self.x + self.w - px(61), self.y - px(17))
		time.sleep(.3)
		self.m.mon("mouse_button 1")
		time.sleep(.1)
		self.m.mon("mouse_button 0")
		self.away()

	def maximise_and_restore(self):
		before = self.x, self.y, self.w, self.h
		self.frame_button()
		self.x, self.y = 0, px(34)
		self.w, self.h = self.screen[0], self.screen[1] - self.y
		self.same("maximised")
		self.frame_button()
		self.x, self.y, self.w, self.h = before
		self.same("restored")

	def at(self, x, y):
		x, y = px(x), px(y)
		self.m.move(-3000, -3000)
		self.m.move(self.x + x, self.y + y)
		self.words.append("at:%d,%d" % (x, y))

	def away(self):
		self.m.move(-3000, -3000)
		self.words.append("away")

	def click(self, button=1, mods=None):
		self.m.mon("mouse_button %d" % {1: 1, 2: 2}[button])
		time.sleep(.1)
		self.m.mon("mouse_button 0")
		time.sleep(.6)		# never a double one
		self.words += ["press:%d" % button, "release:%d" % button]

	def key(self, name, mods=0):
		held = [n for b, n in ((CTRL, "ctrl"), (SHIFT, "shift"))
		    if mods & b]
		self.m.key("-".join(held + [name]))
		self.words.append("key:%d,%d" % (KEYS[name],
		    mods | self.layout))

	def switch(self):
		self.m.key("alt-shift")
		self.layout ^= SECOND

	def same(self, name):
		"""The window here as the window there."""
		W, H = self.w, self.h
		ppm = display.WORK + "uidemo.ppm"
		env = dict(os.environ, MEECHO_SCALE=str(SCALE),
		    SHOT_SIZE="%dx%d" % (W, H))
		subprocess.check_call([SHOT, ppm, DIR] + self.words, env=env)
		with open(ppm, "rb") as f:
			want = uncornered(f.read()[-W * H * 3:], W, H)
		end = time.time() + 15
		while True:
			w, _, px = self.m.picture()
			at = lambda y: ((self.y + y) * w + self.x) * 3
			got = b"".join(px[at(y):at(y) + W * 3]
			    for y in range(H))
			got = uncornered(got, W, H)
			if got == want:
				break
			if time.time() > end:
				self.m.shot("differs")
				bad = [i // 3 for i in range(0, len(got), 3)
				    if got[i:i + 3] != want[i:i + 3]]
				raise RuntimeError("%s: %d pixels differ, the "
				    "first at %d,%d, the last at %d,%d; %s" %
				    (name, len(bad), bad[0] % W, bad[0] // W,
				    bad[-1] % W, bad[-1] // W,
				    " ".join(self.words)))
			time.sleep(.11)
		self.m.shot(name)


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	m.type(FILES)
	if SCALE != 100:
		m.type("export MEECHO_SCALE=%d\n" % SCALE)
	m.type("printf '\\033[H\\033[J'; displayd -v 2>d& sleep 2; "
	    "uidemo %s 2>w; echo over\n" % DIR)
	u = User(m)
	m.until("no window", lambda: m.color(u.x + px(30), u.y + px(113)) == "2e5a82",
	    30)
	u.away()
	u.same("list")
	yield "the window, exactly as the host draws it"

	u.maximise_and_restore()
	yield "maximise and restore by the frame button"

	u.at(400, 190)
	m.mon("mouse_move 0 0 -1")
	u.words.append("wheel:84")
	u.away()
	u.same("scrolled")
	u.at(400, 190)
	m.mon("mouse_move 0 0 1")
	u.words.append("wheel:-84")
	u.away()
	u.same("back")
	yield "the wheel scrolls three rows and back"

	u.at(400, 190)
	u.click()
	u.key("down")
	u.key("down", SHIFT)
	u.key("down", SHIFT)
	u.away()
	u.same("chosen")
	u.key("end")
	u.same("end")
	yield "the list: a click, arrows, Shift, End"

	u.at(640, 63)		# inside Size even when the screen caps the width
	u.click()
	u.away()
	u.same("sorted")
	yield "sorted by size"

	u.at(860, 24)
	u.click()
	u.key("1")
	u.away()
	u.same("filter")
	u.key("backspace")
	u.switch()
	for k in "vtc":
		u.key(k)
	u.away()
	u.same("russian")
	u.key("backspace", CTRL)
	u.switch()
	yield "a field, in two layouts"

	u.at(300, 200)
	u.click()
	u.click(2)
	u.key("down")
	u.away()
	u.same("menu")
	u.key("down")
	u.key("ret")
	u.away()
	u.same("rename")
	for k in "abc":
		u.key(k)
	u.key("ret")
	u.away()
	u.same("renamed")
	yield "a menu, and a question with a field"

	u.key("delete")
	u.away()
	u.same("ask")
	u.key("tab")
	u.key("ret")
	u.same("asked")
	yield "a question"

	u.key("q", CTRL)
	time.sleep(1)
	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.type("printf '\\033[H\\033[J'; cat w; grep times d\n")
	time.sleep(1)
	t = m.text()
	if "uidemo:" in t:
		raise RuntimeError(t)
	print(t.strip())
	yield "Ctrl+Q ends it"


def main():
	global SHOT, SCALE
	a = argparse.ArgumentParser()
	a.add_argument("--scale", type=int, choices=[100, 125, 150, 200], default=100)
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a.add_argument("case", nargs="?", default="uefi-1080")
	a = a.parse_args()
	SCALE = a.scale

	if a.s:
		os.makedirs(a.s, exist_ok=True)
	SHOT = make_shot()
	make_files()
	if not a.k:
		display.make_disk()
	m = display.Desk(a.case, a.s)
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
