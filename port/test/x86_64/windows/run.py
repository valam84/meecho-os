#!/usr/bin/env python3
"""Check winrun: build the Windows programs here and run them in QEMU.

	run.py [--wine] [file.exe ...]

hello.exe must end with status 7 and crt.exe must print expected/crt.txt;
files.exe, process.exe and threads.exe count their own failures; a setuid .exe must not
get its owner's rights; and badpe damages a program in every word of its
headers, and winrun may refuse the result or start it but not crash.  Any
file.exe named here is damaged too.

--wine runs these five under Wine instead, on this machine, and prints
what they said: that is where expected/crt.txt comes from.

Needs x86_64-w64-mingw32-gcc and what ../qemu-suite.py needs.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__)) + "/"
WORK = os.path.join(os.environ.get("OBJ", os.path.expanduser("~/obj-amd64")),
    "work-windows/")
TESTS = ["hello", "crt", "files", "process", "threads"]

SCRIPT = """cd /usr/tests/minix-posix; mkdir w; cp *.exe w; cd w
for p in hello crt files process threads; do
	echo "== $p"; ./$p.exe < /dev/console > $p.out 2>/dev/null
	echo "rc=$?"; cat $p.out
	echo "== end"
done
echo secret > /tmp/s; chmod 600 /tmp/s; chmod 4755 process.exe
echo "== setuid"; ./process.exe child read /tmp/s
su -m nobody -c './process.exe child read /tmp/s'; echo "== end"
cd ..; mkdir b; cp *.exe b; cd b
for p in %s; do echo "== bad $p"; ../badpe $p; echo "== end"; done
"""


def main():
	args = sys.argv[1:]
	os.makedirs(WORK, exist_ok=True)
	for t in TESTS:
		subprocess.check_call(["x86_64-w64-mingw32-gcc", "-O2", "-Wall",
		    "-o", WORK + t + ".exe", HERE + t + ".c"])
	if "--wine" in args:
		# Wine needs a clean environment, and a directory of its own.
		d = WORK + "wine"
		subprocess.check_call(["rm", "-rf", d])
		os.mkdir(d)
		env = {"HOME": os.path.expanduser("~"), "WINEDEBUG": "-all",
		    "PATH": "/usr/bin:/bin", "LC_ALL": "C.UTF-8"}
		for t in TESTS:
			r = subprocess.run(["wine", WORK + t + ".exe"], cwd=d,
			    env=env, stdout=subprocess.PIPE,
			    stderr=subprocess.DEVNULL)
			print("== %s\nrc=%d\n%s== end" % (t, r.returncode,
			    r.stdout.decode().replace("\r", "")))
		return 0

	hurt = [WORK + "hello.exe"] + [os.path.abspath(a) for a in args]
	with open(WORK + "w.sh", "w") as f:
		f.write(SCRIPT % " ".join(map(os.path.basename, hurt)))
	cmd = [sys.executable, HERE + "../qemu-run.py", "-T", "1500"]
	for f in [WORK + t + ".exe" for t in TESTS] + hurt[1:] + [WORK + "w.sh"]:
		cmd += ["-f", f]
	out = subprocess.run(cmd + ["-c", "sh w.sh", HERE + "badpe.c"],
	    stdout=subprocess.PIPE).stdout.decode(errors="replace")
	out = out.replace("\r", "")
	with open(WORK + "log", "w") as f:
		f.write(out)
	part = dict(re.findall(r"^== ([^\n]+)\n(.*?)^== end$", out,
	    re.M | re.S))

	bad = 0

	def check(name, ok, said):
		nonlocal bad
		bad += not ok
		print("%-20s %s" % (name, "ok" if ok else "FAILED\n" + said))

	check("hello", part.get("hello") == "rc=7\nHello from Windows\n",
	    part.get("hello", out))
	with open(HERE + "expected/crt.txt") as f:
		check("crt", part.get("crt") == f.read(), part.get("crt", out))
	for t in ("files", "process", "threads"):
		said = part.get(t, out)
		check(t, " checks, 0 failed\n" in said, said)
	check("setuid", part.get("setuid") == "opened\nrefused\n",
	    part.get("setuid", out))
	for p in map(os.path.basename, hurt):
		said = part.get("bad " + p, out)
		check("damaged " + p, bool(re.search(r"\b0 failed", said)), said)
		print("    " + said.strip().split("\n")[-1])
	print("log: " + WORK + "log")
	return bad != 0


sys.exit(main())
