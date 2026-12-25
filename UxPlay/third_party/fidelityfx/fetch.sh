#!/bin/sh
# Downloads the AMD-signed FSR frame generation DLLs (SDK 2.4.0) next to this script.
set -e
cd "$(dirname "$0")"
mkdir -p bin
base=https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX/signedbin
for f in amd_fidelityfx_loader_dx12.dll amd_fidelityfx_framegeneration_dx12.dll; do
  [ -f "bin/$f" ] || curl -fsSL --retry 5 --retry-delay 3 --retry-all-errors -o "bin/$f" "$base/$f"
done
sha256sum -c <<'EOF'
e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb  bin/amd_fidelityfx_loader_dx12.dll
e6843252f58b0341a0d80f6a20bc0d840643ee95bc48c22cac08745344577bb6  bin/amd_fidelityfx_framegeneration_dx12.dll
EOF
