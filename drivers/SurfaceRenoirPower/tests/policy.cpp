#include "../src/RenoirPolicy.hpp"

#include <cassert>

using namespace renoir;

int main() {
    constexpr Capabilities example {190, 100, 60, 20};
    static_assert(Capabilities::decode(0xbe643c14).highest == example.highest);
    static_assert(Capabilities::decode(0xbe643c14).valid());
    static_assert(!Capabilities::decode(0xbe643c00).valid());
    constexpr uint64_t reserved = 0x714c000000000000;
    uint64_t value = 0;

    assert(profileRequest(example, {}, Profile::Battery, reserved, value));
    assert(value == (reserved | 0xc0001464));
    assert(profileRequest(example, {}, Profile::AC, reserved, value));
    assert(value == (reserved | 0x800014be));
    constexpr Profile profiles[] = {Profile::AC, Profile::Battery};
    for (const auto profile : profiles) {
        assert(suppressBoost(profile, RequestMode::Dynamic, true));
        assert(profileRequest(example, {}, profile, reserved, value, RequestMode::Dynamic, true));
        assert(value == (reserved | 0xff001464));
        assert(profileRequest(example, {}, profile, reserved, value, RequestMode::SoftSleep, true));
        assert(value == (reserved | 0xff001414));
    }
    assert(!suppressBoost(Profile::AC, RequestMode::Dynamic, false));
    assert(suppressBoost(Profile::Battery, RequestMode::Dynamic, false));

    Settings firmwareMinimum {35ULL << 8, 0, 0};
    assert(profileRequest(example, firmwareMinimum, Profile::Battery, 0, value));
    assert((value >> 8 & 0xff) == 35);

    Settings firmwareLimited {0x3228, 1, 0};
    assert(!profileRequest(example, firmwareLimited, Profile::Battery, 0, value));
    Settings firmwareNarrow {0x204b, 1, 0};
    assert(profileRequest(example, firmwareNarrow, Profile::AC, 0, value));
    assert((value & 0xffff) == 0x204b);

    Settings firmwareTooHigh {105ULL << 8, 0, 0};
    assert(!profileRequest(example, firmwareTooHigh, Profile::Battery, 0, value));
    assert(profileRequest(example, firmwareTooHigh, Profile::AC, 0, value));
    assert((value >> 8 & 0xff) == 105);

    assert(!profileRequest({100, 100, 60, 20}, {}, Profile::Battery, 0, value));
    assert(profileRequest(example, {}, Profile::Battery, reserved, value, RequestMode::MinimumTrial));
    assert(value == (reserved | 0xc0001414));
    assert(profileRequest(example, firmwareMinimum, Profile::Battery, 0, value, RequestMode::MinimumTrial));
    assert((value & 0xffff) == 0x2323);
    assert(profileRequest(example, {}, Profile::AC, reserved, value, RequestMode::MinimumTrial));
    assert(value == (reserved | 0xc0001414));

    const auto surface = Capabilities::decode(0xff734018);
    assert(profileRequest(surface, {0xfff0, 0, 0}, Profile::Battery, 0, value, RequestMode::MinimumTrial));
    assert(value == 0xc0001818);
    assert(profileRequest(surface, {0xfff0, 0, 0}, Profile::Battery, 0, value, RequestMode::SoftSleep));
    assert(value == 0xc0001818);
    assert(profileRequest(surface, {0xfff0, 0, 0}, Profile::AC, reserved, value, RequestMode::SoftSleep));
    assert(value == (reserved | 0xc0001818));
    assert(profileRequest(surface, {65ULL << 8, 0, 0}, Profile::Battery, 0, value, RequestMode::SoftSleep));
    assert((value & 0xffff) == 0x4141);
}
