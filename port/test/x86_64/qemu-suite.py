#!/usr/bin/env python3
"""The MINIX test suite (minix/tests) on MEECHO/x86_64 under QEMU.

There is no disk driver on this port yet, so the suite travels in the
ramdisk: the image drivers/storage/ramdisk built, plus /usr/tests, the
commands the tests call and the uds, pty and ptyfs services.  A memory driver
is linked around it and goes into a boot archive of its own; the images the
build made are not touched.

Each test runs by itself with a limit.  One that does not answer costs its
guest, which is started again for the next, so a hang never takes the rest of
the run with it.  Several guests share the list.

	qemu-suite.py [-j guests] [-T seconds] [-n] [-c cmd ...] [test ...]

-n keeps the image of the previous run; -c runs shell commands in one guest
and prints its console instead of running tests.  Needs, built with
MACHINE=amd64: what releasetools/amd64_ramimage.sh needs, minix/tests
(LDSTATIC=-static), and the directories in COMMANDS and SERVICES.
"""
import argparse
import glob
import os
import queue
import re
import select
import subprocess
import sys
import threading
import time

HOME = os.path.expanduser("~")
SRC = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))
OBJ = os.environ.get("OBJ", HOME + "/obj-amd64") + "/"
DEST = os.environ.get("DESTDIR", HOME + "/dest-amd64")
TOOLS = os.environ.get("CROSS_TOOLS", HOME + "/tools-amd64/bin") + "/nb"
CROSS = HOME + "/xtools-x86_64/bin/x86_64-elf64-minix-"
WORK = os.environ.get("WORK_DIR", OBJ + "work-suite") + "/"

COMMANDS = """usr.bin/id usr.bin/uname usr.bin/sed usr.bin/cmp usr.bin/wc
usr.bin/head usr.bin/tail usr.bin/find usr.bin/xargs usr.bin/touch usr.bin/tr
usr.bin/env usr.bin/time usr.bin/su usr.bin/make usr.bin/stat usr.bin/basename
usr.bin/dirname usr.bin/sort usr.bin/mktemp usr.bin/cut usr.bin/uniq
usr.bin/printf usr.bin/tee bin/echo bin/chmod bin/test bin/ps bin/kill bin/pwd
bin/expr bin/ed bin/stty external/historical/nawk/bin""".split()
SERVICES = ["minix/net/uds/uds", "minix/drivers/tty/pty/pty",
            "minix/fs/ptyfs/ptyfs"]

TESTS = [str(n) for n in range(1, 97) if n not in (47, 51, 57, 63)] + \
        ["interp"]
SLOW = {"18": 240, "37": 90, "41": 240, "42": 150, "43": 240, "48": 90,
        "50": 240, "64": 240, "70": 240, "71": 900, "72": 240, "73": 90,
        "74": 2400, "75": 240, "76": 120, "79": 240, "80": 240, "90": 120}

SETUP = """export PATH=$PATH:/usr/sbin; cd /usr/tests/minix-posix; chown bin .
minix-service up /service/uds
minix-service up /service/pty -dev /dev/ptyp0 -args gid=4
mount -t ptyfs -o rslabel=ptyfs none /dev/pts
minix-service up /service/lwip -dev /dev/bpf
ifconfig lo0 inet 127.0.0.1 up""".split("\n")


def run(*cmd):
	subprocess.check_call(cmd, stdout=subprocess.DEVNULL)


def stripped(path):
	"""The image is copied into memory whole: leave the symbols out."""
	out = WORK + "strip/" + path[len(OBJ):].replace("/", "_")
	if not os.path.exists(out) or \
	   os.path.getmtime(out) < os.path.getmtime(path):
		run(CROSS + "strip", "-o", out, path)
	return out


def entry(depth, name, path, mode="---755"):
	return "\t" * depth + "%s %s 0 0 %s\n" % (name, mode, path)


def base_proto():
	"""The proto of the ramdisk the build made, its files where they are."""
	ram = OBJ + "minix/drivers/storage/ramdisk/"
	return re.sub(r"(---\d+ \d+ \d+ )(\S+)",
	    lambda m: m.group(1) + ram + m.group(2),
	    open(ram + "proto.gen").read())


