.include <bsd.own.mk>

SUBDIR+=	btrace
SUBDIR+=	diskctl
SUBDIR+=	fbdctl
SUBDIR+=	fwimport
SUBDIR+=	mkfs.mfs
SUBDIR+=	mkproto
SUBDIR+=	parttab
SUBDIR+=	sntp
SUBDIR+=	treecmp
SUBDIR+=	usbrole

# Only the AArch64 kernel is handed its boot images as one archive, and the
# format header is only installed there.  fbmode speaks the AArch64 frame
# buffer driver's own requests.
.if ${MACHINE_ARCH} == "aarch64"
SUBDIR+=	fbmode
SUBDIR+=	ipaqmid
SUBDIR+=	mkbootarchive
# The WCN3990 Wi-Fi's QMI half (minix/drivers/net/wcn).
SUBDIR+=	wcnd
.endif

.include <bsd.subdir.mk>
