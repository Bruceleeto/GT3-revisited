#pragma once

// The physics' single-precision floats: ee::F, a native float in operators, for ports that keep GT3's
// order of operations:
//   ee::F d = (b - a) * ee::F(0.5f);  // a subtraction then a multiplication
// Construct values with ee::F(host float) or ee::F::raw(bits); there is no implicit conversion from
// host floats. The arithmetic is the host's (IEEE): results are close to the PS2's, not bit for bit.

#include "base/bytes.h"

#include <bit>
#include <cmath>
#include <cstring>

#include <sh4zam/shz_scalar.h>

namespace gt3r::ee {

// A single: `v` the value, `bits` the same value's bit pattern (a union: GCC and Clang define reading the other member).
struct F {
    union {
        u32 bits = 0;
        float v;
    };
    constexpr F() = default;
    explicit F(float host) : v(host) {}
    static constexpr F raw(u32 b) {
        F f;
        f.bits = b;
        return f;
    }
    float host() const { return v; }
    double value() const { return double(v); }
};

#if defined(_MSC_VER)
#define GT3R_EE_INLINE __forceinline
#else
#define GT3R_EE_INLINE inline __attribute__((always_inline))
#endif
namespace fast {
GT3R_EE_INLINE float host(u32 bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
GT3R_EE_INLINE u32 bits(float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    return b;
}
} // namespace fast

GT3R_EE_INLINE F operator+(F a, F b) { return F(a.v + b.v); }
GT3R_EE_INLINE F operator-(F a, F b) { return F(a.v - b.v); }
GT3R_EE_INLINE F operator*(F a, F b) { return F(a.v * b.v); }
GT3R_EE_INLINE F operator/(F a, F b) { return F(a.v / b.v); }
GT3R_EE_INLINE F operator-(F a) { return F(-a.v); }
GT3R_EE_INLINE F& operator+=(F& a, F b) { return a = a + b; }
GT3R_EE_INLINE F& operator-=(F& a, F b) { return a = a - b; }
GT3R_EE_INLINE F& operator*=(F& a, F b) { return a = a * b; }
GT3R_EE_INLINE bool operator==(F a, F b) { return a.v == b.v; }
GT3R_EE_INLINE bool operator!=(F a, F b) { return a.v != b.v; }
GT3R_EE_INLINE bool operator<(F a, F b) { return a.v < b.v; }
GT3R_EE_INLINE bool operator<=(F a, F b) { return a.v <= b.v; }
GT3R_EE_INLINE bool operator>(F a, F b) { return a.v > b.v; }
GT3R_EE_INLINE bool operator>=(F a, F b) { return a.v >= b.v; }
GT3R_EE_INLINE F abs(F a) { return F(shz_fabsf(a.v)); }
GT3R_EE_INLINE F sqrt(F a) { return F(shz_sqrtf(shz_fabsf(a.v))); }        // sqrt(|a|)
GT3R_EE_INLINE F rsqrt(F a, F b) { return F(a.v / shz_sqrtf(shz_fabsf(b.v))); } // a / sqrt(|b|)
GT3R_EE_INLINE F madd(F acc, F b, F c) { return acc + b * c; }
GT3R_EE_INLINE F msub(F acc, F b, F c) { return acc - b * c; }
GT3R_EE_INLINE F max(F a, F b) { return a >= b ? a : b; }
GT3R_EE_INLINE F min(F a, F b) { return a <= b ? a : b; }
// Truncates toward zero and saturates, as the EE's cvt.w.s.
GT3R_EE_INLINE s32 to_int(F a) {
    if (a.v >= 2147483648.0f) return 0x7FFFFFFF;
    if (a.v <= -2147483648.0f) return s32(0x80000000u);
    return a.v == a.v ? s32(a.v) : 0x7FFFFFFF;
}
GT3R_EE_INLINE F int_to_f(s32 v) { return F(float(v)); }

// The sign of a side test (a (b - c)) - (d (e - f)), computed in this order (subtract, multiply, multiply, subtract),
// told without computing it where it is certain, so a port can leave out a test that cannot pass (the outcome is the same;
// where the sign is not certain the caller computes the test as before):
//   +1: the chopped result is >= 0 (positive, or a zero), -1: it is <= 0 (negative, or a zero), 0: not certain.
// Chopping keeps every operation within a bound of its exact result: a subtraction is off by less than 2.5 ulp of its
// larger operand (the adder drops the smaller one's bits below one guard bit, then chops), a multiplication by less than
// 1 ulp, so the result is within 2^-19 (|a| max(|b|, |c|) + |d| max(|e|, |f|)) of the exact value (plus underflows
// below 2^-126). The test evaluates the exact value in host floats (off by less than 2^-21 of the same terms) and counts
// the sign as certain only beyond 2^-14 of them (32 times the bound). The operands must be below 2^60 (no overflow
// anywhere) and exponent-0 values are zeros, as the EE reads them: side_operand gives an operand's value or false.
GT3R_EE_INLINE bool side_range(u32 x) { return ((x >> 23) & 0xFF) < 127 + 60; }
GT3R_EE_INLINE double exact_value(u32 x) { return ((x >> 23) & 0xFF) ? double(fast::host(x)) : 0.0; }
GT3R_EE_INLINE bool side_operand(F x, float& v) {
    v = ((x.bits >> 23) & 0xFF) ? fast::host(x.bits) : 0.0f;
    return side_range(x.bits);
}
GT3R_EE_INLINE int side_sign(float a, float b, float c, float d, float e, float f) {
    const float v = (a * (b - c)) - (d * (e - f));
    const float m = std::fabs(a) * std::fmax(std::fabs(b), std::fabs(c)) + std::fabs(d) * std::fmax(std::fabs(e), std::fabs(f));
    const float tol = m * 0x1p-14f + 0x1p-100f;
    return (v > tol) - (v < -tol);
}
GT3R_EE_INLINE int side_sign(F a, F b, F c, F d, F e, F f) {
    float va, vb, vc, vd, ve, vf;
    if (!side_operand(a, va) || !side_operand(b, vb) || !side_operand(c, vc) || !side_operand(d, vd) || !side_operand(e, ve) ||
        !side_operand(f, vf))
        return 0;
    return side_sign(va, vb, vc, vd, ve, vf);
}

} // namespace gt3r::ee
