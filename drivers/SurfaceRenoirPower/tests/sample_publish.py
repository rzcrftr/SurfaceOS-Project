from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'src/SurfaceRenoirPower.cpp').read_text()
start = source.index('bool SurfaceRenoirPower::sample()')
end = source.index('\n}', start) + 2
stub = r'''
#include <cassert>
#include <cstring>
bool observing = true, allocateData = true, publishData = true, publishComplete = true;
enum class Phase { Observe };
struct OSData {
    static OSData *withBytes(const void *, size_t) { return allocateData ? new OSData : nullptr; }
    void release() { delete this; }
};
struct SurfaceRenoirPower {
    struct { int samples[16]; } transaction;
    static bool run(decltype(transaction) &, Phase) { return observing; }
    bool hasData = false, complete = false;
    bool setProperty(const char *, OSData *) {
        if (!publishData) return false;
        return hasData = true;
    }
    bool setProperty(const char *, bool value) {
        if (value && !publishComplete) return false;
        complete = value;
        return true;
    }
    void removeProperty(const char *) { hasData = false; }
    bool sample();
};
'''
cases = r'''
int main() {
    SurfaceRenoirPower service;
    for (auto *failure : {&observing, &allocateData, &publishData, &publishComplete}) {
        assert(service.sample() && service.complete && service.hasData);
        *failure = false;
        assert(!service.sample() && !service.complete && !service.hasData);
        *failure = true;
    }
}
'''
with tempfile.TemporaryDirectory(prefix='cppc-sample-test-') as directory:
    program = Path(directory) / 'test.cpp'
    executable = program.with_suffix('')
    program.write_text('#include <initializer_list>\n' + stub + source[start:end] + cases)
    subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                    '-Wall', '-Wextra', '-Werror', str(program), '-o', str(executable)], check=True)
    subprocess.run([executable], check=True)
