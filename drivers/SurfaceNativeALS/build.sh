#!/bin/bash
set -eu
cd "$(dirname "$0")"
toolkit=${AppleForgePath:-${APPLEFORGE_PATH:-}}
default_kernel=""
default_lilu=""
if [[ -n "$toolkit" ]]; then
    default_kernel="$toolkit/MacKernelSDK"
    default_lilu="$toolkit/Lilu/Lilu"
fi
kernel=${MAC_KERNEL_SDK:-$default_kernel}
lilu=${LILU_SOURCE:-$default_lilu}
if [[ -z "$kernel" || -z "$lilu" ]]; then
    echo "Set MAC_KERNEL_SDK and LILU_SOURCE, or AppleForgePath, before building." >&2
    exit 2
fi
bundle=../SurfaceNativeALS-TCS3430-Lux.kext
mkdir -p build "$bundle/Contents/MacOS"
common=(-target x86_64-apple-macos15.0 -O2 -ffreestanding -fno-builtin -fno-stack-protector -fno-common -fno-pic -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -DKERNEL -DKERNEL_PRIVATE -nostdinc -isystem "$kernel/Headers" -isystem "$(xcrun clang -print-resource-dir)/include")
xcrun clang "${common[@]}" -c entry.c -o build/entry.o
for unit in SurfaceNativeALS AmbientLightValue; do
    xcrun clang++ "${common[@]}" -std=gnu++17 -nostdinc++ -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics -DPRODUCT_NAME=SurfaceNativeALS -DMODULE_VERSION=1.0.4 -I "$lilu" -I sdk -c "$unit.cpp" -o "build/$unit.o"
done
xcrun ld -ld_classic -arch x86_64 -kext -macos_version_min 15.0 -no_uuid -undefined dynamic_lookup build/entry.o build/SurfaceNativeALS.o build/AmbientLightValue.o "$kernel/Library/x86_64/libkmod.a" -o "$bundle/Contents/MacOS/SurfaceNativeALS"
python3 - <<'PY'
from pathlib import Path
import plistlib
base=Path('Info.plist')
data=plistlib.loads(base.read_bytes())
for key in ('CFBundleExecutable','CFBundleName'):data[key]='SurfaceNativeALS'
data['CFBundleIdentifier']='org.surfaceos.SurfaceNativeALS'
data['CFBundleVersion']=data['CFBundleShortVersionString']='1.0.4'
data['CFBundleDevelopmentRegion']='en'
data['OSBundleRequired']='Root'
data['OSBundleLibraries']['org.surfaceos.SurfaceALS']='1.0.6'
data['IOKitPersonalities']={'Surface native ALS':{
    'CFBundleIdentifier':data['CFBundleIdentifier'],'IOClass':'SurfaceNativeALS',
    'IOProviderClass':'SurfaceALS','IOMatchCategory':'SurfaceNativeALS'}}
Path('../SurfaceNativeALS-TCS3430-Lux.kext/Contents/Info.plist').write_bytes(plistlib.dumps(data))
PY
