from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parent
with tempfile.TemporaryDirectory(prefix="native-als-host-") as work:
    directory = Path(work)
    (directory / "AmbientLightValue.hpp").write_text(
        "\n".join(line for line in (root / "AmbientLightValue.hpp").read_text().splitlines()
                  if not line.startswith("#include")) + "\n"
    )
    (directory / "AmbientLightValue.cpp").write_bytes((root / "AmbientLightValue.cpp").read_bytes())
    source = (root / "SurfaceNativeALS.cpp").read_text()
    header = (root / "SurfaceNativeALS.hpp").read_text()
    class_def = header[header.index("static constexpr SMC_KEY KeyAL "):
                       header.index("/**\n\t *  Ambient light device")]
    initialize = source[source.index("bool SurfaceNativeALS::initializeKeys()"):
                        source.index("bool SurfaceNativeALS::start")]
    preamble = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#define atomic_load_explicit __c11_atomic_load
#define atomic_store_explicit __c11_atomic_store
#define memory_order_acquire __ATOMIC_ACQUIRE
#define memory_order_release __ATOMIC_RELEASE
#define atomic_store(p, v) __c11_atomic_store(p, v, __ATOMIC_SEQ_CST)

#define PACKED __attribute__((packed))
#define SMC_MAKE_IDENTIFIER(a,b,c,d) ((uint32_t(a)<<24)|(uint32_t(b)<<16)|(uint32_t(c)<<8)|uint32_t(d))
#define xStringify(x) "native"
#define parseModuleVersion(x) 1
#define OSSwapHostToBigInt16(x) __builtin_bswap16(x)
#define OSSwapHostToBigInt32(x) __builtin_bswap32(x)

using SMC_DATA = uint8_t;
using SMC_RESULT = unsigned;
using SMC_KEY = uint32_t;
constexpr unsigned SmcSuccess = 0, SMC_KEY_ATTRIBUTE_READ = 1, SMC_KEY_ATTRIBUTE_WRITE = 2,
                   SMC_KEY_ATTRIBUTE_CONST = 4, SmcKeyTypeAli = 1, SmcKeyTypeAlv = 2,
                   SmcKeyTypeLkb = 3, SmcKeyTypeLks = 4;
struct VirtualSMCValue {
    inline static unsigned live = 0;
    unsigned size = 0;
    uint8_t data[32]{};
    VirtualSMCValue() { ++live; }
    virtual ~VirtualSMCValue() { --live; }
    virtual SMC_RESULT update(const SMC_DATA *src) {
        memcpy(data, src, size);
        return SmcSuccess;
    }
    virtual SMC_RESULT readAccess() { return SmcSuccess; }
};
namespace VirtualSMCAPI {
struct Keys {
    std::vector<VirtualSMCValue *> values;
    void deinit() {
        for (auto value : values)
            delete value;
        values.clear();
    }
};
struct Plugin { const char *name; unsigned version, api; Keys data{}; };
constexpr unsigned Version = 1;
unsigned failInsert = 0, failInitialize = 0, insert = 0, initialize = 0;
bool addKey(SMC_KEY, Keys &keys, VirtualSMCValue *value) {
    if (!value) return false;
    if (++insert == failInsert) {
        delete value;
        return false;
    }
    keys.values.push_back(value);
    return true;
}
VirtualSMCValue *valueWithData(const SMC_DATA *data, unsigned size, unsigned,
                               VirtualSMCValue *value = nullptr, unsigned = 0) {
    if (!value) value = new VirtualSMCValue;
    if (++initialize == failInitialize) {
        delete value;
        return nullptr;
    }
    value->size = size;
    value->update(data);
    return value;
}
VirtualSMCValue *valueWithUint16(uint16_t value, VirtualSMCValue *object = nullptr,
                                 unsigned attr = 0) {
    value = OSSwapHostToBigInt16(value);
    return valueWithData(reinterpret_cast<const SMC_DATA *>(&value), sizeof value, 0, object, attr);
}
VirtualSMCValue *valueWithUint8(uint8_t value) {
    return valueWithData(&value, sizeof value, 0);
}
}
#include "AmbientLightValue.cpp"
struct SurfaceNativeALS {
    _Atomic(uint32_t) currentLux;
    _Atomic(uint8_t) forceBits;
    SurfaceNativeALS() { atomic_store(&currentLux, 50); atomic_store(&forceBits, 0); }
    bool initializeKeys();
'''
    tests = r'''
int main() {
    // VirtualSMC deletes attempted inserts on failure. The driver owns only the
    // keys still in its pre-submission vector.
    for (unsigned kind = 0; kind < 2; ++kind) {
        for (unsigned failure = 1; failure <= 9; ++failure) {
            SurfaceNativeALS driver;
            VirtualSMCAPI::insert = VirtualSMCAPI::initialize = 0;
            VirtualSMCAPI::failInsert = kind == 0 ? failure : 0;
            VirtualSMCAPI::failInitialize = kind == 1 ? failure : 0;
            assert(!driver.initializeKeys());
            driver.vsmcPlugin.data.deinit();
            assert(VirtualSMCValue::live == 0);
        }
    }
    VirtualSMCAPI::failInsert = VirtualSMCAPI::failInitialize = 0;
    SurfaceNativeALS driver;
    assert(driver.initializeKeys());
    auto &values = driver.vsmcPlugin.data.values;
    assert(values.size() == 9 && VirtualSMCValue::live == 9);
    auto *force = values[0];
    auto *light = values[4];
    assert(SmcSuccess == light->readAccess());
    auto *sample = reinterpret_cast<SMCAmbientLightValue::Value *>(light->data);
    assert(sample->roomLux == OSSwapHostToBigInt32(50 << 14));
    const SMC_DATA forced[] = {ALSForceBits::kALSForceLux, 0};
    assert(SmcSuccess == force->update(forced));
    // The reading key accesses service-owned state even after key storage
    // independently disposes of the forcing key.
    delete force;
    values.erase(values.begin());
    atomic_store(&driver.currentLux, 51);
    assert(SmcSuccess == light->readAccess());
    assert(sample->roomLux == OSSwapHostToBigInt32(50 << 14));
    assert(sample->chan0 == OSSwapHostToBigInt16(51));
    driver.vsmcPlugin.data.deinit();
    assert(VirtualSMCValue::live == 0);
}
'''
    (directory / "test.cpp").write_text(preamble + class_def + "\n};\n" + initialize + tests)
    executable = directory / "test"
    subprocess.run(["xcrun", "clang++", "-std=c++17", "-fsanitize=address,undefined",
                    "-g", str(directory / "test.cpp"), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
    print("NativeALS host test passed 18 fault-injected paths and force-bit lifetime")
