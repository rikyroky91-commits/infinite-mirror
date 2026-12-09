#!/bin/sh
# Downloads the AMD-signed FSR frame generation DLLs (SDK 2.4.0) next to this script.
set -e
cd "$(dirname "$0")"
mkdir -p bin
base=https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX/signedbin
for f in amd_fidelityfx_loader_dx12.dll amd_fidelityfx_framegeneration_dx12.dll; do
  [ -f "bin/$f" ] || curl -fsSL -o "bin/$f" "$base/$f"
done
