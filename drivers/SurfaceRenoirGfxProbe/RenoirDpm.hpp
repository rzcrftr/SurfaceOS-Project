#pragma once

namespace RenoirDpm {
// SMU12 DpmClocks_t, frequencies in MHz. The native provider copies
// 8 DCF, 8 SOC, 4 fabric and 4 memory records to DAL in that order.
struct Level { unsigned frequency, voltage; };
struct Table {
    Level dcf[8], soc[8], fabric[4], memory[4], video[8], decode[8];
    unsigned char dcfCount, socCount, fabricCount, memoryCount;
};
static_assert(sizeof(Level) == 8 && __builtin_offsetof(Table, dcfCount) == 0x140);

template <unsigned N>
bool valid(const Level (&levels)[N], unsigned count) {
    if (!count || count > N) return false;
    for (unsigned i=0; i<count; ++i) {
        if (!levels[i].frequency || levels[i].frequency == ~0u ||
            !levels[i].voltage || levels[i].voltage == ~0u ||
            (i && levels[i].frequency < levels[i-1].frequency))
            return false;
    }
    return true;
}

// Repair only a false negative from a zero padding entry indexed with
// NumSocClkDpmEnabled. Leave unsupported, inconsistent and partial tables
// alone. The original provider still owns validation and watermark upload.
inline unsigned corrected(const Table &t, unsigned native) {
    if ((native & 0x16) != 0x06 || t.socCount <= t.dcfCount ||
        !valid(t.dcf,t.dcfCount) || !valid(t.soc,t.socCount) ||
        !valid(t.fabric,t.fabricCount) || !valid(t.memory,t.memoryCount))
        return native;
    for (unsigned i=t.dcfCount; i<8; ++i)
        if (t.dcf[i].frequency) return native;
    return native | 0x10;
}
}
