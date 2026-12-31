#!/usr/bin/env python3
"""The file manager's work on files (minix/rust/files), without its window:
port/test/files/check.sh in QEMU.

	qemu-files.py [PROGRAM] [-a ARCHIVE ...]

PROGRAM is the one the "rust" stage of build-amd64.sh has made, unless it is
named; the ARCHIVEs are to be read and unpacked too.  The exit status is 0 if
all holds.
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OBJ = os.environ.get("OBJ", os.path.expanduser("~/obj-amd64"))
IN = "/usr/tests/minix-posix/"


def main():
	a = argparse.ArgumentParser()
	a.add_argument("program", nargs="?",
	    default=OBJ + "/minix/rust/files/files")
	a.add_argument("-a", nargs="+", default=[])
	a = a.parse_args()
	check = HERE + "/../files/check.sh"
	put = [a.program, check, HERE + "/../files/secret.zip"] + a.a
	names = [IN + os.path.basename(f) for f in put]
	files = [x for f in put for x in ("-f", f)]
	return subprocess.call([sys.executable, HERE + "/qemu-run.py", *files,
	    "-T", "900", "-c", "sh %s %s" % (names[1],
	    " ".join([names[0]] + names[3:]))])


if __name__ == "__main__":
	sys.exit(main())
