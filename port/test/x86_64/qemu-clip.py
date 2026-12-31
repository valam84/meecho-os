#!/usr/bin/env python3
# The clipboard of the desktop: what the editor has copied is pasted into
# the terminal and into the start menu, and what the terminal has copied into
# the editor, by the keys and by a menu; it outlives the display server and
# the program that it is from.  Meanwhile a program that is after it, windemo
# -c, gets nothing until the user clicks on its window.
#
#	python3 port/test/x86_64/qemu-clip.py [-s dir] [-k]
#
# As qemu-shell.py: -s keeps pictures, -k takes the disk as it is.

import importlib.util
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("edit",
    os.path.join(here, "qemu-edit.py"))
edit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(edit)


WORD = 429, 149		# in the terminal's first line
PASTE = 78		# how far down the menu that is


def steps(m):
	m.wait(r"^login: ?$", 120)
	m.type("root\n")
	m.wait(r"^# ?$")
	w, h, _ = m.picture()
	m.type("desktop -v; echo over\n")

	def is_(x, y, color=edit.ACCENT):
		return lambda: m.color(x, y) == color

	def button(i):
		return 56 + 214 * i + 105, h - 5

	def front(i):
		m.key("meta_l-%d" % (i + 1))
		m.until("window %d is not in front" % i, is_(*button(i)))
		time.sleep(.5)

	def click(x, y, b=1, n=1):
		m.move(-3000, -3000)
		m.move(x, y)
		time.sleep(2)
		for _ in range(n):
			m.mon("mouse_button %d" % b)
			time.sleep(.05)
			m.mon("mouse_button 0")
			time.sleep(.05)
		time.sleep(.5)

	start = (17, h - 22)
	m.until("no panel", is_(*start), 30)
	m.key("meta_l-ret")
	m.until("no terminal", is_(*button(0)))
	time.sleep(1)
	m.type("cd /root; edit a.txt &\n")
	m.until("no editor", is_(*button(1)))
	time.sleep(1)
	m.type("echo from the editor >one")
	m.key("ctrl-a")
	m.key("ctrl-c")
	front(0)
	m.type("windemo -c -n 1 -t 600 >snoop &\n")
	m.until("no windemo", is_(*button(2)))
	time.sleep(2)
	front(0)
	m.key("ctrl-shift-v")
	m.type("\n")
	time.sleep(1)
	m.shot("terminal")
	yield "from the editor to the terminal"

	# The word of the prompt's last line, by two clicks: the command that
	# prints it comes to stand in the first line.
	m.type("printf '\\033[H\\033[Jback\\n'\n")
	time.sleep(1)
	click(*WORD, 1, 2)
	m.key("ctrl-shift-c")
	time.sleep(.5)
	m.shot("chosen")
	front(1)
	m.key("ctrl-end")
	m.key("ret")
	m.key("ctrl-v")
	m.type("+")
	click(800, 500, 2)
	m.shot("offer")
	click(860, 500 + PASTE)
	m.key("ctrl-s")
	time.sleep(1)
	m.shot("editor")
	yield "from the terminal to the editor, and what is typed next is after it"

	front(2)
	time.sleep(1)
	front(0)
	m.type("cp snoop before\n")
	time.sleep(1)
	front(2)
	m.key("x")
	time.sleep(1)
	yield "the one that is after it has it only when a key is pressed there"

	front(0)
	m.type("kill -SEGV $(set -- /proc/*; for i; do read a b c n r "
	    "<$i/psinfo && [ $n = displayd ] && o=${i#/proc/}; done "
	    "2>/dev/null; echo $o)\n")
	time.sleep(5)
	m.until("no desktop again", lambda: is_(*start)() and
	    any(is_(*button(i))() for i in range(3)))
	m.type("echo two >")
	m.key("ctrl-shift-v")
	m.type("\n")
	time.sleep(1)
	m.shot("again")
	m.key("meta_l")
	time.sleep(1)
	m.key("ctrl-v")
	time.sleep(1)
	m.shot("menu")
	m.key("esc")
	yield "after a fall of the server it is still there"

	m.key("ctrl-alt-backspace")
	m.wait(r"^over$")
	m.type("printf '\\033[H\\033[J'; cat a.txt; echo; cat one back; "
	    "cat before; echo end-before; cat snoop; ls | grep forged; "
	    "echo end\n")
	seen = " ".join(m.wait(r"^end$").split())
	for want in ("echo from the editor >one back+back", "from the editor two",
	    "end-before"):
		if want not in seen:
			raise RuntimeError("no \"%s\" in: %s" % (want, seen))
	before, after = seen.split("end-before")
	if "got" in before or after.count('got "back"') != 1 or \
	    after.count("got") != 1 or "forged" in seen:
		raise RuntimeError("somebody was at the clipboard: %s" % seen)
	yield "the files say so too, and nothing was forged"


if __name__ == "__main__":
	edit.steps = steps
	sys.exit(edit.main())
