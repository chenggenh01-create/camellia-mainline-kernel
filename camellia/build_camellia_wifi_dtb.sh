#!/bin/bash
set -euo pipefail

workspace=$(dirname "$(realpath "$0")")
base=$1
output=$2
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cp "$base" "$scratch/base.dtb"
base="$scratch/base.dtb"
if ! fdtget -p "$base" /__symbols__ >/dev/null 2>&1; then
    fdtput -c "$base" /__symbols__
fi

set_symbol() {
    local label=$1 path=$2 handle=$3
    if ! fdtget "$base" "$path" phandle >/dev/null 2>&1; then
        fdtput -t x "$base" "$path" phandle "$handle"
    fi
    fdtput -t s "$base" /__symbols__ "$label" "$path"
}

pmic=/soc/pwrap@10026000/pmic
set_symbol wifi_infra /soc/clock-controller@10001000 100
set_symbol wifi_pinctrl /soc/pinctrl 101
set_symbol wifi_pmic "$pmic" 102
set_symbol wifi_vcn18 "$pmic/regulators/ldo_vcn18" 103
set_symbol wifi_vcn13 "$pmic/regulators/ldo_vcn13" 104
set_symbol wifi_vcn33_1_bt "$pmic/regulators/ldo_vcn33_1_bt" 105
set_symbol wifi_vcn33_1_wifi "$pmic/regulators/ldo_vcn33_1_wifi" 106
set_symbol wifi_vcn33_2_wifi "$pmic/regulators/ldo_vcn33_2_wifi" 107
dtc -q -@ -I dts -O dtb -o "$scratch/wifi.dtbo" "$workspace/camellia-wifi.dts"
dtc -q -@ -I dts -O dtb -o "$scratch/vcn33.dtbo" "$workspace/camellia-wifi-vcn33.dts"
fdtoverlay -i "$base" -o "$output" "$scratch/wifi.dtbo" "$scratch/vcn33.dtbo"
