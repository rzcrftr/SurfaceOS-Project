#pragma once

#include <stdint.h>

namespace renoir {

constexpr uint32_t capabilityMSR = 0xc00102b0;
constexpr uint32_t enableMSR = 0xc00102b1;
constexpr uint32_t requestMSR = 0xc00102b3;
constexpr uint32_t hwcrMSR = 0xc0010015;
constexpr uint64_t boostDisabled = 1ULL << 25;
constexpr uint64_t instructionCounter = 1ULL << 30;
constexpr uint64_t hwcrOwned = boostDisabled | instructionCounter;
constexpr uint64_t requestFields = 0xffffffff;

enum class Profile : uint8_t { Battery, AC };
enum class RequestMode : uint8_t { Dynamic, MinimumTrial, SoftSleep };

struct Capabilities {
    uint8_t highest;
    uint8_t nominal;
    uint8_t efficient;
    uint8_t lowest;

    static constexpr Capabilities decode(uint64_t value) {
        return {uint8_t(value >> 24), uint8_t(value >> 16),
            uint8_t(value >> 8), uint8_t(value)};
    }

    constexpr bool valid() const {
        return lowest && lowest <= efficient && efficient <= nominal && nominal < highest;
    }
};

struct Settings {
    uint64_t request;
    uint64_t enabled;
    uint64_t hwcr;
};

constexpr bool suppressBoost(Profile profile, RequestMode mode, bool lowPowerMode) {
    return lowPowerMode || profile == Profile::Battery || mode != RequestMode::Dynamic;
}

inline bool profileRequest(Capabilities cap, Settings firmware, Profile profile,
                           uint64_t currentRequest, uint64_t &result,
                           RequestMode mode = RequestMode::Dynamic, bool lowPowerMode = false) {
    if (!cap.valid())
        return false;

    uint8_t minimum = cap.lowest;
    uint8_t maximum = lowPowerMode || profile == Profile::Battery ? cap.nominal : cap.highest;

    // Preserve an existing enabled firmware policy and the BIOS-min-only encoding.
    const auto oldMinimum = uint8_t(firmware.request >> 8);
    const auto oldMaximum = uint8_t(firmware.request);
    if ((firmware.enabled & 1) || !(firmware.request & ~0xff00ULL)) {
        if (oldMinimum > minimum)
            minimum = oldMinimum;
    }
    if ((firmware.enabled & 1) && oldMaximum && oldMaximum < maximum)
        maximum = oldMaximum;
    if (minimum > maximum)
        return false;
    if (mode != RequestMode::Dynamic)
        maximum = minimum;

    constexpr uint8_t batteryEPP = 192;
    constexpr uint8_t acEPP = 128;
    constexpr uint8_t lowPowerEPP = 255;
    const auto epp = lowPowerMode ? lowPowerEPP :
        (suppressBoost(profile, mode, false) ? batteryEPP : acEPP);
    // A zero desired-performance field selects autonomous operation.
    result = (currentRequest & ~requestFields) | (uint64_t(epp) << 24) |
        (uint64_t(minimum) << 8) | maximum;
    return true;
}

} // namespace renoir
