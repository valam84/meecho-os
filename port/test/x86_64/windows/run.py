#!/usr/bin/env python3
"""Check winrun: build the Windows programs here and run them in QEMU.

	run.py [--wine] [--only gui] [file.exe ...]

hello.exe must end with status 7, crt.exe must print expected/crt.txt and
gui.exe, which draws and has windows but shows none, expected/gui.txt.
widgets.exe checks resource dialogs, menus, controls and icon pixels
against expected/widgets.txt. loader.exe checks the DLL and control APIs.
Only the guest also runs it with a deliberately misaligned stack.
files.exe, process.exe and threads.exe count their own failures; a setuid
.exe must not get its owner's rights; and badpe damages a program in every
word of its headers, and winrun may refuse the result or start it but not
crash.  Any file.exe named here is damaged too.

--wine runs these programs under Wine instead, on this machine, and prints
what they said: that is where expected/*.txt come from.  Wine wants an X
server for gui.exe and widgets.exe: xvfb-run run.py --wine.  --only NAME runs one of them
and damages nothing.

Needs x86_64-w64-mingw32-gcc, x86_64-w64-mingw32-windres and what
../qemu-suite.py needs.
"""
import difflib
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__)) + "/"
WORK = os.path.join(os.environ.get("OBJ", os.path.expanduser("~/obj-amd64")),
    "work-windows/")
# MinGW's POSIX model can pull libwinpthread-1.dll into the TLS test.
# The guest provides Win32 threads itself.
CC = shutil.which("x86_64-w64-mingw32-gcc-win32") or "x86_64-w64-mingw32-gcc"
TESTS = ["hello", "crt", "files", "process", "threads", "gui", "widgets", "loader", "settings", "controls", "large"]

