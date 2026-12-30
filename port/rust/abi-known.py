# Name or structure: why it may differ (abicheck.py).
KNOWN = {
	"ELAST": "the last error number; nothing is sized by it",
	"FD_SETSIZE": "255 descriptors, but the set's own size is the same",
	"mcontext_t": "MINIX's own; only signal handlers see it",
	"ucontext_t": "holds an mcontext_t",
}
