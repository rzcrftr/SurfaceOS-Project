#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
forge=${AppleForgePath:-${APPLEFORGE_PATH:-}}
default_sdk=""
default_lilu=""
if [[ -n "$forge" ]]; then
    default_sdk="$forge/MacKernelSDK"
    default_lilu="$forge/Lilu/Lilu"
fi
sdk=${MAC_KERNEL_SDK:-$default_sdk}
lilu=${LILU_SOURCE:-$default_lilu}
if [[ -z "$sdk" || -z "$lilu" ]]; then
    echo "Set MAC_KERNEL_SDK and LILU_SOURCE, or AppleForgePath, before building." >&2
    exit 2
fi
out=build
bundle="$out/SurfaceRenoirPower.kext/Contents"
mkdir -p "$bundle/MacOS"
resource=$(xcrun clang -print-resource-dir)
common=(-target x86_64-apple-macos15 -O2 -Wall -Wextra -Werror
    -ffreestanding -fstack-protector-strong -fno-common -fno-pic
    -mno-red-zone -mcmodel=kernel -DKERNEL -DKERNEL_PRIVATE
    -nostdinc -isystem "$sdk/Headers" -isystem "$resource/include")
cpp=(-std=gnu++17 -fapple-kext -nostdinc++ -fno-exceptions
     -fno-rtti -fno-threadsafe-statics)
plugin=(-isystem "$lilu" -DPRODUCT_NAME=SurfaceRenoirPower -DMODULE_VERSION=0.1.5
        -DLILU_CUSTOM_IOKIT_INIT)
xcrun clang++ "${common[@]}" "${cpp[@]}" -c src/SurfaceRenoirPower.cpp -o "$out/SurfaceRenoirPower.o"
xcrun clang++ "${common[@]}" "${cpp[@]}" "${plugin[@]}" -c src/ResolveMSR.cpp -o "$out/ResolveMSR.o"
xcrun clang++ "${common[@]}" "${cpp[@]}" "${plugin[@]}" -Wno-error=unused-parameter \
    -c "$lilu/Library/plugin_start.cpp" -o "$out/plugin_start.o"
xcrun clang "${common[@]}" -std=gnu11 -c src/entry.c -o "$out/entry.o"
xcrun ld -ld_classic -arch x86_64 -kext -macos_version_min 15.0 -undefined dynamic_lookup \
    "$out/SurfaceRenoirPower.o" "$out/ResolveMSR.o" "$out/plugin_start.o" \
    "$out/entry.o" "$sdk/Library/x86_64/libkmod.a" -o "$bundle/MacOS/SurfaceRenoirPower"
cp src/Info.plist "$bundle/Info.plist"
plutil -lint "$bundle/Info.plist"
xcrun clang -O2 -Wall -Wextra -Werror scripts/sample.c -framework IOKit -framework CoreFoundation -o "$out/cppc-sample"
xcrun clang -O2 -Wall -Wextra -Werror scripts/cpuid.c -o "$out/cpuid"
