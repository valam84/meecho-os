#!/usr/bin/env python3
"""The file manager's window (minix/rust/files) on a PC in QEMU, by mouse and
keyboard; what has come of it is asked of the disk afterwards.

	qemu-files-window.py [-s shots-dir] [-k] [case]

The machine is qemu-display.py's; -k keeps its disk of the run before.
"""
import argparse
import importlib.util
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("display",
    HERE + "/qemu-display.py")
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)

SIZE = (1040, 640)
LIST, FIELD = "1d2330", "151a24"	# colours of the list and of its fields
CHOSEN = "2e5a82"		# a selected line
PANEL = "1d2230"		# where nothing is


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	# The first window of a desk is a step up and left of the middle.
	x0 = (w - SIZE[0]) // 2 - 96
	y0 = (h - SIZE[1] - 34) // 2 - 96 + 34

	def at(x, y):
		m.move(-3000, -3000)
		m.move(x0 + x, y0 + y)
		time.sleep(.2)

	def click(x, y, n=1, button=1):
		at(x, y)
		for _ in range(n):
			m.mon("mouse_button %d" % button)
			time.sleep(.05)
			m.mon("mouse_button 0")
			time.sleep(.05)
		time.sleep(.6)

	def line(n):
		return 48 + 1 + 30 + 28 * n + 14

	def chosen(n):
		"""Line n is selected."""
		m.until("line %d is not selected" % n,
		    lambda: m.color(x0 + 460, y0 + line(n)) != LIST)

	m.type("clear() { printf '\\033[H\\033[J'; }\n")
	m.type("mkdir -p /tmp/d/sub /tmp/d/box; cd /tmp/d; echo 'one line' "
	    ">note.txt; cp /etc/rc big.txt; echo old >sub/note.txt; cd /tmp\n")
	m.type("clear; displayd -v 2>d.log& sleep 3; files /tmp/d 2>f; "
	    "echo over\n")
	# The list's own colour, and that of the address: the desk behind has
	# neither, and a window still fading in has other ones.
	m.until("no window", lambda: m.color(x0 + 460, y0 + line(16)) == LIST
	    and m.color(x0 + 600, y0 + 24) == FIELD, 30)
	time.sleep(1.5)
	m.shot("window")
	yield "the window is there"

	# box, sub, big.txt, note.txt
	click(400, line(3))
	chosen(3)
	time.sleep(1.5)
	m.shot("text")
	yield "a file selected and looked at"

	click(400, line(3), 2)		# the editor, over the window
	time.sleep(3)
	m.shot("editor")
	m.type("edited\n")
	m.key("ctrl-s")
	time.sleep(1)
	m.shot("edited")
	m.key("ctrl-q")
	m.until("the editor stays", lambda: m.color(x0 + 460, y0 + line(16))
	    == LIST and m.color(x0 + 600, y0 + 24) == FIELD)
	time.sleep(1)
	m.shot("back")
	yield "the editor opens it"

	m.key("ctrl-c")
	click(400, line(1), 2)
	time.sleep(.5)
	m.key("ctrl-v")
	time.sleep(1.5)
	m.shot("taken")
	m.key("ret")			# both
	time.sleep(1.5)
	m.shot("both")
	m.key("backspace")
	time.sleep(.5)
	yield "copied to where the name is taken"

	click(400, line(2))
	m.key("f2")
	time.sleep(.3)
	m.type("renamed")
	m.shot("rename")
	m.key("ret")
	time.sleep(.5)
	yield "another name"

	click(400, line(0))
	m.key("delete")
	time.sleep(1.5)
	click(400, line(0), button=2)	# sub, now the first
	m.shot("menu")
	m.key("up", "up", "up", "ret")	# to "pack"
	time.sleep(.5)
	m.shot("pack")
	m.type("all")
	m.key("ret")
	time.sleep(2)
	click(400, line(1), 2)
	time.sleep(1.5)
	m.shot("archive")
	yield "into the trash, and an archive"

	m.key("ctrl-q")
	time.sleep(1)
	m.key("ctrl-alt-backspace")
	m.wait(r"^over$", 20)
	m.type("clear; cd d; echo *; echo sub/*; cat 'sub/note (2).txt'; "
	    "files trash-list; files ls all.zip/sub; cat ../f\n")
	time.sleep(3)
	t = m.wait(r"^# ?$", 20)
	m.shot("disk")
	for want in [r"^all\.zip note\.txt renamed\.txt sub$",
	    r"^sub/note \(2\)\.txt sub/note\.txt$", r"^edited$",
	    r"^one line$",
	    r"/tmp/d/box$", r"note \(2\)\.txt$"]:
		if not re.search(want, t, re.M):
			raise RuntimeError("no %s in:\n%s" % (want, t))
	yield "and so it is on the disk"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a.add_argument("case", nargs="?", default="uefi-1080")
	a = a.parse_args()
	if a.s:
		os.makedirs(a.s, exist_ok=True)
	if not a.k:
		display.make_disk()
	m = display.Desk(a.case, a.s)
	try:
		for name in steps(m):
			print("ok    %s" % name, flush=True)
	except RuntimeError as e:
		m.key("ctrl-alt-backspace")
		m.type("clear; cat /tmp/d.log /tmp/f\n")
		time.sleep(2)
		m.shot("log")
		print("FAIL  %s" % e, flush=True)
		return 1
	finally:
		m.p.kill()
		m.p.wait()
	return 0


if __name__ == "__main__":
	sys.exit(main())
