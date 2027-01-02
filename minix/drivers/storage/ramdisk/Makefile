# Makefile for ramdisk image
.include <bsd.own.mk>

USE_BITCODE:=no

install:

all:

# Add a few defines we are going to use during the image
# creation to determine what features and binaries to include
# in the final image
# ACPI            do we have/include the acpi binary
# RAMDISK_SMALL   is the script called with MKSMALL=yes
# DYNAMIC         does the ramdisk contain dynamic binaries?
RAMDISK_INC_ACPI=	0
RAMDISK_SMALL=		0
RAMDISK_DYNAMIC=	0

RAMDISK_DEFINES= \
	-DRAMDISK_INC_ACPI=${RAMDISK_INC_ACPI} \
	-DRAMDISK_SMALL=${RAMDISK_SMALL} \
	-DRAMDISK_DYNAMIC=${RAMDISK_DYNAMIC}

# The name of the proto file to use
PROTO=			proto

# Common to all architectures
ETC=			system.conf group
EXTRA=			rc
PROTO_FILES=		proto.common.etc
PROTO_FILES+=		proto.common.dynamic
PROGRAMS=		# defined
PROGRAMS+=		fsck_mfs
dir.fsck_mfs:=	minix/commands/fsck.mfs
PROGRAMS+=		grep
dir.grep:=	minix/usr.bin/grep
PROGRAMS+=		input
dir.input:=	minix/servers/input
PROGRAMS+=		loadramdisk
dir.loadramdisk:=	minix/commands/loadramdisk
PROGRAMS+=		mfs
dir.mfs:=	minix/fs/mfs
PROGRAMS+=		mount
dir.mount:=	minix/commands/mount
PROGRAMS+=		procfs
dir.procfs:=	minix/fs/procfs
PROGRAMS+=		minix-service
dir.minix-service:=	minix/commands/minix-service
PROGRAMS+=		sh
dir.sh:=	bin/sh
PROGRAMS+=		sysenv
dir.sysenv:=	minix/commands/sysenv
PROGRAMS+=		umount
dir.umount:=	minix/commands/umount

.if ${MKSMALL} != "yes"
RAMDISK_SMALL=		1
.endif

.if ${MACHINE_ARCH} == "i386"
ETC+=			rs.single
PROGRAMS+=		at_wini
dir.at_wini:=	minix/drivers/storage/at_wini
PROGRAMS+=		floppy
dir.floppy:=	minix/drivers/storage/floppy
PROGRAMS+=		pci
dir.pci:=	minix/drivers/bus/pci
PROGRAMS+=		pckbd
dir.pckbd:=	minix/drivers/hid/pckbd
PROGRAMS+=		cdprobe
dir.cdprobe:=	minix/commands/cdprobe
PROGRAMS+=		pwd_mkdb
dir.pwd_mkdb:=	usr.sbin/pwd_mkdb
PROGRAMS+=		isofs
dir.isofs:=	minix/fs/isofs

.if ${MKSMALL} != "yes"
PROGRAMS+=		ahci
dir.ahci:=	minix/drivers/storage/ahci
PROGRAMS+=		virtio_blk
dir.virtio_blk:= minix/drivers/storage/virtio_blk
PROGRAMS+=		ext2
dir.ext2:=	minix/fs/ext2
.endif

.if ${MKACPI} != "no"
RAMDISK_INC_ACPI= 1
PROGRAMS+=		acpi
dir.acpi:=	minix/drivers/power/acpi
.endif
.endif # ${MACHINE_ARCH} == "i386"

.if ${MACHINE_ARCH} == "earm"
PROGRAMS+=		mmc
dir.mmc:=	minix/drivers/storage/mmc
.endif # ${MACHINE_ARCH} == "earm"

