#!/usr/bin/env python3
"""The battery's sign on the desktop's panel, on a laptop made up in QEMU
(port/test/acpi/laptop.asl): the charge, the mains, the list behind the sign,
what is said when little is left, and a battery taken out.

	qemu-power.py [-s shots-dir] [-k]		as qemu-shell.py

Needs iasl (IASL=, package acpica-tools).
"""
import importlib.util
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name, path):
	spec = importlib.util.spec_from_file_location(name, HERE + path)
	m = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(m)
	return m


tray = load("tray", "/qemu-tray.py")
laptop = load("laptop", "/../acpi/qemu-laptop.py")
CASES = tray.CASES
GREEN, YELLOW, RED, TEXT = [tray.PALETTE[c].lower()
    for c in ("green", "yellow", "red", "text")]
RAM = "/dev/shm/meecho-power-%d" % os.getpid()
AML = "/tmp/power-%d.aml" % os.getpid()
# UEFI keeps its own things at the end of the memory: the laptop's words are
# in the middle, and beyond what the system uses.
SIZE = 2 << 30


def steps(m):
	w, h = tray.desktop(m)
	sign = w - 176, h - 22		# 76 wide
	top = h - 52 - 212		# of the list, 300 wide
	bar = w - 308 + 16, top + 101	# its middle's left end

	def has(color, x, y, cw, ch):
		_, _, px = m.picture()
		c = bytes.fromhex(color)
		return any(px[(j * w + i) * 3:][:3] == c
		    for j in range(y, y + ch) for i in range(x, x + cw))

	def shows(color):
		return lambda: has(color, w - 214, h - 40, 76, 36)

	def note(color):		# its icon, the lowest of the notes
		return has(color, w - 360, h - 160, 24, 100)

	def filled(percent):
		def f():
			_, _, px = m.picture()
			row = px[(bar[1] * w + bar[0]) * 3:][:268 * 3]
			c = bytes.fromhex(tray.edit.ACCENT)
			n = sum(row[i:i + 3] == c for i in range(0, 804, 3))
			return abs(n - 268 * percent // 100) <= 6
		return f

	words.set(**laptop.START)
	m.until("no sign", shows(TEXT), 40)
	if shows(GREEN)() or shows(YELLOW)():
		raise RuntimeError("the sign has a colour")
	tray.click(m, sign, (w, h))
	m.until("not 75 percent", filled(75))
	m.shot("battery")
	yield "three quarters, on the battery"

	words.set(ac=1, state=2, rate=2000, remaining=2000)
	m.until("not 50 percent", filled(50), 40)
	m.until("not charging", shows(GREEN), 40)
	m.shot("charging")
	m.key("esc")
	time.sleep(1)
	if filled(50)():
		raise RuntimeError("the list is still there")
	yield "charging, with the list open"

	words.set(ac=0, state=1, rate=1000, remaining=600)
	m.until("nothing said at 15 percent", lambda: note(YELLOW), 40)
	m.shot("low")
	m.until("the sign is not yellow", shows(YELLOW))
	m.until("the note stays", lambda: not note(YELLOW), 20)
	words.set(remaining=240)
	m.until("nothing said at 6 percent", lambda: note(RED), 40)
	m.shot("last")
	m.until("the sign is not red", shows(RED))
	m.until("the note stays", lambda: not note(RED), 20)
	yield "low, and nearly empty: each is told"

	words.set(remaining=3000)
	m.until("still red", lambda: not shows(RED)(), 40)
	m.key("meta_l-equal", "meta_l-equal")
	time.sleep(4)
	m.shot("scale-150")
	m.key("meta_l-minus", "meta_l-minus")
	time.sleep(4)
	tray.click(m, sign, (w, h))
	m.until("not 75 percent", filled(75))
	words.set(present=0)
	m.until("the list stays", lambda: not filled(75)(), 40)
	time.sleep(1)
	m.shot("none")
	# The network's sign has moved to where the battery's was.
	net = w - 157, h - 22
	tray.click(m, net, (w, h))
	m.shot("network")
	if has(TEXT, w - 214, h - 40, 40, 36):
		raise RuntimeError("the sign is still there")
	yield "taken out: no sign"

	m.key("esc", "ctrl-alt-backspace")
	m.wait(r"^over$")


if __name__ == "__main__":
	subprocess.run([os.environ.get("IASL", "iasl"), "-p", AML[:-4],
	    HERE + "/../acpi/laptop.asl"], check=True,
	    stdout=subprocess.DEVNULL)
	os.environ["QEMU_MEM"] = str(SIZE >> 20)
	os.environ["BOOTARGS"] = "bootramdisk=1 console=tty00 maxmem=960"
	CASES["uefi-1080"] = CASES["uefi-1080"] + ["-machine",
	    "q35,memory-backend=ram", "-object", "memory-backend-file,id=ram,"
	    "size=%d,share=on,mem-path=%s" % (SIZE, RAM),
	    "-acpitable", "file=" + AML]
	words = laptop.Words(RAM, SIZE)
	tray.edit.steps = steps
	try:
		sys.exit(tray.edit.main())
	finally:
		words.close()
		os.unlink(AML)
