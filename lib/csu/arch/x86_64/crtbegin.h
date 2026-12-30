/*
 * What crtbegin.c runs at start-up and at exit, for x86-64.
 *
 * The pointers are put into the arrays by name rather than with the
 * constructor attribute. Whether the attribute means .init_array or .ctors
 * is decided when the compiler is configured, and a cross compiler's
 * configure may answer .ctors; the linker folds everybody's .ctors into
 * .init_array except crtbegin.o's, where it expects the list head of the old
 * scheme, and the one constructor that lives there would silently not run.
 */

typedef void (*crt_fptr_t)(void);

static void __do_global_ctors_aux(void) __used;
static const crt_fptr_t __do_global_ctors_ptr
    __section(".init_array") __used = __do_global_ctors_aux;
#ifdef SHARED
static void __do_global_dtors_aux(void) __used;
static const crt_fptr_t __do_global_dtors_ptr
    __section(".fini_array") __used = __do_global_dtors_aux;
#endif
