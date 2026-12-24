from pathlib import Path
import subprocess
import tempfile


source = Path(__file__).with_name("SurfaceALS.cpp").read_text()
poll = source[source.index("    void invalidateLux()"):source.index("    static void elapsed")]
constants = source[source.index("    static constexpr uint8_t IntegrationCycles"):
                   source.index("    enum Register")]

preamble = r'''
#include <cassert>
#include <cstdint>
#include <map>
#include <string>

constexpr unsigned kSurfaceALSMessageSampleChanged = 0x153;
struct Driver {
    struct Timer {
        unsigned delay = 0;
        void setTimeoutMS(unsigned value) { delay = value; }
    } event;
    Timer *timer = &event;
    bool awake = true, initialized = true, readable = false;
    bool sensorReadOK = true, publicationOK = true;
    unsigned failures = 0, notifications = 0;
    uint16_t sample = 12;
    uint32_t publishedLux = UINT32_MAX;
    std::map<std::string, uint32_t> properties;
    bool setProperty(const char *name, bool value) {
        properties[name] = value;
        return true;
    }
    bool setProperty(const char *name, unsigned long long value, unsigned) {
        if (std::string(name) == "AmbientIlluminanceLux" && !publicationOK) return false;
        properties[name] = value;
        return true;
    }
    void removeProperty(const char *name) { properties.erase(name); }
    void messageClients(unsigned type) {
        assert(type == kSurfaceALSMessageSampleChanged);
        if (properties.count("AmbientIlluminanceLux")) {
            assert(properties.at("SensorReady") == 1);
            assert(properties.at("AmbientIlluminanceLux") == publishedLux);
        } else {
            assert(publishedLux == UINT32_MAX);
        }
        ++notifications;
    }
    bool configure() { return true; }
    bool get(uint8_t, uint8_t &status) { status = 0; return sensorReadOK; }
    bool transfer(uint8_t, uint8_t *data, unsigned count, bool receive) {
        assert(count == 2 && receive);
        data[0] = sample;
        data[1] = sample >> 8;
        return sensorReadOK;
    }
'''

test = r'''
};
int main() {
    Driver driver;
    driver.poll();
    assert(driver.notifications == 1 && driver.event.delay == 1500);
    driver.poll();
    assert(driver.notifications == 1);

    driver.sample = 24;
    driver.publicationOK = false;
    driver.poll();
    assert(driver.notifications == 1);
    driver.publicationOK = true;
    driver.poll();
    assert(driver.notifications == 2);

    driver.sensorReadOK = false;
    driver.poll();
    driver.poll();
    assert(driver.notifications == 2);
    driver.poll();
    assert(driver.notifications == 3 && driver.event.delay == 10000);
    assert(driver.properties.at("SensorReady") == 0);
    assert(driver.properties.count("AmbientIlluminanceLux") == 0);

    driver.sensorReadOK = true;
    driver.poll();
    assert(driver.event.delay == 150 && driver.notifications == 3);
    driver.poll();
    assert(driver.notifications == 4);
    driver.invalidateLux();
    driver.invalidateLux();
    assert(driver.notifications == 5);
}
'''

with tempfile.TemporaryDirectory(prefix="surface-als-notification-") as temp:
    path = Path(temp) / "test.cpp"
    path.write_text(preamble + constants + poll + test)
    executable = path.with_suffix("")
    subprocess.run(["xcrun", "clang++", "-std=c++17", "-fsanitize=address,undefined",
                    "-g", str(path), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
    print("SurfaceALS host test passed change, duplicate, publication retry and invalidation")
