.include <bsd.own.mk>

.if ${MACHINE_ARCH} == "earm"
SUBDIR+=	eepromread
.endif # ${MACHINE_ARCH} == "earm"

SUBDIR+=	diff
SUBDIR+=	grep
SUBDIR+=	mined
SUBDIR+=	ministat
SUBDIR+=	mtop
SUBDIR+=	toproto
SUBDIR+=	trace

# The compositor (stage 11.4), on the Wayland stack in external/mit, and
# its x-ray view of the system and its cards for restarted services (11.7),
# and its on-screen keyboard (11.9).
.if ${MACHINE_ARCH} == "aarch64"
SUBDIR+=	meechowm meechowm-xray meechowm-notify meechowm-osk
.endif

# Windows console programs, started by the exec of VFS.
.if ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	winrun
.endif

.include <bsd.subdir.mk>
