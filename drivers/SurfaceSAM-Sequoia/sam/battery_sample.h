#pragma once
#include <stdint.h>
#include <stddef.h>

namespace SurfaceGauge {
constexpr uint32_t unknown = UINT32_MAX;
inline uint32_t le(const uint8_t *b) {
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}
inline uint32_t scale(uint32_t n, uint32_t mul, uint32_t div) {
    if (n == unknown || !div || div == unknown || mul == unknown) return unknown;
    uint64_t result = (uint64_t(n) * mul + div / 2) / div;
    return result < unknown ? uint32_t(result) : unknown;
}
template <size_t N> inline void label(char (&dst)[N], const uint8_t *src) {
    size_t i = 0;
    for (; i < N-1 && src[i] && src[i] != 0xff; ++i)
        dst[i] = (src[i] >= 32 && src[i] <= 126) ? char(src[i]) : '?';
    while (i && dst[i-1] == ' ') --i;
    dst[i] = 0;
}
struct Info {
    uint32_t unit, design, full, designMV, warning, low, cycles;
    char model[22], serial[12], chemistry[6], manufacturer[22];
    bool decode(const uint8_t *b) {
        unit=le(b+1); design=le(b+5); full=le(b+9); designMV=le(b+17);
        warning=le(b+21); low=le(b+25); cycles=le(b+29);
        label(model,b+61); label(serial,b+82); label(chemistry,b+93); label(manufacturer,b+98);
        return b[0]==0 && unit<=1 && full && full!=unknown &&
            (unit==1 || (designMV && designMV!=unknown));
    }
    uint32_t charge(uint32_t raw) const { return unit ? raw : scale(raw,1000,designMV); }
};
struct Status {
    uint32_t state, rate, remaining, mv;
    bool decode(const uint8_t *b) {
        state=le(b); rate=le(b+4); remaining=le(b+8); mv=le(b+12);
        return state!=unknown && remaining!=unknown;
    }
    uint32_t current(const Info &i) const { return i.unit ? rate : scale(rate,1000,mv); }
    uint32_t power(const Info &i) const { return i.unit ? (mv ? scale(rate,mv,1000) : unknown) : rate; }
    int direction() const { return (state&3)==1 ? -1 : (state&3)==2 ? 1 : 0; }
    int minutes(const Info &i, bool external) const {
        if (!rate || rate==unknown || !direction() || (direction()>0 && !external)) return -1;
        uint32_t amount=direction()<0 ? remaining : (i.full>remaining ? i.full-remaining : 0);
        uint32_t t=scale(amount,60,rate);
        return t<=INT32_MAX ? int(t) : -1;
    }
};
}
