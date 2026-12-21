#pragma once

// The interpreter's single-precision arithmetic (EE COP1 and VU0) on raw bit patterns, in native IEEE floats like the
// engine's ee::F (src/base/ee_float.h): the original's code and ours run on the same float rules, so a difference is in
// the port (or in sh4zam's trig against the program's own), not in the PS2's rounding, which nothing reproduces any more.

#include "base/ee_float.h"

#include <cstring>

namespace gt3r::diff {
namespace ps2f {

enum class Round : u8 { Chop, Nearest }; // (kept for the callers; both are the host's rounding)

struct Flags {
    bool overflow = false, underflow = false, divzero = false, invalid = false;
};

inline float to_host(u32 b) {
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
inline u32 from_host(float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    return b;
}

inline u32 add(u32 a, u32 b, Round = Round::Chop, Flags* = nullptr) { return from_host(to_host(a) + to_host(b)); }
inline u32 sub(u32 a, u32 b, Round = Round::Chop, Flags* = nullptr) { return from_host(to_host(a) - to_host(b)); }
inline u32 mul(u32 a, u32 b, Flags* = nullptr) { return from_host(to_host(a) * to_host(b)); }
inline u32 div(u32 a, u32 b, Flags* f = nullptr) {
    if (f && (b & 0x7FFFFFFFu) == 0) f->divzero = true;
    return from_host(to_host(a) / to_host(b));
}
inline u32 sqrt(u32 a, Flags* = nullptr) { return ee::sqrt(ee::F::raw(a)).bits; }                 // sqrt(|a|)
inline u32 rsqrt(u32 a, u32 b, Flags* = nullptr) { return ee::rsqrt(ee::F::raw(a), ee::F::raw(b)).bits; } // a / sqrt(|b|)
inline u32 madd(u32 acc, u32 b, u32 c, Flags* = nullptr) { return add(acc, mul(b, c)); }
inline u32 msub(u32 acc, u32 b, u32 c, Flags* = nullptr) { return sub(acc, mul(b, c)); }
inline u32 neg(u32 a) { return a ^ 0x80000000u; }
inline u32 abs(u32 a) { return a & 0x7FFFFFFFu; }
inline int compare(u32 a, u32 b) {
    const float x = to_host(a), y = to_host(b);
    return (x > y) - (x < y);
}
inline u32 max(u32 a, u32 b) { return compare(a, b) >= 0 ? a : b; }
inline u32 min(u32 a, u32 b) { return compare(a, b) <= 0 ? a : b; }
inline s32 to_int(u32 a) { return ee::to_int(ee::F::raw(a)); }
inline u32 from_int(s32 v, Round = Round::Chop) { return from_host(float(v)); }
// VU0's fixed-point conversions with n fractional bits (0, 4, 12, 15).
inline s32 to_fixed(u32 a, int frac_bits) { return ee::to_int(ee::F(std::ldexp(to_host(a), frac_bits))); }
inline u32 from_fixed(s32 v, int frac_bits) { return from_host(std::ldexp(float(v), -frac_bits)); }

} // namespace ps2f

// GT3R_OPLOG=<file> (GT3R_OPLOG_UNIQUE: each operand pair once per kind): every FPU / VU0 multiply (the multiply-adds'
// products too), divide, square root and reciprocal square root the interpreter runs, as 12-byte records {kind, a, b} (kind:
// 1 FPU mul, 2 mula, 6 madd, 7 msub, 8 madda, 9 msuba, 3 FPU div, 4 FPU sqrt, 5 FPU rsqrt, 11 VU0 mul, 13 VU0 div, 14 VU0
// sqrt, 15 VU0 rsqrt).
void oplog(u32 kind, u32 a, u32 b);
} // namespace gt3r::diff
