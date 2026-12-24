#pragma once
#include <stdint.h>

namespace RenoirGc93 {
// Absolute CAIL DWORD indices, 24H241 gc_9_0_set_cpg_door_bell and
// gc_9_0_init_csb_header. Doorbell offsets are encoded in bytes.
constexpr uint32_t Ring = 0x3059, Lower = 0x305a, Upper = 0x305b;
constexpr uint32_t CsbLow = 0xeca2, CsbHigh = 0xeca3, CsbLength = 0xeca4;
constexpr uint32_t Offset = 0x0ffffffc;
enum : unsigned { Mec = 1, Graphics = 2, ClearState = 4, Complete = 7 };

// GC 9.1 RLC_PG_CNTL bit 0 reflects GFX_POWER_GATING_ENABLE.
// Retain both slowdown requirements and the CP_PG_DISABLE veto.
constexpr uint32_t PowerPolicyMask = 0x68001u;
inline bool powerPolicy(uint32_t pg,bool enabled) {
    return (pg & PowerPolicyMask)==(enabled ? 0x60001u : 0x60000u);
}

inline bool covers(uint32_t lo, uint32_t hi, uint32_t first, uint32_t last) {
    return !((lo | hi) & ~Offset) && lo <= first && last <= hi;
}

// Block 2 contains the native CSB, block 6 the CP restore image.
// Check their full extents within the same queried MC range before copying.
inline uint64_t clearStateAddress(uint64_t base, uint64_t length, uint64_t csb,
                                  uint32_t bytes, uint64_t cp, uint64_t span) {
    constexpr uint64_t limit = 1ULL << 48;
    if (!bytes || (bytes & 3) || !span || base >= limit || length > limit-base ||
        csb >= length || bytes > length-csb || cp >= length || span > length-cp ||
        ((base+csb) & 3) || (csb < cp+span && cp < csb+bytes)) return 0;
    return base+csb;
}

// Caller already holds the native startup inhibit and observed SMUIO awake.
// Do not acknowledge HIT, change a range or rewrite a live CSIB here.
template<class Read>
unsigned check(uint32_t mecLo, uint32_t mecHi, uint64_t address, uint32_t bytes, Read read) {
    unsigned result = covers(mecLo, mecHi, 0x58, 0x450) ? Mec : 0;
    const auto control = read(Ring);
    const auto offset = control & Offset;
    const auto lower = read(Lower);
    const auto upper = read(Upper);
    // HIT is transient. Require enable, no BIF drop and a valid offset
    // outside the X5000 user queue pool, within the graphics window.
    if ((control & ~(Offset | 0x80000000u)) == 0x40000000u &&
        lower >= 0x458 && covers(lower, upper, offset, offset))
        result |= Graphics;

    // CailInitCSBCommandBuffer takes a byte length, while the header
    // consumed by the RLC contains a DWORD count and a 48-bit MC address.
    if (!address || !bytes || ((address | bytes) & 3) ||
        address >= (1ULL<<48) || bytes > (1ULL<<48)-address) return result;
    if (read(CsbHigh) == uint32_t(address >> 32) &&
        read(CsbLow) == uint32_t(address) && read(CsbLength) == bytes/4)
        result |= ClearState;
    return result;
}
}
