#!/usr/bin/env python3
"""Updating an installed MEECHO and going back, in QEMU.

	qemu-update.py [-j N] [case ...]

Version 1.0 is installed from a USB stick as a person would (qemu-install.py),
and its user changes things: files at home, a password file, settings.  Then:

	uefi, bios	version 2.0 from a file: it is tried once, stays, has the
			user's files and settings and its own of the rest; "back"
			returns to 1.0, and again to 2.0
	stick		version 2.0 from a newer USB stick, by its menu
	hang		a version that never comes up: the watchdog restarts, and
			the start after that is 1.0, which says so
	kernel		a version with a broken kernel: GRUB goes on to 1.0
	noroot		a version whose system is not on the disk: it restarts
	refuse		files that are damaged or not an update, no way back:
			nothing changes
	cut		the power goes at many points of an update: the disk starts
			1.0 every time, or a whole 2.0

Needs what qemu-install.py needs, and the network: the files come by HTTP.
"""
import concurrent.futures
import functools
import http.server
import importlib.util
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("WORK_DIR", os.path.expanduser(
    os.environ.get("OBJ", "~/obj-amd64")) + "/work-update")
spec = importlib.util.spec_from_file_location("inst", HERE + "/qemu-install.py")
inst = importlib.util.module_from_spec(spec)
spec.loader.exec_module(inst)
WORK, GB = inst.WORK, inst.GB
SATA = ["-device", inst.SATA % (0, "d")]
NET = ["-netdev", "user,id=n", "-device", "e1000,netdev=n"]


def make():
	os.makedirs(WORK, exist_ok=True)
	env = dict(os.environ, WORK_DIR=WORK, DISK_FRESH="1", GRUB_TIMEOUT="0",
	    GRUB_DEFAULT="1", INSTALL="1")
	for version, args in (("1.0", ["amd64_ramimage.sh", "-d", "-n"]),
	    ("2.0", ["amd64_diskimage.sh", WORK + "stick2.img"]),
	    ("1.0", ["amd64_diskimage.sh", WORK + "stick.img"])):
		subprocess.check_call(["bash", inst.REL + args[0]] + args[1:],
		    cwd=inst.suite.SRC, env=dict(env, VERSION=version),
		    stdout=subprocess.DEVNULL)


def version(number, name, change=lambda path, data: data):
	"""1.0's file as another version, with some of its files changed."""
	src = tarfile.open(WORK + "stick-update.tgz")
	with tarfile.open(WORK + name, "w:gz", compresslevel=1,
	    format=tarfile.USTAR_FORMAT) as out:
		for m in src:
			m.name = number + m.name[len("1.0"):]
			path = m.name[len(number) + 1:]
			data = src.extractfile(m).read() if m.isreg() else None
			if path == "release":
				data = (number + "\namd64\n").encode()
			if data is not None:
				data = change(path, data)
				m.size = len(data)
			out.addfile(m, io.BytesIO(data) if data is not None
			    else None)


def newer(path, data):
	"""What a real new version has: changed settings, a new account."""
	if path in ("etc/motd", "etc.dist/motd", "etc/man.conf",
	    "etc.dist/man.conf"):
		data += b"# of version 2.0\n"
	if path in ("etc/master.passwd", "etc.dist/master.passwd"):
		data += b"_newd:*:77:77::0:0:New service:/var/empty:/bin/false\n"
	if path in ("etc/group", "etc.dist/group"):
		data += b"_newd:*:77:\n"
	return data


def hung(path, data):
	return b"#!/bin/sh\necho HUNG\nwhile :; do :; done\n" \
	    if path == "etc/rc" else data