.if ${MACHINE_ARCH} == "aarch64" || ${MACHINE_ARCH} == "x86_64"
# On these two this image is not a stepping stone to a disk: it is the root
# filesystem the system runs on, mounted by VFS from the memory driver
# (bootramdisk=1).  So it has to be able to offer a login, which the other
# architectures get from the real root they switch to.
ETC+=			gettytab
ETC+=			man.conf
ETC+=			motd
# The search path of every login shell; see the comment in etc/profile.
ETC+=			profile
# What the DHCP client asks for.  It is a CONFIGFILES item of its own
# Makefile, which is to say a file the NetBSD sets install and this build
# does not; without it dhcpcd asks for an address and nothing else, and a
# server that gives only what was asked - most of them - gives no name
# servers.  See the comment in etc/dhcpcd.conf.
ETC+=			dhcpcd.conf
# Настройки sshd. Как и dhcpcd.conf, это CONFIGFILES чужого Makefile,
# то есть файл, который ставит NetBSD'шный install и не ставит эта
# сборка; к тому же наш отличается от импортного - см. etc/sshd_config.
ETC+=			sshd_config
# What certctl(8) reads to build /etc/openssl/certs: which CA bundle to
# trust.  Its source is the tool's own directory, not etc/; ETCSRC below
# says so.  Without the file "certctl rehash" refuses, and without the
# store every TLS client verifies against nothing.
ETC+=			openssl/certs.conf
# Port names for getaddrinfo(3): without /etc/services "https" is not a
# service and ftp(1) cannot even look the host up.
ETC+=			services
ETC+=			protocols
ETCSRC.openssl/certs.conf=	${NETBSDSRCDIR}/usr.sbin/certctl/certs.conf
EXTRA+=			ttys
PROGRAMS+=		getty
dir.getty:=	libexec/getty
PROGRAMS+=		login
dir.login:=	usr.bin/login
# The shell that login leads to has nothing to look at without these two.
PROGRAMS+=		cat
dir.cat:=	bin/cat
PROGRAMS+=		ls
dir.ls:=	bin/ls
# And no way to stop the machine without these. Not a convenience: the
# kernel's shutdown path - stopping the secondary cores among it - is only
# reachable through them, so without them it is code that cannot be run.
PROGRAMS+=		reboot
dir.reboot:=	sbin/reboot
PROGRAMS+=		shutdown
dir.shutdown:=	sbin/shutdown
.if ${MACHINE_ARCH} == "aarch64"
# The disk drivers, for a root that is not this image.  Two machines and two
# parts: on QEMU's virt the disk is a virtio device, a "virtio,mmio" node of
# the device tree; on the CB2 it is the eMMC behind an SD host controller.
# Each driver looks for its own node and fails when there is none, so rc can
# simply try both and let the tree decide.
PROGRAMS+=		virtio_blk
dir.virtio_blk:= minix/drivers/storage/virtio_blk
PROGRAMS+=		sdmmc
dir.sdmmc:=	minix/drivers/storage/mmc
.endif # ${MACHINE_ARCH} == "aarch64"
# The real-time clock: the driver that finds it in the device tree, the
# command that copies it into the system time, and date for the machine
# that has no clock, so that the time never stays at the epoch.
PROGRAMS+=		readclock.drv
dir.readclock.drv:= minix/drivers/clock/readclock
.if ${MACHINE_ARCH} == "x86_64"
# The letters of Windows programs' windows (winrun).
.for font in inter/dist/Inter-Regular inter/dist/Inter-Bold \
	jetbrains-mono/dist/JetBrainsMono-Regular \
	jetbrains-mono/dist/JetBrainsMono-Bold
ETC+=			fonts/${font:T}.ttf
ETCSRC.fonts/${font:T}.ttf=	${NETBSDSRCDIR}/external/ofl/${font}.ttf
.endfor
# The keyboard and mouse of a PC: PS/2, or USB ones the firmware makes look so.
PROGRAMS+=		pckbd
dir.pckbd:=	minix/drivers/hid/pckbd
# The disks: SATA behind an AHCI controller, NVMe, or virtio in a virtual
# machine, all found through the PCI server.
PROGRAMS+=		pci
dir.pci:=	minix/drivers/bus/pci
PROGRAMS+=		ahci
dir.ahci:=	minix/drivers/storage/ahci
PROGRAMS+=		nvme
dir.nvme:=	minix/drivers/storage/nvme
PROGRAMS+=		virtio_blk
dir.virtio_blk:= minix/drivers/storage/virtio_blk
# diskstart picks the drivers this machine needs; parttab knows partition
# tables, and finds the root of an installed system by its number.
ETC+=			diskstart
ETCSRC.diskstart=	${NETBSDSRCDIR}/minix/drivers/storage/diskstart.sh
PROGRAMS+=		parttab
dir.parttab:=	minix/usr.sbin/parttab
PROGRAMS+=		treecmp
dir.treecmp:=	minix/usr.sbin/treecmp
# The installation; what it installs comes beside the boot images.
ETC+=			meecho-install
ETCSRC.meecho-install= ${NETBSDSRCDIR}/minix/commands/meecho-install/meecho-install.sh
ETC+=			meecho-update
ETCSRC.meecho-update= ${NETBSDSRCDIR}/minix/commands/meecho-update/meecho-update.sh
# USB keyboards and mice, for a machine with no PS/2 or whose firmware does
# not make them look so: the controller, hubs and the two kinds of device.
.for usbdrv in xhci ohci usb_hub usb_kbd usb_mouse
PROGRAMS+=		${usbdrv}
dir.${usbdrv}:=	minix/drivers/usb/${usbdrv}
ETC+=			system.conf.d/${usbdrv}
ETCSRC.system.conf.d/${usbdrv}= \
	${NETBSDSRCDIR}/minix/drivers/usb/${usbdrv}/${usbdrv}.conf
