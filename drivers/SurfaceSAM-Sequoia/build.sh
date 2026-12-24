#!/bin/bash
set -eu
cd "$(dirname "$0")"
sdk=${MAC_KERNEL_SDK:-}
if [[ -z "$sdk" ]]; then
    echo "Set MAC_KERNEL_SDK to the MacKernelSDK headers and libraries." >&2
    exit 2
fi
out=${SAM_BUILD_DIR:-build}
bundle="$out/SurfaceSAM-0413-Sequoia.kext"
mkdir -p "$out/obj" "$bundle/Contents/MacOS"
objects=()
common=(-target x86_64-apple-macos15.0 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-common -fno-pic -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -DKERNEL -DKERNEL_PRIVATE -nostdinc -isystem "$sdk/Headers" -isystem "$(xcrun clang -print-resource-dir)/include")
for u in ssh_protocol ssh_session dw_uart dw_uart_hw acpi_crs ssh_transport iokit/sam_entry; do
    xcrun clang "${common[@]}" -std=gnu11 -c "sam/$u.c" -o "$out/obj/${u##*/}.o"
    objects+=("$out/obj/${u##*/}.o")
done
for u in SurfaceSAM SurfaceInput SurfaceLidPoller SurfaceBattery; do
    xcrun clang++ -I"$(xcrun --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers" "${common[@]}" -std=gnu++17 -nostdinc++ -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics -c "sam/iokit/$u.cpp" -o "$out/obj/$u.o"
    objects+=("$out/obj/$u.o")
done
# Preserve the release's lexical object order in the linked image.
IFS=$'\n' sorted=($(printf '%s\n' "${objects[@]}" | LC_ALL=C sort))
xcrun ld -ld_classic -arch x86_64 -kext -macosx_version_min 15.0 -no_uuid -undefined dynamic_lookup "${sorted[@]}" "$sdk/Library/x86_64/libkmod.a" -o "$bundle/Contents/MacOS/SurfaceSAM"
cp Info.plist "$bundle/Contents/Info.plist"
plutil -lint "$bundle/Contents/Info.plist"
