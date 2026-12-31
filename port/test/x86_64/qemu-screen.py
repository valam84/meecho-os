#!/usr/bin/env python3
"""The screen, keyboard and mouse of a PC, in QEMU, used the way a person does.

The disk image is started by GRUB on BIOS and on UEFI, on a machine WITHOUT a
serial port, so there is no other way in: what is typed goes through the PS/2
keyboard (QEMU's sendkey), and what is checked is read off the picture on the
monitor, cell by cell, with the font it was drawn with.

	qemu-screen.py [-s shots-dir] [-k] [case ...]

Cases: bios, uefi, uefi-1080 (the font is drawn doubled there), usb-bios,
usb-uefi, ohci-bios and ohci-uefi (no PS/2: a USB keyboard and mouse, on xHCI
or on the older controllers; ends with poweroff).  -s keeps a
picture of each step as PNG (needs PIL), -k keeps the image of the previous
run.  Needs what releasetools/amd64_diskimage.sh needs, OVMF for the UEFI
cases, and the system built by port/build-amd64.sh.
"""
import argparse
import collections
import importlib.util
import os
import re
import shutil
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("suite", HERE + "/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)
WORK = suite.WORK = os.environ.get("WORK_DIR",
    suite.OBJ + "work-screen") + "/"
OVMF = os.environ.get("OVMF", "/usr/share/OVMF")
PROGRAMS = ["port/test/fb/fbflip.c", "port/test/usbmouse/mouseev.c"]
OHCI = ["-device", "ich9-usb-ehci1,id=e", "-device",
    "pci-ohci,id=o,masterbus=e.0,firstport=0,num-ports=6",
    "-device", "pci-ohci,id=p", "-device", "usb-mouse,id=m,bus=e.0,port=1",
    "-device", "usb-hub,bus=p.0,port=1", "-device",
    "usb-kbd,bus=p.0,port=1.2"]
CASES = {"bios": [], "uefi": [], "uefi-1080": ["-vga", "none", "-device",
    "VGA,edid=on,xres=1920,yres=1080,vgamem_mb=32"],
    # No PS/2 at all: everything comes over USB.  nec-usb-xhci interrupts by
    # message and UEFI on q35 puts its registers above 4 GiB; qemu-xhci has a
    # wire, the keyboard hangs off a hub and the mouse is on a controller of
    # its own.
    "usb-bios": ["-machine", "pc,i8042=off", "-device", "qemu-xhci,id=a",
	"-device", "usb-hub,bus=a.0,port=1", "-device",
	"usb-kbd,bus=a.0,port=1.3", "-device", "nec-usb-xhci,id=b",
	"-device", "usb-mouse,bus=b.0"],
    "usb-uefi": ["-machine", "q35,i8042=off", "-device", "nec-usb-xhci",
	"-device", "usb-kbd", "-device", "usb-mouse"],
    # The connectors of an AMD laptop of 2013: an EHCI whose slow devices are
    # its companion's, and an OHCI on its own.  The mouse is in the first, the
    # keyboard behind a hub in the second.
    "ohci-bios": ["-machine", "pc,i8042=off"] + OHCI,
    "ohci-uefi": ["-machine", "q35,i8042=off"] + OHCI}


def make_disk():
	os.makedirs(WORK, exist_ok=True)
	text = ""
	for src in PROGRAMS:
		name = os.path.basename(src)[:-2]
		subprocess.check_call([suite.CROSS + "gcc", "-O2", "-static",
		    "-Wall", "-o", WORK + name, suite.SRC + "/" + src])
		text += suite.entry(3, name, WORK + name)
	suite.make_image(lambda: suite.insert(suite.base_proto(), "usr/bin",
	    text))
	subprocess.check_call(["bash", suite.SRC +
	    "/releasetools/amd64_diskimage.sh", WORK + "disk.img"],
	    env=dict(os.environ, WORK_DIR=WORK, GRUB_TIMEOUT="0"),
	    stdout=subprocess.DEVNULL)


def load_font():
	text = open(suite.SRC + "/sys/dev/wsfont/spleen8x16.h",
	    encoding="latin-1").read()
	nums = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})",
	    text[text.index("_data[] = {"):]))
	glyphs = {}
	for i in range(95):		# printable ASCII, from the space on
		g = nums[i * 16:i * 16 + 16]
		glyphs.setdefault(g, chr(32 + i))
		glyphs.setdefault(bytes(b ^ 255 for b in g), chr(32 + i))
	return glyphs


GLYPHS = load_font()

KEYS = {" ": "spc", "\n": "ret", "-": "minus", "=": "equal", "/": "slash",
    "\t": "tab", ".": "dot", ",": "comma", ";": "semicolon", "'": "apostrophe",
    "\\": "backslash", "`": "grave_accent", "[": "bracket_left",
    "]": "bracket_right"}