.endfor
# Randomness: DHCP's transaction numbers, TCP's first ones, keys.
PROGRAMS+=		random
PROGRAMS+=		hexdump
dir.hexdump:=	usr.bin/hexdump
dir.random:=	minix/drivers/system/random
ETC+=			system.conf.d/random
ETCSRC.system.conf.d/random= \
	${NETBSDSRCDIR}/minix/drivers/system/random/random.conf
# The wired network: the cards QEMU has and Realtek's PCI Express ones, and
# netstart, which picks the drivers this machine needs and asks DHCP for an
# address.  dhcpcd hands what it learns to a shell script and its hooks,
# which write /etc/resolv.conf with sed.
.for netdrv in e1000 rtl8139 rtl8169 virtio_net
PROGRAMS+=		${netdrv}
dir.${netdrv}:=	minix/drivers/net/${netdrv}
ETC+=			system.conf.d/${netdrv}
ETCSRC.system.conf.d/${netdrv}= \
	${NETBSDSRCDIR}/minix/drivers/net/${netdrv}/${netdrv}.conf
.endfor
ETC+=			netstart
ETCSRC.netstart=	${NETBSDSRCDIR}/minix/drivers/net/netstart.sh
PROGRAMS+=		dhcpcd
dir.dhcpcd:=	external/bsd/dhcpcd/sbin/dhcpcd
ETC+=			dhcpcd-run-hooks
ETCSRC.dhcpcd-run-hooks= ${PROGROOT}/external/bsd/dhcpcd/sbin/dhcpcd/dhcpcd-run-hooks
ETC+=			dhcpcd-hooks/20-resolv.conf
ETCSRC.dhcpcd-hooks/20-resolv.conf= \
	${NETBSDSRCDIR}/external/bsd/dhcpcd/dist/dhcpcd-hooks/20-resolv.conf
PROGRAMS+=		route
dir.route:=	sbin/route
PROGRAMS+=		sed
dir.sed:=	usr.bin/sed
# The graphics of AMD's Trinity and Richland, and gputest, which runs it.
# Nothing starts it by itself.
PROGRAMS+=		acpi
dir.acpi:=	minix/drivers/power/acpi
PROGRAMS+=		radeon
dir.radeon:=	minix/drivers/video/radeon
ETC+=			system.conf.d/radeon
ETCSRC.system.conf.d/radeon= \
	${NETBSDSRCDIR}/minix/drivers/video/radeon/radeon.conf
ETC+=			gputest
ETCSRC.gputest=	${NETBSDSRCDIR}/minix/drivers/video/radeon/gputest.sh
# The RTL8723BE Wi-Fi card and wifitest, which lists the networks it hears.
# Only when asked for: RAMDISK_WIFI names a directory outside the tree with
# the card's firmware, rtl8723befw_36.bin, and the licence that must go
# wherever it goes, LICENCE.rtlwifi-firmware.txt.  Nothing starts it by
# itself.
.if !empty(RAMDISK_WIFI)
RAMDISK_DEFINES+=	-DRAMDISK_WIFI=1
PROGRAMS+=		rtl8723be
dir.rtl8723be:=	minix/drivers/net/rtl8723be
ETC+=			system.conf.d/rtl8723be
ETCSRC.system.conf.d/rtl8723be= \
	${NETBSDSRCDIR}/minix/drivers/net/rtl8723be/rtl8723be.conf
