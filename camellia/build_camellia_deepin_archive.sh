#!/bin/bash
set -euo pipefail
workspace=$(realpath "${1:-$(dirname "$0")}")
output=$(realpath -m "$2")
wifi_bundle=${3:-}
power_bundle=${4:-}
speaker_build=${5:-}
keys_build=${6:-}
rotation=${7:-}
screen_power=${8:-}
gpu_bundle=${9:-}
live_apps=${10:-}
if [ -n "$gpu_bundle" ]; then
    gpu_bundle=$(realpath "$gpu_bundle")
fi
if [ -n "$wifi_bundle" ]; then
    wifi_bundle=$(realpath "$wifi_bundle")
fi
if [ -n "$power_bundle" ]; then
    power_bundle=$(realpath "$power_bundle")
fi
if [ -n "$speaker_build" ]; then
    speaker_build=$(realpath "$speaker_build")
fi
if [ -n "$keys_build" ]; then
    keys_build=$(realpath "$keys_build")
fi
kernel=$(realpath "${CAMELLIA_KERNEL_SOURCE:-$(dirname "$(realpath "$0")")/..}")
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
cd "$stage"
mkdir -p root/camellia usr
tar --numeric-owner -xzf "$workspace/alpine-minirootfs-3.23.8-aarch64.tar.gz" -C root
install -m 0755 "$workspace/camellia-deepin-init" root/init
install -D -m 0755 "$workspace/camellia-usb-console" root/usr/local/sbin/camellia-usb-console
install -D -m 0644 "$workspace/focaltech_ts_fw_tianma.bin" root/lib/firmware/focaltech_ts_fw_tianma.bin
install -m 0644 "$workspace/"{20-camellia-fbdev.conf,20-camellia-modesetting.conf,80-camellia-live.conf,camellia-usb-console.service} root/camellia/
if [ -n "$wifi_bundle" ]; then
    cp -a "$wifi_bundle" root/camellia/wifi
    install -m 0755 "$workspace/camellia-wifi-start" root/camellia/wifi/start
    install -m 0644 "$workspace/camellia-wifi.service" root/camellia/
    install -m 0644 "$workspace/wmtlaunch.py" root/camellia/wifi/wmtlaunch.py
    if [ -f "$wifi_bundle/btmtk_stp.ko" ]; then
        install -m 0644 "$workspace/camellia-bt-address.py" root/camellia/wifi/bt-address.py
    fi
    if [ -d "$wifi_bundle/regdb" ]; then
        install -D -m 0644 "$wifi_bundle/regdb/regulatory.db" root/lib/firmware/regulatory.db
        install -D -m 0644 "$wifi_bundle/regdb/regulatory.db.p7s" root/lib/firmware/regulatory.db.p7s
        rm -r root/camellia/wifi/regdb
    fi
fi
if [ -n "$power_bundle" ]; then
    install -d root/camellia/power
    for module in mfd-core mt6360-core mt6360-adc mt6360_charger mt6359-fuel-gauge; do
        install -m 0644 "$power_bundle/$module.ko" root/camellia/power/
        cmp "$power_bundle/$module.ko" "root/camellia/power/$module.ko"
        modinfo -F vermagic "root/camellia/power/$module.ko" >/dev/null
    done
    install -m 0755 "$workspace/camellia-power-start" root/camellia/power/start
    install -m 0644 "$workspace/camellia-power.service" root/camellia/
    if [ -f "$power_bundle/leds-mt6360.ko" ]; then
        install -m 0644 "$power_bundle/leds-mt6360.ko" root/camellia/power/
        install -m 0755 "$workspace/camellia-torch.py" root/camellia/
        install -m 0644 "$workspace/camellia-torch.desktop" root/camellia/
    fi
fi
if [ -n "$speaker_build" ]; then
    install -d root/camellia/speaker
    install -m 0644 "$speaker_build/sound/soc/codecs/"{snd-soc-mt6359,fs1815}.ko \
        "$speaker_build/sound/soc/mediatek/mt8192/mt6833-mt6359.ko" root/camellia/speaker/
    install -m 0755 "$workspace/camellia-speaker-start" root/camellia/speaker/start
    install -m 0644 "$workspace/camellia-speaker.service" root/camellia/
    install -d root/camellia/ucm
    install -m 0644 "$workspace/camellia-ucm/"*.conf root/camellia/ucm/
fi
if [ -n "$keys_build" ]; then
    install -D -m 0644 "$keys_build/drivers/input/keyboard/mtk-pmic-keys.ko" \
        root/camellia/keys/mtk-pmic-keys.ko
    install -m 0644 "$workspace/camellia-keys.service" root/camellia/
fi
if [ "$rotation" = rotation ]; then
    install -m 0644 "$workspace/"{camellia-auto-rotate.py,camellia-auto-rotate.service} root/camellia/
fi
if [ "$screen_power" = screen-off ]; then
    install -m 0644 "$workspace/"{45camellia-display-power,camellia-screen-off.py,camellia-screen-off.service} root/camellia/
    install -m 0644 "$workspace/"{camellia-display-controls.py,camellia-display-controls.service,camellia-display-controls.desktop} root/camellia/
fi
if [ -n "$gpu_bundle" ]; then
    install -d root/camellia/gpu
    install -m 0644 "$gpu_bundle/"*.ko root/camellia/gpu/
    install -m 0755 "$workspace/camellia-gpu-start" root/camellia/gpu/start
    install -m 0644 "$workspace/"{camellia-gpu.service,20-camellia-gpu-modesetting.conf} root/camellia/
fi
if [ "$live_apps" = live-apps ]; then
    install -m 0755 "$workspace/85camellia-desktop-shortcuts" root/camellia/
    install -m 0644 "$workspace/"{camellia-deepin.list,99camellia-live-apt.conf} root/camellia/
fi
aarch64-linux-gnu-gcc -Os -Wall -Wextra -Werror -static -s \
    -Wl,-z,max-page-size=4096 -o root/usr/local/sbin/camellia-direct-iso \
    "$workspace/camellia-direct-iso.c"
aarch64-linux-gnu-gcc -Os -Wall -Wextra -Werror -static -s \
    -Wl,-z,max-page-size=4096 -o root/usr/local/sbin/camellia-persistent-loop \
    "$workspace/camellia-persistent-loop.c"
aarch64-linux-gnu-gcc -Os -ffreestanding -fno-stack-protector -static -nostdlib -s \
    -Wl,-z,max-page-size=4096 -o root/usr/local/sbin/camellia-ovl-opaque \
    "$workspace/camellia-ovl-opaque.c"
install -m 0755 "$workspace/camellia-grow-state" root/usr/local/sbin/camellia-grow-state
sh -n root/usr/local/sbin/camellia-grow-state
sh -n root/init
cc -O2 -o usr/gen_init_cpio "$kernel/usr/gen_init_cpio.c"
bash "$kernel/usr/gen_initramfs.sh" -o "$stage/deepin.cpio" \
    "$stage/root" "$workspace/camellia-alpine-devices.list"
xz -T2 -6 --check=crc32 -c deepin.cpio > "$output"
xz -t "$output"
