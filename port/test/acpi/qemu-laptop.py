#!/usr/bin/env python3
"""The acpi service on a laptop made up in QEMU (laptop.asl).

	qemu-laptop.py [case ...]

Boots the image that port/build-amd64.sh has built (WORK_DIR, ~/obj-amd64/work)
and plays the laptop's battery, mains, lid and thermometer:

	facts	what /proc/power says, and how it follows what happens
	crash	the service is killed, and tells the same again
	button	the power button shuts the machine down in order
	empty	so does a battery that runs out
	hot	and a thermal zone past its limit
	sleep	the lid is shut: no program runs, the processors halt, the
		services live; opened, everything goes on (one CPU and four)
	off	"poweroff", and the lid is shut at once: it goes off
	stuck	the firmware hangs in the machine's sleep: the programs are
		let go
	desk	sleep on the desktop: the picture stands still for longer than
		displayd's keeper has patience, and then lives on (needs what
		../x86_64/qemu-shell.py needs)
	plain	QEMU's own machines (pc, q35, UEFI needs a disk: qemu-disk.py)
		have none of this, and boot as before

Needs iasl (IASL=, package acpica-tools) and what qemu-suite.py needs.
"""
import importlib.util
import mmap
import os
import re
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OBJ = os.environ.get("OBJ", os.path.expanduser("~/obj-amd64"))
os.environ.setdefault("WORK_DIR", OBJ + "/work")
os.environ["QEMU_MEM"] = "1024"
spec = importlib.util.spec_from_file_location("suite",
    HERE + "/../x86_64/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)
suite.SETUP = []

REGS = 0x3F000000
NAMES = "ac present state rate remaining volts design full lid temp".split()
START = dict(ac=0, present=1, state=1, rate=1000, remaining=3000, volts=11000,
    design=5000, full=4000, lid=1, temp=2731 + 543)


class Words:
	"""The laptop's words, in the file that is the guest's memory."""
	def __init__(self, ram, size):
		self.ram = ram
		with open(ram, "wb") as f:
			f.truncate(size)
		self.f = open(ram, "r+b")
		self.map = mmap.mmap(self.f.fileno(), 0x1000, offset=REGS)
		self.words = memoryview(self.map).cast("I")
		self.set(**START)

	def set(self, **kv):
		for k, v in kv.items():
			self.words[NAMES.index(k)] = v

	def close(self):
		self.words.release()
		self.map.close()
		self.f.close()
		os.unlink(self.ram)


class Laptop:
	def __init__(self, name, args="", machine="q35"):
		self.name = name
		self.words = Words("/dev/shm/meecho-laptop-%s-%d" % (name,
		    os.getpid()), 1 << 30)
		self.set = self.words.set
		os.environ["BOOTARGS"] = "maxmem=960 " + args
		self.sock = "/tmp/laptop-%s-%d" % (name, os.getpid())
		self.g = suite.Guest(["-machine", machine +
		    ",memory-backend=ram", "-object",
		    "memory-backend-file,id=ram,size=1G,share=on,mem-path=" +
		    self.words.ram, "-acpitable", "file=" + AML,
		    "-monitor", "unix:%s,server=on,wait=off" % self.sock])

	def qemu(self, line):
		c = socket.socket(socket.AF_UNIX)
		c.connect(self.sock)
		c.recv(4096)
		c.sendall(line.encode() + b"\n")
		time.sleep(.3)
		c.close()

	def power(self):
		ok, out = self.g.command("cat /proc/power", 10)
		return dict(re.findall(r"^(ac|battery|state|minutes|temperature|"
		    r"lid) (\S+)$", out, re.M))

	def expect(self, limit=40, **want):
		end = time.time() + limit
		while True:
			got = self.power()
			if all(got.get(k) == (None if v is None else str(v))
			    for k, v in want.items()):
				return
			if time.time() > end:
				raise AssertionError("%s, not %s" % (got, want))
			time.sleep(1)

	def expect_off(self, reason, limit=60):
		start = len(self.g.buf)
		end = time.time() + limit
		while self.g.p.poll() is None and time.time() < end:
			self.g.wait(rb"(?!)", start, 1)
		text = self.g.text(start)
		if reason not in text:
			raise AssertionError("no word of '%s':\n%s" %
			    (reason, text))
		if self.g.p.poll() is None:
			raise AssertionError("still on:\n" + text)

	def gone(self):
		try:
			self.g.p.wait(3)
		except subprocess.TimeoutExpired:
			return False
		return True

	def close(self):
		if self.g.p.poll() is None:
			self.g.p.kill()
		self.g.p.wait()
		self.words.close()


def facts(name):
	l = Laptop(name, "lidsleep=0")
	try:
		# 3000 of 4000 mAh, one ampere: three hours.
		l.expect(ac="offline", battery=75, state="discharging",
		    minutes=180, temperature=54, lid="open")
		l.set(ac=1, state=2, rate=2000)
		l.expect(ac="online", state="charging", minutes=30)
		l.set(state=0, rate=0, remaining=4100)
		l.expect(battery=100, state="full", minutes=None)
		l.set(lid=0)
		l.expect(5, lid="closed")
		l.set(lid=1, temp=2731 + 712)
		l.expect(lid="open", temperature=71)
		# Taken out, and another one put in: its sheet is new.
		l.set(present=0)
		l.expect(battery=None, state=None, ac="online")
		l.set(present=1, full=2000, remaining=1000, state=2,
		    rate=0xffffffff)
		l.expect(battery=50, state="charging", minutes=None)
		# A current told as a negative number.
		l.set(ac=0, state=1, rate=0xffff - 499)
		l.expect(state="discharging", minutes=120)
	finally:
		l.close()


def crash(name):
	l = Laptop(name)
	try:
		l.expect(battery=75)
		start = len(l.g.buf)
		l.g.command("for i in /proc/[0-9]*; do read a b c n r "
		    "<$i/psinfo && [ $n = acpi ] && kill -9 ${i#/proc/}; done",
		    10)
		l.set(remaining=2000)
		l.expect(battery=50)
	finally:
		l.close()


def button(name):
	l = Laptop(name)
	try:
		l.expect(battery=75)
		l.qemu("system_powerdown")
		l.expect_off("the power button")
	finally:
		l.close()


def empty(name):
	l = Laptop(name)
	try:
		l.expect(battery=75)
		l.set(remaining=80, ac=1)	# the mains are there: stay
		l.expect(battery=2, ac="online")
		time.sleep(20)
		l.expect(battery=2)
		l.set(ac=0)
		l.expect_off("the battery is empty")
	finally:
		l.close()


def hot(name):
	l = Laptop(name)
	try:
		l.expect(temperature=54)
		l.set(temp=2731 + 1060)
		l.expect_off("it is too hot")
	finally:
		l.close()


def busy(l):
	"""Loops for every CPU, and a clock that prints."""
	l.g.type("for i in 1 2 3 4 5 6; do while :; do :; done & done")
	l.g.type("while :; do echo t''ick; sleep 1; done &")
	time.sleep(5)


def load(l, seconds):
	"""CPUs of the host that QEMU takes."""
	def ticks():
		with open("/proc/%d/stat" % l.g.p.pid) as f:
			v = f.read().rsplit(")", 1)[1].split()
		return int(v[11]) + int(v[12])
	a = ticks()
	l.g.wait(rb"(?!)", 0, seconds)
	return (ticks() - a) / os.sysconf("SC_CLK_TCK") / seconds


def said(l, start):
	return l.g.text(start).count("tick\n")


def sleep(name):
	for smp in "1", "4":
		os.environ["QEMU_SMP"] = smp
		l = Laptop(name + smp)
		try:
			l.expect(lid="open")
			busy(l)
			awake = load(l, 5)
			for turn in range(3):
				start = len(l.g.buf)
				l.set(lid=0)
				if not l.g.wait(rb"shut, sleeping", start, 10):
					raise AssertionError("it stays awake")
				l.g.wait(rb"(?!)", 0, 1)
				start = len(l.g.buf)
				# Longer than one lease.
				used = load(l, 14)
				if said(l, start) or used > .3:
					raise AssertionError("%s CPUs: asleep,"
					    " %d ticks, load %.2f of %.2f" %
					    (smp, said(l, start), used, awake))
				l.set(lid=1)
				if not l.g.wait(rb"open, awake after", start,
				    10):
					raise AssertionError("it sleeps on")
				start = len(l.g.buf)
				back = load(l, 6)
				if said(l, start) < 3 or back < awake * .7:
					raise AssertionError("%s CPUs: awake, "
					    "%d ticks, load %.2f of %.2f" %
					    (smp, said(l, start), back, awake))
			print("     %s CPUs: load %.2f awake, %.2f asleep" %
			    (smp, awake, used), flush=True)
			start = len(l.g.buf)
			l.set(lid=0)
			l.g.wait(rb"shut, sleeping", start, 10)
			time.sleep(3)
			l.qemu("system_powerdown")
			if not l.g.wait(rb"button, awake", start, 10):
				raise AssertionError("the button wakes no one")
			l.qemu("system_powerdown")
			l.expect_off("the power button")
		finally:
			l.close()


def off(name):
	l = Laptop(name)
	try:
		l.expect(lid="open")
		start = len(l.g.buf)
		l.g.type("poweroff")
		time.sleep(.7)
		l.set(lid=0)
		# It may say that it sleeps in the last second, when there is
		# no program left to stop.
		if l.g.wait(rb"(?!)", start, 40) or not l.gone():
			raise AssertionError("it is not off:\n" +
			    l.g.text(start))
	finally:
		l.close()


def stuck(name):
	os.environ["QEMU_SMP"] = "4"
	l = Laptop(name)
	try:
		l.expect(lid="open")
		busy(l)
		start = len(l.g.buf)
		l.set(lid=0)
		l.g.wait(rb"shut, sleeping", start, 10)
		l.set(lid=2)
		start = len(l.g.buf)
		l.g.wait(rb"(?!)", 0, 5)
		if said(l, start):
			raise AssertionError("not asleep")
		l.g.wait(rb"(?!)", 0, 15)
		if not said(l, start):
			raise AssertionError("the programs stand for ever")
	finally:
		l.close()


def desk(name):
	at = os.path.join(HERE, "../x86_64/qemu-shell.py")
	spec = importlib.util.spec_from_file_location("shell", at)
	shell = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(shell)
	display, screen = shell.display, shell.display.screen
	os.environ["BOOTARGS"] = "bootramdisk=1 console=tty00 maxmem=960"
	os.environ["QEMU_SMP"] = "4"
	display.make_disk()
	words = Words("/dev/shm/meecho-laptop-desk-%d" % os.getpid(), 1 << 30)
	put = words.set
	screen.CASES["bios-lid"] = ["-machine", "q35,memory-backend=ram",
	    "-object", "memory-backend-file,id=ram,size=1G,share=on,mem-path="
	    + words.ram, "-acpitable", "file=" + AML]
	m = display.Desk("bios-lid", os.environ.get("SHOTS"))
	try:
		put(**START)
		m.wait(r"^login: ?$", 120)
		# GRUB puts a large archive where the machine's words are.
		put(**START)
		m.type("root\n")
		m.wait(r"^# ?$")
		w, h, _ = m.picture()
		# Less than the lid stays shut below: the screen must not take
		# the sleep for an hour with nobody there.
		m.type("echo 40 >.desktop-rest\n")
		m.wait(r"^# ?$")
		m.type("desktop -v; echo over\n")
		m.until("no panel", lambda: m.color(17, h - 22) == "7fc8ff",
		    30)
		time.sleep(2)
		m.key("meta_l")
		time.sleep(1)
		m.type("term")
		time.sleep(1)
		m.key("ret")
		time.sleep(4)
		m.type("while :; do date; sleep 1; done\n")
		time.sleep(3)

		def alive():
			a = m.picture()
			time.sleep(3)
			return a != m.picture()

		if not alive():
			raise AssertionError("no clock on the screen")
		for seconds in 5, 45:
			put(lid=0)
			time.sleep(3)
			m.shot("asleep")
			a = m.picture()
			time.sleep(seconds)
			if m.picture() != a:
				raise AssertionError("the picture moves")
			put(lid=1)
			time.sleep(3)
			if not alive():
				raise AssertionError("the picture stands")
		m.shot("awake")

		# And one that was dark before shows itself when the lid opens.
		def dark():
			return m.color(17, h - 22) == "000000"

		m.until("still bright", dark, 60)
		put(lid=0)
		time.sleep(15)
		if not dark():
			raise AssertionError("bright under the lid")
		put(lid=1)
		m.until("dark with the lid open", lambda: not dark(), 5)
		if not alive():
			raise AssertionError("the picture stands")
		m.key("ctrl-alt-backspace")
		m.wait(r"^over$", 20)
	finally:
		m.p.kill()
		m.p.wait()
		words.close()


def plain(name):
	for machine in "pc", "q35":
		os.environ["BOOTARGS"] = ""
		sock = "/tmp/plain-%s-%d" % (machine, os.getpid())
		g = suite.Guest(["-machine", machine,
		    "-monitor", "unix:%s,server=on,wait=off" % sock])
		try:
			time.sleep(3)
			ok, out = g.command("cat /proc/power; ls /proc/power",
			    10)
			if "battery" in out or "\n/proc/power" not in out:
				raise AssertionError(out)
		finally:
			g.p.kill()


CASES = {f.__name__: f for f in (facts, crash, button, empty, hot, sleep, off,
    stuck, desk, plain)}


def one(name):
	try:
		CASES[name](name)
	except (AssertionError, RuntimeError) as e:
		print("FAIL %s: %s" % (name, e), flush=True)
		return 1
	print("ok   " + name, flush=True)
	return 0


def main():
	global AML
	AML = "/tmp/laptop-%d.aml" % os.getpid()
	subprocess.run([os.environ.get("IASL", "iasl"), "-p", AML[:-4],
	    HERE + "/laptop.asl"], check=True, stdout=subprocess.DEVNULL)
	names = sys.argv[1:] or list(CASES)
	bad = 0
	# Two at a time, each a process: the arguments go by the environment.
	running = []
	for n in names:
		if len(running) == 2:
			bad += os.waitstatus_to_exitcode(os.wait()[1]) != 0
			running.pop()
		pid = os.fork()
		if pid == 0:
			os._exit(one(n))
		running.append(pid)
	for _ in running:
		bad += os.waitstatus_to_exitcode(os.wait()[1]) != 0
	os.unlink(AML)
	return bad != 0


if __name__ == "__main__":
	sys.exit(main())