def files():
	version("2.0", "v2.tgz", newer)
	version("3.0", "hang.tgz", hung)
	version("4.0", "kernel.tgz",
	    lambda p, d: b"not a kernel" * 99 if p == "boot/kernel" else d)
	version("1.0", "same.tgz")
	version("5.0", "arch.tgz",
	    lambda p, d: b"5.0\naarch64\n" if p == "release" else d)
	with open(WORK + "v2.tgz", "rb") as f:
		whole = f.read()
	with open(WORK + "short.tgz", "wb") as f:
		f.write(whole[:len(whole) // 2])
	with open(WORK + "wrong.tgz", "wb") as f:
		f.write(whole[:len(whole) // 2] + b"\0" * 9 +
		    whole[len(whole) // 2 + 9:])


class Quiet(http.server.SimpleHTTPRequestHandler):
	def log_message(self, *args):
		pass


def running(pc):
	return re.search(r"\n(\d\.\d)\n", pc.ok("sysenv system"))[1]


class Disk:
	"""The installed computer of one case."""

	def __init__(self, case, uefi=True):
		self.path, self.uefi = WORK + case + ".img", uefi
		shutil.copy(WORK + "installed.img", self.path)

	def start(self, runs, tried=False, net=False):
		pc = inst.PC([("d", self.path)], SATA + (NET if net else []),
		    self.uefi, stick=False)
		pc.login(240)
		if running(pc) != runs:
			pc.fail("this is not version " + runs)
		if ("Version %s works" % runs in pc.text(0)) != tried:
			pc.fail("tried, or not, the wrong way round")
		if net:
			pc.ok("until ifconfig em0 | grep 'inet 10'; do sleep 1; "
			    "done")
		return pc

	def restart(self, pc, *args, **kw):
		pc.type("/sbin/reboot")
		pc.gone()
		return self.start(*args, **kw)

	def get(self, pc, name):
		pc.ok("test -f /root/%s || ftp -V -o /root/%s "
		    "http://10.0.2.2:%d/%s" % (name, name, PORT, name), 300)

	def update(self, pc, name):
		self.get(pc, name)
		return pc.ok("meecho-update /root/" + name, 600)

	def remove(self):
		os.remove(self.path)


def has(pc, what):
	if what not in pc.text(0):
		pc.fail("it did not say: " + what)


def install():
	"""One installation for all cases, with somebody living in it."""
	path = WORK + "installed.img"
	inst.somebodys(path, 4 * GB)
	inst.install([("d", path)], SATA, True)
	pc = inst.installed([("d", path)], SATA, True, "c0d0p3")
	for line in ("echo mine >/root/mine; mkdir -p /home/me/a",
	    "echo '# my profile' >>/etc/profile",
	    "echo '# my man' >>/etc/man.conf",
	    "echo secret >'/etc/ssh/my key' && chmod 600 '/etc/ssh/my key'",
	    "mkdir /etc/mine && echo x >/etc/mine/x && ln -s x /etc/mine/l",
	    "rm /etc/services",
	    "echo 'me:*:1000:1000::0:0:Me:/home/me:/bin/sh' "
	    ">>/etc/master.passwd && pwd_mkdb -p /etc/master.passwd",
	    "chown me /home/me"):
		pc.ok(line)
	pc.type("/sbin/reboot")
	pc.gone()


MINE = ("grep mine /root/mine && test -d /home/me/a && "
    "tail -n 1 /etc/profile | grep 'my profile'",
    "grep secret '/etc/ssh/my key' && ls -l '/etc/ssh/my key' | grep -e -rw-----",
    "cat /etc/mine/l && test -h /etc/mine/l && test ! -e /etc/services",
    "su me -c 'id' | grep 'uid=1000(me)'")


def mine(pc):
	for line in MINE:
		pc.ok(line)


def there_and_back(case, uefi):
	disk = Disk(case, uefi)
	pc = disk.start("1.0", net=True)
	mine(pc)
	disk.update(pc, "v2.tgz")
	has(pc, "/etc/man.conf stays as you changed it")
	if "2.0, new: the next start tries it" not in pc.ok("meecho-update"):
		pc.fail("the versions are not told")
	yield "2.0 is in"
	pc = disk.restart(pc, "2.0", tried=True)
	mine(pc)
	pc.ok("grep 2.0 /etc/motd && tail -n 1 /etc/man.conf | grep 'my man'")
	pc.ok("test `stat -f %u /home/me` = 1000 && su _newd -c true; "
	    "id _newd | grep 77")
	pc.ok("test /bin/. -ef /system/2.0/bin && "
	    "ls -l /dev/null | grep '^crw-rw-rw-'")
	yield "it came up, with the user's files and settings"
	pc = disk.restart(pc, "2.0")
	if "2.0, running, starts by itself" not in pc.ok("meecho-update"):
		pc.fail("2.0 does not stay")
	pc.ok("echo later >/root/later; meecho-update back")
	pc = disk.restart(pc, "1.0")
	mine(pc)
	pc.ok("test -f /root/later && ! grep 2.0 /etc/motd")
	yield "back to 1.0"
	pc.ok("meecho-update back")
	pc = disk.restart(pc, "2.0")
	pc.kill()
	yield "and to 2.0 again"
	disk.remove()


def stick(case):
	disk = Disk(case)
	drives = [("d", disk.path), ("stick",
	    "snapshot=on,format=raw,file=" + WORK + "stick2.img")]
	pc = inst.PC(drives, inst.STICK + SATA, True, stick=False)
	pc.see(inst.PROMPT, 240)
	pc.answer("1", rb"Update or erase\?[^\n]*: $")
	pc.answer("q", rb"Nothing was changed")
	pc.login()
	pc.answer("meecho-install", inst.PROMPT)
	pc.answer("1", rb"Update or erase\?[^\n]*: $")
	if "MEECHO is updated" not in pc.answer("u",
	    rb"press Enter to restart|The installation failed", 600):
		pc.fail("not updated")
	pc.type("")
	pc.gone()
	yield "updated"
	pc = disk.start("2.0", tried=True)
	mine(pc)
	pc.kill()
	yield "it came up, with the user's files and settings"
	disk.remove()


def bad(case, name, number, sign, limit):
	"""A version that does not come up."""
	disk = Disk(case)
	pc = disk.start("1.0", net=True)
	disk.update(pc, name)
	if case == "noroot":
		pc.ok("mv /system/%s /system/.gone" % number)
	pc.type("/sbin/reboot")
	pc.gone()
	pc = inst.PC([("d", disk.path)], SATA, True, stick=False)
	if sign:	# else it is the boot loader that restarts
		pc.see(sign, 180)
	pc.gone(limit)
	yield "%s did not come up, and restarted by itself" % number
	pc = disk.start("1.0")
	has(pc, "version %s did not come up; this is 1.0 again" % number)
	mine(pc)
	pc = disk.restart(pc, "1.0", net=True)
	if "did not come up" in pc.text(0):
		pc.fail("said twice")
	yield "1.0 again, and says so once"
	disk.update(pc, "v2.tgz")
	disk.restart(pc, "2.0", tried=True).kill()
	yield "a good version still goes in"
	disk.remove()


def refuse(case):
	disk = Disk(case)
	pc = disk.start("1.0", net=True)
	for name, why in (("short.tgz", "is damaged"), ("wrong.tgz",
	    "is damaged"), ("same.tgz", "is what this computer has"),
	    ("arch.tgz", "another kind of computer")):
		disk.get(pc, name)
		text = pc.command("meecho-update /root/%s; echo rc=$?" % name,
		    300)[1]
		if why not in text or "\nrc=1" not in text:
			pc.fail(name + " was taken")
		pc.ok("rm /root/" + name)
	for line, why in (("back", "there is no version but 1.0"),
	    ("http://10.0.2.2/x", "only https://"), ("/none", "cannot read")):
		if why not in pc.command("meecho-update " + line, 60)[1]:
			pc.fail("wrong answer to " + line)
	pc.ok("test `ls -A /system | wc -l` = 2 && ! mount | grep /boot")
	disk.restart(pc, "1.0").kill()
	yield "all refused, 1.0 as it was"
	disk.remove()


def cut(case):
	disk = Disk(case)
	pc = disk.start("1.0", net=True)
	disk.get(pc, "v2.tgz")
	pc.ok("sync")
	ran = {"1.0": 0, "2.0": 0}
	runs = "1.0"
	# Seconds into the update, from the first changes to after its end.
	for after in (3, 6, 9, 13, 18, 24, 30, 40, 55, 75):
		pc.type("meecho-update /root/v2.tgz")
		pc.wait(rb"never", 0, after)
		pc.kill()
		pc = inst.PC([("d", disk.path)], SATA, disk.uefi, stick=False)
		pc.login(240)
		runs = running(pc)
		ran[runs] += 1
		mine(pc)
		if runs == "2.0":
			# Go back, to be cut again.
			pc.ok("meecho-update back")
			pc = disk.restart(pc, "1.0")
	if not ran["1.0"]:
		pc.fail("never cut in the middle")
	print("     cut: %s" % ran, flush=True)
	pc.ok("meecho-update /root/v2.tgz", 600)
	disk.restart(pc, "2.0", tried=True).kill()
	yield "whole after every cut, and then updated"
	disk.remove()


CASES = {
	"uefi": lambda c: there_and_back(c, True),
	"bios": lambda c: there_and_back(c, False),
	"stick": stick,
	"hang": lambda c: bad(c, "hang.tgz", "3.0", rb"HUNG", 400),
	"kernel": lambda c: bad(c, "kernel.tgz", "4.0", None, 90),
	"noroot": lambda c: bad(c, "v2.tgz", "2.0", rb"is not on this disk", 60),
	"refuse": refuse,
	"cut": cut,
}


def main():
	global PORT
	cases, jobs = sys.argv[1:], 4
	if cases[:1] == ["-j"]:
		jobs, cases = int(cases[1]), cases[2:]
	if not os.environ.get("KEEP"):	# KEEP=1: the files of the last run
		make()
		files()
		install()
		print("ok   1.0 is installed", flush=True)
	server = http.server.ThreadingHTTPServer(("127.0.0.1", 0),
	    functools.partial(Quiet, directory=WORK))
	PORT = server.server_port
	threading.Thread(target=server.serve_forever, daemon=True).start()

	def run(case):
		try:
			for what in CASES[case](case):
				print("ok   %-7s %s" % (case, what), flush=True)
			return 0
		except Exception as e:
			print("FAIL %-7s %s" % (case, e), flush=True)
			return 1

	with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
		failed = sum(pool.map(run, cases or list(CASES)))
	sys.exit(failed != 0)


if __name__ == "__main__":
	main()
