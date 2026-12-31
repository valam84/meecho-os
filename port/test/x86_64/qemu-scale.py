#!/usr/bin/env python3
"""The size of everything on the desktop, changed while it is in use, on a PC
in QEMU at 1920x1080: with the mouse from the panel, with the keys, over a
fall of the server and over a new start of the desktop.

	qemu-scale.py [-s shots-dir] [-k]		as qemu-shell.py
"""
import importlib.util
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("tray", HERE + "/qemu-tray.py")
tray = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tray)
spec = importlib.util.spec_from_file_location("shell", HERE + "/qemu-shell.py")
shell = importlib.util.module_from_spec(spec)
spec.loader.exec_module(shell)
edit, click = tray.edit, tray.click

SIZES = 100, 125, 150, 200
ROW = 191			# of the sizes, from the bottom, in points


def steps(m):
	w, h = tray.desktop(m)

	def px(percent, points):
		return (points * percent + 50) // 100

	# From the right edge and from the bottom, in points.
	def at(percent, right, bottom):
		return w - px(percent, right), h - px(percent, bottom)

	def panel(percent):		# the sign in its corner, the line above
		x, y = 4, h - px(percent, 44)
		return (m.color(px(percent, 17), h - px(percent, 22)) == edit.ACCENT
		    and any(m.color(x, y + i) != m.color(x, y - 3) for i in (0, 1)))

	def chosen(percent):		# its place in the list is marked
		i = SIZES.index(percent)
		return m.color(*at(percent, 348 - 16 - 77 * i - 8, ROW)) == edit.ACCENT

	def choose(old, new):
		i = SIZES.index(new)
		click(m, at(old, 348 - 16 - 77 * i - 38, ROW), (w, h))
		m.until("not %d %%" % new, lambda: panel(new) and chosen(new))
		time.sleep(1)
		m.shot("choice-%d" % new)

	def still():
		m.move(-3000, -3000)
		time.sleep(2.5)
		_, _, p = m.picture()
		# But for the panel: the time is there.
		return p[:w * 3 * (h - px(200, 44))]

	m.key("meta_l-ret")
	time.sleep(2)
	m.type(shell.PID + "clear() { printf '\\033[H\\033[2J'; }; uidemo &\n")
	time.sleep(3)
	click(m, at(100, 195, 22), (w, h))
	m.until("no choice", lambda: chosen(100))
	m.shot("choice-100")
	for old, new in zip(SIZES, SIZES[1:]):
		choose(old, new)
	yield "every size, with the mouse; the choice stays open"

	choose(200, 150)
	m.key("esc")
	m.until("the choice stays", lambda: not chosen(150))
	m.key("meta_l")
	time.sleep(1.5)
	m.shot("start-150")
	m.key("esc")
	m.key("alt-tab")
	time.sleep(1)
	yield "the start menu"

	m.key("meta_l-up")
	time.sleep(1)
	m.type("clear; ls /\n")
	time.sleep(1.5)
	before = still()
	m.shot("whole-150")
	m.key("meta_l-minus")
	m.until("not smaller", lambda: panel(125))
	m.key("meta_l-minus")
	m.until("not smaller", lambda: panel(100))
	time.sleep(1)
	m.shot("whole-100")
	if still() == before:
		raise RuntimeError("the window is as it was")
	m.key("meta_l-equal")
	m.until("not larger", lambda: panel(125))
	m.key("meta_l-equal")
	m.until("not larger", lambda: panel(150))
	time.sleep(1)
	after = still()
	m.shot("again-150")
	yield "smaller and larger with the keys"

	n = sum(a != b for a, b in zip(before[::3], after[::3]))
	if n:
		raise RuntimeError("%d pixels of the window are others" % n)

	m.type("kill -SEGV $(p displayd)\n")
	time.sleep(4)
	m.until("not as large after a fall", lambda: panel(150))
	m.type("clear; echo alive\n")
	time.sleep(1)
	m.shot("fallen")
	m.type("kill -SEGV $(p shell)\n")
	time.sleep(4)
	m.until("not as large with a new shell", lambda: panel(150))
	yield "the server falls, the shell falls"

	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.type("desktop -v; echo over\n")
	m.until("not as large the next time", lambda: panel(150), 30)
	yield "the choice is kept"


if __name__ == "__main__":
	edit.steps = steps
	sys.exit(edit.main())