def insert(proto, path, text):
	"""Put entries at the start of a directory of a proto."""
	pos = 0
	for depth, name in enumerate(path.split("/"), 1):
		m = re.compile(r"^ {%d}%s d--\d+ \d+ \d+\n" %
		    (depth, re.escape(name)), re.M).search(proto, pos)
		if not m:
			sys.exit("no /%s in proto.gen" % path)
		pos = m.end()
	return proto[:pos] + text + proto[pos:]


def make_proto():
	proto = base_proto()

	def add(path, text):
		nonlocal proto
		proto = insert(proto, path, text)

	text = entry(3, "[", "/usr/bin/test", "s--755")
	# Not in sbin, where it belongs: the tests' own PATH has no sbin.
	text += entry(3, "chgrp", "/usr/sbin/chown", "s--755")
	for d in COMMANDS:
		name = "awk" if "nawk" in d else os.path.basename(d)
		text += entry(3, name, stripped(OBJ + d + "/" + name),
		    "-u-755" if name == "su" else "---755")
	add("usr/bin", text)

	add("service", "".join(entry(2, os.path.basename(s), stripped(OBJ + s))
	    for s in SERVICES))
	conf = ""
	for s in SERVICES:
		for c in glob.glob(os.path.join(SRC, os.path.dirname(s),
		    "*.conf")):
			conf += entry(3, os.path.basename(s), c, "---644")
	add("etc/system.conf.d", conf)

	chown = stripped(OBJ + "sbin/chown/chown")
	text = "\t\tsbin d--755 0 0\n" + entry(3, "chown", chown) + "\t\t$\n"
	text += "\t\ttests d--755 0 0\n\t\t\tminix-posix d--755 2 0\n"
	tests = OBJ + "minix/tests/"
	for f in sorted(os.listdir(tests)):
		p = tests + f
		if os.path.isfile(p) and os.access(p, os.X_OK) and \
		   not f.endswith(".o") and \
		   open(p, "rb").read(4) == b"\x7fELF":
			text += entry(4, f, stripped(p))
	src = SRC + "/minix/tests/"
	for f in ["run"] + sorted(map(os.path.basename,
	    glob.glob(src + "*.sh"))):
		text += entry(4, f, src + f)
	for f in ["test1.c", "testvm.conf"]:
		text += entry(4, f, src + f, "---644")
	add("usr", text + "\t\t\t$\n\t\t$\n")
	return proto


def make_image(make_proto=make_proto):
	os.makedirs(WORK + "strip", exist_ok=True)
	with open(WORK + "proto", "w") as f:
		f.write(make_proto())
	if os.path.exists(WORK + "image"):
		os.unlink(WORK + "image")
	run(TOOLS + "mkfs.mfs", "-x", "60", WORK + "image", WORK + "proto")

	os.chdir(WORK)		# objcopy names the symbols after the path
	if not os.path.lexists("imgrd.mfs"):
		os.symlink("image", "imgrd.mfs")
	run(CROSS + "objcopy", "-Ibinary", "-Bi386:x86-64",
	    "-Ox86_64-elf64-minix", "imgrd.mfs", "imgrd.o")
	run(CROSS + "gcc", "-static", "-o", "memory",
	    OBJ + "minix/drivers/storage/memory/memory.o", "imgrd.o",
	    "-nodefaultlibs", "-lblockdriver", "-lchardriver", "-lsys",
	    "-lminc", "-L" + DEST + "/usr/lib")

	where = {"memory": WORK + "memory",
	         "tty": OBJ + "minix/drivers/tty/tty/tty",
	         "pfs": OBJ + "minix/fs/pfs/pfs",
	         "mfs": OBJ + "minix/fs/mfs/mfs",
	         "init": OBJ + "sbin/init/init"}
	names = re.findall(r'^\s*\{\w*_PROC_NR,\s*"(\w+)"',
	    open(SRC + "/minix/kernel/table.c").read(), re.M)
	run(TOOLS + "mkbootarchive", "-o", "boot.mba", *["%s=%s" % (n,
	    where.get(n, OBJ + "minix/servers/%s/%s" % (n, n)))
	    for n in names])
	run(CROSS + "objcopy", "-O", "binary",
	    os.environ.get("KERNEL_ELF", OBJ + "minix/kernel/kernel"),
	    "kernel.bin")


