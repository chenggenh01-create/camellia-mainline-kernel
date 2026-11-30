#!/bin/bash
set -euo pipefail

workspace=$(dirname "$(realpath "$0")")
base=$1
output=$2
kernel=$(realpath "${CAMELLIA_KERNEL_SOURCE:-$workspace/..}")
scratch=$(mktemp -d)
trap 'rm -f -- "$scratch/"*.dtb "$scratch/"*.dtbo; rmdir -- "$scratch"' EXIT

dtc -q -@ -I dts -O dtb -o "$scratch/i2c.dtbo" "$workspace/camellia-speaker-i2c.dts"
fdtoverlay -i "$base" -o "$scratch/i2c.dtb" "$scratch/i2c.dtbo"
fdtput -t s "$scratch/i2c.dtb" /__symbols__ speaker_topckgen /soc/clock-controller@10000000
fdtput -t s "$scratch/i2c.dtb" /__symbols__ speaker_apmixed /soc/clock-controller@1000c000

cpp -nostdinc -undef -x assembler-with-cpp -I "$kernel/include" "$workspace/camellia-speaker.dts" |
    dtc -q -@ -I dts -O dtb -o "$scratch/audio.dtbo"
fdtoverlay -i "$scratch/i2c.dtb" -o "$output" "$scratch/audio.dtbo"
fdtput -t s "$output" /chosen bootargs \
    'console=tty0 loglevel=8 ignore_loglevel clk_ignore_unused pd_ignore_unused initramfs_async=0 maxcpus=6 boot=live components=user-setup live-config.username=liveuser live-config.user-default-groups=audio,video,render,input,plugdev,netdev'
test "$(fdtget "$output" /sound model)" = Camellia
test "$(fdtget -t x "$output" /soc/i2c@11f00000/amplifier@34 reg)" = 34
