//! A row of pixels over another, four at a time where the processor can.  The
//! result is `over()`'s to the last bit, so nobody can see where the change
//! from one to the other is.

use crate::{fade, over};

/// Blend `to.len()` pixels at `src`, premultiplied unless `opaque`, over `to`.
///
/// # Safety
/// `src` must be readable for that many.
pub unsafe fn row(src: *const u32, to: &mut [u32], opaque: bool, opacity: u32) {
    let solid = if opaque { 0xff00_0000 } else { 0 };
    #[cfg(target_arch = "x86_64")]
    // SAFETY: as promised to us; SSE2 is part of x86-64.
    let done = unsafe { sse2::fours(src, to, solid, opacity) };
    #[cfg(not(target_arch = "x86_64"))]
    let done = 0;
    for (i, d) in to.iter_mut().enumerate().skip(done) {
        // SAFETY: i is below to.len().
        let s = unsafe { src.add(i).read() } | solid;
        *d = over(if opacity == 255 { s } else { fade(s, opacity) }, *d);
    }
}

#[cfg(target_arch = "x86_64")]
mod sse2 {
    use core::arch::x86_64::*;

    /// v * by / 255, rounded, for eight channels of sixteen bits.
    #[inline(always)]
    unsafe fn scale(v: __m128i, by: __m128i) -> __m128i {
        let t = _mm_add_epi16(_mm_mullo_epi16(v, by), _mm_set1_epi16(128));
        _mm_srli_epi16::<8>(_mm_add_epi16(t, _mm_srli_epi16::<8>(t)))
    }

    /// How many were done: all but the last three at most.
    #[inline(always)]
    pub unsafe fn fours(src: *const u32, to: &mut [u32], solid: u32, opacity: u32) -> usize {
        let n = to.len() & !3;
        let zero = _mm_setzero_si128();
        let solid = _mm_set1_epi32(solid as i32);
        let opaque = _mm_set1_epi32(0xff00_0000u32 as i32);
        let part = _mm_set1_epi16(opacity as i16);
        let mut i = 0;
        while i < n {
            let mut s = _mm_or_si128(_mm_loadu_si128(src.add(i).cast()), solid);
            let at: *mut __m128i = to.as_mut_ptr().add(i).cast();
            i += 4;
            // Most of a window is one or the other.
            if _mm_movemask_epi8(_mm_cmpeq_epi32(s, zero)) == 0xffff {
                continue;
            }
            if opacity == 255 {
                let a = _mm_and_si128(s, opaque);
                if _mm_movemask_epi8(_mm_cmpeq_epi32(a, opaque)) == 0xffff {
                    _mm_storeu_si128(at, s);
                    continue;
                }
            } else {
                s = _mm_packus_epi16(
                    scale(_mm_unpacklo_epi8(s, zero), part),
                    scale(_mm_unpackhi_epi8(s, zero), part),
                );
            }
            let d = _mm_loadu_si128(at);
            // 255 - alpha, in both halves of each pixel's 32 bits.
            let keep = _mm_srli_epi32::<24>(_mm_xor_si128(s, opaque));
            let keep = _mm_or_si128(keep, _mm_slli_epi32::<16>(keep));
            let rest = _mm_packus_epi16(
                scale(_mm_unpacklo_epi8(d, zero), _mm_unpacklo_epi32(keep, keep)),
                scale(_mm_unpackhi_epi8(d, zero), _mm_unpackhi_epi32(keep, keep)),
            );
            _mm_storeu_si128(at, _mm_add_epi32(s, rest));
        }
        n
    }
}