class Guest:
	def __init__(self):
		self.p = subprocess.Popen(["qemu-system-x86_64",
		    "-cpu", os.environ.get("QEMU_CPU", "max"),
		    "-m", os.environ.get("QEMU_MEM", "1024"),
		    "-smp", os.environ.get("QEMU_SMP", "1"),
		    "-net", "none", "-no-reboot", "-display", "none",
		    "-serial", "stdio", "-kernel", WORK + "kernel.bin",
		    "-initrd", WORK + "boot.mba",
		    "-append", "bootramdisk=1 console=tty00 " +
		    os.environ.get("BOOTARGS", "")],
		    stdin=subprocess.PIPE, stdout=subprocess.PIPE,
		    stderr=subprocess.STDOUT)
		self.buf = b""
		if not self.wait(rb"login: $", 0, 90):
			self.p.kill()
			raise RuntimeError("no login:\n" + self.text(0))
		self.type("root")
		self.wait(rb"# $", len(self.buf), 30)
		for c in SETUP:
			self.command(c, 30)

	def text(self, start):
		return self.buf[start:].decode("latin1").replace("\r", "")

	def type(self, line):
		self.p.stdin.write(line.encode() + b"\n")
		self.p.stdin.flush()

	def wait(self, pattern, start, limit):
		end = time.time() + limit
		while time.time() < end:
			if re.search(pattern, self.buf[start:]):
				return True
			if select.select([self.p.stdout], [], [], .3)[0]:
				d = os.read(self.p.stdout.fileno(), 65536)
				if not d:
					return False
				self.buf += d
		return False

	def command(self, line, limit):
		start = len(self.buf)
		# Split, so that the echo of the line is not taken for the mark.
		self.type(line + "; echo D''ONE")
		ok = self.wait(rb"\nDONE\r?\n[^\n]*# $", start, limit)
		return ok, self.text(start)


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-j", type=int, default=4)
	a.add_argument("-T", type=float, default=60)
	a.add_argument("-n", action="store_true")
	a.add_argument("-c", action="append")
	a.add_argument("tests", nargs="*")
	a = a.parse_args()

	if not a.n:
		make_image()
	if a.c:
		g = Guest()
		for c in a.c:
			if not g.command(c, a.T)[0]:
				break
		g.p.kill()
		print(g.text(0))
		return 0

	tests = a.tests or TESTS
	todo, res = queue.Queue(), {}
	for t in sorted(tests, key=lambda t: -SLOW.get(t, 0)):
		todo.put(t)

	def work():
		g = None
		while True:
			try:
				t = todo.get_nowait()
			except queue.Empty:
				break
			start = time.time()
			try:
				g = g or Guest()
				ok, out = g.command("./run -T -t '%s'" % t,
				    max(a.T, SLOW.get(t, 0)))
			except (RuntimeError, OSError) as e:
				ok, out = False, str(e)
			res[t] = "TIMEOUT" if not ok else "PASS" if \
			    re.search(r"^ok test", out, re.M) else "FAIL"
			print("%-7s %-8s %4.0f s" % (t, res[t],
			    time.time() - start), flush=True)
			if res[t] != "PASS":
				print("\n".join("\t" + l[:150] for l in
				    out.split("\n")[1:][-8:]), flush=True)
			if not ok and g:
				g.p.kill()
				g = None
		if g:
			g.p.kill()

	threads = [threading.Thread(target=work) for _ in range(a.j)]
	for t in threads:
		t.start()
	for t in threads:
		t.join()
	for what in "PASS", "FAIL", "TIMEOUT":
		print(what, *[t for t in tests if res[t] == what])
	return 0 if set(res.values()) == {"PASS"} else 1


if __name__ == "__main__":
	sys.exit(main())
