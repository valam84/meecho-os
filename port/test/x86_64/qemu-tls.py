#!/usr/bin/env python3
"""Secure connections of MEECHO/x86_64: https and ssh.

	qemu-tls.py [-n] [-d image]

https: a server here, whose certificate a CA of this run has signed.  ftp has
to fetch from it once the CA is trusted, and to refuse it before that, under
another name, and out of date: a client that refuses nothing would pass the
first check as well.  All of it with QEMU_CPU=max,-rdrand by default, which
is an older PC: /dev/random then lives on memory timing alone (cpu_rng.c).

ssh: sshd is put into the guest with a key of this run.  The guest's own ssh
enters it, and, where SSH_BIN names one, the ssh of this machine, both ways
carrying megabytes; a key that is not listed must not enter.

-n keeps the image of the previous run.  Needs openssl(1) here and what
qemu-suite.py needs.
"""
import argparse
import hashlib
import http.server
import importlib.util
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.setdefault("WORK_DIR", os.path.join(os.environ.get("OBJ",
    os.path.expanduser("~/obj-amd64")), "work-tls"))
os.environ.setdefault("QEMU_MEM", "1024")
os.environ.setdefault("QEMU_CPU", "max,-rdrand")
spec = importlib.util.spec_from_file_location("suite", HERE + "/qemu-suite.py")
suite = importlib.util.module_from_spec(spec)
spec.loader.exec_module(suite)

SSH_BIN = os.environ.get("SSH_BIN", "ssh")
OPENSSH = "crypto/external/bsd/openssh/"
DATA = b"".join(hashlib.sha256(b"%d" % i).digest() for i in range(1 << 17))
W = suite.WORK


def certificates():
	def x(*a):
		subprocess.run(["openssl", *a], check=True, cwd=W,
		    stderr=subprocess.DEVNULL)

	x("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3650",
	    "-keyout", "ca.key", "-out", "ca.pem", "-subj", "/CN=stand CA",
	    "-addext", "keyUsage=critical,keyCertSign")
	x("req", "-newkey", "rsa:2048", "-nodes", "-keyout", "good.key",
	    "-out", "good.csr", "-subj", "/CN=stand")
	with open(W + "ext", "w") as f:
		f.write("subjectAltName=DNS:good.test\n")
	x("x509", "-req", "-in", "good.csr", "-CA", "ca.pem", "-CAkey",
	    "ca.key", "-CAcreateserial", "-days", "30", "-extfile", "ext",
	    "-out", "good.pem")


def serve(cert):
	class Handler(http.server.BaseHTTPRequestHandler):
		def do_GET(self):
			self.send_response(200)
			self.send_header("Content-Length", str(len(DATA)))
			self.end_headers()
			self.wfile.write(DATA)

		def log_message(self, *a):
			pass

	class Server(http.server.ThreadingHTTPServer):
		daemon_threads = True

		def handle_error(self, *a):
			pass		# refused by the client: as it should be

	s = Server(("127.0.0.1", 0), Handler)
	c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
	c.load_cert_chain(W + cert + ".pem", W + cert + ".key")
	# In the thread of the connection, not in accept().
	s.socket = c.wrap_socket(s.socket, server_side=True,
	    do_handshake_on_connect=False)
	threading.Thread(target=s.serve_forever, daemon=True).start()
	return s.server_address[1]


def proto():
	p = suite.base_proto()

	def add(path, *files):
		nonlocal p
		depth = path.count("/") + 2
		p = suite.insert(p, path, "".join(suite.entry(depth,
		    os.path.basename(f), suite.stripped(suite.OBJ + OPENSSH + f))
		    for f in files))
	add("usr/bin", "bin/ssh-keygen/ssh-keygen")
	add("usr/libexec", "libexec/sshd-auth/sshd-auth",
	    "libexec/sshd-session/sshd-session")
	p = suite.insert(p, "root", suite.entry(2, "ca.pem", W + "ca.pem",
	    "---644"))
	return suite.insert(p, "usr", "\t\tsbin d--755 0 0\n" + suite.entry(3,
	    "sshd", suite.stripped(suite.OBJ + OPENSSH + "bin/sshd/sshd")) +
	    "\t\t$\n")


