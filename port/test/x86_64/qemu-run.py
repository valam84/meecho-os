#!/usr/bin/env python3
"""Compile C programs for MEECHO/x86_64 and run commands with them in QEMU.

	qemu-run.py [-f file ...] [-T seconds] [-c command ...] source.c ...

Every program goes into the ramdisk as /usr/tests/minix-posix/<name>, and so
does every file given with -f; without -c each program is run once with no
arguments.  The console is printed.  The exit status is 0 if every command
came back with status 0.  The image is qemu-suite.py's, in a directory of its
own, and needs what that script needs.
"""
import argparse
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("WORK_DIR", os.path.join(os.environ.get("OBJ",
    os.path.expanduser("~/obj-amd64")), "work-run"))
spec = importlib.util.spec_from_file_location("suite", HERE + "/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-f", action="append", default=[])
	a.add_argument("-T", type=float, default=60)
	a.add_argument("-c", action="append", default=[])
	a.add_argument("sources", nargs="*")
	a = a.parse_args()

	os.makedirs(suite.WORK, exist_ok=True)
	files, programs = [os.path.abspath(f) for f in a.f], []
	for s in a.sources:
		out = suite.WORK + os.path.basename(s)[:-2]
		suite.run(suite.CROSS + "gcc", "-O2", "-Wall", "-static",
		    "-o", out, s)
		files.append(out)
		programs.append(os.path.basename(out))

	extra = "".join(suite.entry(4, os.path.basename(f), f) for f in files)
	make_proto = suite.make_proto

	def with_extra():
		mark = "\t\t\tminix-posix d--755 2 0\n"
		proto = make_proto()
		if mark not in proto:
			sys.exit("no /usr/tests/minix-posix in the proto")
		return proto.replace(mark, mark + extra)

	suite.make_proto = with_extra
	suite.make_image()

	bad, g = 0, suite.Guest()
	try:
		for c in a.c or ["./" + p for p in programs]:
			ok, out = g.command(c + "; echo status=$?", a.T)
			print(out, flush=True)
			bad += not ok or "\nstatus=0\n" not in out
			if not ok:
				break
	finally:
		g.p.kill()
	return bad != 0


if __name__ == "__main__":
	sys.exit(main())
