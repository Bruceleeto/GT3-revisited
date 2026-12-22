// The C library's float maths through sh4zam, for the whole program: newlib's are generic C, several times slower on the
// SH-4. Defined under the library's own names, so std::fmod(float, float) and the compiler's own calls come here as well
// (the linker then has no reason to take newlib's). sqrtf, fabsf, sinf and cosf are instructions already.
#include <sh4zam/shz_scalar.h>
#include <sh4zam/shz_trig.h>

extern "C" {

float floorf(float x) { return shz_floorf(x); }
float ceilf(float x) { return shz_ceilf(x); }
float truncf(float x) { return shz_truncf(x); }
float roundf(float x) { return shz_roundf(x); }
long lroundf(float x) { return long(shz_roundf(x)); }
float fmodf(float x, float y) { return shz_fmodf(x, y); }
float remainderf(float x, float y) { return shz_remainderf(x, y); }
float hypotf(float x, float y) { return shz_hypotf(x, y); }
float tanf(float x) { return shz_tanf(x); }
float asinf(float x) { return shz_asinf(x); }
float acosf(float x) { return shz_acosf(x); }
float atanf(float x) { return shz_atan2f(x, 1.0f); } // (shz_atanf is 0.3 degrees out at worst)
float atan2f(float y, float x) { return shz_atan2f(y, x); }
float expf(float x) { return shz_expf(x); }
float logf(float x) { return shz_logf(x); }
float log2f(float x) { return shz_log2f(x); }
// (sh4zam's is for x > 0)
float powf(float x, float p) {
    if (x > 0) return shz_powf(x, p);
    if (p == 0) return 1;
    if (x == 0) return 0;
    const float r = shz_powf(-x, p);
    return int(p) & 1 ? -r : r;
}

} // extern "C"
