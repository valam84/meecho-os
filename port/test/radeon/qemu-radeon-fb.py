#!/usr/bin/env python3
"""The screen driver of the Radeon (radeon_fb) inside the system, in QEMU.

	qemu-radeon-fb.py [-k] [-s shots-dir]

QEMU has no such card, so this script plays it, as qemu-radeon.py does: the
memory of an ivshmem device is the card's registers and video memory.  The
machine is started by GRUB and has an ordinary VGA screen as well, which is
what the firmware left (service fb); the shell is on the serial port.  The
panel is 1280x800 and the firmware's frame on it 1024x768, stretched.

What the panel shows is worked out from the registers, as the chip does it, so
a wrong size, pitch or address shows as a wrong picture.  The frame's start is
an interrupt of the clock chip here (bench_rtc.c), not the card's MSI.

-k keeps the image of the last run.
"""
import argparse
import importlib.util
import os
import re
import select
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OBJ = os.path.expanduser(os.environ.get("OBJ", "~/obj-amd64")) + "/"
os.environ.setdefault("WORK_DIR", OBJ + "work-radeon-fb")


def load(name, path):
	spec = importlib.util.spec_from_file_location(name, HERE + "/" + path)
	m = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(m)
	return m


radeon = load("radeon", "qemu-radeon.py")
display = load("display", "../x86_64/qemu-display.py")
screen, suite = display.screen, radeon.suite
WORK = os.environ["WORK_DIR"] + "/"
REGS = radeon.REGS
PW, PH = 1280, 800
VIDEO = suite.SRC + "/minix/drivers/video/"


def make():
	os.makedirs(WORK, exist_ok=True)
	card = VIDEO + "radeon/"
	wrap = ["-Wl,--wrap=radeon_" + f for f in ("open", "irq_start",
	    "irq_take", "irq_stop")]
	objs = OBJ + "minix/drivers/video/radeon_fb/"
	subprocess.check_call([suite.CROSS + "gcc", "-O2", "-static",
	    "-mgeneral-regs-only", "-fno-builtin", "-D_MINIX_SYSTEM=1",
	    "-DRADEON_BENCH_ID=0x1af41110", "-nodefaultlibs", "-I" + card,
	    "-L" + suite.DEST + "/usr/lib"] + wrap + ["-o",
	    WORK + "radeon_fb", card + "radeon_pci.c", HERE + "/bench_rtc.c"] +
	    [objs + f for f in sorted(os.listdir(objs)) if f.endswith(".o") and
	    f != "radeon_pci.o"] + ["-losk", "-lchardriver", "-lsys",
	    "-ltimers", "-lsys", "-lminc"])
	with open(WORK + "radeon_fb.conf", "w") as f:
		f.write(open(VIDEO + "radeon_fb/radeon_fb.conf").read().replace(
		    "3/80", "5/0").replace("service radeon_fb\n{",
		    "service radeon_fb\n{\n\tio 70:2;\n\tirq 8;").replace(
		    "IRQCTL", "IRQCTL DEVIO"))
	def proto():
		p = suite.base_proto()
		ram = OBJ + "minix/drivers/storage/ramdisk/"
		for a, b in ((ram + "radeon_fb\n", WORK + "radeon_fb\n"), (ram +
		    "etc/system.conf.d/radeon_fb\n", WORK + "radeon_fb.conf\n")):
			assert a in p, a
			p = p.replace(a, b)
		return p
	suite.WORK = WORK
	suite.make_image(proto)
	subprocess.check_call(["bash", suite.SRC +
	    "/releasetools/amd64_diskimage.sh", WORK + "disk.img"],
	    env=dict(os.environ, WORK_DIR=WORK, GRUB_TIMEOUT="0"),
	    stdout=subprocess.DEVNULL)


HOME = {0x6d08: 1, 0x6d0c: 0x303, 0x6d1c: 0x11, 0x6d4c: 0x1212, 0x6b04: 768, 0x6d74: 1024 << 16 | 768, 0x6d78: 0x80008,
    0x6d7c: 0x40004, 0x6b18: 0x11, 0x6b1c: 0x22,
    0x6e04: 20 << 16 | 20 + PW, 0x6e34: 5 << 16 | 5 + PH}


