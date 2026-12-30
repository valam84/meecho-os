# $NetBSD: Makefile.inc,v 1.1 2010/08/07 18:01:34 joerg Exp $

CPPFLAGS+=	-DELFSIZE=64
CPPFLAGS+=	-I${ARCHDIR}
# The linker folds .ctors into .init_array, so walking __CTOR_LIST__ the way
# the 2010 crtbegin.S did finds an empty list and runs nothing.
CPPFLAGS+=	-DHAVE_INITFINI_ARRAY
