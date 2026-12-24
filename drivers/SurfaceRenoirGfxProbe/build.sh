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
out=${GFX_PROBE_BUILD_DIR:-build}
bundle="$out/SurfaceRenoirGfxProbe.kext"
mkdir -p "$bundle/Contents/MacOS"
common=(-target x86_64-apple-macos15.0 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-common -fno-pic -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -DKERNEL -DKERNEL_PRIVATE -nostdinc -isystem "$sdk/Headers" -isystem "$resource/include")
cpp=(-std=gnu++17 -nostdinc++ -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics)
objects=("$out/entry.o" "$out/SurfaceRenoirGfxProbe.o")
plugin_version=1.0.38
if [[ ${GFX_PROBE_TRACE:-0} == 1 ]]; then
    common+=(-DSURFACE_GFXOFF_TRACE)
    if [[ ${RENOIR_GATE_TRIAL:-0} == 1 ]]; then common+=(-DRENOIR_GATE_TRIAL); fi
    if [[ ${RENOIR_BOOT_RESTORE:-0} == 1 ]]; then
        common+=(-DRENOIR_BOOT_RESTORE)
    fi
    if [[ ${SURFACE_MAP_LIFETIME_TRACE:-0} == 1 ]]; then
        common+=(-DSURFACE_MAP_LIFETIME_TRACE)
        plugin_version=1.0.39
    fi
    lilu=${LILU_SOURCE:-$default_lilu}
    if [[ -z "$lilu" ]]; then
        echo "Set LILU_SOURCE or AppleForgePath to build the Lilu plug-in." >&2
        exit 2
    fi
    plugin=(-isystem "$lilu" -DPRODUCT_NAME=SurfaceRenoirGfxProbe -DMODULE_VERSION="$plugin_version")
    xcrun clang++ "${common[@]}" "${cpp[@]}" "${plugin[@]}" -c GfxOffTrace.cpp -o "$out/GfxOffTrace.o"
    xcrun clang++ "${common[@]}" "${cpp[@]}" "${plugin[@]}" -c RenoirDmaUnwire.cpp -o "$out/RenoirDmaUnwire.o"
    objects+=("$out/GfxOffTrace.o" "$out/RenoirDmaUnwire.o")
fi
xcrun clang "${common[@]}" -std=gnu11 -c entry.c -o "$out/entry.o"
xcrun clang++ "${common[@]}" "${cpp[@]}" -c SurfaceRenoirGfxProbe.cpp -o "$out/SurfaceRenoirGfxProbe.o"
xcrun ld -ld_classic -arch x86_64 -kext -macosx_version_min 15.0 -undefined dynamic_lookup "${objects[@]}" "$sdk/Library/x86_64/libkmod.a" -o "$bundle/Contents/MacOS/SurfaceRenoirGfxProbe"

cp Info.plist "$bundle/Contents/Info.plist"
if [[ ${GFX_PROBE_TRACE:-0} == 1 ]]; then
    plist="$bundle/Contents/Info.plist"
    plutil -insert 'OSBundleLibraries.as\.vit9696\.Lilu' -string 1.7.2 "$plist"
    plutil -replace CFBundleVersion -string "$plugin_version" "$plist"
    plutil -replace CFBundleShortVersionString -string "$plugin_version" "$plist"
    plutil -insert IOKitPersonalities.SurfaceRenoirGfxTraceBootstrap -xml '
        <dict>
            <key>CFBundleIdentifier</key><string>org.surfaceos.SurfaceRenoirGfxProbe</string>
            <key>IOClass</key><string>SurfaceRenoirGfxTraceBootstrap</string>
            <key>IOMatchCategory</key><string>SurfaceRenoirGfxTraceBootstrap</string>
            <key>IOProviderClass</key><string>IOResources</string>
            <key>IOResourceMatch</key><string>IOKit</string>
        </dict>' "$plist"
fi
plutil -lint "$bundle/Contents/Info.plist"
