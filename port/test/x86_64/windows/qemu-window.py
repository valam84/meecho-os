#!/usr/bin/env python3
"""A Windows program with a window (window.c) on a PC in QEMU.

The program is started under the display server and used with the mouse and
the keyboard; what it printed says that the messages came, and the picture
that they are seen.

	qemu-window.py [--widgets] [-s shots-dir] [-k] [case]		as qemu-display.py
"""
import argparse
import importlib.util
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__)) + "/"
os.environ.setdefault("WORK_DIR", os.path.join(os.environ.get("OBJ",
    os.path.expanduser("~/obj-amd64")), "work-window"))
spec = importlib.util.spec_from_file_location("display",
    HERE + "../qemu-display.py")
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)
suite = display.suite

W, H = 640, 360


def make_disk(widgets):
	os.makedirs(display.WORK, exist_ok=True)
	name = "widgets" if widgets else "window"
	exe = display.WORK + name + ".exe"
	flags = ["-municode", "-mwindows"]
	if widgets:
		obj = display.WORK + "widgets.o"
		subprocess.check_call(["x86_64-w64-mingw32-windres",
		    HERE + "widgets.rc", "-O", "coff", "-o", obj])
		flags = [obj]
	subprocess.check_call(["x86_64-w64-mingw32-gcc", "-O2", "-Wall",
	    "-o", exe, HERE + name + ".c", *flags, "-lgdi32"])
	base = suite.base_proto
	suite.base_proto = lambda: suite.insert(base(), "usr/bin",
	    suite.entry(3, name + ".exe", exe))
	display.make_disk()


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	x0 = (w - W) // 2 - 96
	y0 = (h - H - 34) // 2 - 96 + 34

	def click(x, y):
		m.move(-3000, -3000)
		m.move(x0 + x, y0 + y)
		time.sleep(1.5)		# the pointer takes its time
		m.mon("mouse_button 1")
		time.sleep(.1)
		m.mon("mouse_button 0")
		time.sleep(.5)

	m.type("displayd 2>/tmp/d& sleep 2; window.exe >/tmp/w 2>&1; "
	    "echo rc=$? >>/tmp/w\n")
	m.until("no window", lambda: m.color(x0 + 625, y0 + 350) == "f0f0f0",
	    30)
	time.sleep(1)
	m.shot("window")
	m.until("no red circle", lambda: m.color(x0 + 415, y0 + 95) ==
	    "c82828")
	yield "a window with controls and what it paints"

	m.key("i")
	for c in "van":
		m.key(c)
	m.key("ret")
	time.sleep(1)
	click(30, 130)
	click(140, 155)
	m.until("no green circle", lambda: m.color(x0 + 415, y0 + 95) ==
	    "28963c")
	click(400, 200)
	click(90, 94)
	m.shot("used")
	yield "the keyboard, a check box, radio buttons, a click"

	click(240, 94)
	time.sleep(1)
	m.shot("message")
	m.key("ret")
	time.sleep(1)
	m.shot("answered")
	yield "a message box"

	m.key("alt-f4")
	time.sleep(2)
	m.key("ctrl-alt-backspace")
	m.wait(r"^# ?$")
	# The warning can scroll off the console. Check the entire log in
	# the guest and require grep's "no match" status.
	m.type("grep 'winrun: no font' /tmp/w; echo font=$?\n")
	result = m.wait(r"^font=[0-9]+$")
	if "font=1" not in result.splitlines():
		raise RuntimeError("winrun: no font or unreadable /tmp/w\n" + result)
	m.type("cat /tmp/w\n")
	time.sleep(1)
	m.wait(r"^rc=5$")
	m.shot("said")
	yield "it ended as it should\n" + m.text()


def widget_steps(m):
	"""Same actions and result as widgets.exe live under Wine."""
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	x0 = (w - 420) // 2 - 96
	y0 = (h - 300 - 34) // 2 - 96 + 34

	def click(x, y):
		m.move(-3000, -3000)
		m.move(x0 + x, y0 + y)
		time.sleep(1.5)
		m.mon("mouse_button 1")
		time.sleep(.1)
		m.mon("mouse_button 0")
		time.sleep(.5)

	m.type("displayd 2>/tmp/d& sleep 2; widgets.exe live >/tmp/w 2>&1; "
	    "echo rc=$? >>/tmp/w\n")
	m.until("no dialog icon", lambda: m.color(x0 + 355, y0 + 65) ==
	    "ff0000", 30)
	m.until("combo list visible before opening", lambda:
	    m.color(x0 + 280, y0 + 110) == "f0f0f0")
	m.shot("dialog")
	yield "a modal resource dialog and its icon"
	click(50, 88)			# second list item
	click(315, 70)			# open drop-down
	m.until("combo list did not open", lambda:
	    m.color(x0 + 280, y0 + 110) == "ffffff")
	m.shot("dropdown")
	click(230, 110)			# second combo item
	click(332, 177)			# SCROLLBAR
	click(411, 274)			# vertical
	click(395, 291)			# horizontal
	click(25, 12)
	# The menu overlaps both a label and a list. Ensure it actually
	# covers the controls even if the command would be delivered anyway.
	m.until("popup painted under its siblings", lambda:
	    m.color(x0 + 75, y0 + 61) == "cccccc")
	m.shot("menu")
	click(45, 36)			# File > Open
	m.shot("chosen")
	click(285, 233)			# OK
	time.sleep(2)
	m.key("ctrl-alt-backspace")
	m.wait(r"^# ?$")
	m.type("grep 'winrun: no font' /tmp/w; echo font=$?\n")
	if "font=1" not in m.wait(r"^font=[0-9]+$").splitlines():
		raise RuntimeError("winrun: no font or unreadable /tmp/w")
	m.type("cat /tmp/w\n")
	m.wait(r"^rc=63$")		# one bit for each notification
	yield "list, combo, scroll control, both window bars and a menu command"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("--widgets", action="store_true")
	a.add_argument("-k", action="store_true")
	a.add_argument("case", nargs="?", default="bios")
	a = a.parse_args()

	if a.s:
		a.s = os.path.abspath(a.s)  # make_image changes the current directory
		os.makedirs(a.s, exist_ok=True)
	if not a.k:
		make_disk(a.widgets)
	m = display.Desk(a.case, a.s)
	try:
		for name in (widget_steps if a.widgets else steps)(m):
			print("ok    %s" % name, flush=True)
	except RuntimeError as e:
		print("FAIL  %s" % e, flush=True)
		m.key("ctrl-alt-backspace")
		time.sleep(2)
		m.type("cat /tmp/w\n")
		time.sleep(2)
		print(m.text()[-1500:])
		return 1
	finally:
		m.p.kill()
		m.p.wait()
	return 0


if __name__ == "__main__":
	sys.exit(main())
