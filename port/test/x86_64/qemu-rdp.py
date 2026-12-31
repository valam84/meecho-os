#!/usr/bin/env python3
"""Launcher smoke test in the MEECHO image built with MEECHO_RDP=yes.

As for qemu-display.py the guest has no network adapter. Test a connection
failure, then switch to the server settings. No credentials are needed.
"""
import argparse
import importlib.util
import os
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("display", HERE + "/qemu-display.py")
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)


def click(m, dx, dy):
	m.move(dx, dy)
	time.sleep(.3)
	m.mon("mouse_button 1")
	time.sleep(.2)
	m.mon("mouse_button 0")
	time.sleep(.4)


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	m.type("cd /tmp; export HOME=/tmp; displayd -v 2>d& sleep 2; rdp 2>w; echo over\n")
	m.until("launcher", lambda: m.color(1110, 662) == "2e5a82", 80)
	m.shot("launcher")
	m.key("ctrl-n")
	m.type("127.0.0.1")
	time.sleep(.4)
	m.key("ctrl-s")
	m.until("profile", lambda: m.color(435, 411) == "263c62", 15)
	m.shot("profile")
	click(m, 168, -88)
	m.key("ret")
	time.sleep(5)
	m.shot("connection")
	click(m, -561, 258)
	m.until("server settings", lambda: m.color(800, 370) == "283142", 15)
	m.shot("server")
	m.key("alt-f4")
	time.sleep(2)
	m.key("ctrl-alt-backspace")
	time.sleep(2)
	m.type("cat .meecho-rdp\n")
	m.wait(r"^127\.0\.0\.1\s+127\.0\.0\.1\s+0\s+false", 20)
	print("ok    RDP launcher, profile, settings and return to the console")


def main():
	p = argparse.ArgumentParser()
	p.add_argument("-s")
	p.add_argument("-k", action="store_true")
	args = p.parse_args()
	if args.s:
		os.makedirs(args.s, exist_ok=True)
	if not args.k:
		display.make_disk()
	m = display.Desk("uefi-1080", args.s)
	try:
		steps(m)
	finally:
		m.p.kill()
		m.p.wait()


if __name__ == "__main__":
	main()
