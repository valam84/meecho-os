#!/usr/bin/env python3
"""An installed system as versions, out of the proto of one root.

	amd64_systemproto.py version proto.root files update.tgz >proto.install

On an installed system the root holds what is the user's, and every version of
the system lies beside the others in a directory of its own:

	/home /root /var /tmp /usr/local ...	the user's, one for all versions
	/system/VERSION/			bin, dev, etc, sbin, service, usr/bin ...
	/system/now				a link to the version that runs
	/bin, /etc, /usr/bin ...		links into /system/now

so that putting a version in, or going back to the one before, is one name that
the start-up script writes (minix/drivers/storage/ramdisk/rc, by the version
the boot loader started).  In a version there are also

	release		its number and the machine it is for
	boot/		what goes to the /boot partition: kernel, boot.mba, start.cfg
	etc.dist/	/etc as it came: what differs from it is the user's
	skel/		the root around /system: the user's directories, empty,
			and the links

This writes the proto of the file system that meecho-install copies from, which
has the boot loader's files beside /system, and update.tgz, the version alone,
for meecho-update.  "files" is the directory with boot/ and loader/.
"""
import copy
import importlib.util
import os
import sys
import tarfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("rootproto",
    HERE + "/evbarm64_rootproto.py")
rootproto = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rootproto)
Node = rootproto.Node

# What is the user's; all the rest comes with a version.
KEPT = {"boot", "home", "mnt", "proc", "root", "tmp", "usr", "var"}
KEPT_USR = {"adm", "local", "log", "pkg", "preserve", "run", "spool", "tmp",
    "var"}


def directory(kids=()):
	node = Node()
	node.line = "d--755 0 0"
	node.kids = {}
	for name, kid in kids:
		node.add(name, kid)
	return node


def files(path):
	return directory((name, Node("---644 0 0 " + os.path.join(path, name)))
	    for name in sorted(os.listdir(path)))


def split(root, version, kept, now):
	"""Move what is not kept from root to version, and leave links."""
	skel = directory()
	for name in root.order:
		if name in kept:
			skel.add(name, root.kids[name])
		else:
			version.add(name, root.kids[name])
			skel.add(name, Node("s--755 0 0 %s/%s" % (now, name)))
	return skel


def archive(tar, node, path):
	mode, uid, gid, *rest = node.line.split()
	info = tarfile.TarInfo(path)
	info.uid, info.gid, info.mtime = int(uid), int(gid), int(time.time())
	info.mode = int(mode[3:], 8) | (mode[1] == "u") << 11 | \
	    (mode[2] == "g") << 10
	if node.kids is not None:
		info.type = tarfile.DIRTYPE
		tar.addfile(info)
		for name in node.order:
			archive(tar, node.kids[name], path + "/" + name)
	elif mode[0] == "s":
		info.type, info.linkname = tarfile.SYMTYPE, rest[0]
		tar.addfile(info)
	elif mode[0] in "bc":
		info.type = tarfile.CHRTYPE if mode[0] == "c" else tarfile.BLKTYPE
		info.devmajor, info.devminor = int(rest[0]), int(rest[1])
		tar.addfile(info)
	else:
		info.size = os.path.getsize(rest[0])
		with open(rest[0], "rb") as f:
			tar.addfile(info, f)


def main(number, proto, made, update):
	header, root = rootproto.parse_proto(proto)
	with open(made + "/release", "w") as f:
		f.write("%s\namd64\n" % number)
	version = directory([("release", Node("---644 0 0 " + made + "/release"))])
	root.kids["boot"].kids, root.kids["boot"].order = {}, []
	usr = directory()
	skel_usr = split(root.kids["usr"], usr, KEPT_USR, "../system/now/usr")
	skel = split(root, version, KEPT, "system/now")
	skel_usr.line = root.kids["usr"].line
	skel.kids["usr"] = skel_usr
	version.add("usr", usr)
	version.add("etc.dist", copy.deepcopy(version.kids["etc"]))
	version.add("boot", files(made + "/boot"))
	version.add("skel", skel)

	with tarfile.open(update, "w:gz", compresslevel=6,
	    format=tarfile.USTAR_FORMAT) as tar:
		archive(tar, version, number)
	image = directory([("system", directory([(number, version)])),
	    ("loader", files(made + "/loader"))])
	sys.stdout.write("%s\n0 0\n%s\n" % (header[0], image.line))
	rootproto.emit(image, sys.stdout, 1)
	sys.stdout.write("$\n")


if __name__ == "__main__":
	if len(sys.argv) != 5:
		sys.exit(__doc__)
	main(*sys.argv[1:])
