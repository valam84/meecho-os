#!/usr/bin/env python3
# The editor on the desktop: a file is made, searched, changed behind its
# back and left unsaved; the display server falls while something in it is
# not saved.  What it wrote is read by cat, on the console.
#
#	python3 port/test/x86_64/qemu-edit.py [-s dir] [-k]
#
# As qemu-shell.py: -s keeps pictures, -k takes the disk as it is.

import argparse
import importlib.util
import os
import sys
import time

spec = importlib.util.spec_from_file_location("display",
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu-display.py"))
display = importlib.util.module_from_spec(spec)
spec.loader.exec_module(display)

ACCENT = "7fc8ff"


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	m.type("desktop -v; echo over\n")

	def is_(x, y, color=ACCENT):
		return lambda: m.color(x, y) == color

	def button(i):
		return 56 + 214 * i + 105, h - 5

	start = (17, h - 22)
	m.until("no panel", is_(*start), 30)
	m.key("meta_l-ret")
	m.until("no terminal", is_(*button(0)))
	time.sleep(1)
	m.type("edit /root/a.txt &\n")
	m.until("no editor", is_(*button(1)))
	time.sleep(1)
	m.type("first line\n\tsecond\nthird")
	m.shot("typed")
	m.key("ctrl-s")
	time.sleep(1)
	m.shot("saved")
	yield "a new file, typed and saved"

	m.key("ctrl-f")
	time.sleep(.3)
	m.type("SEC")
	time.sleep(.5)
	m.shot("found")
	m.key("esc")
	m.type("2")			# in place of what was found
	m.key("ctrl-z")
	m.key("ctrl-y")
	time.sleep(.3)
	yield "a search, and there and back"

	m.key("meta_l-1")		# the terminal
	m.until("no terminal", is_(*button(0)))
	m.type("cp /root/a.txt /root/b.txt; echo mine >/root/a.txt; "
	    "kill -SEGV $(set -- /proc/*; for i; do read a b c n r "
	    "<$i/psinfo && [ $n = displayd ] && o=${i#/proc/}; done "
	    "2>/dev/null; echo $o)\n")
	time.sleep(5)
	m.until("no desktop again",
	    lambda: is_(*start)() and (is_(*button(0))() or is_(*button(1))()))
	m.shot("again")
	# Who comes back first is the first; the terminal is on top, as it was.
	other = 1 if is_(*button(0))() else 0
	m.key("meta_l-%d" % (other + 1))
	m.until("no editor", is_(*button(other)))
	time.sleep(.5)
	m.key("ctrl-s")
	time.sleep(1)
	m.shot("changed")
	m.key("esc")
	time.sleep(.5)
	yield "the server falls; the file was written by another: it asks"

	m.key("ctrl-shift-s")
	time.sleep(.7)
	m.key("ctrl-a")
	m.type("/root/c.txt\n")
	time.sleep(1)
	m.type("X")
	m.key("ctrl-q")
	time.sleep(.7)
	m.shot("leave")
	m.key("ret")			# save
	m.until("not gone", lambda: is_(*button(0))())
	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.type("printf '\\033[H\\033[J'; for i in a b c; do cat /root/$i.txt; "
	    "echo; done; ls -A /root | grep txt; echo end\n")
	seen = m.wait(r"^end$").split()
	want = ("mine first line second third first line 2Xond third "
	    "a.txt b.txt c.txt end").split()
	if want not in [seen[i:i + len(want)] for i in range(len(seen))]:
		raise RuntimeError("the files: %s" % " ".join(seen))
	yield "three files, and nothing beside them"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a = a.parse_args()
	if a.s:
		os.makedirs(a.s, exist_ok=True)
	if not a.k:
		display.make_disk()
	m = display.Desk("uefi-1080", a.s)
	try:
		for name in steps(m):
			print("ok    %s" % name, flush=True)
	except RuntimeError as e:
		print("FAIL  %s" % e, flush=True)
		m.shot("failed")
		return 1
	finally:
		m.p.kill()
		m.p.wait()
	return 0


if __name__ == "__main__":
	sys.exit(main())