SHIFTED = dict(zip('_+?><:"|~{}!@#$%^&*()', '-=/.,;\'\\`[]1234567890'))


class Machine:
	def __init__(self, case, shots):
		self.case, self.shots, self.nshot = case, shots, 0
		mon = WORK + case + ".mon"
		cmd = ["qemu-system-x86_64", "-cpu", "max", "-m", os.environ.get("QEMU_MEM", "1024"),
		    "-smp", os.environ.get("QEMU_SMP", "1"),
		    "-net", "none", "-no-reboot", "-display", "none",
		    "-serial", "none", "-parallel", "none",
		    "-monitor", "unix:%s,server,nowait" % mon,
		    "-drive", "format=raw,snapshot=on,file=" + WORK +
		    "disk.img"] + CASES[case]
		if "bios" not in case:
			shutil.copy(OVMF + "/OVMF_VARS_4M.fd", WORK + case +
			    ".vars")
			cmd += ["-drive", "if=pflash,format=raw,readonly=on,"
			    "file=" + OVMF + "/OVMF_CODE_4M.fd", "-drive",
			    "if=pflash,format=raw,file=" + WORK + case +
			    ".vars"]
		self.p = subprocess.Popen(cmd)
		self.s = socket.socket(socket.AF_UNIX)
		for _ in range(50):
			try:
				self.s.connect(mon)
				break
			except OSError:
				time.sleep(.1)
		self.answer()

	def answer(self):
		buf = b""
		while not buf.endswith(b"(qemu) "):
			d = self.s.recv(65536)
			if not d:
				raise RuntimeError("QEMU is gone")
			buf += d

	def mon(self, line):
		self.s.sendall(line.encode() + b"\n")
		self.answer()

	def picture(self):
		f = WORK + self.case + ".ppm"
		self.mon("screendump " + f)
		d = open(f, "rb").read()
		m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", d)
		return int(m.group(1)), int(m.group(2)), d[m.end():]

	def text(self):
		"""The screen as lines; a cell that is no letter is '\\x7f'."""
		w, h, px = self.picture()
		k = 2 if min(w, h) >= 1000 else 1
		lines = []
		for row in range(h // (16 * k)):
			out = ""
			for col in range(w // (8 * k)):
				cell = []
				for y in range(16):
					o = 3 * ((row * 16 + y) * k * w +
					    col * 8 * k)
					cell += [px[o + 3 * k * x:
					    o + 3 * k * x + 3]
					    for x in range(8)]
				n = collections.Counter(cell).most_common(2)
				bg = n[0][0]
				g = bytes(sum((cell[y * 8 + x] != bg) <<
				    (7 - x) for x in range(8))
				    for y in range(16))
				out += GLYPHS.get(g, "\x7f")
			lines.append(out.rstrip())
		return "\n".join(lines).rstrip()

	def wait(self, pattern, limit=20):
		end = time.time() + limit
		while True:
			t = self.text()
			if re.search(pattern, t, re.M):
				return t
			if time.time() > end:
				self.shot("failed")
				raise RuntimeError("no %r on the screen:\n%s" %
				    (pattern, t))
			time.sleep(.3)

	def key(self, *names):
		for n in names:
			self.mon("sendkey %s 15" % n)
			time.sleep(.04)

	def type(self, text):
		for c in text:
			if c in SHIFTED:
				b = SHIFTED[c]
				self.key("shift-" + KEYS.get(b, b))
			elif c.isupper():
				self.key("shift-" + c.lower())
			else:
				self.key(KEYS.get(c, c))

	def shot(self, name):
		if not self.shots:
			return
		from PIL import Image
		w, h, px = self.picture()
		self.nshot += 1
		Image.frombytes("RGB", (w, h), px).save("%s/%s-%d-%s.png" %
		    (self.shots, self.case, self.nshot, name))


def steps(m):
	"""One check after another; each yields its name when it has passed."""
	t = m.wait(r"^login: ?$", 90)
	if "Derived from MINIX 3" not in t:
		raise RuntimeError("the boot messages are not there:\n" + t)
	m.shot("login")
	yield "the kernel's messages and login: on the screen"

	m.type("root\n")
	m.wait(r"^# ?$")
	m.type("echo 'Hello, PC!' $((6*7))_{ok}|cat\n")
	m.wait(r"^Hello, PC! 42_\{ok\}$")
	yield "login and a command from the keyboard, with Shift"

	m.type("echo ac")
	m.key("left")
	m.type("b\n")
	m.wait(r"^abc$")
	m.key("caps_lock")
	m.type("echo caps")
	m.key("caps_lock")
	m.type("\n")
	m.wait(r"^# ECHO CAPS$")
	m.type("cat\n")
	time.sleep(1)			# too soon, it would hit the shell
	m.key("ctrl-c")
	m.type("echo $?.\n")
	m.wait(r"^130\.$")
	yield "arrows, Caps Lock and Ctrl-C"

	m.type("i=0; while [ $i -lt 150 ]; do i=$((i+1)); echo line $i; done\n")
	t = m.wait(r"^line 150\n# ?$")
	got = [int(n) for n in re.findall(r"^line (\d+)$", t, re.M)]
	if len(got) < 30 or got != list(range(got[0], 151)):
		raise RuntimeError("scrolled wrong:\n" + t)
	m.shot("scroll")
	yield "scrolling"

	m.type("clear; ls -l / /service; fbflip\n")
	t = m.wait(r"^FBFLIP checks \d+ failed \d+$", 30)
	if not re.search(r"^FBFLIP checks \d+ failed 0$", t, re.M):
		raise RuntimeError(t)
	m.shot("shell")
	yield "a program's own buffers on the screen, and the console back"

	m.type("mouseev -q -t 6\n")
	time.sleep(1.5)
	m.mon("mouse_move 30 20")
	m.mon("mouse_move -5 7")
	m.mon("mouse_button 1")
	m.mon("mouse_button 0")
	# Two moves within one look at a USB mouse are one: 4 events, not 6.
	m.wait(r"^MOUSE events [46] x 25 y 27 wheel 0 b1 1/1 b2 0/0 b3 0/0", 15)
	yield "the mouse: movement and a click"

	if "usb" in m.case or "ohci" in m.case:
		yield from usb_crash(m)
		if "ohci" in m.case:
			yield from ohci_more(m)
		m.type("poweroff\n")
		try:
			m.p.wait(30)
		except subprocess.TimeoutExpired:
			raise RuntimeError("still on:\n" + m.text())
		yield "poweroff switches the machine off"
		return

	m.type("minix-service refresh tty\n")	# it cannot be: the system stops
	m.wait(r"^Restarting in 30 seconds", 20)
	if "kernel panic: " not in m.text():
		raise RuntimeError("no reason given:\n" + m.text())
	m.shot("panic")
	yield "a panic shows on the screen"


def usb_crash(m):
	"""
	The drivers of the controllers are killed three times and then replaced
	alive (refresh); what is plugged in has to work again without anybody touching it.  The command
	that kills waits first: the last key's release has to be out.
	"""
	name, label = ("ohci", "usbd4") if "ohci" in m.case else ("xhci",
	    "usbd")
	for n in range(1, 5):
		kill = ("minix-service refresh %s && echo k''illed" % label
		    if n == 4 else "for p in /proc/[0-9]*; do grep -q ' %s ' "
		    "$p/psinfo && kill -9 ${p#/proc/} && echo k''illed; done"
		    % name)
		m.type("clear; sleep 1; %s\n" % kill)
		m.wait(r"^killed$", 10)
		keyboard_back(m, n)
	yield "the keyboard, after its controller's driver fell and was replaced"

	mouse_works(m)
	yield "and the mouse"


def keyboard_back(m, n):
	end = time.time() + 40
	while True:				# keys typed too soon are lost
		time.sleep(2)
		m.key("ctrl-c")			# half a word may be there
		m.type("\necho alive %d\n" % n)
		time.sleep(1)
		if re.search(r"^alive %d$" % n, m.text(), re.M):
			return
		if time.time() > end:
			m.shot("dead")
			raise RuntimeError("no keyboard after restart %d:\n%s" %
			    (n, m.text()))


def mouse_works(m):
	m.type("clear; mouseev -q -t 6\n")
	time.sleep(1.5)
	m.mon("mouse_move 30 20")
	m.mon("mouse_button 1")
	m.mon("mouse_button 0")
	m.wait(r"^MOUSE events 4 x 30 y 20 wheel 0 b1 1/1", 15)


def ohci_more(m):
	m.mon("device_del m")
	time.sleep(2)
	m.mon("device_add usb-mouse,id=m2,bus=e.0,port=3")
	time.sleep(3)
	mouse_works(m)
	yield "the mouse, moved to another connector"

	# A line that says nothing: the controllers are looked at by the clock.
	m.type("clear; sleep 1; minix-service down usbd4; minix-service up "
	    "/service/ohci -label usbd4 -args 'irq=0 log=1'\n")
	keyboard_back(m, 9)
	mouse_works(m)
	yield "both, without interrupts"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a.add_argument("cases", nargs="*", default=list(CASES))
	a = a.parse_args()

	if a.s:
		os.makedirs(a.s, exist_ok=True)
	if not a.k:
		make_disk()
	bad = 0
	for case in a.cases:
		m = Machine(case, a.s)
		try:
			for name in steps(m):
				print("ok    %-10s %s" % (case, name),
				    flush=True)
		except (RuntimeError, OSError, subprocess.TimeoutExpired) as e:
			bad += 1
			print("FAIL  %-10s %s" % (case, e), flush=True)
		finally:
			m.p.kill()
			m.p.wait()
	return bad != 0


if __name__ == "__main__":
	sys.exit(main())
