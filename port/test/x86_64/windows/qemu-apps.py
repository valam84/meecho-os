#!/usr/bin/env python3
"""Run unpacked Windows applications, one at a time in disposable QEMU guests.

    qemu-apps.py [directory] [-s screenshots] [--case bios]

Keep private DLLs next to each executable. No application is downloaded.
The Uninstall dialog is cancelled. Never confirm a removal.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import zipfile

APPS = {"uninstall.exe", "puttygen.exe", "putty.exe", "7zfm.exe",
    "akelpad.exe", "scite.exe", "notepad++.exe", "winmergeu.exe",
    "wxhexeditor.exe", "wxhexeditor-64bit.exe"}


def disk(display, app):
	suite = display.suite
	base = suite.base_proto
	# mkfs proto fields cannot contain spaces. Use private staging names.
	stage = Path(display.WORK) / "pe"
	stage.mkdir(parents=True, exist_ok=True)
	# Copy distribution templates, not private sessions or recent files.
	templates = {"dolocalconf.xml", "disablenppautoupdate.xml",
	    "langs.model.xml", "stylers.model.xml"}
	files = [app] + sorted(f for f in app.parent.iterdir()
	    if f.is_file() and (f.suffix.lower() in (".dll", ".ini", ".properties")
	    or (app.name.lower() == "notepad++.exe" and f.name.lower() in templates)))
	entries = ""
	if app.name.lower() == "7zfm.exe":
		archive = stage / "sample.zip"
		with zipfile.ZipFile(archive, "w") as z:
			z.writestr("inside.txt", "meecho")
		entries += suite.entry(3, "sample.zip", archive)
	for i, f in enumerate(files):
		if re.search(r"\s", f.name):
			raise RuntimeError("unsupported space in guest file name " + f.name)
		dest = stage / str(i)
		shutil.copyfile(f, dest)
		entries += suite.entry(3, f.name, dest)
	suite.base_proto = lambda: suite.insert(base(), "usr/bin", entries)
	try:
		display.make_disk()
	finally:
		suite.base_proto = base


def run(m, app):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	# Start the program after the empty desktop has settled. Its stdout
	# and stderr must not change the screen used to detect the window.
	# /N prevents the uninstaller from spawning a detached copy in /tmp.
	arg = " /N" if app.name.lower() == "uninstall.exe" else ""
	if app.name.lower() == "7zfm.exe":
		arg = r" 'C:\usr\bin\sample.zip'"
	editor = app.name.lower() in ("akelpad.exe", "notepad++.exe", "scite.exe")
	if editor:
		m.type("echo original >/tmp/edit.txt\n")
		arg = " edit.txt"
		if app.name.lower() == "notepad++.exe":
			arg = " -nosession -multiInst edit.txt"
	w, h, _ = m.picture()
	m.type("cd /tmp; displayd 2>/tmp/d & sleep 12; /usr/bin/" + app.name + arg +
	    " >/tmp/app 2>&1; echo status=$? >>/tmp/app\n")
	# A slow compositor can itself look like a window appearing over
	# the console. Require the same empty desk as qemu-display.py.
	m.expect(w // 2, h // 2)
	_, _, empty = m.picture()
	m.shot("desktop")

	def visible():
		_, _, px = m.picture()
		# Sample every 16th pixel. Ignore the pointer and small changes.
		# The short-lived 7-Zip "Opening..." window is about 660 by
		# 400. Require the larger file manager before pressing Tab.
		threshold = 19000 if app.name.lower() == "7zfm.exe" else 500
		return sum(a != b for a, b in zip(empty[::48], px[::48])) > threshold

	opened = False
	try:
		m.until("no window", visible, 40)
		time.sleep(3 if editor or app.name.lower() == "7zfm.exe" else 1)
		opened = visible()
		if opened:
			m.shot("opened")
			if editor:
				m.key("ctrl-a")
				m.type("meecho")
				m.key("ctrl-s")
			else:
				m.key("tab")
			time.sleep(.8)
			m.shot("saved" if editor else "tab")
			m.key("alt-f4")
			# Do not pull the display out from under a program still
			# saving its preferences. Even a small dialog must be gone.
			m.until("window still open", lambda: m.picture()[2] == empty, 30)
			time.sleep(2)
	except RuntimeError:
		m.shot("still-open" if opened else "no-window")
		opened = False
	m.key("ctrl-alt-backspace")
	m.wait(r"^# ?$", 20)
	m.type("cat /tmp/app\n")
	out = m.wait(r"^status=[0-9]+$")
	status = int(re.search(r"^status=(\d+)$", out, re.M)[1])
	m.shot("exit")
	if not opened or status >= 126 or (editor and status) or re.search(r"SIGSEGV|Segmentation fault", out):
		raise RuntimeError("window=%s exit=%d\n%s" % (opened, status, out[-800:]))
	if editor:
		m.type("cat /tmp/edit.txt; echo\n")
		m.wait(r"^meecho$")
	print("ok    %s window, %s, Alt-F4, exit=%d" %
	    (app.name, "saved edit" if editor else "Tab", status))


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("directory", nargs="?", type=Path)
	parser.add_argument("-s", type=Path, default=Path("shots"))
	parser.add_argument("--case", default="bios")
	args = parser.parse_args()
	if args.directory is None:
		print("SKIP  no Windows application directory supplied")
		return 0
	apps = sorted(f for f in args.directory.resolve().rglob("*")
	    if f.is_file() and f.name.lower() in APPS)
	if not apps:
		parser.error("no supported Windows applications found")
	shots = args.s.resolve()
	os.environ.setdefault("WORK_DIR", os.path.join(os.environ.get("OBJ",
	    os.path.expanduser("~/obj-amd64")), "work-apps"))
	spec = importlib.util.spec_from_file_location("display",
	    Path(__file__).resolve().parents[1] / "qemu-display.py")
	display = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(display)
	display.PICTURE = display.make_picture()
	failed = False
	for i, app in enumerate(apps):
		dest = shots / ("%d-%s" % (i, app.stem))
		dest.mkdir(parents=True, exist_ok=True)
		try:
			disk(display, app)
			m = display.Desk(args.case, str(dest))
			try:
				run(m, app)
			finally:
				m.p.kill()
				m.p.wait()
		except (OSError, RuntimeError, subprocess.CalledProcessError) as e:
			print("FAIL  %s: %s" % (app, e))
			failed = True
	return int(failed)


if __name__ == "__main__":
	sys.exit(main())
