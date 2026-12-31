#!/usr/bin/env python3
"""The radeon service inside the system, in QEMU, which has no such card.

	qemu-radeon.py [-k]

Two machines.  The first is an ordinary one with QEMU's VGA: the service has
to name it, say that it is none of its own, and leave.  The second gets a card
made of shared memory: QEMU's ivshmem device, whose memory this script holds
too and plays the chip in - it counts frames, notes where the screen reads
from, and executes the DMA engine's ring.  The service is built once more for
it, knowing that device's ID (RADEON_BENCH_ID); all else is the same file for
file.  That proves the way to the card - PCI server, rights, both mappings,
RS, gputest - and not the chip, which is played from the same sources the
service was written from (see model.c), nor MSI.

Needs the system built by port/build-amd64.sh.  -k keeps the last image.
"""
import importlib.util
import mmap
import os
import re
import struct
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("suite", HERE +
    "/../x86_64/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)
WORK = suite.WORK = os.environ.get("WORK_DIR",
    suite.OBJ + "work-radeon") + "/"
DRV = suite.SRC + "/minix/drivers/video/radeon/"
SIZE, REGS = 32 << 20, 0x40000		# registers, then video memory
FB_BASE = 0xf00000000


def make():
	os.makedirs(WORK, exist_ok=True)
	subprocess.check_call([suite.CROSS + "gcc", "-O2", "-static",
	    "-mgeneral-regs-only", "-fno-builtin", "-D_MINIX_SYSTEM=1",
	    "-DRADEON_BENCH_ID=0x1af41110", "-nodefaultlibs", "-L" +
	    suite.DEST + "/usr/lib", "-o", WORK + "radeon-bench"] +
	    [DRV + f for f in sorted(os.listdir(DRV)) if f.endswith(".c")] +
	    ["-lsys", "-ltimers", "-lsys", "-lminc"])
	with open(WORK + "bench.conf", "w") as f:
		f.write(open(DRV + "radeon.conf").read().replace(
		    "service radeon\n", "service radeon-bench\n").replace(
		    "3/80", "5/0"))
	def proto():
		p = suite.insert(suite.base_proto(), "service", suite.entry(2,
		    "radeon-bench", WORK + "radeon-bench"))
		return suite.insert(p, "etc/system.conf.d", suite.entry(3,
		    "radeon-bench", WORK + "bench.conf", "---644"))
	suite.make_image(proto)


class Guest(suite.Guest):
	def __init__(self, extra):
		self.p = subprocess.Popen(["qemu-system-x86_64", "-cpu", "max",
		    "-smp", os.environ.get("QEMU_SMP", "1"),
		    "-m", "512", "-net", "none", "-no-reboot", "-display",
		    "none", "-serial", "stdio", "-kernel", WORK +
		    "kernel.bin", "-initrd", WORK + "boot.mba", "-append",
		    "bootramdisk=1 console=tty00"] + extra,
		    stdin=subprocess.PIPE, stdout=subprocess.PIPE,
		    stderr=subprocess.STDOUT)
		self.buf = b""
		if not self.wait(rb"login: $", 0, 90):
			raise RuntimeError("no login:\n" + self.text(0))
		self.type("root")
		self.wait(rb"# $", len(self.buf), 30)


class Card(threading.Thread):
	"""The chip, looking at its memory a thousand times a second."""
	def __init__(self):
		super().__init__(daemon=True)
		with open(WORK + "card", "w+b") as f:
			f.truncate(SIZE)
			self.m = mmap.mmap(f.fileno(), SIZE)
		# Whole words: struct.pack_into() clears a word before it
		# fills it, and the service would see the zero.
		self.w = memoryview(self.m).cast("I")
		self.stop, self.flips, self.jobs, self.wrong = False, 0, 0, []
		for reg, v in {0x2024: 0x0f010f00, 0x5428: (SIZE >> 20) - 1,
		    0x6e70: 1, 0x6e00: 1343, 0x6e1c: 805,
		    0x6e34: 32 << 16 | 800, 0x6800: 1, 0x6804: 2,
		    0x6818: 1024, 0x6834: 1024, 0x6838: 768,
		    0x681c: FB_BASE >> 32, 0x6848: 1, 0xd034: 1}.items():
			self.wr(reg, v)
		self.home = bytes(range(256)) * 12288
		self.m[REGS:REGS + len(self.home)] = self.home

	def rd(self, reg):
		return self.w[reg // 4]

	def wr(self, reg, v):
		self.w[reg // 4] = v

	def at(self, a, n):
		o = a - FB_BASE
		if o < len(self.home) or o + n > SIZE - REGS:
			self.wrong.append("DMA at %x" % a)
			o = len(self.home)
		return REGS + o

	def dma(self, wptr):
		ring = self.at(self.rd(0xd004) << 8, 4096)
		r = self.rd(0xd008)
		d = lambda i: struct.unpack_from("<I", self.m, ring +
		    (r + 4 * i) % 4096)[0]
		while r != wptr:
			cmd, n = d(0) >> 28, (d(0) & 0xfffff) * 4
			if cmd == 0xf:
				step = 1
			elif cmd == 6:
				self.wr(self.at(d(1) | d(2) << 32, 4), d(3))
				step = 4
			elif cmd == 0xd:
				o = self.at(d(1) | d(3) >> 16 << 32, n)
				self.m[o:o + n] = struct.pack("<I", d(2)) * (
				    n // 4)
				step = 4
			elif cmd == 3:
				o = self.at(d(1) | d(3) << 32, n)
				s = self.at(d(2) | d(4) << 32, n)
				self.m[o:o + n] = self.m[s:s + n]
				step = 5
			else:
				self.wrong.append("DMA packet %x" % d(0))
				break
			r = (r + 4 * step) % 4096
		self.jobs += 1
		self.wr(0xd008, r)

	def run(self):
		t, frame, addr = time.time(), 0, 0
		while not self.stop:
			time.sleep(.001)
			while time.time() - t > 1 / 60:
				t += 1 / 60
				frame += 1
				self.wr(0x6e98, frame)
			# Taken at once, so many go by between two looks.
			a = self.rd(0x681c) << 32 | self.rd(0x6810)
			self.flips += addr != 0 and a != addr
			addr = a
			if self.rd(0xd000) & 1 and \
			   self.rd(0xd00c) != self.rd(0xd008):
				self.dma(self.rd(0xd00c))


def expect(text, *patterns):
	for p in patterns:
		if not re.search(p, text, re.M):
			raise RuntimeError("no %r in:\n%s" % (p, text))


def nothing(g):
	ok, t = g.command("gputest", 60)
	expect(t, r"radeon: .*1234:1111 board", r"no graphics this driver "
	    "knows", r"^gputest: the end")
	ok, t = g.command("ls /proc/service", 20)
	if "radeon" in t:
		raise RuntimeError("the service stayed:\n" + t)


def card(g, c):
	run = "minix-service -f up /service/radeon-bench -args '%s'; " \
	    "while [ -e /proc/service/radeon-bench ]; do sleep 1; done"
	g.command("minix-service up /service/pci -dev /dev/pci", 20)
	ok, t = g.command(run % "flip=0", 40)
	expect(t, r"1af4:1110 .*this driver's", r"screen 0: 1344x806",
	    r"RATE: (59|60)\.\d+ frames", r"radeon: done")
	if c.flips:
		raise RuntimeError("the report flipped")
	ok, t = g.command(run % "flip=2 dma=1", 60)
	expect(t, r"FLIP: 1[12]\d frames shown", r"DMA: right", "radeon: done")
	time.sleep(.1)
	if c.m[REGS:REGS + len(c.home)] != c.home:
		raise RuntimeError("the console's frame was written to")
	if c.rd(0x6810) != 0 or c.rd(0x681c) != FB_BASE >> 32 or \
	   c.rd(0x6848) != 1 or c.rd(0xd000) & 1:
		raise RuntimeError("the registers are not as they were")
	if c.flips < 4 or c.jobs != 2 or c.wrong:
		raise RuntimeError("the card saw %d flips, %d jobs, %s" %
		    (c.flips, c.jobs, c.wrong))
	ok, t = g.command("cat /proc/uptime", 20)
	expect(t, r"^\d+\.\d+")
	return t


def main():
	if "-k" not in sys.argv:
		make()
	c = Card()
	c.start()
	bad = 0
	for name, extra, steps in (
	    ("no such card", [], nothing),
	    ("a played card", ["-object", "memory-backend-file,id=m,share=on,"
	    "size=32M,mem-path=" + WORK + "card", "-device",
	    "ivshmem-plain,memdev=m"], lambda g: card(g, c))):
		g = None
		try:
			g = Guest(extra)
			steps(g)
			print("ok   ", name, flush=True)
		except RuntimeError as e:
			bad += 1
			print("FAIL ", name, e, flush=True)
		finally:
			if g:
				g.p.kill()
				g.p.wait()
	c.stop = True
	return bad != 0


if __name__ == "__main__":
	sys.exit(main())
