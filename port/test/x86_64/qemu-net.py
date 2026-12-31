#!/usr/bin/env python3
"""The wired network of MEECHO/x86_64, on every card QEMU has a driver for.

	qemu-net.py [-n] [-m megabytes] [card ...]

Each card is a guest of its own, all at once: e1000, e1000e (the same driver
by MSI), rtl8139, virtio-net-pci; "two" is a guest with two different cards,
"none" one without any, "off" one told net=0, "unplugged" one whose cable is put in after the boot.
The boot has to find the driver by itself and DHCP to give an address; then
megabytes go in and out through TCP, every byte checked at both ends, the
driver is killed, and the same has to work again.  The Realtek chips of the
8168 family are not in QEMU: port/test/rtl8169.

Needs what qemu-suite.py needs.  -n keeps the image of the previous run.
"""
import argparse
import importlib.util
import os
import re
import socket
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("WORK_DIR", os.path.join(os.environ.get("OBJ",
    os.path.expanduser("~/obj-amd64")), "work-net"))
os.environ.setdefault("QEMU_MEM", "512")
spec = importlib.util.spec_from_file_location("suite", HERE + "/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)

DRIVER = {"e1000": "e1000", "e1000e": "e1000", "rtl8139": "rtl8139",
          "virtio-net-pci": "virtio_net", "unplugged": "e1000"}
CASES = list(DRIVER) + ["two", "none", "off"]


def pattern(size):
	"""BYTE(i) of nettest.c for i below size, a whole number of 64K."""
	out = []
	for i in range(0, size, 256):
		x = ((i >> 8) * 7 ^ (i >> 16) * 13) & 255
		out.append(bytes(b ^ x for b in range(256)))
	return b"".join(out)


def serve(data):
	s = socket.create_server(("127.0.0.1", 0), backlog=16)

	def client(c):
		with c:
			c.settimeout(120)
			c.sendall(data)
			got = bytearray()
			while len(got) < len(data):
				d = c.recv(1 << 20)
				if not d:
					return
				got += d
			c.sendall(b"k" if got == data else b"-")

	def loop():
		while True:
			threading.Thread(target=client, args=(s.accept()[0],),
			    daemon=True).start()
	threading.Thread(target=loop, daemon=True).start()
	return s.getsockname()[1]


def case(name, port, mb):
	def nic(i, device, net):
		return ["-netdev", "user,id=n%d,net=10.0.%d.0/24" % (i, net),
		    "-device", "%s,netdev=n%d,id=nic%d" % (device, i, i)]

	drivers = [DRIVER[name]] if name in DRIVER else []
	extra = nic(0, "e1000" if name == "unplugged" else name, 2) \
	    if drivers else []
	if name == "two":
		drivers = ["e1000", "virtio_net"]
		extra = nic(0, "e1000", 2) + nic(1, "virtio-net-pci", 3)
	mon = suite.WORK + "mon-" + name
	extra += ["-monitor", "unix:%s,server=on,wait=off" % mon]
	if name == "off":
		# QEMU goes by the last -append.
		extra += ["-append", "bootramdisk=1 console=tty00 net=0"]
	if name == "unplugged":
		# Before the first instruction: QEMU has no option for it.
		extra += ["-S"]

	def qemu(line):
		c = socket.socket(socket.AF_UNIX)
		end = time.time() + 10
		while True:
			try:
				c.connect(mon)
				break
			except OSError:
				if time.time() > end:
					raise
				time.sleep(.1)
		c.settimeout(5)
		while b"(qemu)" not in c.recv(4096):
			pass
		c.sendall(line.encode() + b"\n")
		time.sleep(.3)
		c.close()

	if name == "unplugged":
		threading.Thread(target=lambda: (qemu("set_link nic0 off"),
		    qemu("cont")), daemon=True).start()
	g = suite.Guest(extra)

	def sh(line, limit=30):
		ok, out = g.command(line, limit)
		if not ok:
			raise RuntimeError("no answer to: %s\n%s" % (line, out))
		return out

	def wait(line, want, limit=30):
		end = time.time() + limit
		while True:
			out = sh(line)
			if len(re.findall(want, out, re.M)) > 0:
				return out
			if time.time() > end:
				raise RuntimeError("never came: %s\n%s\n%s" %
				    (want, out, g.text(0)[-3000:]))
			time.sleep(1)

	def transfer(what):
		out = sh("nettest 10.0.2.2 %d %d" % (port, mb), 150)
		if "\nnet ok\n" not in out:
			raise RuntimeError("%s:\n%s" % (what, out))
		print("%s: ok   %s, %s" % (name, what, ", ".join(
		    re.findall(r"^(?:in|out) .*", out, re.M))), flush=True)

	try:
		if name == "off":
			# There is a login prompt only if the boot survived it.
			out = sh("ifconfig -a")
			if "lo0" in out:
				raise RuntimeError("there is a stack:\n" + out)
			print("off: ok   net=0, no stack", flush=True)
			return
		if name == "none":
			sh("ifconfig lo0")
			out = sh("ping -c 1 127.0.0.1")
			if " 0.0% packet loss" not in out:
				raise RuntimeError(out)
			print("none: ok   no card, 127.0.0.1 answers", flush=True)
			return
		if name == "unplugged":
			out = sh("ifconfig -a")
			if "10.0.2." in out or "no carrier" not in out:
				raise RuntimeError("a cable was seen:\n" + out)
			qemu("set_link nic0 on")
		wait("ifconfig -a", r"inet 10\.0\.2\.15 ")
		if name == "two":
			wait("ifconfig -a", r"inet 10\.0\.3\.15 ")
			out = sh("ping -c 1 10.0.3.2")
			if " 0.0% packet loss" not in out:
				raise RuntimeError(out)
		wait("cat /etc/resolv.conf", r"^nameserver 10\.0\.2\.3$")
		transfer("%s, its address and %d MB" % (" and ".join(drivers),
		    mb))
		out = sh("for p in /proc/[0-9]*; do grep -q ' %s ' $p/psinfo &&"
		    " kill -9 ${p#/proc/} && echo k''illed; done" % drivers[0])
		if "\nkilled\n" not in out:
			raise RuntimeError("nothing to kill:\n" + out)
		wait("ping -c 1 10.0.2.2", r" 0\.0% packet loss", 40)
		transfer("after its driver was killed")
	finally:
		g.p.kill()


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-n", action="store_true")
	a.add_argument("-m", type=int, default=16)
	a.add_argument("cases", nargs="*", default=CASES)
	a = a.parse_args()

	os.makedirs(suite.WORK, exist_ok=True)
	if not a.n:
		prog = suite.WORK + "nettest"
		suite.run(suite.CROSS + "gcc", "-O2", "-Wall", "-static",
		    "-o", prog, HERE + "/nettest.c")
		suite.make_image(lambda: suite.insert(suite.make_proto(),
		    "usr/bin", suite.entry(3, "nettest", prog)))
	port = serve(pattern(a.m << 20))

	bad = []
	todo = list(a.cases)

	def work():
		while todo:
			c = todo.pop(0)
			try:
				case(c, port, a.m)
			except Exception as e:
				bad.append(c)
				print("%s: FAIL %s" % (c, e), flush=True)
	threads = [threading.Thread(target=work) for i in range(4)]
	for t in threads:
		t.start()
	for t in threads:
		t.join()
	return bool(bad)


if __name__ == "__main__":
	sys.exit(main())