class Card(radeon.Card):
	"""The chip, with a panel larger than the firmware's frame."""
	def __init__(self):
		super().__init__()
		for reg, v in HOME.items():
			self.wr(reg, v)
		self.first = self.state()

	def state(self):
		return [self.rd(r) for r in list(HOME) + [0x6804, 0x6810,
		    0x6818, 0x681c, 0x6824, 0x6828, 0x682c, 0x6830, 0x6834,
		    0x6838, 0x6844, 0x6848, 0x6b40, 0x6d44, 0x6d70, 0xd02c]]

	def shown(self):
		"""What the panel shows, as (width, height, RGB)."""
		if self.rd(0x6d08):
			raise RuntimeError("the picture is stretched")
		if any(self.rd(r) for r in (0x6d0c, 0x6d14, 0x6d1c, 0x6d4c)):
			raise RuntimeError("the picture is filtered")
		w, h = self.rd(0x6d74) >> 16, self.rd(0x6d74) & 0xffff
		if (w, h) != (PW, PH) or self.rd(0x6834) != w or \
		   self.rd(0x6838) != h or self.rd(0x6844) or self.rd(0x6d44):
			raise RuntimeError("%dx%d, up to %d,%d" % (w, h,
			    self.rd(0x6834), self.rd(0x6838)))
		a = REGS + (self.rd(0x681c) << 32 | self.rd(0x6810)) - \
		    radeon.FB_BASE
		p = self.rd(0x6818) * 4
		rows = b"".join(self.m[a + y * p:a + y * p + w * 4]
		    for y in range(h))
		out = bytearray(w * h * 3)
		for i in range(3):
			out[i::3] = rows[2 - i::4]
		return w, h, bytes(out)


class Panel(display.Desk):
	"""Desk's and Machine's eyes, on the played card's panel."""
	def __init__(self, card, shots):
		self.card, self.shots = card, shots
		self.case, self.nshot = "panel", 0

	def picture(self):
		return self.card.shown()


class Vga(screen.Machine):
	"""And on the machine's own screen."""
	def __init__(self, guest, shots):
		self.s, self.shots, self.case, self.nshot = guest.s, shots, \
		    "vga", 0


