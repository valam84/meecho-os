#!/usr/bin/env python3
"""The network's sign on the desktop's panel, on a PC in QEMU: a card whose
cable is pulled out and put back, the list behind the sign, the driver
killed; and a PC without a card.

	qemu-tray.py [-s shots-dir] [-k]		as qemu-shell.py
"""
import importlib.util
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("edit", HERE + "/qemu-edit.py")
edit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(edit)
display = edit.display
CASES = display.screen.CASES
PLAIN = CASES["uefi-1080"]

PALETTE = dict(re.findall(r"^(\w+)\s+#?([0-9a-fA-F]{6})",
    open(HERE + "/../../../minix/share/style/palette").read(), re.M))
GREEN, YELLOW = PALETTE["green"].lower(), PALETTE["yellow"].lower()


def desktop(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	m.type("desktop -v; echo over\n")
	m.until("no panel", lambda: m.color(17, h - 22) == edit.ACCENT, 30)
	return w, h


def click(m, at, size):
	m.move(3000, 3000)
	m.move(at[0] - size[0] + 1, at[1] - size[1] + 1)
	time.sleep(2)
	m.mon("mouse_button 1")
	time.sleep(.1)
	m.mon("mouse_button 0")
	time.sleep(1)


def steps(m):
	w, h = desktop(m)
	sign = w - 157, h - 22
	top = h - 52 - 181		# of the list

	def has(color, x, y, cw, ch):
		_, _, px = m.picture()
		c = bytes.fromhex(color)
		return any(px[(j * w + i) * 3:][:3] == c
		    for j in range(y, y + ch) for i in range(x, x + cw))

	def waits():			# the dot of "no address yet"
		return has(YELLOW, sign[0], sign[1], 16, 16)

	def says(color):		# the line under the card's name
		return has(color, w - 298, top + 89, 120, 24)

	click(m, sign, (w, h))
	m.until("no address", lambda: says(GREEN), 40)
	m.shot("ready")
	if waits():
		raise RuntimeError("the sign waits for an address it has")
	yield "the address that DHCP has given"

	m.mon("set_link nic0 off")
	m.until("the cable is not missed", lambda: not says(GREEN))
	time.sleep(1)
	m.shot("no-cable")
	m.mon("set_link nic0 on")
	m.until("the cable is not seen", lambda: says(GREEN), 40)
	yield "the cable pulled out and put back, with the list open"

	m.key("esc")
	time.sleep(1)
	if says(GREEN):
		raise RuntimeError("the list is still there")
	m.key("meta_l-ret")
	time.sleep(3)
	m.type("minix-service refresh e1000_0\n")
	time.sleep(4)
	click(m, sign, (w, h))
	m.until("no address after a restart", lambda: says(GREEN), 40)
	m.shot("restarted")
	m.key("esc")
	time.sleep(1)
	yield "the driver started anew"

	m.type("ifconfig em0 delete\n")
	m.until("the address is not missed", waits)
	m.shot("no-address")
	m.type("ifconfig em0 inet 10.0.2.15/24\n")
	m.until("the address is not seen", lambda: not waits())
	yield "an address taken away and given"

	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.p.kill()
	m.p.wait()
	CASES["uefi-1080"] = PLAIN
	m = display.Desk("uefi-1080", m.shots)
	try:
		desktop(m)
		where = w - 200, top + 170
		before = m.color(*where)
		click(m, sign, (w, h))
		m.shot("no-card")
		if m.color(*where) == before:
			raise RuntimeError("no list")
	finally:
		m.p.kill()
		m.p.wait()
	yield "no card at all"


if __name__ == "__main__":
	CASES["uefi-1080"] = PLAIN + ["-netdev", "user,id=n0", "-device",
	    "e1000,netdev=n0,id=nic0"]
	edit.steps = steps
	sys.exit(edit.main())
