# winrun: 64-bit Windows programs as ordinary processes (winrun.h).

PROG=	winrun
SRCS=	main.c pe.c text.c path.c error.c handle.c find.c \
	k32_file.c k32_proc.c k32_con.c k32_sync.c k32_mem.c k32_nls.c \
	thread.c lock.c \
	printf.c stdio.c crt.c math.c other.c actctx.c bcrypt.c gdiplus.c comdlg.c shlwapi.c registry.c version.c asm.S \
	region.c gdi.c font.c display.c msg.c user32.c control.c treeview.c listview.c toolbar.c images.c resource.c dialog.c comctl.c menu.c scroll.c icon.c

CPPFLAGS+=	-D_NETBSD_SOURCE -I${DESTDIR}/usr/include/freetype2
# Half of every signature is there for Windows' sake and not used.
COPTS+=		-Wno-unused-parameter
# Formats a Windows program brought along are not known here.
COPTS.printf.c+=	-Wno-format-nonliteral

# Static, whatever the rest of the tree is, and at 512 MB: Windows programs
# without relocations have to be at 4 MB, where this one would be otherwise.
LDSTATIC=	-static
LDFLAGS+=	-Wl,-Ttext-segment=0x20000000

LDADD+=	-lfreetype -lpng -lz -lm -lpthread
DPADD+=	${DESTDIR}/usr/lib/libfreetype.a ${DESTDIR}/usr/lib/libpng.a ${LIBZ} ${LIBM} ${LIBPTHREAD}

WARNS?=	3

.include <bsd.prog.mk>
