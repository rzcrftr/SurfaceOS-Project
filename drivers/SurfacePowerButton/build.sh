#!/bin/bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
sdk=${MAC_KERNEL_SDK:-}
if [[ -z "$sdk" ]]; then
    echo "Set MAC_KERNEL_SDK to the MacKernelSDK headers and libraries." >&2
    exit 2
fi
resource=$(xcrun clang -print-resource-dir)
out=${PWRB_BUILD_DIR:-build}
bundle="$out/SurfacePowerButton.kext"
mkdir -p "$bundle/Contents/MacOS"
common=(-target x86_64-apple-macos15.0 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-common -fno-pic -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -DKERNEL -DKERNEL_PRIVATE -nostdinc -isystem "$sdk/Headers" -isystem "$resource/include")
xcrun clang "${common[@]}" -std=gnu11 -c acpi_crs.c -o "$out/acpi_crs.o"
xcrun clang "${common[@]}" -std=gnu11 -c entry.c -o "$out/entry.o"
xcrun clang++ "${common[@]}" -std=gnu++17 -nostdinc++ -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics -c SurfacePowerButton.cpp -o "$out/SurfacePowerButton.o"
xcrun ld -ld_classic -arch x86_64 -kext -macosx_version_min 15.0 -undefined dynamic_lookup "$out/entry.o" "$out/SurfacePowerButton.o" "$out/acpi_crs.o" "$sdk/Library/x86_64/libkmod.a" -o "$bundle/Contents/MacOS/SurfacePowerButton"

cp Info.plist "$bundle/Contents/Info.plist"
plutil -lint "$bundle/Contents/Info.plist"
