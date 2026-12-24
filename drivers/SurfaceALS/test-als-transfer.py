from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().with_name("SurfaceALS.cpp")).read_text()
state = source[source.index("    struct ControllerState"):
               source.index("    static constexpr uint8_t IntegrationCycles")]
registers = source[source.index("    enum Register"):
                   source.index("    uint32_t read(Register")]
logic = source[source.index("    bool waitFor("):
               source.index("    bool get(uint8_t")]
preamble = r'''
#include <array>
#include <cassert>
#include <cstdint>
void IODelay(unsigned) {}
struct Device {
    bool delayDisable = false, failTransfer = false;
    unsigned writes = 0, earlyRestoreWrites = 0;
    std::array<uint32_t, 64> regs{};
    uint32_t *mmio = regs.data();
'''
io = r'''
    uint32_t read(Register reg) const { return regs[reg/4]; }
    void write(Register reg, uint32_t value) {
        ++writes;
        if ((reg == Config || reg == Target || reg == High || reg == Low || reg == Mask)
            && (read(EnableStatus) & 1)) {
            ++earlyRestoreWrites;
        }
        if (reg == Enable) {
            if (value != 0 || !delayDisable)
                regs[EnableStatus/4] = value;
        } else {
            regs[reg/4] = value;
        }
        if (reg == Data && (value & 0x200))
            regs[Raw/4] = failTransfer ? (0x200 | 0x40) : 0x200;
    }
    void original() {
        regs[Config/4] = 0x02;
        regs[Target/4] = 0x55;
        regs[High/4] = 601;
        regs[Low/4] = 602;
        regs[Mask/4] = 0xf;
        regs[Component/4] = 0x44570140;
        regs[Status/4] = 2;
    }
    void assertRestored() {
        assert(regs[Config/4] == 0x02 && regs[Target/4] == 0x55);
        assert(regs[High/4] == 601 && regs[Low/4] == 602 && regs[Mask/4] == 0xf);
        assert(!controllerRestorePending && earlyRestoreWrites == 0);
    }
'''
test = r'''
};
int main() {
    uint8_t byte = 0;
    Device device;
    device.original();
    assert(device.transfer(0x80, &byte, 1, false));
    device.assertRestored();

    device.failTransfer = true;
    assert(!device.transfer(0x80, &byte, 1, false));
    device.assertRestored();
    device.failTransfer = false;

    device.delayDisable = true;
    assert(!device.transfer(0x80, &byte, 1, false));
    assert(device.controllerRestorePending && device.regs[Device::Target/4] == 0x39);
    const unsigned previousWrites = device.writes;
    assert(!device.transfer(0x80, &byte, 1, false));
    assert(device.writes == previousWrites && device.controllerRestorePending);
    device.regs[Device::EnableStatus/4] = 0;
    device.regs[Device::Status/4] |= 1;   // Controller still reports serial activity.
    assert(!device.transfer(0x80, &byte, 1, false));
    assert(device.writes == previousWrites && device.controllerRestorePending);
    device.regs[Device::Status/4] &= ~1U;
    device.delayDisable = false;
    assert(device.transfer(0x80, &byte, 1, false));
    device.assertRestored();
}
'''
with tempfile.TemporaryDirectory(prefix="surface-als-transfer-host-") as work:
    path = Path(work) / "test.cpp"
    path.write_text(preamble + state + registers + io + logic + test)
    executable = path.with_suffix("")
    subprocess.run(["xcrun", "clang++", "-std=c++17", "-fsanitize=address,undefined",
                    "-g", str(path), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
    print("SurfaceALS host test passed delayed disable, busy bus, and transmit abort")
