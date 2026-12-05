#!/bin/bash
set -euo pipefail

if [ "$#" -ne 3 ]; then
    echo "Usage: $0 KERNEL_BUILD BASE_BOOT_DTB OUTPUT_DIR" >&2
    exit 2
fi

sources=$(dirname "$(realpath "$0")")
kernel=$(realpath "$sources/../..")
build=$(realpath "$1")
base_dtb=$(realpath "$2")
output=$(realpath -m "$3")
mkdir -p "$output/modules"

# These labels point to nodes already present in the prepared Deepin DTB.
for symbol in wifi_pinctrl wifi_infra i2c_w speaker_topckgen; do
    fdtget -t s "$base_dtb" /__symbols__ "$symbol" >/dev/null
done
vcamio=/soc/pwrap@10026000/pmic/regulators/ldo_vcamio
fdtget -t s "$base_dtb" "$vcamio" regulator-name >/dev/null
prepared_dtb=$(mktemp)
trap 'rm -f -- "$prepared_dtb"' EXIT
cp "$base_dtb" "$prepared_dtb"
fdtput -t s "$prepared_dtb" /__symbols__ camera_vcamio "$vcamio"
for overlay in camellia-camera-probe camellia-receiver-probe; do
    clang -E -P -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
        -I "$kernel/include" "$sources/$overlay.dts" |
        dtc -q -@ -I dts -O dtb -o "$output/$overlay.dtbo"
done
fdtoverlay -i "$prepared_dtb" -o "$output/camellia-camera.dtb" \
    "$output/camellia-camera-probe.dtbo" "$output/camellia-receiver-probe.dtbo"

make -C "$build" ARCH=arm64 LLVM=1 M="$sources" modules
media="$build/drivers/media"
for module in "$media/mc/mc.ko" "$media/v4l2-core/videodev.ko" \
    "$media/common/videobuf2/"videobuf2-{common,memops,v4l2,vmalloc}.ko \
    "$sources/"camellia-{receiver-probe,camera-probe,camera-video}.ko; do
    llvm-strip --strip-debug -o "$output/modules/${module##*/}" "$module"
done
cp "$sources/"{camellia-camera.py,camellia-camera-load,camellia-camera.service,camellia-camera.desktop,install-camera.sh} "$output/"
