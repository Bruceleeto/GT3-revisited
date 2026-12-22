#include "race/car_lamp_set.h"

#include <cstring>

namespace gt3r::race {

namespace {

float rdf(ByteSpan d, size_t o) {
    u32 v = rd32(d, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

} // namespace

CarLampSet CarLampSet::parse(ByteSpan g) {
    CarLampSet out;
    if (g.size() < 0x58) return out;
    auto vec = [&](size_t o) { return render::Vec3{rdf(g, o), rdf(g, o + 4), rdf(g, o + 8)}; };
    auto list = [&](size_t at, std::vector<CarLampRecord>& dst) {
        u32 n = rd32(g, at), off = rd32(g, at + 4);
        for (u32 i = 0; i < n && i < 32 && off + 0x80ull * (i + 1) <= g.size(); ++i) {
            size_t o = off + 0x80ull * i;
            CarLampRecord l;
            l.xaxis = vec(o), l.view_axis = vec(o + 0x20), l.pos = vec(o + 0x30), l.test = vec(o + 0x4C);
            l.a = rdf(g, o + 0x40), l.b = rdf(g, o + 0x44);
            l.rgb = {rdf(g, o + 0x58), rdf(g, o + 0x5C), rdf(g, o + 0x60)};
            l.exponent = int(rd32(g, o + 0x64));
            l.fade = (rd32(g, o + 0x68) & 1) != 0;
            dst.push_back(l);
        }
    };
    list(0x40, out.head);
    list(0x48, out.tail);
    list(0x50, out.brake);
    return out;
}

} // namespace gt3r::race
