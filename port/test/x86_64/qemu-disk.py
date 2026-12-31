#!/usr/bin/env python3
"""The disk of a PC, in QEMU: a root that lives on it and keeps what it is told.

	qemu-disk.py [case ...]

Cases, each a machine with the root on its disk:

	ahci		SATA on the third port of q35's own controller, by MSI
	virtio		virtio-blk on i440fx, by the interrupt pin
	bios, uefi	one SATA disk with GRUB, the kernel and the root on it

What each goes through: a file is copied and compared; the machine reboots and
the copy is compared again; the disk driver is killed while the disk is being
read and written, and the work must come out right all the same; the power
goes in the middle of writing, and the next boot must repair the file system
and still have the file.

Two more cases are about somebody else's disk.  "untouched": started without a
word about disks, the system must leave a SATA disk exactly as it was and run
no driver for it (the PCI bus is read all the same: USB keyboards are there).  "readonly": told to look (blkdrv=ahci disk_ro=1), it must
read the disk right and refuse every way of writing to it.

Needs the system built by port/build-amd64.sh; bios and uefi need what
releasetools/amd64_diskimage.sh needs, and OVMF for uefi.
"""
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("suite", HERE + "/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)
WORK = suite.WORK = os.environ.get("WORK_DIR", suite.OBJ + "work-disk") + "/"
OVMF = os.environ.get("OVMF", "/usr/share/OVMF")
REL = suite.SRC + "/releasetools/"
AHCI = ["-device", "ahci,id=a", "-device", "ide-hd,bus=a.0,drive=d"]
CASES = {
	"ahci": ["-M", "q35", "-device", "ide-hd,bus=ide.2,drive=d"],
	"virtio": ["-device", "virtio-blk-pci,disable-modern=on,drive=d"],
	"bios": AHCI,
	"uefi": ["-M", "q35", "-device", "ide-hd,bus=ide.0,drive=d"],
	"untouched": ["-M", "q35", "-device", "ide-hd,bus=ide.0,drive=d"],
	"readonly": ["-M", "q35", "-device", "ide-hd,bus=ide.0,drive=d"],
}
FOREIGN = ("untouched", "readonly")
DRIVER = {"virtio": "virtio_blk"}


def make():
	os.makedirs(WORK, exist_ok=True)
	env = dict(os.environ, WORK_DIR=WORK, DISK_FRESH="1", GRUB_TIMEOUT="0")
	subprocess.check_call(["bash", REL + "amd64_ramimage.sh", "-d", "-n"],
	    cwd=suite.SRC, env=env, stdout=subprocess.DEVNULL)
	return env


class Machine(suite.Guest):
	def __init__(self, case, disk, args):
		cmd = ["qemu-system-x86_64", "-cpu", "max", "-m", os.environ.get("QEMU_MEM", "1024"),
		    "-smp", os.environ.get("QEMU_SMP", "1"),
		    "-nic", "none", "-no-reboot", "-display", "none",
		    "-serial", "stdio", "-drive",
		    "if=none,id=d,format=raw,file=" + disk] + CASES[case]
		if case in ("ahci", "virtio", "untouched", "readonly"):
			cmd += ["-kernel", WORK + "kernel.bin", "-initrd",
			    WORK + "boot.mba", "-append", args]
		if case == "uefi":
			vars = WORK + "vars.fd"
			shutil.copy(OVMF + "/OVMF_VARS_4M.fd", vars)
			for f, ro in ((OVMF + "/OVMF_CODE_4M.fd", "on"),
			    (vars, "off")):
				cmd += ["-drive", "if=pflash,format=raw,"
				    "readonly=%s,file=%s" % (ro, f)]
		self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE,
		    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
		self.buf = b""
		self.case = case
		if not self.wait(rb"login: $", 0, 120):
			self.fail("no login")
		self.type("root")
		self.wait(rb"# $", len(self.buf), 30)

	def fail(self, why):
		self.p.kill()
		raise RuntimeError(why + ":\n" + self.text(0)[-3000:])

	def ok(self, line, limit=120):
		"""Run a command that must succeed; its output."""
		done, text = self.command("(%s) && echo f''ine" % line, limit)
		if not done or "\nfine\n" not in text:
			self.fail("failed: " + line)
		return text

	def end(self):
		self.type("/sbin/reboot")
		try:
			self.p.communicate(timeout=60)
		except subprocess.TimeoutExpired:
			self.fail("did not reboot")


def foreign(case):
	disk = WORK + case + ".img"
	shutil.copy(WORK + "root.img", disk)	# a disk one could write to
	was = hashlib.sha256(open(disk, "rb").read()).digest()
	args = "bootramdisk=1 console=tty00"
	if case == "readonly":
		args += " blkdrv=ahci disk_ro=1"
	m = Machine(case, disk, args)
	text = m.command("cat /proc/pci; dd if=/dev/c0d0 of=/dev/null "
	    "bs=64k count=9", 60)[1]
	if case == "untouched":
		if "not configured" not in text:
			m.fail("the disk has a driver")
	else:
		if "1/6/1" not in text or "9+0 records in" not in text:
			m.fail("the disk was not read")
		m.ok("! dd if=/bin/cat of=/dev/c0d0 bs=4k count=1")
		m.ok("! mount /dev/c0d0 /mnt || ! cp /bin/cat /mnt/x")
		m.command("umount /mnt; mount -r /dev/c0d0 /mnt", 30)
		m.ok("cmp /bin/cat /mnt/bin/cat; umount /mnt")
	m.end()
	if hashlib.sha256(open(disk, "rb").read()).digest() != was:
		raise RuntimeError("the disk was written to")
	yield "not a byte changed"


def rooted(case, env):
	disk = WORK + case + ".img"
	dev = "c0d2" if case == "ahci" else "c0d0"	# the SATA port
	if case in ("bios", "uefi"):
		dev = "c0d0p1"
		subprocess.check_call(["bash", REL + "amd64_diskimage.sh",
		    disk], env=dict(env, ROOT_IMG=WORK + "root.img"),
		    cwd=suite.SRC, stdout=subprocess.DEVNULL)
	else:
		subprocess.check_call(["cp", "--sparse=always",
		    WORK + "root.img", disk])
	args = "rootdevname=%s console=tty00" % dev
	driver = DRIVER.get(case, "ahci")

	m = Machine(case, disk, args)
	if "/dev/%s on / type mfs" % dev not in m.ok("mount"):
		m.fail("the root is not on the disk")
	yield "root on /dev/" + dev

	# The system's own programs are the data: there is nothing random here
	# to make a file of, and /bin is on the disk already.
	m.ok("cat /bin/* /sbin/* > /data && cp /data /copy && cmp /data /copy")
	m.end()
	m = Machine(case, disk, args)
	if "clean" not in m.text(0):
		m.fail("the file system was not left clean")
	m.ok("cmp /data /copy && cat /bin/* /sbin/* | cmp - /copy")
	yield "written, and there after a reboot"

	pid = r"`ps ax | awk '/\/service\/%s/ && !/awk/ {print $1}'`" % driver
	old = m.ok("echo pid " + pid)
	m.ok("rm /copy; (sleep 1; kill -9 %s) & "
	    "for i in 1 2 3; do cp /data /copy$i || exit 1; done; wait; "
	    "for i in 1 2 3; do cmp /data /copy$i || exit 1; done" % pid, 240)
	new = m.ok("echo pid " + pid)
	pids = [re.findall(r"^pid (\d+)$", t, re.M) for t in (old, new)]
	if not pids[0] or not pids[1] or pids[0] == pids[1]:
		m.fail("the driver was not restarted: %s" % pids)
	yield "driver killed at work, pid %s then %s" % (pids[0][0], pids[1][0])

	m.ok("mv /copy1 /copy; rm /copy2 /copy3; sync")
	m.type("i=0; while :; do i=$((i+1)); mkdir /d$i; "
	    "cp /bin/cat /d$i/f; [ $i -gt 5 ] && rm -r /d$((i-5)); done")
	time.sleep(4)
	m.p.kill()
	m.p.wait()
	m = Machine(case, disk, args)
	if "dirty, checking" not in m.text(0):
		m.fail("the power cut went unnoticed")
	m.ok("cmp /data /copy && for d in /d*; do ls $d; done >/dev/null")
	m.end()
	yield "power cut while writing, repaired"


def main():
	cases = sys.argv[1:] or list(CASES)
	env = make()
	bad = 0
	for case in cases:
		try:
			for what in (foreign(case) if case in FOREIGN
			    else rooted(case, env)):
				print("ok   %-9s %s" % (case, what), flush=True)
		except RuntimeError as e:
			bad += 1
			print("FAIL %-9s %s" % (case, e), flush=True)
	sys.exit(bad != 0)


if __name__ == "__main__":
	main()