ETC+=			wifitest
ETCSRC.wifitest=	${NETBSDSRCDIR}/minix/drivers/net/rtl8723be/wifitest.sh
.for f in rtl8723befw_36.bin LICENCE.rtlwifi-firmware.txt
ETC+=			firmware/${f}
ETCSRC.firmware/${f}=	${RAMDISK_WIFI}/${f}
.endfor
.endif
# A Windows program to try winrun with, port/test/x86_64/windows/window.c.
# Nothing in the tree builds one, it takes a mingw compiler: RAMDISK_WINEXE
# names the finished window.exe, and only then is it in the image.
.if !empty(RAMDISK_WINEXE)
RAMDISK_DEFINES+=	-DRAMDISK_WINEXE=1
ETC+=			window.exe
ETCSRC.window.exe=	${RAMDISK_WINEXE}
.endif
# A finished program to open a file with: RAMDISK_AKELPAD names AkelPad.exe
# (BSD licence, akelpad.sourceforge.net), which is never in the tree.
.if !empty(RAMDISK_AKELPAD)
RAMDISK_DEFINES+=	-DRAMDISK_AKELPAD=1
ETC+=			akelpad.exe
ETCSRC.akelpad.exe=	${RAMDISK_AKELPAD}
.endif
# And the driver that has the screen in place of fb, when screen(sh) says so.
PROGRAMS+=		radeon_fb
dir.radeon_fb:=	minix/drivers/video/radeon_fb
ETC+=			system.conf.d/radeon_fb
ETCSRC.system.conf.d/radeon_fb= \
	${NETBSDSRCDIR}/minix/drivers/video/radeon_fb/radeon_fb.conf
ETC+=			screen
ETCSRC.screen=	${NETBSDSRCDIR}/minix/drivers/video/radeon_fb/screen.sh
.endif # ${MACHINE_ARCH} == "x86_64"
# The screen, when there is one the fb driver can draw on.  On a ramdisk root
# this is the only console a machine without a serial line has - the Mi Pad
# 4's boot loader leaves its panel lit and the tree says where - and the
# console there is a better one than the kernel's (scrolling, colour, an
# on-screen keyboard with osk=1).  QEMU's virt has no display: the driver
# says so and leaves.
PROGRAMS+=		fb
dir.fb:=	minix/drivers/video/fb
.if ${MACHINE_ARCH} == "aarch64"
# And the rest of what a machine with no keyboard and no serial line needs
# to be used at all - the Mi Pad 4's: its buttons, backlight and battery
# (qcom_pmic, over the SPMI PMIC arbiter) and its touch screen as the
# on-screen keyboard's keys (qcom_touch).  Each finds its hardware in the
# device tree or says there is none and leaves.
PROGRAMS+=		qcom_pmic
dir.qcom_pmic:=	minix/drivers/power/qcom_pmic
PROGRAMS+=		qcom_touch
dir.qcom_touch:= minix/drivers/hid/qcom_touch
# The regulators the tree keeps on, asked of the RPM (qcom_rpm): without it
# the touch screen has no supply.
PROGRAMS+=		qcom_rpm
dir.qcom_rpm:=	minix/drivers/power/qcom_rpm
# The Mi Pad 4's USB-C port in device mode, its network to the hub
# (port/clover/hw-net.md); rc starts it when netdrv= names it.
PROGRAMS+=		dwc3_ecm
dir.dwc3_ecm:=	minix/drivers/net/dwc3_ecm
.endif # ${MACHINE_ARCH} == "aarch64"
# And the network on a ramdisk root, for the driver netdrv= names: the
# stack, ifconfig to give its interface the address in netaddr=, ping to
# see the other end answer.  The stack's lines of system.conf are a file
# of its own in system.conf.d, which minix-service reads beside
# system.conf; its source is the stack's directory, not etc/.
PROGRAMS+=		lwip
dir.lwip:=	minix/net/lwip
PROGRAMS+=		ifconfig
dir.ifconfig:=	sbin/ifconfig
PROGRAMS+=		ping
dir.ping:=	sbin/ping
# rc waits for the stack to name the driver's interface.
PROGRAMS+=		sleep
dir.sleep:=	bin/sleep
ETC+=			system.conf.d/lwip
ETCSRC.system.conf.d/lwip=	${NETBSDSRCDIR}/minix/net/lwip/lwip.conf
.if ${MACHINE_ARCH} == "aarch64"
# QEMU's network device beside it, the way virtio_blk stands beside sdmmc:
# the same rc lines are then tried on the emulator (netdrv=virtio_net).
PROGRAMS+=		virtio_net
dir.virtio_net:= minix/drivers/net/virtio_net
ETC+=			system.conf.d/virtio_net
ETCSRC.system.conf.d/virtio_net= \
	${NETBSDSRCDIR}/minix/drivers/net/virtio_net/virtio_net.conf