def main():
	a = argparse.ArgumentParser()
	a.add_argument("-n", action="store_true")
	a = a.parse_args()

	os.makedirs(W, exist_ok=True)
	if not a.n:
		certificates()		# the image holds the CA
		suite.make_image(proto)
	good = serve("good")
	with socket.socket() as s:
		s.bind(("127.0.0.1", 0))
		fwd = s.getsockname()[1]
	g = suite.Guest(["-netdev", "user,id=n0,hostfwd=tcp:127.0.0.1:%d-:22" %
	    fwd, "-device", "e1000,netdev=n0"])
	bad = 0

	def sh(line, limit=60):
		ok, out = g.command(line, limit)
		if not ok:
			raise RuntimeError("no answer to: %s\n%s" % (line, out))
		return out

	def check(what, ok, out=""):
		nonlocal bad
		bad += not ok
		print("%s %s" % ("ok   " if ok else "FAIL ", what), flush=True)
		if not ok:
			print(out, flush=True)

	def fetch(name, port):
		return sh("rm -f /tmp/f; ftp -V -o /tmp/f https://%s:%d/x; "
		    "echo rc=$?; ls -l /tmp/f" % (name, port), 90)

	def ssh(key, line, data=b""):
		return subprocess.run([SSH_BIN, "-F", "none", "-i", W + key,
		    "-p", str(fwd), "-o", "BatchMode=yes", "-o",
		    "IdentitiesOnly=yes", "-o", "StrictHostKeyChecking=no",
		    "-o", "UserKnownHostsFile=/dev/null", "-o",
		    "LogLevel=ERROR", "root@127.0.0.1", line], input=data,
		    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
		    timeout=90)

	try:
		end = time.time() + 40
		while "inet 10.0.2.15" not in sh("ifconfig -a"):
			if time.time() > end:
				raise RuntimeError("no address")
			time.sleep(1)
		out = sh("dd if=/dev/random bs=32 count=1 of=/tmp/r; ls -l /tmp/r")
		check("random numbers right after the boot",
		    re.search(r" 32 .*/tmp/r", out), out)
		sh("echo 10.0.2.2 good.test other.test >> /etc/hosts")

		out = fetch("good.test", good)
		check("https: an unknown CA is refused",
		    "rc=0" not in out and "verify" in out, out)
		sh("cat /root/ca.pem >> /etc/openssl/cert.pem")
		out = fetch("good.test", good)
		check("https: %d MB through a trusted one" % (len(DATA) >> 20),
		    "rc=0" in out and " %d " % len(DATA) in out, out)
		sh("mv /tmp/f /tmp/kept")
		out = fetch("other.test", good)
		check("https: another name is refused",
		    "rc=0" not in out and "verify" in out, out)
		sh("mv /tmp/kept /tmp/f")

		sh("cd /root; ssh-keygen -q -t ed25519 -N '' -f in")
		sh("ssh-keygen -q -t ed25519 -N '' -f out")
		sh("cat in.pub >> /etc/ssh/authorized_keys")
		sh("ssh-keygen -q -t ed25519 -N '' "
		    "-f /etc/ssh/ssh_host_ed25519_key")
		# It is in the background before it listens; the file says when.
		out = sh("/usr/sbin/sshd; echo rc=$?; for i in 1 2 3 4 5 6 7 8; "
		    "do [ -s /var/run/sshd.pid ] || sleep 1; done; "
		    "cat /var/run/sshd.pid")
		check("sshd starts", re.search(r"rc=0\n\d+\n", out), out)
		sh("s='ssh -o BatchMode=yes -o StrictHostKeyChecking=no'")
		out = sh("$s -i in 127.0.0.1 'echo in''side; ls /service' "
		    "</dev/null; echo rc=$?")
		check("ssh: from the guest into itself",
		    "\ninside" in out and "\nlwip" in out and "rc=0" in out, out)
		out = sh("$s -i out 127.0.0.1 'echo in''side' </dev/null; "
		    "echo rc=$?")
		check("ssh: a key that is not listed stays outside",
		    "\ninside" not in out and "denied" in out, out)
		if shutil.which(SSH_BIN):
			for k in "in", "out":
				t = sh("cat " + k)
				with open(W + k, "w") as f:
					f.write(re.search(r"-----BEGIN.*KEY-----\n",
					    t, re.S).group(0))
				os.chmod(W + k, 0o600)
			q = ssh("in", "cat /tmp/f")
			check("ssh: %d MB out, what https brought" %
			    (len(DATA) >> 20), q.stdout == DATA,
			    "%d bytes, %s" % (len(q.stdout), q.stderr))
			q = ssh("in", "cat > /tmp/g; cat /tmp/g", DATA)
			check("ssh: %d MB in and back" % (len(DATA) >> 20),
			    q.stdout == DATA,
			    "%d bytes, %s" % (len(q.stdout), q.stderr))
			q = ssh("out", "echo inside")
			check("ssh: from outside, the key that is not listed",
			    b"inside" not in q.stdout and
			    b"denied" in q.stderr, q.stderr)
		else:
			print("skip  ssh from this machine: no SSH_BIN")

		sh("date -u 203001010000")
		out = fetch("good.test", good)
		sh("date -u %s" % time.strftime("%Y%m%d%H%M.%S", time.gmtime()))
		back = fetch("good.test", good)
		check("https: a certificate out of date is refused",
		    "rc=0" not in out and "verify" in out and "rc=0" in back,
		    out + back)
	finally:
		g.p.kill()
	sys.exit(bad != 0)


if __name__ == "__main__":
	main()
