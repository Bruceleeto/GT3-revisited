// The program's doubles as native doubles (see ee_double.h): the host's IEEE arithmetic, not fp-bit's rounding.

#include "base/ee_double.h"

#include <cstring>

namespace gt3r::ee {

namespace {

double get(D d) {
    double v;
    std::memcpy(&v, &d.bits, 8);
    return v;
}
D put(double v) {
    D d;
    std::memcpy(&d.bits, &v, 8);
    return d;
}

} // namespace

D operator+(D a, D b) { return put(get(a) + get(b)); }
D operator-(D a, D b) { return put(get(a) - get(b)); }
D operator*(D a, D b) { return put(get(a) * get(b)); }
D widen(F x) { return put(double(x.v)); }
F narrow(D x) { return F(float(get(x))); }

D add(D a, D b, Fp) { return a + b; }
D sub(D a, D b, Fp) { return a - b; }
D mul(D a, D b, Fp) { return a * b; }
F narrow(D x, Fp) { return narrow(x); }

} // namespace gt3r::ee