.endif # ${MACHINE_ARCH} == "aarch64"
# The binary of mib, the one boot-image service that restarts without
# state: rc hands RS its path, and on a ramdisk root this is the only copy
# there is.  See the comment in rc.
PROGRAMS+=		mib
dir.mib:=	minix/servers/mib
PROGRAMS+=		readclock
dir.readclock:=	minix/commands/readclock
PROGRAMS+=		date
dir.date:=	bin/date
# The way to ask a disk for a flush or a discard from the shell, which is
# how the two are exercised on a machine that has nothing else asking yet.
PROGRAMS+=		diskctl
dir.diskctl:=	minix/usr.sbin/diskctl
# Enough of a tool set to make and unmake a directory tree, which is what
# a file system is for and what its directory code needs to be tried with.
PROGRAMS+=		mkdir
dir.mkdir:=	bin/mkdir
PROGRAMS+=		rm
dir.rm:=	bin/rm
PROGRAMS+=		rmdir
dir.rmdir:=	bin/rmdir
PROGRAMS+=		ln
dir.ln:=	bin/ln
PROGRAMS+=		mv
dir.mv:=	bin/mv
PROGRAMS+=		cp
dir.cp:=	bin/cp
PROGRAMS+=		sync
dir.sync:=	bin/sync
# Making a filesystem on a disk the machine has only just learned to talk to.
# Without mkfs.mfs in the image there is nothing on the board that can put a
# filesystem on the eMMC at all: this image is the whole of the system until
# there is a root to switch to, and it is the thing that has to create that
# root.  dd is here for the step before it - reading and writing raw sectors
# is how a new block driver is tried before a filesystem is trusted to it -
# and df for looking at the result.
# The program is mkfs.mfsv3; mkfs.mfs is the name it is reached by, and on
# an installed system a symlink.  The image does the same, in proto.
PROGRAMS+=		mkfs.mfsv3
dir.mkfs.mfsv3:= minix/usr.sbin/mkfs.mfs/v3
PROGRAMS+=		dd
dir.dd:=	bin/dd
PROGRAMS+=		df
dir.df:=	bin/df
# The knobs services hang in the sysctl tree - minix.pmic.nextboot among
# them, which sends the Mi Pad 4 to fastboot on its next reset: on a ramdisk
# root nothing else can turn them.
PROGRAMS+=		sysctl
dir.sysctl:=	sbin/sysctl
.if ${MACHINE_ARCH} == "x86_64"
# What exec starts for a Windows program (minix/usr.bin/winrun).
PROGRAMS+=		winrun
dir.winrun:=	minix/usr.bin/winrun
# Unix sockets, over which programs talk to the display server.
PROGRAMS+=		uds
dir.uds:=	minix/net/uds
ETC+=			system.conf.d/uds
ETCSRC.system.conf.d/uds=	${NETBSDSRCDIR}/minix/net/uds/uds.conf
# The two clients that need OpenSSL, a clock to believe certificates by, and
# the certificates: one file, made here, because sorting them out on every
# boot of a ramdisk (certctl) would cost seconds each time.
.if exists(${.OBJDIR:S,/minix/drivers/storage/ramdisk,,}/crypto/external/bsd/openssh/bin/ssh/ssh)
RAMDISK_DEFINES+=	-DRAMDISK_SSL=1
PROGRAMS+=		ssh
dir.ssh:=	crypto/external/bsd/openssh/bin/ssh
PROGRAMS+=		ftp
dir.ftp:=	usr.bin/ftp
PROGRAMS+=		sntp
dir.sntp:=	minix/usr.sbin/sntp
CERTDATA=		${NETBSDSRCDIR}/external/mpl/mozilla-certdata/share
EXTRA_SSL=		cert.pem
CLEANFILES+=		cert.pem
cert.pem: ${CERTDATA}/server.trust
	while read c; do cat "${CERTDATA}/certs/$$c.pem" || exit 1; done \
	    < ${CERTDATA}/server.trust > ${.TARGET}.tmp
	mv ${.TARGET}.tmp ${.TARGET}
