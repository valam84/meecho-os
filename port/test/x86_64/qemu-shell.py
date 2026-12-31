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

ACCENT = "7fc8ff"


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	# What happens to the system while the desktop has the keyboard.
	m.type("(sleep 45; shell notify 'Готово' 'Копирование окончено'; "
	    "sleep 3; minix-service refresh readclock.drv) >l 2>&1 &\n")
	m.type("desktop -v; echo over\n")
	start = 26, h - 22
	m.until("no panel", lambda: m.color(*start) == ACCENT, 30)
	time.sleep(1)
	m.shot("panel")
	yield "the panel"

	m.key("meta_l")
	time.sleep(1.5)
	m.shot("start")
	m.type("ui")
	time.sleep(1)
	m.shot("found")
	m.key("ret")
	time.sleep(3)
	m.shot("uidemo")
	yield "a program from the start menu, by the keys"

	m.move(-3000, 3000)
	m.move(20, -20)
	m.mon("mouse_button 1")
	m.mon("mouse_button 0")
	time.sleep(1)
	m.key("down")
	m.shot("again")
	m.key("ret")
	time.sleep(3)
	m.shot("windemo")
	m.mon("sendkey alt-tab 2500")
	time.sleep(1.2)
	m.shot("switch")
	time.sleep(2.5)
	yield "Alt-Tab"
	time.sleep(20)
	m.shot("notes")
	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.shot("over")
	print(m.text())
	yield "the end"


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
		print("FAIL  %s" % e, flush=True)
		return 1
	finally:
		m.p.kill()
		m.p.wait()
	return 0


if __name__ == "__main__":
	sys.exit(main())
