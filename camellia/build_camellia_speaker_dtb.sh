#!/bin/bash
set -euo pipefail

workspace=$(dirname "$(realpath "$0")")
usage() {
    printf 'Usage: %s BASE_DTB OUTPUT_DTB [--keys] [--backlight] [--rotation] [--screen-off] [--90hz]\n' "$0" >&2
    exit 2
}
[ "$#" -ge 2 ] || usage
base=$1
output=$2
shift 2
keys_enabled=false
backlight_enabled=false
rotation_enabled=false
screen_off_enabled=false
refresh_90hz_enabled=false
for option in "$@"; do
    case "$option" in
        --keys) keys_enabled=true ;;
        --backlight) backlight_enabled=true ;;
        --rotation) rotation_enabled=true ;;
        --screen-off) screen_off_enabled=true; backlight_enabled=true ;;
        --90hz) refresh_90hz_enabled=true ;;
        *) usage ;;
    esac
done
kernel=$(realpath "${CAMELLIA_KERNEL_SOURCE:-$workspace/..}")
scratch=$(mktemp -d)
trap 'rm -f -- "$scratch/"*.dtb "$scratch/"*.dtbo; rmdir -- "$scratch"' EXIT

dtc -q -@ -I dts -O dtb -o "$scratch/i2c.dtbo" "$workspace/camellia-speaker-i2c.dts"
fdtoverlay -i "$base" -o "$scratch/i2c.dtb" "$scratch/i2c.dtbo"
fdtput -t s "$scratch/i2c.dtb" /__symbols__ speaker_topckgen /soc/clock-controller@10000000
fdtput -t s "$scratch/i2c.dtb" /__symbols__ speaker_apmixed /soc/clock-controller@1000c000

cpp -nostdinc -undef -x assembler-with-cpp -I "$kernel/include" "$workspace/camellia-speaker.dts" |
    dtc -q -@ -I dts -O dtb -o "$scratch/audio.dtbo"
overlays=("$scratch/audio.dtbo")
if "$keys_enabled"; then
    cpp -nostdinc -undef -x assembler-with-cpp -I "$kernel/include" "$workspace/camellia-keys.dts" |
        dtc -q -@ -I dts -O dtb -o "$scratch/keys.dtbo"
    overlays+=("$scratch/keys.dtbo")
fi
if "$backlight_enabled"; then
    dtc -q -@ -I dts -O dtb -o "$scratch/backlight.dtbo" "$workspace/camellia-backlight.dts"
    overlays+=("$scratch/backlight.dtbo")
fi
if "$rotation_enabled"; then
    dtc -q -@ -I dts -O dtb -o "$scratch/rotation.dtbo" "$workspace/camellia-rotation.dts"
    overlays+=("$scratch/rotation.dtbo")
fi
if "$screen_off_enabled"; then
    dtc -q -@ -I dts -O dtb -o "$scratch/screen-off.dtbo" "$workspace/camellia-screen-off.dts"
    overlays+=("$scratch/screen-off.dtbo")
fi
if "$refresh_90hz_enabled"; then
    dtc -q -@ -I dts -O dtb -o "$scratch/refresh-90hz.dtbo" "$workspace/camellia-refresh-90hz.dts"
    overlays+=("$scratch/refresh-90hz.dtbo")
fi
fdtoverlay -i "$scratch/i2c.dtb" -o "$output" "${overlays[@]}"
if "$keys_enabled"; then
    keys=/soc/pwrap@10026000/pmic/keys
    test "$(fdtget -l "$output" "$keys")" = $'power\nhome'
    test "$(fdtget -t x "$output" "$keys/power" linux,keycodes)" = 74
    test "$(fdtget -t x "$output" "$keys/home" linux,keycodes)" = 73
    test "$(fdtget -t x "$output" /soc/keypad@10010000 linux,keymap)" = 72
fi
if "$backlight_enabled"; then
    backlight=/soc/i2c@11f00000/backlight@36
    test "$(fdtget -t x "$output" "$backlight" reg)" = 36
    test "$(fdtget "$output" "$backlight" compatible)" = xiaomi,camellia-lm3697
fi
if "$screen_off_enabled"; then
    test "$(fdtget -t x "$output" /chosen/framebuffer@7ba10000 backlight)" = \
        "$(fdtget -t x "$output" "$backlight" phandle)"
fi
if "$rotation_enabled"; then
    sensor=/soc/spi@11012000/accelerometer@0
    test "$(fdtget -t s "$output" "$sensor" compatible)" = invensense,icm40607
    test "$(fdtget -t s "$output" "$sensor" mount-matrix)" = '1 0 0 0 1 0 0 0 1'
fi
if "$refresh_90hz_enabled"; then
    test "$(fdtget -t x "$output" /chosen/framebuffer@7ba10000 xiaomi,dsi-handoff)" = \
        "$(fdtget -t x "$output" /soc/dsi@14013000 phandle)"
fi
fdtput -t s "$output" /chosen bootargs \
    'console=tty0 loglevel=8 ignore_loglevel clk_ignore_unused pd_ignore_unused initramfs_async=0 maxcpus=8 boot=live components=user-setup live-config.username=liveuser live-config.user-default-groups=audio,video,render,input,plugdev,netdev'
test "$(fdtget "$output" /sound model)" = Camellia
test "$(fdtget -t x "$output" /soc/i2c@11f00000/amplifier@34 reg)" = 34