.endif
# The display server and a window to try it with (minix/rust), where the
# "rust" stage of port/build-amd64.sh has made them.
.if exists(${.OBJDIR:S,/minix/drivers/storage/ramdisk,,}/minix/rust/displayd/displayd)
RAMDISK_DEFINES+=	-DRAMDISK_RUST=1
PROGRAMS+=		displayd
dir.displayd:=	minix/rust/displayd
PROGRAMS+=		windemo
dir.windemo:=	minix/rust/windemo
PROGRAMS+=		uidemo
dir.uidemo:=	minix/rust/uidemo
PROGRAMS+=		shell
dir.shell:=	minix/rust/shell
PROGRAMS+=		term
dir.term:=	minix/rust/term
PROGRAMS+=		edit
dir.edit:=	minix/rust/edit
PROGRAMS+=		pty
dir.pty:=	minix/drivers/tty/pty
PROGRAMS+=		ptyfs
dir.ptyfs:=	minix/fs/ptyfs
ETC+=			desktop
ETCSRC.desktop=	${NETBSDSRCDIR}/minix/rust/desktop.sh
ETC+=			desktest
ETCSRC.desktest=	${NETBSDSRCDIR}/minix/rust/desktest.sh
.endif
.if exists(${.OBJDIR:S,/minix/drivers/storage/ramdisk,,}/minix/rust/rdp/rdp)
RAMDISK_DEFINES+=	-DRAMDISK_RDP=1
PROGRAMS+=		rdp
dir.rdp:=	minix/rust/rdp
.endif
# The file manager, which is made of crates and may be missing.
.if exists(${.OBJDIR:S,/minix/drivers/storage/ramdisk,,}/minix/rust/files/files)
RAMDISK_DEFINES+=	-DRAMDISK_FILES=1
PROGRAMS+=		files
dir.files:=	minix/rust/files
.endif
.endif
# A filesystem that is only ever read can be sized to its contents exactly,
# and that is what mkfs.mfs does by default.  This one is written to - utmpx,
# wtmpx, lastlogx, /tmp - so it needs free inodes and free blocks, or the
# first login says "Out of i-nodes" three times.
MKFSMFS_FLAGS=		-x 25
.endif # ${MACHINE_ARCH} == "aarch64" || ${MACHINE_ARCH} == "x86_64"

.if ${LDSTATIC} == "-dynamic"
RAMDISK_DYNAMIC=	 1
PROGRAMS+=		ld.elf_so
PROG_LIBS+=		libc
PROG_MINIXLIBS+=	libterminfo
.endif

CPPFLAGS+= -I${NETBSDSRCDIR}/servers