class Guest(suite.Guest):
	def __init__(self):
		mon = WORK + "mon"
		self.p = subprocess.Popen(["qemu-system-x86_64", "-cpu", "max",
		    "-smp", os.environ.get("QEMU_SMP", "1"),
		    "-m", "1024", "-net", "none", "-no-reboot", "-display",
		    "none", "-serial", "stdio", "-monitor",
		    "unix:%s,server,nowait" % mon, "-drive",
		    "format=raw,snapshot=on,file=" + WORK + "disk.img",
		    "-object", "memory-backend-file,id=m,share=on,size=32M,"
		    "mem-path=" + WORK + "card", "-device",
		    "ivshmem-plain,memdev=m"], stdin=subprocess.PIPE,
		    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
		self.buf = b""
		import socket
		self.s = socket.socket(socket.AF_UNIX)
		for _ in range(50):
			try:
				self.s.connect(mon)
				break
			except OSError:
				time.sleep(.1)
		screen.Machine.answer(self)
		if not self.wait(rb"login: $", 0, 90):
			raise RuntimeError("no login:\n" + self.text(0))
		self.type("root")
		self.wait(rb"# $", len(self.buf), 30)

	def expect(self, pattern, start, limit=30):
		if not self.wait(pattern, start, limit):
			raise RuntimeError("no %r in:\n%s" % (pattern,
			    self.text(start)))


def steps(g, c, panel, vga):
	expect = radeon.expect
	vga.wait(r"^# ?$")
	yield "the firmware's screen"

	at = len(g.buf)
	g.type("screen radeon")
	g.expect(rb"press Enter", at, 40)
	panel.wait(r"^screen: press Enter to keep this one")
	g.type("")
	g.expect(rb"screen: kept\r?\n[^\n]*# $", at)
	expect(g.text(at), r"the screen: 1280x800 \(it was 1024x768\)")
	g.command("echo Hello, panel", 20)
	panel.wait(r"^Hello, panel$")
	panel.shot("console")
	yield "the panel's own size, with the console on it"

	ok, t = g.command("gputest", 20)
	expect(t, "the card has the screen")
	g.command("cd /tmp; displayd -v -t 12 2>d& sleep 1", 20)
	panel.expect(PW // 2, PH // 2)
	panel.shot("desk")
	flips = c.flips
	yield "displayd's desk, pixel for pixel as drawn on the host"

	g.command("windemo -a -t 7 >w; wait", 40)
	ok, t = g.command("cat d w", 20)
	print("\t" + "\n\t".join(l[:150] for l in t.split("\n")[1:-2]))
	expect(g.text(0), r"radeon: \d+ frames shown")
	m = re.search(r"radeon: (\d+) frames shown, (\d+) interrupts, (\d+) "
	    r"found by the clock; .* (\d+) by DMA", g.text(0))
	print("\t" + m.group(0))
	n, irqs, late, dmas = map(int, m.groups())
	if c.flips - flips < 60 or n < 60 or irqs < 300 or late > n // 10:
		raise RuntimeError("%d flips seen" % (c.flips - flips))
	if dmas < 1 or c.jobs < dmas or c.wrong:
		raise RuntimeError("DMA: %d jobs, %s" % (c.jobs, c.wrong))
	yield "windows in motion: frames by interrupt, and by DMA"

	g.command("echo back again", 20)
	panel.wait(r"^back again$")
	yield "the console after the display server"

	at = len(g.buf)
	ok, t = g.command("cat /proc/service/radeon_fb", 20)
	print("\t" + " ".join(t.split("\n")[1:-2]))
	pid = re.search(r"^pid:?\s+(\d+)", t, re.M) or \
	    re.search(r"\b(\d{2,})\b", t.split("\n", 1)[1])
	g.command("kill -9 %s; sleep 3" % pid.group(1), 30)
	g.command("echo risen", 20)
	expect(g.text(at), "the last instance left the screen changed",
	    r"the screen: 1280x800 \(it was 1024x768\)")
	panel.wait(r"^risen$")
	yield "killed, and back by itself"

	g.command("screen fw", 40)
	time.sleep(.2)
	if c.state() != c.first or c.rd(0xd000) & 1 or c.rd(0x3e00) & 1:
		raise RuntimeError("registers not as they were:\n%s\n%s" %
		    (c.state(), c.first))
	if c.m[REGS:REGS + len(c.home)] != c.home:
		raise RuntimeError("the firmware's frame was written to")
	g.command("echo old screen", 20)
	vga.wait(r"^old screen$")
	yield "back to the firmware's screen, all registers as they were"

	at = len(g.buf)
	g.type("screen radeon")
	g.expect(rb"press Enter", at, 40)
	time.sleep(1)
	c.shown()
	for _ in range(60):
		time.sleep(.5)
		if c.state() == c.first:
			break
	else:
		raise RuntimeError("it stayed:\n" + g.text(at))
	time.sleep(3)
	g.type("")
	g.expect(rb"too late, the old one is back\r?\n[^\n]*# $", at)
	g.command("echo by itself", 20)
	vga.wait(r"^by itself$")
	yield "nobody pressed Enter: the old screen by itself"

	at = len(g.buf)
	g.type("screen radeon small")
	g.expect(rb"press Enter", at, 40)
	g.type("")
	g.expect(rb"screen: kept\r?\n[^\n]*# $", at)
	if any(c.rd(r) != v for r, v in HOME.items()) or \
	   c.state() == c.first:
		raise RuntimeError("not the firmware's size on the card")
	yield "the card, in the firmware's size"

	at = len(g.buf)
	g.type("screen radeon lb")
	g.expect(rb"press Enter", at, 60)
	g.type("")
	g.expect(rb"screen: kept\r?\n[^\n]*# $", at)
	g.command("echo whole buffer", 20)
	panel.wait(r"^whole buffer$")
	if c.rd(0x6b0c) != 2 << 20:
		raise RuntimeError("the line buffer: %x" % c.rd(0x6b0c))
	g.command("screen fw", 40)
	time.sleep(.2)
	if c.state() != c.first or c.rd(0x6b0c):
		raise RuntimeError("registers not as they were")
	yield "and with the whole line buffer, and back"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-s")
	a.add_argument("-k", action="store_true")
	a = a.parse_args()
	if a.s:
		os.makedirs(a.s, exist_ok=True)
	radeon.WORK = screen.WORK = WORK
	if not a.k:
		make()
	display.PICTURE = display.make_picture()
	c = Card()
	c.start()
	g, bad = None, 0
	try:
		g = Guest()
		for name in steps(g, c, Panel(c, a.s), Vga(g, a.s)):
			print("ok   ", name, flush=True)
	except (RuntimeError, OSError) as e:
		bad = 1
		print("FAIL ", e, flush=True)
	finally:
		c.stop = True
		if g:
			with open(WORK + "console", "wb") as f:
				f.write(g.buf)
			g.p.kill()
			g.p.wait()
	return bad


if __name__ == "__main__":
	sys.exit(main())
