#!/usr/bin/env python3
"""Installing MEECHO on a PC's disk, in QEMU: from a USB stick, by its menu.

	qemu-install.py [-j N] [case ...]

The stick is the image of releasetools/amd64_diskimage.sh with INSTALL=1, on a
USB port; the disk belongs to somebody else before.  Cases that install answer
the questions as a person would, take the stick away, and then: the system
starts from the disk by its own boot loader with the root on the last
partition, all the files are there, what is written survives a restart and a
power cut.

	uefi, bios	a SATA disk with a Windows on it
	nvme, virtio	the other controllers, by UEFI and by BIOS
	big		a disk of 3 TB
	moved		the disk starts from another port, beside a second one that
			has a MEECHO too: each must take its own root

	no		every way of leaving before the "yes": not a byte changes
	refuse		a disk that is too small, one with blocks of 4 KB, one
			that may only be read, no disk, no stick
	cut		the power goes while the files are copied: the disk must
			not start, and installing again must work
	fail		a disk that fails to write one sector: the installation
			must say so, and leave a disk that does not start

Needs what qemu-disk.py needs for its case uefi.
"""
import concurrent.futures
import hashlib
import importlib.util
import os
import re
import shutil
import struct
import subprocess
import sys
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("suite", HERE + "/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)
WORK = os.environ.get("WORK_DIR", suite.OBJ + "work-install") + "/"
OVMF = os.environ.get("OVMF", "/usr/share/OVMF")
REL = suite.SRC + "/releasetools/"
GB = 1 << 30
SATA = "ide-hd,bus=ide.%d,drive=%s"
STICK = ["-device", "qemu-xhci", "-device",
    "usb-storage,drive=stick,bootindex=0"]
PROMPT = rb"Which disk is for MEECHO\?[^\n]*: $"
SURE = rb"Type yes to erase it and install MEECHO: $"
# asked first of a disk that has MEECHO; updating it is for qemu-update.py
OVER = rb"Update or erase\? u or e, or q to leave: $"


def make():
	os.makedirs(WORK, exist_ok=True)
	env = dict(os.environ, WORK_DIR=WORK, DISK_FRESH="1", GRUB_TIMEOUT="0",
	    GRUB_DEFAULT="1", INSTALL="1")
	for script in (["amd64_ramimage.sh", "-d", "-n"],
	    ["amd64_diskimage.sh", WORK + "stick.img"]):
		subprocess.check_call(["bash", REL + script[0]] + script[1:],
		    cwd=suite.SRC, env=env, stdout=subprocess.DEVNULL)


def somebodys(path, size):
	"""A disk with a Windows of sorts: an old table and an NTFS."""
	with open(path, "wb") as f:
		f.truncate(size)
		f.seek(446)
		f.write(struct.pack("<BBBBBBBBII", 0x80, 0, 2, 0, 7, 255, 255,
		    255, 2048, min(size // 512 - 4096, 0xffffffff)))
		f.seek(510)
		f.write(b"\x55\xaa")
		f.seek(2048 * 512)
		f.write(b"\xebR\x90NTFS    " + b"precious" * 100)
		f.seek(size - 4096)
		f.write(b"the end." * 512)


def digest(path):
	"""Of a sparse file, as fast as its contents allow."""
	h = hashlib.sha256()
	with open(path, "rb") as f:
		at, end = 0, os.path.getsize(path)
		while at < end:
			try:
				at = os.lseek(f.fileno(), at, os.SEEK_DATA)
			except OSError:
				break
			stop = os.lseek(f.fileno(), at, os.SEEK_HOLE)
			f.seek(at)
			while at < stop:
				d = f.read(min(1 << 20, stop - at))
				if d.strip(b"\0"):
					h.update(b"%d" % at + d)
				at += len(d)
	return h.digest()


class PC(suite.Guest):
	"""drives: (id, file or -drive option), devices: what they are."""
	n = 0
	lock = threading.Lock()

	def __init__(self, drives, devices, uefi=True, stick=True, args=None):
		cmd = ["qemu-system-x86_64", "-cpu", "max", "-m", "1024",
		    "-smp", os.environ.get("QEMU_SMP", "1"), "-M", "q35",
		    "-nic", "none", "-no-reboot", "-display", "none",
		    "-serial", "stdio"]
		if stick:
			drives = drives + [("stick", "snapshot=on,format=raw,"
			    "file=" + WORK + "stick.img")]
			devices = STICK + devices
		for name, what in drives:
			if "=" not in what:
				what = "format=raw,file=" + what
			cmd += ["-drive", "if=none,id=%s,%s" % (name, what)]
		if uefi:
			with PC.lock:
				PC.n += 1
				vars = WORK + "vars%d.fd" % PC.n
			shutil.copy(OVMF + "/OVMF_VARS_4M.fd", vars)
			cmd += ["-drive", "if=pflash,format=raw,readonly=on,"
			    "file=" + OVMF + "/OVMF_CODE_4M.fd", "-drive",
			    "if=pflash,format=raw,file=" + vars]
		if args:
			cmd += ["-kernel", WORK + "kernel.bin", "-initrd",
			    WORK + "boot.mba", "-append",
			    "bootramdisk=1 console=tty00 " + args]
		self.p = subprocess.Popen(cmd + devices, stdin=subprocess.PIPE,
		    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
		self.buf = b""

	def fail(self, why):
		self.p.kill()
		raise RuntimeError(why + ":\n" + self.text(0)[-1500:])

	def see(self, pattern, limit=120, start=0):
		if not self.wait(pattern, start, limit):
			self.fail("never came: %r" % pattern)

	def answer(self, line, pattern, limit=120):
		start = len(self.buf)
		self.type(line)
		self.see(pattern, limit, start)
		return self.text(start)

	def login(self, limit=120):
		self.see(rb"login: $", limit)
		self.answer("root", rb"# $", 30)

	def ok(self, line, limit=120):
		done, text = self.command("(%s) && echo f''ine" % line, limit)
		if not done or "\nfine\n" not in text:
			self.fail("failed: " + line)
		return text

	def gone(self, limit=60):
		try:
			self.p.communicate(timeout=limit)
		except subprocess.TimeoutExpired:
			self.fail("did not restart")

	def kill(self):
		self.p.kill()
		self.p.wait()


def install(drives, devices, uefi, number=1, shows=r"Windows \(NTFS\)"):
	pc = PC(drives, devices, uefi)
	pc.see(PROMPT, 180)
	if shows and not re.search(shows, pc.text(0)):
		pc.fail("the disk was not described")
	if "Update or erase" in pc.answer(str(number), SURE + b"|" + OVER):
		pc.answer("e", SURE)
	if "press Enter" not in pc.answer("yes",
	    rb"press Enter to restart|The installation failed", 600):
		pc.fail("not installed")
	pc.type("")
	pc.gone()


def installed(drives, devices, uefi, dev):
	pc = PC(drives, devices, uefi, stick=False)
	pc.login()
	if "/dev/%s on / type mfs" % dev not in pc.ok("mount"):
		pc.fail("the root is not /dev/" + dev)
	return pc


def whole(case, uefi, model, size=4 * GB, dev="c0d0p3"):
	disk = WORK + case + ".img"
	somebodys(disk, size)
	drives, devices = [("d", disk)], ["-device", model]
	install(drives, devices, uefi)
	yield "installed"
	if subprocess.run(["sfdisk", "--verify", disk], capture_output=True,
	    text=True).stdout.find("No errors detected") < 0:
		raise RuntimeError("sfdisk does not like the table")
	pc = installed(drives, devices, uefi, dev)
	if "clean" not in pc.text(0):
		pc.fail("the root was not clean")
	pc.ok("test -c /dev/console && test -h /etc/mtab && test -x /usr/bin/su")
	print("     %s: %s" % (case, re.search(r"\n(/dev/.*)",
	    pc.ok("df -k /"))[1]), flush=True)
	pc.ok("cat /bin/* /sbin/* >/data; sync")
	pc.type("/sbin/reboot")
	pc.gone()
	yield "starts without the stick"
	pc = installed(drives, devices, uefi, dev)
	pc.ok("cat /bin/* /sbin/* | cmp - /data")
	pc.type("i=0; while :; do i=$((i+1)); mkdir /d$i; "
	    "cp /bin/cat /d$i/f; done")
	pc.wait(rb"never", 0, 4)
	pc.kill()
	pc = installed(drives, devices, uefi, dev)
	if "dirty, checking" not in pc.text(0):
		pc.fail("the power cut went unnoticed")
	pc.ok("cat /bin/* /sbin/* | cmp - /data")
	pc.kill()
	yield "keeps what it is told, through a power cut too"
	os.remove(disk)


def moved(case):
	a, b = WORK + "moved-a.img", WORK + "moved-b.img"
	somebodys(a, 4 * GB)
	install([("a", a)], ["-device", SATA % (0, "a")], True)
	shutil.copy(a, b)	# to install over
	install([("b", b)], ["-device", SATA % (0, "b")], True,
	    shows="MEECHO, system")
	yield "installed on two, one over an older MEECHO"
	for first, other in (("a", "b"), ("b", "a")):
		pc = installed([("a", a), ("b", b)], ["-device",
		    SATA % (3, first) + ",bootindex=0", "-device",
		    SATA % (1, other)], first == "b", "c0d3p3")
		pc.kill()
	yield "on another port, each starts with its own root"
	os.remove(a)
	os.remove(b)


def no(case):
	disk = WORK + "no.img"
	somebodys(disk, 4 * GB)
	was = digest(disk)
	devices = ["-device", SATA % (0, "d")]
	for answers in (["q"], ["7", "", "1", "y"], ["1", ""], ["1", "YES"]):
		pc = PC([("d", disk)], devices)
		pc.see(PROMPT, 180)
		for i, a in enumerate(answers):
			last = i == len(answers) - 1
			pc.answer(a, rb"Nothing was changed" if last else
			    SURE if a == "1" else PROMPT)
		pc.login()
		pc.type("/sbin/reboot")
		pc.gone()
		if digest(disk) != was:
			raise RuntimeError("the disk was written to: %s" % answers)
	yield "not a byte changed"
	os.remove(disk)


def refuse(case):
	small, big = WORK + "small.img", WORK + "4k.img"
	somebodys(small, GB)
	somebodys(big, 4 * GB)
	was = digest(small), digest(big)
	pc = PC([("s", small), ("k", big)], ["-device", SATA % (0, "s"),
	    "-device", "nvme,serial=x,drive=k,logical_block_size=4096,"
	    "physical_block_size=4096"])
	pc.see(PROMPT, 180)
	pc.answer("1", rb"too small[^$]*Nothing was changed")
	pc.login()
	pc.answer("meecho-install", PROMPT)
	pc.answer("2", rb"blocks of 4096[^$]*Nothing was changed")
	pc.answer("", rb"# $")
	pc.kill()
	yield "a small disk, blocks of 4 KB"

	pc = PC([], [])
	pc.see(rb"no disk that MEECHO knows", 180)
	pc.login()
	pc.kill()
	yield "no disk"

	pc = PC([("k", big)], ["-device", SATA % (0, "k")], False, False,
	    "blkdrv=ahci disk_ro=1 install=1")
	pc.see(rb"did not bring what is to be installed", 180)
	pc.login()
	if "may only be read" not in pc.command("parttab check /dev/c0d0",
	    30)[1]:
		pc.fail("a disk that may only be read was taken")
	pc.kill()
	if (digest(small), digest(big)) != was:
		raise RuntimeError("a disk was written to")
	yield "nothing to install, a disk that may only be read"
	os.remove(small)
	os.remove(big)


def starts(drives, devices, uefi):
	pc = PC(drives, devices, uefi, stick=False)
	alive = pc.wait(rb"MEECHO", 0, 25)
	pc.kill()
	return alive


def cut(case):
	disk = WORK + "cut.img"
	somebodys(disk, 4 * GB)
	drives, devices = [("d", disk)], ["-device", SATA % (0, "d")]
	pc = PC(drives, devices)
	pc.see(PROMPT, 180)
	pc.answer("1", SURE)
	pc.answer("yes", rb"\[3/5\]", 300)
	pc.wait(rb"\[4/5\]", 0, 3)
	pc.kill()
	if starts(drives, devices, True) or starts(drives, devices, False):
		raise RuntimeError("half a system started")
	yield "cut short, does not start"
	install(drives, devices, True, shows="MEECHO")
	installed(drives, devices, False, "c0d0p3").kill()
	yield "installed again"
	os.remove(disk)


def broken(case):
	disk, rules = WORK + "fail.img", WORK + "fail.rules"
	somebodys(disk, 4 * GB)
	# In the root, past what mkfs writes: only the files get there.
	with open(rules, "w") as f:
		f.write('[inject-error]\nevent = "write_aio"\nerrno = "5"\n'
		    'sector = "%d"\n' % ((578 + 150) * 2048))
	drives = [("d", "werror=report,format=raw,file=blkdebug:%s:%s" %
	    (rules, disk))]
	devices = ["-device", SATA % (0, "d")]
	pc = PC(drives, devices)
	pc.see(PROMPT, 180)
	pc.answer("1", SURE)
	pc.answer("yes", rb"The installation failed", 600)
	pc.login()
	pc.kill()
	if starts([("d", disk)], devices, True):
		raise RuntimeError("a system with a hole in it started")
	yield "said so, does not start"
	os.remove(disk)


CASES = {
	"uefi": lambda c: whole(c, True, SATA % (0, "d")),
	"bios": lambda c: whole(c, False, SATA % (0, "d")),
	"nvme": lambda c: whole(c, True, "nvme,serial=x,drive=d"),
	"virtio": lambda c: whole(c, False,
	    "virtio-blk-pci,disable-modern=on,drive=d"),
	"big": lambda c: whole(c, True, "nvme,serial=x,drive=d", 3000 * GB),
	"moved": moved,
	"no": no,
	"refuse": refuse,
	"cut": cut,
	"fail": broken,
}


def main():
	cases, jobs = sys.argv[1:], 4
	if cases[:1] == ["-j"]:
		jobs, cases = int(cases[1]), cases[2:]
	make()

	def run(case):
		try:
			for what in CASES[case](case):
				print("ok   %-7s %s" % (case, what), flush=True)
			return 0
		except Exception as e:
			print("FAIL %-7s %s" % (case, e), flush=True)
			return 1

	with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
		bad = sum(pool.map(run, cases or list(CASES)))
	sys.exit(bad != 0)


if __name__ == "__main__":
	main()
