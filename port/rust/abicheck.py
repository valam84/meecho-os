#!/usr/bin/env python3
"""What Rust believes of MEECHO's libc against what its headers say.

	abicheck.py [-a]

A Rust program for MEECHO is compiled as one for NetBSD, where libc's names
and most of its types come from (port/rust/README).  Not all of them: a
structure that differs would be read wrongly without a word from anybody.  So
the size of every structure of the libc crate, the offset of every field and
the value of every constant are asked of both compilers and compared.
Nothing is run: the answers are read out of the object files.

Prints the names that differ; -a also those the headers have not got.  Ends
with 1 if a difference is not in KNOWN below.  Needs the sysroot made by
sysroot.sh.
"""
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HOME = os.environ.get("MEECHO_RUST", os.path.expanduser("~/meecho-rust"))
XT = os.environ.get("XTOOLS", os.path.expanduser("~/xtools-x86_64"))
CROSS = XT + "/bin/x86_64-elf64-minix-"
LIBC = HOME + "/src/library/vendor/"
LIBC += [d for d in os.listdir(LIBC) if d.startswith("libc-0")][0]
FILES = ["mod.rs", "bsd/mod.rs", "bsd/netbsdlike/mod.rs",
    "bsd/netbsdlike/netbsd/mod.rs", "bsd/netbsdlike/netbsd/x86_64.rs"]

HEADERS = """
#define _NETBSD_SOURCE 1
#include <sys/param.h>
#include <sys/types.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/shm.h>
#include <sys/sem.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/ucontext.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <grp.h>
#include <ifaddrs.h>
#include <langinfo.h>
#include <limits.h>
#include <link.h>
#include <locale.h>
#include <netdb.h>
#include <paths.h>
#include <poll.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
"""

# Differences that are looked at and stay, with the reason.
KNOWN = {}
exec(open(HERE + "/abi-known.py").read())


def ask():
	"""(name, C expression, Rust expression) for all there is to compare."""
	out, seen = [], set()

	def add(name, c, r):
		if name not in seen:
			seen.add(name)
			out.append((name, c, r))

	for f in FILES:
		t = open(LIBC + "/src/unix/" + f).read()
		for m in re.finditer(r"^( *)pub (?:struct|union) (\w+) \{\n"
		    r"(.*?)^\1\}", t, re.M | re.S):
			s, body = m.group(2), m.group(3)
			c = s if re.search(r"_t$|^DIR$|^Dl_info$", s) \
			    else "struct " + s
			add("sizeof " + s, "sizeof(%s)" % c,
			    "size_of::<libc::%s>()" % s)
			for fl in re.findall(r"^\s*pub (?:r#)?(\w+):", body,
			    re.M):
				add("%s.%s" % (s, fl), "offsetof(%s, %s)" %
				    (c, fl), "core::mem::offset_of!(libc::%s,"
				    " %s)" % (s, "r#type" if fl == "type"
				    else fl))
		for n, ty in re.findall(r"^ *pub const (\w+): ([\w:]+) =", t,
		    re.M):
			if ty in ("c_int", "c_uint", "c_long", "c_ulong",
			    "size_t", "c_short", "c_ushort", "i32", "u32",
			    "i64", "u64", "usize", "u8", "c_uchar", "c_char",
			    "u16", "i16", "ssize_t") or ty.startswith("crate"):
				add(n, n, "libc::" + n)
		for n in re.findall(r"^pub type (\w+) =", t, re.M):
			if n.endswith("_t"):
				add("sizeof " + n, "sizeof(%s)" % n,
				    "size_of::<libc::%s>()" % n)
	return out


def values(items, compile_one):
	"""The value of each item one compiler knows: {name: value}."""
	while items:
		bad = compile_one(items)
		if isinstance(bad, bytes):
			v = struct.unpack("<%dQ" % len(items), bad)
			return dict(zip([i[0] for i in items], v))
		if not bad:
			sys.exit("abicheck: cannot make sense of the errors")
		items = [x for n, x in enumerate(items) if n not in bad]
	return {}


