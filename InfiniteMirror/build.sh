#!/bin/bash
# Builds Infinite Mirror and assembles a portable folder (no MSYS2 needed to run it).
# Run inside an MSYS2 UCRT64 shell from this directory.
set -euo pipefail
cd "$(dirname "$0")"
UXPLAY_BUILD=../UxPlay/build
DIST=${DIST:-dist/InfiniteMirror}      # it is deleted and made again: not one that is running
PLUGINS="coreelements app videoparsersbad d3d11 d3d12 libav playback typefindfunctions
         videoconvertscale videofilter audioconvert audioresample volume autodetect
         wasapi wasapi2 directsound jpeg level audioparsers imagefreeze"

echo "== build UxPlay core"
# (re)configure when the build folder is missing or was created in another location
if [ ! -f "$UXPLAY_BUILD/build.ninja" ] || ! grep -q "$(cd ../UxPlay && pwd -W 2>/dev/null || pwd)" "$UXPLAY_BUILD/CMakeCache.txt" 2>/dev/null; then
    rm -rf "$UXPLAY_BUILD"
fi
# strip this machine's folder names from the paths the compiler embeds (assert messages)
ROOT="$(cd .. && pwd -W 2>/dev/null || pwd)"
PREFIX_MAP="-ffile-prefix-map=$ROOT/= -ffile-prefix-map=$(cd .. && pwd)/="
cmake -S ../UxPlay -B "$UXPLAY_BUILD" -G Ninja -DCMAKE_C_FLAGS="$PREFIX_MAP" -DCMAKE_CXX_FLAGS="$PREFIX_MAP" > /dev/null
ninja -C "$UXPLAY_BUILD"

echo "== build GUI"
mkdir -p obj
windres --use-temp-file src/app.rc -O coff -o obj/app.res
SRC="main ui settings receiver reports overlay network hotspot firewall android dlss switch usbdriver util"
for f in $SRC; do
    g++ -O2 -std=c++17 -Wall -Wextra -Wno-missing-field-initializers -Wno-cast-function-type -municode -c "src/$f.cpp" -o "obj/$f.o" &
done
for job in $(jobs -p); do wait "$job"; done
g++ -municode -mwindows -static -static-libgcc -static-libstdc++ $(printf 'obj/%s.o ' $SRC) obj/app.res -o obj/InfiniteMirror.exe \
    -lcomctl32 -lshell32 -lole32 -loleaut32 -luuid -lws2_32 -liphlpapi -lwlanapi -ldxgi -lcomdlg32 -lversion -lwintrust -lcrypt32 \
    -lsetupapi -lnewdev

g++ -std=c++17 -Wall -Wextra tests/test_nx_config.cpp -static -o obj/test_nx_config.exe
obj/test_nx_config.exe

echo "== assemble $DIST"
rm -rf "$DIST"
mkdir -p "$DIST/lib/gstreamer-1.0"
cp obj/InfiniteMirror.exe "$DIST/"
cp "$UXPLAY_BUILD/uxplay.exe" "$DIST/"
files=("$DIST/uxplay.exe")
for p in $PLUGINS; do
    f=/ucrt64/lib/gstreamer-1.0/libgst$p.dll
    if [ -f "$f" ]; then cp "$f" "$DIST/lib/gstreamer-1.0/"; files+=("$f"); else echo "  (plugin $p not installed, skipped)"; fi
done
# every MSYS2 DLL needed by uxplay.exe and the plugins, recursively
ldd "${files[@]}" | awk '/\/ucrt64\/bin\//{print $3}' | sort -u | while read -r dll; do cp -n "$dll" "$DIST/"; done

# AMD FidelityFX (MIT): FSR 3 frame generation DLLs (AMD-signed, downloaded once) and FSR 1 shaders (built in)
FFX=../UxPlay/third_party/fidelityfx
[ -f "$FFX/bin/amd_fidelityfx_loader_dx12.dll" ] || bash "$FFX/fetch.sh"
cp "$FFX"/bin/amd_fidelityfx_loader_dx12.dll "$FFX"/bin/amd_fidelityfx_framegeneration_dx12.dll "$DIST/"
cp "$FFX/docs/license.md" "$DIST/LICENSE-AMD-FidelityFX-MIT.txt"
cp ../UxPlay/third_party/fsr1/license.txt "$DIST/LICENSE-AMD-FSR1-MIT.txt"

# DLSS 5: the bridge to the file each user brings (nothing from NVIDIA is shipped)
cp "$UXPLAY_BUILD/nvngx.dll_dlssnr.dll" "$DIST/"

# Android: adb and scrcpy's server (Apache-2.0, official files, downloaded once)
SCRCPY=../UxPlay/third_party/scrcpy
[ -f "$SCRCPY/bin/scrcpy-server" ] || bash "$SCRCPY/fetch.sh"
mkdir -p "$DIST/adb"
cp "$SCRCPY"/bin/{adb.exe,AdbWinApi.dll,AdbWinUsbApi.dll,scrcpy-server} "$DIST/adb/"
cp "$SCRCPY/bin/LICENSE.txt" "$DIST/LICENSE-scrcpy-Apache2.txt"
cp ../UxPlay/LICENSE "$DIST/LICENSE-UxPlay-GPL3.txt"
cp LEGGIMI.txt uxplay-modifiche.diff "$DIST/"
du -sh "$DIST"
echo "== done"