# LSC We have to take care of not erasing the source file, so never add EXTRA
# to CLEANFILES
CLEANFILES += ${PROGRAMS} ${SCRIPTS} ${ETC} image image.c
CLEANFILES += proto.gen proto.dev proto.dev.mtree
CLEANFILES += ${PROG_LIBEXEC}
CLEANFILES += ${.OBJDIR}/etc/*

#############################################################
# LSC Below this point the rules should not be modified
#############################################################

# Tool to bootstrap the password db
TOOL_PWD_MKDB?= ${NETBSDSRCDIR}/usr.sbin/pwd_mkdb/pwd_mkdb

# Remove "drivers/storage/ramdisk" component from path
PROGROOT:= ${.OBJDIR:S,/minix/drivers/storage/ramdisk,,}

# Generate dependencies rules for config files
.for etc in ${ETC}
etc/${etc}: ${ETCSRC.${etc}:U${NETBSDSRCDIR}/etc/${etc}}
	mkdir -p ${.OBJDIR}/etc/${etc:H}
	${INSTALL} $> $@
.endfor

# LSC Force the regeneration of the proto file as it seems sometimes 
# they are not copied over as needed.
# LSC ramdisk rc file != /etc/rc
# BJG if ${.CURDIR} == ${.OBJDIR}, we are building in-tree and install
# shouldn't try to install the originals over the originals. Otherwise
# we are building out-of-tree and the contents should be copied
# unconditionally in case the contents have changed after the first copy.
.if ${.CURDIR} != ${.OBJDIR}
.for file in ${EXTRA} ${PROTO} ${PROTO_FILES}
CLEANFILES += ${.OBJDIR}/${file}
${file}: ${NETBSDSRCDIR}/minix/drivers/storage/ramdisk/${file} .PHONY
	${INSTALL} $> $@
.endfor
.endif

# Generate dependencies rules for dynamic libraries, if needed
.for lib in ${PROG_LIBS}
PROGRAMS+= ${lib}.so.0
CLEANFILES += ${lib}.so.0
${lib}.so.0:${PROGROOT}/lib/${lib}/${lib}.so.0
	${INSTALL} $> $@

# BJG - Don't invoke parallel Makes
#${PROGROOT}/lib/${lib}/${lib}.so.0:
#	${MAKE} -C ${NETBSDSRCDIR}/lib/${lib} all
.endfor

.for lib in ${PROG_MINIXLIBS}
PROGRAMS+= ${lib}.so.0
CLEANFILES += ${lib}.so.0
${lib}.so.0:${PROGROOT}/minix/lib/${lib}/${lib}.so.0
	${INSTALL} $> $@

# BJG - Don't invoke parallel Makes
#${PROGROOT}/minix/lib/${lib}/${lib}.so.0:
#	${MAKE} -C ${NETBSDSRCDIR}/minix/lib/${lib} all
.endfor

# Generate dependencies rules for binaries
.for prog in ${PROGRAMS}
${prog}: ${PROGROOT}/${dir.${prog}}/${prog}
	${INSTALL} $> $@

# BJG - don't invoke parallel Makes
#${PROGROOT}/${dir.${prog}}/${prog}:
#	${MAKE} -C ${NETBSDSRCDIR}/${dir.${prog}} all
.endfor # prog

realall image:	proto.gen ${ETC:C/^/etc\//} ${EXTRA} ${EXTRA_SSL} \
		etc/master.passwd etc/pwd.db etc/spwd.db etc/passwd etc/group
	${_MKMSG_CREATE} "Generating ramdisk image"
	${TOOL_MKFSMFS} ${MKFSMFS_FLAGS} image proto.gen || { rm -f image; false; }

etc/pwd.db etc/spwd.db etc/passwd: etc/master.passwd

etc/master.passwd: ${NETBSDSRCDIR}/etc/master.passwd
	mkdir -p ${.OBJDIR}/etc
	${INSTALL} $> $@
	${TOOL_PWD_MKDB} -V 0 -p -d . etc/master.passwd

proto.dev.mtree: ${NETBSDSRCDIR}/minix/commands/MAKEDEV/MAKEDEV.sh
	@echo ". type=dir uname=root gname=wheel mode=0755" \
		>${.TARGET}.tmp && \
	echo "./dev type=dir uname=root gname=wheel mode=0755" \
		>>${.TARGET}.tmp && \
	${NETBSDSRCDIR}/minix/commands/MAKEDEV/MAKEDEV.sh -m -r \
		>> ${.TARGET}.tmp && mv ${.TARGET}.tmp ${.TARGET}

# We have to remove the two first entries of the generated proto file, as
# well as the two last ones (closing $).
# Do not forget to double $ so that make doesn't try to expand it.
proto.dev: proto.dev.mtree etc/pwd.db etc/spwd.db etc/passwd etc/group
	${TOOL_MTREE} -f ${.TARGET}.mtree -N ${.OBJDIR}/etc -C -K device | \
		${TOOL_TOPROTO} | ${TOOL_SED} -e '1,4d' | \
		${TOOL_SED} -e '$$d' |${TOOL_SED} -e '$$d' > ${.TARGET}.tmp
	grep console ${.TARGET}.tmp	# sanity check; is there a console entry?
	mv ${.TARGET}.tmp ${.TARGET}

proto.gen: ${PROTO} ${PROTO_FILES} proto.dev ${PROGRAMS}
	${STRIP} ${PROGRAMS}
	# We are using the c preprocessor to generate proto.gen
	# used in the mkfs tool.
	${TOOL_CAT} ${PROTO} | ${CC} \
	    	${RAMDISK_DEFINES} \
		-E - | grep -v "^$$" | grep -v "#" >${.TARGET}

.include <minix.service.mk>
