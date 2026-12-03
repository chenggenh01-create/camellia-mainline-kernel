#!/bin/bash
set -euo pipefail

if [ "$#" -ne 5 ]; then
    printf 'Usage: %s KERNEL_BUILD BASE_DTB OUTPUT_DTB GPU_BUNDLE WIFI_BUNDLE\n' "$0" >&2
    exit 2
fi

workspace=$(dirname "$(realpath "$0")")
kernel=$(realpath "${CAMELLIA_KERNEL_SOURCE:-$workspace/..}")
build=$(realpath "$1")
base=$(realpath "$2")
output=$(realpath -m "$3")
bundle=$(realpath -m "$4")
wifi_bundle=$(realpath "$5")
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT

grep -Fx CONFIG_OF_OVERLAY=y "$build/.config"
grep -Fx CONFIG_DRM_PANFROST=m "$build/.config"
grep -Fx CONFIG_COMMON_CLK_MT6833_MFGSYS=m "$build/.config"

# The runtime overlay references the regulator phandle in the boot DTB.
dtc -q -@ -I dts -O dtb -o "$scratch/supply.dtbo" "$workspace/camellia-gpu-supply.dts"
fdtoverlay -i "$base" -o "$scratch/base.dtb" "$scratch/supply.dtbo"
cpp -nostdinc -undef -x assembler-with-cpp -I "$kernel/include" "$workspace/camellia-gpu-late.dts" |
    dtc -q -@ -I dts -O dtb -o "$scratch/gpu.dtbo"
fdtoverlay -i "$scratch/base.dtb" -o "$scratch/check.dtb" "$scratch/gpu.dtbo"
test "$(fdtget -t s "$scratch/check.dtb" /soc/gpu@13000000 compatible)" = \
    'mediatek,mt6833-mali arm,mali-valhall-jm'
test "$(fdtget -t x "$scratch/check.dtb" /soc/gpu@13000000 mali-supply)" = \
    "$(fdtget -t x "$scratch/base.dtb" /soc/pwrap@10026000/pmic/regulators/buck_vproc1 phandle)"

cp "$workspace/camellia-gpu-overlay.c" "$scratch/"
printf '%s\n' 'obj-m := camellia-gpu-overlay.o' > "$scratch/Makefile"
python3 - "$scratch" <<'PY'
from pathlib import Path
import sys

scratch = Path(sys.argv[1])
data = (scratch / "gpu.dtbo").read_bytes()
rows = [
    "    " + ", ".join(f"0x{byte:02x}" for byte in data[i:i + 12])
    for i in range(0, len(data), 12)
]
(scratch / "gpu-dtbo.h").write_text(
    "static const unsigned char gpu_dtbo[] = {\n" + ",\n".join(rows) + "\n};\n"
)
PY
make -C "$kernel" O="$build" M="$scratch" ARCH=arm64 LLVM=1 modules

install -d "$bundle"
install -m 0644 "$scratch/camellia-gpu-overlay.ko" \
    "$build/drivers/clk/mediatek/clk-mt6833-mfgcfg.ko" \
    "$build/drivers/gpu/drm/panfrost/panfrost.ko" \
    "$build/drivers/gpu/drm/scheduler/gpu-sched.ko" \
    "$wifi_bundle/"{mtk-pmic-wrap,mfd-core,mt6397,mt6359-regulator}.ko "$bundle/"
install -m 0644 "$scratch/base.dtb" "$output"
