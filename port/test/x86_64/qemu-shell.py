#!/usr/bin/env python3
"""The desktop's shell (minix/rust/shell) on a PC in QEMU, at 1920x1080, by
the mouse and the keyboard: the panel, the start menu, Alt-Tab, notes.

	qemu-shell.py [-s shots-dir] [-k] [case]		as qemu-display.py
"""
import argparse
import importlib.util
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("display",
    HERE + "/qemu-display.py")
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)

ACCENT, INK = "7fc8ff", "1d2330"

# In a terminal of the desktop: the newest process of a name.
PID = ("p() { for i in /proc/[0-9]*; do read a b c n r <$i/psinfo && "
    "[ $n = $1 ] && o=${i#/proc/}; done; echo $o; }\n")


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	m.type("desktop -v; echo over\n")

	def is_(x, y, color=ACCENT):
		return lambda: m.color(x, y) == color

	def button(i):		# the line under the active window's
		return 56 + 214 * i + 105, h - 5

	def click(x, y, b=1):
		# QEMU's mouse says 127 points at a time: a long way takes it
		# a second and more.
		m.move(-3000, -3000)
		m.move(x, y)
		time.sleep(2)
		m.mon("mouse_button %d" % b)
		time.sleep(.1)
		m.mon("mouse_button 0")
		time.sleep(.5)

	start, bell = (17, h - 22), (w - 113, h - 28)
	m.until("no panel", is_(*start), 30)
	time.sleep(1)
	m.shot("panel")
	yield "the panel"

	# The menu is a line taller where the remote desktop is installed.
	more = 54 * os.path.exists(os.path.join(display.suite.OBJ, "minix/rust/rdp/rdp"))
	field = 210, h - 436 - more
	m.key("meta_l")
	m.until("no menu", is_(*field))
	time.sleep(.5)
	m.shot("start")
	m.type("ui")
	time.sleep(.5)
	m.shot("found")
	m.key("ret")
	m.until("no window", is_(*button(0)))
	m.until("the menu is still there", lambda: not is_(*field)())
	yield "a program from the start menu, by the keys"

	click(5, h - 3)
	m.until("no menu", is_(*field))
	click(60, h - 340 - more)		# the first: the terminal
	m.until("no terminal", is_(*button(1)))
	m.type("ls -l /\n")
	time.sleep(1.5)
	m.shot("terminal")
	yield "a terminal, by the mouse from the corner of the screen"

	m.type(PID + "clear() { printf '\\033[H\\033[2J'; }; clear\n")
	m.type("shell notify Done '12 files'; "
	    "minix-service refresh readclock.drv\n")
	m.until("no mark at the bell", is_(*bell))
	time.sleep(2)
	m.shot("notes")
	above = w - 200, h - 450
	bare = m.color(*above)
	click(*bell)
	m.until("no list", lambda: m.color(*above) != bare)
	m.until("still marked", lambda: not is_(*bell)())
	time.sleep(.5)
	m.shot("list")
	m.key("esc")
	m.until("the list stays", lambda: m.color(*above) == bare)
	yield "notes: from a program, and of a service that was restarted"

	# QEMU holds each key down for so long before the next.
	m.mon("sendkey alt-tab 1500")
	m.until("no other window", is_(*button(0)), 8)
	m.shot("switch")
	time.sleep(3)
	click(56 + 40, h - 20)
	m.until("not put away", is_(*button(1)))
	m.shot("away")
	click(56 + 40, h - 20)
	m.until("not back", is_(*button(0)))
	click(56 + 40, h - 20, 2)
	time.sleep(.5)
	m.shot("menu")
	m.key("up")
	m.key("ret")			# close
	time.sleep(1)
	m.until("not closed", is_(*button(0)))
	yield "Alt-Tab, windows put away and back, a window's menu"

	m.type("kill -SEGV $(p shell)\n")
	time.sleep(4)
	m.until("no shell again", lambda: is_(*start)() and is_(*button(0))())
	m.type("kill -SEGV $(p displayd)\n")
	time.sleep(4)
	m.until("no desktop again",
	    lambda: is_(*start)() and is_(*button(0))())
	m.type("ls /\n")
	time.sleep(1)
	m.shot("fallen")
	yield "the shell falls, the server falls: all comes back"

	# A late Files window takes focus and dismisses the start menu.
	# The ramdisk can be built without the file manager.
	m.key("meta_l-e")
	with open(display.WORK + "proto") as f:
		if any(line.split()[:2] == ["files", "---755"] for line in f):
			m.until("no Files window after Super+E", is_(*button(1)))
		else:
			time.sleep(1)
	m.key("meta_l")
	m.until("no menu", is_(*field))
	click(340, h - 80)		# to the console
	time.sleep(.5)
	m.shot("sure")
	click(350, h - 80)
	m.wait(r"^over$")
	print(m.text())
	yield "the way out"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a.add_argument("case", nargs="?", default="uefi-1080")
	a = a.parse_args()

	if a.s:
		a.s = os.path.abspath(a.s)  # make_image changes the current directory
		os.makedirs(a.s, exist_ok=True)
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
