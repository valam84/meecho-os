#!/usr/bin/env python3
"""Check winrun: build the Windows programs here and run them in QEMU.

	run.py [--wine] [--only gui] [file.exe ...]

hello.exe must end with status 7, crt.exe must print expected/crt.txt and
gui.exe, which draws and has windows but shows none, expected/gui.txt;
files.exe, process.exe and threads.exe count their own failures; a setuid
.exe must not get its owner's rights; and badpe damages a program in every
word of its headers, and winrun may refuse the result or start it but not
crash.  Any file.exe named here is damaged too.

--wine runs these six under Wine instead, on this machine, and prints
what they said: that is where expected/*.txt come from.  Wine wants an X
server for gui.exe: xvfb-run run.py --wine.  --only NAME runs one of them
and damages nothing.

Needs x86_64-w64-mingw32-gcc and what ../qemu-suite.py needs.
"""
import difflib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__)) + "/"
WORK = os.path.join(os.environ.get("OBJ", os.path.expanduser("~/obj-amd64")),
    "work-windows/")
TESTS = ["hello", "crt", "files", "process", "threads", "gui"]

SCRIPT = """cd /usr/tests/minix-posix; mkdir w; cp *.exe w; cd w
for p in %s; do
	echo "== $p"; ./$p.exe < /dev/console > $p.out 2>/dev/null
	echo "rc=$?"; cat $p.out
	echo "== end"
done
[ %d = 1 ] && exit
echo secret > /tmp/s; chmod 600 /tmp/s; chmod 4755 process.exe
echo "== setuid"; ./process.exe child read /tmp/s
su -m nobody -c './process.exe child read /tmp/s'; echo "== end"
cd ..; mkdir b; cp *.exe b; cd b
for p in %s; do echo "== bad $p"; ../badpe $p; echo "== end"; done
"""


def main():
	args = sys.argv[1:]
	only = "--only" in args
	if only:
		i = args.index("--only")
		TESTS[:] = [args[i + 1]]
		del args[i:i + 2]
	os.makedirs(WORK, exist_ok=True)
	for t in TESTS:
		subprocess.check_call(["x86_64-w64-mingw32-gcc", "-O2", "-Wall",
		    "-o", WORK + t + ".exe", HERE + t + ".c", "-lgdi32"])
	if "--wine" in args:
		# Wine needs a clean environment, and a directory of its own.
		d = WORK + "wine"
		subprocess.check_call(["rm", "-rf", d])
		os.mkdir(d)
		env = {"HOME": os.path.expanduser("~"), "WINEDEBUG": "-all",
		    "PATH": "/usr/bin:/bin", "LC_ALL": "C.UTF-8"}
		for v in ("DISPLAY", "XAUTHORITY"):
			if v in os.environ:
				env[v] = os.environ[v]
		for t in TESTS:
			r = subprocess.run(["wine", WORK + t + ".exe"], cwd=d,
			    env=env, stdout=subprocess.PIPE,
			    stderr=subprocess.DEVNULL)
			print("== %s\nrc=%d\n%s== end" % (t, r.returncode,
			    r.stdout.decode().replace("\r", "")))
		return 0

	hurt = [WORK + "hello.exe"] + [os.path.abspath(a) for a in args]
	with open(WORK + "w.sh", "w") as f:
		f.write(SCRIPT % (" ".join(TESTS), only,
		    " ".join(map(os.path.basename, hurt))))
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

	if only and TESTS[0] not in ("crt", "gui"):
		print(part.get(TESTS[0], out))
		return 0
	if not only:
		check("hello", part.get("hello") == "rc=7\nHello from Windows\n",
		    part.get("hello", out))
	for t in only and TESTS or ("crt", "gui"):
		with open(HERE + "expected/" + t + ".txt") as f:
			want = f.read()
		said = part.get(t, out)
		check(t, said == want, "\n".join(difflib.unified_diff(
		    want.split("\n"), said.split("\n"), "expected", "said",
		    lineterm="", n=1)))
	if only:
		return bad != 0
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
