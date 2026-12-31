.include <bsd.own.mk>

.if ${MACHINE_ARCH} == "earm"
SUBDIR+=	usbd
.endif # ${MACHINE_ARCH} == "earm"

SUBDIR+=	usb_storage usb_hub
# xHCI, one controller for every speed: the RK3566/RK3568's, which a device
# tree describes, and a PC's, on its PCI bus.  Nobody has tried the latter on
# i386, whose keyboards are pckbd's.
.if ${MACHINE_ARCH} == "aarch64" || ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	xhci
.endif

# OHCI, for a PC's USB 2 connectors: mice and keyboards there are its.
.if ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	ohci
.endif

# A keyboard, through the boot protocol.  Only where something above it
# turns key events into characters: tty on aarch64 does since the screen
# console (arch/aarch64/keyboard.c), and so does x86_64; i386 has pckbd for
# its keyboards and earm no consumer at all.
.if ${MACHINE_ARCH} == "aarch64" || ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	usb_kbd
.endif

# A mouse, through the boot protocol.  Its events go to the readers of
# /dev/mousemux - the compositor of stage 11 - and the same reasoning
# keeps it from the 32-bit two: nothing there reads them from USB.
.if ${MACHINE_ARCH} == "aarch64" || ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	usb_mouse
.endif

# CDC Ethernet, a network interface on USB: an adapter, or the Mi Pad 4 on
# a cable.  aarch64 only, for xhci's reason: it is the only controller
# that waits a bulk IN transfer for a frame (USB_URB_WAITS) and tells its
# endpoints about an alternate setting.
.if ${MACHINE_ARCH} == "aarch64"
SUBDIR+=	usb_ecm
.endif


.include <bsd.subdir.mk>
