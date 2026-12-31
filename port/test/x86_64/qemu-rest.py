#!/usr/bin/env python3
"""The desktop's screen goes dark when nobody is there, on a PC in QEMU: what
wakes it, that the press which does is for nobody, that nothing is drawn
meanwhile; and the choice on the panel.

	qemu-rest.py [-s shots-dir] [-k]		as qemu-shell.py
"""
import importlib.util
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("scale", HERE + "/qemu-scale.py")
scale = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scale)
edit, tray, shell, click = scale.edit, scale.tray, scale.shell, scale.click
ROW = 87			# of the times, from the bottom
WAIT = 8			# seconds


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	m.type("echo %d >.desktop-rest\n" % WAIT)
	w, h, _ = m.picture()
	m.type("desktop -v; echo over\n")
	start = 17, h - 22

	def lit():
		return m.color(*start) == edit.ACCENT

	def dark():
		return not any(m.picture()[2])

	def sleeps():
		m.until("not dark", dark, WAIT + 8)
		# Longer than the clock on the panel stands still.
		until = time.time() + 5
		while time.time() < until:
			if not dark():
				raise RuntimeError("something is drawn in the dark")
			time.sleep(.5)

	def rows():			# of text in the terminal
		_, _, p = m.picture()
		return p[:w * 3 * (h - 60)]

	m.until("no panel", lit, 30)
	m.key("meta_l-ret")
	time.sleep(2)
	m.type(shell.PID)
	time.sleep(1)
	m.move(-3000, -3000)
	time.sleep(2)
	before = rows()
	sleeps()
	yield "dark, and nothing is drawn"

	m.key("x")
	m.until("a key does not wake it", lit, 3)
	time.sleep(.5)
	m.shot("woken")
	if rows() != before:
		raise RuntimeError("the picture is another one")
	m.key("x")
	time.sleep(1)
	if rows() == before:
		raise RuntimeError("the second key is not heard")
	m.key("backspace")
	yield "a key wakes it, and only the next one is typed"

	sleeps()
	m.move(40, 40)
	m.until("the mouse does not wake it", lit, 3)
	sleeps()
	m.mon("mouse_button 1")
	m.mon("mouse_button 0")
	m.until("a click does not wake it", lit, 3)
	yield "the mouse wakes it"

	m.type("(sleep %d; kill -SEGV $(p displayd)) &\n" % (WAIT + 4))
	m.until("not dark", dark, WAIT + 8)
	m.until("no new server", lit, 15)
	m.until("not dark after a fall", dark, WAIT + 8)
	m.key("shift")
	m.until("does not wake", lit, 3)
	yield "the server falls in the dark; the next one knows the time"

	click(m, (w - 195, h - 22), (w, h))
	times = [w - 348 + 16 + 77 * i + 8 for i in range(4)]

	def chosen(i):
		return m.color(times[i], h - ROW - 12) == edit.ACCENT	# above the text

	click(m, (times[0] + 30, h - ROW), (w, h))
	m.until("not chosen", lambda: chosen(0))
	m.shot("choice")
	time.sleep(WAIT + 4)
	if not lit():
		raise RuntimeError("dark all the same")
	click(m, (times[3] + 30, h - ROW), (w, h))
	m.until("not chosen", lambda: chosen(3) and not chosen(0))
	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.type("read a <.desktop-rest; echo =$a=\n")
	m.wait(r"^=0=$")
	yield "another time chosen with the mouse, and kept"


if __name__ == "__main__":
	edit.steps = steps
	sys.exit(edit.main())