def section(obj):
	subprocess.check_call([CROSS + "objcopy", "-O", "binary", "-j", ".abi",
	    "--set-section-flags", ".abi=alloc,load", obj, obj + ".bin"])
	return open(obj + ".bin", "rb").read()


def main():
	tmp = tempfile.mkdtemp()

	def c(items):
		head = HEADERS + "const uint64_t abi[] __attribute__((" \
		    "section(\".abi\"))) = {\n"
		first = head.count("\n") + 1
		open(tmp + "/a.c", "w").write(head + "".join(
		    "(uint64_t)(%s),\n" % i[1] for i in items) + "};\n")
		p = subprocess.run([CROSS + "gcc", "-w", "-fmax-errors=0",
		    "-std=gnu17", "-c", tmp + "/a.c", "-o", tmp + "/c.o"],
		    stderr=subprocess.PIPE, text=True)
		if p.returncode == 0:
			return section(tmp + "/c.o")
		if "fatal error" in p.stderr:
			sys.exit(p.stderr)
		return {int(n) - first for n in re.findall(
		    r"a\.c:(\d+):\d+: error", p.stderr)}

	rlib = [HOME + "/sysroot/lib/rustlib/x86_64-unknown-meecho/lib/" + f
	    for f in os.listdir(HOME +
	    "/sysroot/lib/rustlib/x86_64-unknown-meecho/lib")
	    if re.match(r"liblibc-.*\.rlib", f)][0]

	def rust(items):
		head = "#![feature(rustc_private)]\n#![no_std]\n" \
		    "extern crate libc;\n#[used]\n" \
		    "#[unsafe(link_section=\".abi\")]\n" \
		    "pub static ABI: [u64; %d] = [\n" % len(items)
		first = head.count("\n") + 1
		open(tmp + "/a.rs", "w").write(head + "".join(
		    "(%s) as u64,\n" % i[2] for i in items) + "];\n")
		p = subprocess.run(["rustc", "--edition", "2024", "-Awarnings",
		    "--sysroot", HOME + "/sysroot", "-Zunstable-options",
		    "--target", HERE + "/x86_64-unknown-meecho.json",
		    "--extern", "libc=" + rlib, "--crate-type", "lib",
		    "--emit", "obj=" + tmp + "/r.o", "--error-format", "json",
		    tmp + "/a.rs"], stderr=subprocess.PIPE, text=True,
		    env=dict(os.environ, RUSTC_BOOTSTRAP="1"))
		if p.returncode == 0:
			return section(tmp + "/r.o")
		bad = set()
		for l in p.stderr.splitlines():
			d = json.loads(l)
			if d.get("level") == "error":
				bad |= {s["line_start"] - first
				    for s in d["spans"]}
				if not d["spans"] and "abort" not in \
				    d["message"]:
					sys.exit(d["message"])
		return bad

	items = ask()
	rs = values(items, rust)
	cs = values(items, c)
	bad = 0
	for n, _, _ in items:
		if n not in rs:
			continue
		if n not in cs:
			if "-a" in sys.argv:
				print("not in the headers: " + n)
			continue
		a, b = rs[n], cs[n]
		if a == b or a & 0xffffffff == b & 0xffffffff and \
		    (a >> 32 in (0, 0xffffffff) and b >> 32 in (0, 0xffffffff)):
			continue
		why = KNOWN.get(n) or KNOWN.get(n.split(".")[0].replace(
		    "sizeof ", ""))
		if why is None:
			bad += 1
			print("DIFFERS %-32s Rust %#x, C %#x" % (n, a, b))
	print("ABICHECK %d compared, %d differ and are not explained" %
	    (len(set(rs) & set(cs)), bad))
	return bad != 0


sys.exit(main())
