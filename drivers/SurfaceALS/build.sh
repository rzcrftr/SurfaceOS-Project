#!/bin/bash
set -eu
cd "$(dirname "$0")"
sdk=${MAC_KERNEL_SDK:-}
if [[ -z "$sdk" ]]; then
    echo "Set MAC_KERNEL_SDK to the MacKernelSDK headers and libraries." >&2
    exit 2
fi
bundle=SurfaceALS-TCS3430-Lux.kext
mkdir -p build "$bundle/Contents/MacOS"
common=(-target x86_64-apple-macos15.0 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-common -fno-pic -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -DKERNEL -DKERNEL_PRIVATE -nostdinc -isystem "$sdk/Headers" -isystem "$(xcrun clang -print-resource-dir)/include")
xcrun clang "${common[@]}" -c entry.c -o build/entry.o
xcrun clang++ "${common[@]}" -std=gnu++17 -nostdinc++ -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics -c SurfaceALS.cpp -o build/SurfaceALS.o
xcrun ld -ld_classic -arch x86_64 -kext -macos_version_min 15.0 -no_uuid -undefined dynamic_lookup build/entry.o build/SurfaceALS.o "$sdk/Library/x86_64/libkmod.a" -o "$bundle/Contents/MacOS/SurfaceALS"
python3 - <<'PY'
import plistlib
from pathlib import Path
name='org.surfaceos.SurfaceALS'
libs={f'com.apple.kpi.{k}':'10.0.0' for k in ('iokit','libkern','mach')}
libs['com.apple.iokit.IOACPIFamily']='1.0.0d1'
personality=dict(CFBundleIdentifier=name,IOClass='SurfaceALS',IOProviderClass='IOACPIPlatformDevice',IONameMatch='MSHW0184')
data=dict(CFBundleIdentifier=name,CFBundleExecutable='SurfaceALS',CFBundleName='SurfaceALS',CFBundlePackageType='KEXT',CFBundleVersion='1.0.6',CFBundleShortVersionString='1.0.6',OSBundleCompatibleVersion='1.0.0',OSBundleLibraries=libs,OSBundleRequired='Root',IOKitPersonalities={'Surface Ambient Light Sensor':personality})
Path('SurfaceALS-TCS3430-Lux.kext/Contents/Info.plist').write_bytes(plistlib.dumps(data))
PY
