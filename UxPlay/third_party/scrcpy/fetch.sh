#!/bin/sh
# Downloads the official scrcpy 5.2 package and keeps what Infinite Mirror uses: the server that runs on the
# phone (unmodified, Apache-2.0) and adb. The version must match SCRCPY_VERSION in renderers/scrcpy_proto.h.
set -e
cd "$(dirname "$0")"
files="adb.exe AdbWinApi.dll AdbWinUsbApi.dll scrcpy-server LICENSE.txt"
dir=scrcpy-win64-v5.2
zip=$dir.zip
if [ ! -f bin/scrcpy-server ]; then
  mkdir -p bin
  curl -fsSL --retry 5 --retry-delay 3 --retry-all-errors -o "bin/$zip" "https://github.com/Genymobile/scrcpy/releases/download/v5.2/$zip"
  echo "f5f70ed1f7fa09577f1b6d79743623bfd52f325c5e4d3c37eec6771d8234e0fa  bin/$zip" | sha256sum -c
  for f in $files; do bsdtar -xf "bin/$zip" -C bin --strip-components 1 "$dir/$f"; done
  rm "bin/$zip"
fi
sha256sum -c <<'SUMS'
850de62ff164027a78f23f4ff3e38b1c0b697d84b3271e72f27c345aac02bb5a  bin/adb.exe
440711d973a1bec0aa50ba6cc9092c6b20fcc9cabbd96774630ef1eaa3f93e9f  bin/AdbWinApi.dll
fbdd4b8e9646df7c8bfbefae742727feb0ec23a364c33885de62dab86af902a5  bin/AdbWinUsbApi.dll
24c077cb675b72adfa759e9d46a561585201a999fba172e196de85c71aae7e56  bin/scrcpy-server
SUMS
