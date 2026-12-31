// SPDX-License-Identifier: BSD-2-Clause
//! Only in this executable, fulfil getrandom's KERN_ARND fallback with
//! the OS random service. All other sysctls keep their normal semantics.
use libc::{c_int, c_uint, c_void, size_t};

unsafe extern "C" {
    fn __real_sysctl(
        name: *const c_int,
        n: c_uint,
        out: *mut c_void,
        len: *mut size_t,
        new: *const c_void,
        size: size_t,
    ) -> c_int;
}

// SAFETY: the statically linked sysctl callers supply the same pointers
// and sizes as libc::sysctl. No reference is made to uninitialised output.
#[unsafe(no_mangle)]
unsafe extern "C" fn __wrap_sysctl(
    name: *const c_int,
    n: c_uint,
    out: *mut c_void,
    len: *mut size_t,
    new: *const c_void,
    size: size_t,
) -> c_int {
    unsafe {
        if n != 2
            || name.is_null()
            || *name != libc::CTL_KERN
            || *name.add(1) != libc::KERN_ARND
            || out.is_null()
            || len.is_null()
            || !new.is_null()
            || size != 0
        {
            return __real_sysctl(name, n, out, len, new, size);
        }
        let fd = libc::open(c"/dev/random".as_ptr(), libc::O_RDONLY | libc::O_CLOEXEC);
        if fd < 0 {
            return -1;
        }
        let result = libc::read(fd, out, (*len).min(256));
        libc::close(fd);
        if result <= 0 {
            return -1;
        }
        *len = result as usize;
        0
    }
}