SCRIPT = """cd /usr/tests/minix-posix; mkdir w; cp *.exe w; cd w
for p in %s; do
	echo "== $p"; ./$p.exe < /dev/console > $p.out 2>/dev/null
	echo "rc=$?"; cat $p.out
	echo "== end"
done
if [ -f settings.exe ]; then
	echo "== concurrent"
	./settings.exe a & first=$!
	./settings.exe b & second=$!
	wait $first; echo "a=$?"
	wait $second; echo "b=$?"
	./settings.exe -; echo "verify=$?"
	echo "== end"
fi
if [ -f loader.exe ]; then
	echo "== probe"; ./loader.exe probe; echo "rc=$?"; echo "== end"
	echo "== shift"; ./loader.exe shift; echo "rc=$?"; echo "== end"
	for p in lazy absent; do
		echo "== $p"; ./$p.exe >/dev/null 2>err; echo "rc=$?"; cat err
		echo "== end"
	done
fi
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
		res = []
		if os.path.isfile(HERE + t + ".rc"):
			res = [WORK + t + ".o"]
			if t == "settings":
				# windres needs a .cur file to create RT_GROUP_CURSOR.
				# Monochrome 32x32, white top left pixel, black elsewhere.
				Path(WORK + "settings.cur").write_bytes(
				    struct.pack("<3H4B2H2I", 0, 2, 1, 32, 32, 2, 0, 3, 5, 304, 22) +
				    struct.pack("<3I2H8I", 40, 32, 64, 1, 1, 0, 256,
				    0, 0, 2, 0, 0, 0xffffff) +
				    bytes(124) + bytes([128]) + bytes(131))
			subprocess.check_call(["x86_64-w64-mingw32-windres",
			    "-I", WORK, HERE + t + ".rc", "-O", "coff", "-o", res[0]])
		if t == "large":
			res.extend(["-lbcrypt", "-lgdiplus", "-lcomctl32", "-lshlwapi"])
		if t == "controls":
			res.extend(["-lcomctl32", "-lole32", "-lshell32"])
		if t == "settings":
			res.extend(["-lole32", "-lversion", "-ladvapi32", "-lcomctl32", "-lshell32", "-lshlwapi", "-lcomdlg32"])
		if t == "loader":
			res.extend(["-lcomctl32", "-lole32"])
		subprocess.check_call([CC, "-O2", "-Wall",
		    "-o", WORK + t + ".exe", HERE + t + ".c", *res, "-lgdi32"])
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
			r = subprocess.run([shutil.which("wine") or "wine", WORK + t + ".exe"], cwd=d,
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
	files = [WORK + t + ".exe" for t in TESTS] + hurt[1:] + [WORK + "w.sh"]
	if "loader" in TESTS:
		# Same PE, same imported CoInitialize. Redirect just its DLL
		# to a known empty one, then to an unknown application DLL.
		data = Path(WORK + "loader.exe").read_bytes()
		for name, dll in [("lazy", b"imm32.dll"), ("absent", b"none0.dll")]:
			path = WORK + name + ".exe"
			Path(path).write_bytes(re.sub(rb"ole32[.]dll\x00", dll + b"\0",
			    data, flags=re.I))
			files.append(path)
	for f in files:
		cmd += ["-f", f]
	guest = subprocess.run(cmd + ["-c", "sh w.sh", HERE + "badpe.c"],
	    stdout=subprocess.PIPE)
	out = guest.stdout.decode(errors="replace").replace("\r", "")
	with open(WORK + "log", "w") as f:
		f.write(out)
	part = dict(re.findall(r"^== ([^\n]+)\n(.*?)^== end$", out,
	    re.M | re.S))

	bad = 0

	def check(name, ok, said):
		nonlocal bad
		bad += not ok
		print("%-20s %s" % (name, "ok" if ok else "FAILED\n" + said))

	if guest.returncode:
		check("QEMU", False, "guest command failed or timed out\n" + out[-600:])
	if "large" in TESTS:
		check("large", bool(re.fullmatch(r"rc=0\n[1-9]\d* checks, 0 failed\n",
		    part.get("large", ""))), part.get("large", out))
		if only:
			return bad != 0
	if "controls" in TESTS:
		check("controls", bool(re.fullmatch(r"rc=0\n[1-9]\d* checks, 0 failed\n",
		    part.get("controls", ""))), part.get("controls", out))
		if only:
			return bad != 0
	if "settings" in TESTS:
		check("concurrent", part.get("concurrent") == "a=0\nb=0\nverify=0\n",
		    part.get("concurrent", out))
		check("settings", bool(re.fullmatch(r"rc=0\n[1-9]\d* checks, 0 failed\n",
		    part.get("settings", ""))), part.get("settings", out))
		if only:
			return bad != 0
	if "loader" in TESTS:
		check("probe", part.get("probe") == "rc=0\n", part.get("probe", out))
		for name, code, diagnostic in [("lazy", 127, "CoInitialize (imm32.dll)"),
		    ("absent", 126, "needs none0.dll")]:
			said = part.get(name, "")
			check(name, said.startswith("rc=%d\n" % code) and diagnostic in said, said)
		check("shift", part.get("shift") == "rc=7\n", part.get("shift", out))
	if only and TESTS[0] not in ("crt", "gui", "widgets", "loader"):
		t = TESTS[0]
		said = part.get(t, "")
		print(said or out)
		if t in ("files", "process", "threads"):
			check(t, " checks, 0 failed\n" in said, said)
		elif t == "hello":
			check(t, said == "rc=7\nHello from Windows\n", said)
		return bad != 0 or t not in part
	if not only:
		check("hello", part.get("hello") == "rc=7\nHello from Windows\n",
		    part.get("hello", out))
	for t in only and TESTS or ("crt", "gui", "widgets", "loader"):
		with open(HERE + "expected/" + t + ".txt") as f:
			want = f.read()
		said = part.get(t, out)
		check(t, said == want, "\n".join(difflib.unified_diff(
		    want.split("\n"), said.split("\n"), "expected", "said",
		    lineterm="", n=1)))
	if only:
		return bad != 0
	for t in ("files", "process", "threads"):
		said = part.get(t, "")
		check(t, " checks, 0 failed\n" in said, said or out[-600:])
	check("setuid", part.get("setuid") == "opened\nrefused\n",
	    part.get("setuid", out))
	for p in map(os.path.basename, hurt):
		said = part.get("bad " + p, "")
		summary = re.search(r"^([1-9]\d*) files: (\d+) refused, (\d+) started, 0 failed\n\Z",
		    said, re.M)
		check("damaged " + p, summary and int(summary[1]) ==
		    int(summary[2]) + int(summary[3]), said or out[-600:])
		if summary:
			print("    " + summary[0].strip())
	print("log: " + WORK + "log")
	return bad != 0


sys.exit(main())
