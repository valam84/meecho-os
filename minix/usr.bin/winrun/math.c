/*
 * The C run-time: arithmetic.  The same functions as libc's libm; what these
 * lines add is the Windows calling convention.
 */
#include "winrun.h"
#include <math.h>
#include <float.h>

#define M1(f)	static W double c_##f(double x) { return f(x); }
#define M2(f)	static W double c_##f(double x, double y) { return f(x, y); }
#define F1(f)	static W float c_##f(float x) { return f(x); }
#define F2(f)	static W float c_##f(float x, float y) { return f(x, y); }

M1(sin) M1(cos) M1(tan) M1(asin) M1(acos) M1(atan) M1(sinh) M1(cosh) M1(tanh)
M1(asinh) M1(acosh) M1(atanh) M1(exp) M1(exp2) M1(expm1) M1(log) M1(log10)
M1(log1p) M1(log2) M1(logb) M1(sqrt) M1(cbrt) M1(ceil) M1(floor) M1(trunc)
M1(round) M1(rint) M1(nearbyint) M1(fabs) M1(erf) M1(erfc) M1(tgamma)
M1(lgamma) M1(j0) M1(j1) M1(y0) M1(y1)
M2(atan2) M2(pow) M2(fmod) M2(hypot) M2(fdim) M2(fmax) M2(fmin) M2(remainder)
M2(nextafter) M2(copysign)
F1(sinf) F1(cosf) F1(tanf) F1(asinf) F1(acosf) F1(atanf) F1(expf) F1(logf)
F1(log10f) F1(log2f) F1(sqrtf) F1(ceilf) F1(floorf) F1(truncf) F1(roundf)
F1(fabsf)
F2(atan2f) F2(powf) F2(fmodf) F2(fmaxf) F2(fminf)

static W double c_fma(double x, double y, double z) { return fma(x, y, z); }
static W double c_ldexp(double x, int n) { return ldexp(x, n); }
static W double c_frexp(double x, int *n) { return frexp(x, n); }
static W double c_modf(double x, double *i) { return modf(x, i); }
static W double c_jn(int n, double x) { return jn(n, x); }
static W double c_yn(int n, double x) { return yn(n, x); }
static W int c_lround(double x) { return lround(x); }
static W i64 c_llround(double x) { return llround(x); }
static W int c_lrint(double x) { return lrint(x); }
static W i64 c_llrint(double x) { return llrint(x); }
static W int c_finite(double x) { return isfinite(x) != 0; }
static W int c_isnan(double x) { return isnan(x) != 0; }

/* _dclass: FP_NAN 2, FP_INFINITE 1, FP_ZERO 0, FP_SUBNORMAL -2, FP_NORMAL -1 */
static W short
c_dclass(double x)
{
	return isnan(x) ? 2 : isinf(x) ? 1 : x == 0 ? 0 :
	    fabs(x) < DBL_MIN ? -2 : -1;
}
static W short c_fdclass(float x) { return c_dclass(x); }

const struct export math_exports[] = {
	C(sin), C(cos), C(tan), C(asin), C(acos), C(atan), C(sinh), C(cosh),
	C(tanh), C(asinh), C(acosh), C(atanh), C(exp), C(exp2), C(expm1),
	C(log), C(log10), C(log1p), C(log2), C(logb), C(sqrt), C(cbrt),
	C(ceil), C(floor), C(trunc), C(round), C(rint), C(nearbyint), C(fabs),
	C(erf), C(erfc), C(tgamma), C(lgamma), { "_j0", c_j0 }, { "_j1", c_j1 },
	{ "_jn", c_jn }, { "_y0", c_y0 }, { "_y1", c_y1 }, { "_yn", c_yn },
	C(atan2), C(pow), C(fmod), C(hypot), { "_hypot", c_hypot }, C(fdim),
	C(fmax), C(fmin), C(remainder), C(nextafter), C(copysign),
	{ "_copysign", c_copysign }, C(sinf), C(cosf), C(tanf), C(asinf),
	C(acosf), C(atanf), C(expf), C(logf), C(log10f), C(log2f), C(sqrtf),
	C(ceilf), C(floorf), C(truncf), C(roundf), C(fabsf), C(atan2f),
	C(powf), C(fmodf), C(fmaxf), C(fminf), C(fma), C(ldexp), C(frexp),
	C(modf), C(lround), C(llround), C(lrint), C(llrint),
	{ "_finite", c_finite }, { "_isnan", c_isnan },
	{ "_dclass", c_dclass }, { "_fdclass", c_fdclass },
	END
};
