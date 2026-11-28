#!/bin/bash
# Surgical -j2 rebuild for nvservices -> stratosphere_core.romfs -> loader.kip -> mesosphere.bin
# Usage:
#   WSL_ATMOS_DIR=/home/horizon-port/Atmosphere WIN_OUT=/path/to/out ./scripts/surgical_build_nv.sh
set -e
source /etc/profile.d/devkit-env.sh

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
WSL_DEST="${WSL_ATMOS_DIR:-$HOME/horizon-port/Atmosphere}"
WIN_OUT="${WIN_OUT:-$REPO_ROOT/out}"
WIN_SRC="${WIN_SRC:-$REPO_ROOT/Atmosphere}"

if [ ! -f "$WIN_SRC/stratosphere/nvservices/source/nvservices_font_ttf.inc" ]; then
    echo "ERROR: Missing nvservices_font_ttf.inc! Run scripts/generate_font_inc.py first (BYOF)." >&2
    exit 1
fi

echo "=== [1/4] Syncing nvservices sources ==="
for f in nvservices_hal.cpp nvservices_hid.cpp nvservices_main.cpp nvservices_ipc.cpp nvservices_hal.hpp nvservices_hid.hpp nvservices_ipc.hpp; do
    cp "$WIN_SRC/stratosphere/nvservices/source/$f" "$WSL_DEST/stratosphere/nvservices/source/"
    sed -i 's/\r$//' "$WSL_DEST/stratosphere/nvservices/source/$f"
done
cp "$WIN_SRC/stratosphere/nvservices/source/nvservices_font_ttf.inc" "$WSL_DEST/stratosphere/nvservices/source/"
cp "$WIN_SRC/stratosphere/nvservices/nvservices.json" "$WSL_DEST/stratosphere/nvservices/"
sed -i 's/\r$//' "$WSL_DEST/stratosphere/nvservices/nvservices.json"

echo "=== [2/4] Rebuilding nvservices -> nvservices.nso -> exefs.nsp (-j2) ==="
rm -rf "$WSL_DEST/stratosphere/nvservices/out"
rm -f "$WSL_DEST/stratosphere/nvservices/build/qualcomm_sm8250_arm64_armv8a/release/nvservices_"*.o
make -j2 -C "$WSL_DEST/stratosphere/nvservices" qualcomm_sm8250_release
cp "$WSL_DEST/stratosphere/nvservices/out/qualcomm_sm8250_arm64_armv8a/release/nvservices.nso" "$WIN_OUT/atmosphere/contents/0100000000000019/exefs/main"
/opt/devkitpro/tools/bin/npdmtool "$WSL_DEST/stratosphere/nvservices/nvservices.json" "$WIN_OUT/atmosphere/contents/0100000000000019/exefs/main.npdm"
/opt/devkitpro/tools/bin/build_pfs0 "$WIN_OUT/atmosphere/contents/0100000000000019/exefs" "$WIN_OUT/atmosphere/contents/0100000000000019/exefs.nsp"
cp "$WIN_OUT/atmosphere/contents/0100000000000019/exefs.nsp" "$WIN_OUT/romfs_core_staging/atmosphere/contents/0100000000000019/exefs.nsp"
cp "$WIN_OUT/atmosphere/contents/0100000000000019/exefs.nsp" "$WIN_OUT/stratosphere/nvservices.nsp"

echo "=== [3/4] Building stratosphere_core.romfs -> loader.kip (-j2) ==="
/opt/devkitpro/tools/bin/build_romfs "$WIN_OUT/romfs_core_staging" "$WIN_OUT/atmosphere/stratosphere_core.romfs"
rm -rf "$WSL_DEST/stratosphere/loader/out"
rm -f "$WSL_DEST/stratosphere/loader/build/qualcomm_sm8250_arm64_armv8a/release/stratosphere_romfs_data.o"
make -j2 -C "$WSL_DEST/stratosphere/loader" qualcomm_sm8250_release
cp "$WSL_DEST/stratosphere/loader/out/qualcomm_sm8250_arm64_armv8a/release/loader.kip" "$WIN_OUT/stratosphere/loader.kip"

echo "=== [4/4] Packing mesosphere.bin with NEW loader.kip + existing KIPs ==="
mkdir -p "$WSL_DEST/out"
python3 "$WSL_DEST/mesosphere/build_mesosphere.py" \
    "$WSL_DEST/mesosphere/kernel_ldr/out/qualcomm_sm8250_arm64_armv8a/release/kernel_ldr.bin" \
    "$WSL_DEST/mesosphere/kernel/out/qualcomm_sm8250_arm64_armv8a/release/kernel.bin" \
    "$WSL_DEST/out/mesosphere.bin" \
    "$WIN_OUT/stratosphere/loader.kip" \
    "$WIN_OUT/stratosphere/sm.kip" \
    "$WIN_OUT/stratosphere/pm.kip" \
    "$WIN_OUT/stratosphere/boot.kip" \
    "$WIN_OUT/stratosphere/spl.kip" \
    "$WIN_OUT/stratosphere/fs.kip"
cp "$WSL_DEST/out/mesosphere.bin" "$WIN_OUT/mesosphere.bin"
echo "SURGICAL NV BUILD DONE"
