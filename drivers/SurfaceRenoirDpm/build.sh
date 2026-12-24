#!/bin/bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
forge=${AppleForgePath:-${APPLEFORGE_PATH:-}}
default_sdk=""
default_lilu=""
if [[ -n "$forge" ]]; then
    default_sdk="$forge/MacKernelSDK"
    default_lilu="$forge/Lilu/Lilu"
fi
sdk=${MAC_KERNEL_SDK:-$default_sdk}
if [[ -z "$sdk" ]]; then
    echo "Set MAC_KERNEL_SDK or AppleForgePath before building." >&2
    exit 2
fi
resource=$(xcrun clang -print-resource-dir)
out=${DPM_BUILD_DIR:-build}
bundle="$out/SurfaceRenoirDpm.kext"
mkdir -p "$bundle/Contents/MacOS"
common=(-target x86_64-apple-macos15.0 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-common -fno-pic -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -DKERNEL -DKERNEL_PRIVATE -nostdinc -isystem "$sdk/Headers" -isystem "$resource/include")
cpp=(-std=gnu++17 -nostdinc++ -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics)
if [[ ${RENOIR_NATIVE_CLOCKS:-0} == 1 ]]; then cpp+=(-DRENOIR_NATIVE_CLOCKS); fi
lilu=${LILU_SOURCE:-$default_lilu}
if [[ -z "$lilu" ]]; then
    echo "Set LILU_SOURCE or AppleForgePath before building." >&2
    exit 2
fi
xcrun clang++ "${common[@]}" "${cpp[@]}" -isystem "$lilu" -DPRODUCT_NAME=SurfaceRenoirDpm -DMODULE_VERSION=1.0.0 -c Capture.cpp -o "$out/Capture.o"
xcrun clang "${common[@]}" -std=gnu11 -c entry.c -o "$out/entry.o"
xcrun ld -ld_classic -arch x86_64 -kext -macosx_version_min 15.0 -undefined dynamic_lookup "$out/entry.o" "$out/Capture.o" "$sdk/Library/x86_64/libkmod.a" -o "$bundle/Contents/MacOS/SurfaceRenoirDpm"
cp Info.plist "$bundle/Contents/Info.plist"
plutil -lint "$bundle/Contents/Info.plist"
