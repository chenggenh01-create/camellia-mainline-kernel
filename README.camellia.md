# Camellia mainline kernel

Linux 6.18.0-rc1 for the Xiaomi Redmi Note 10 5G / POCO M3 Pro 5G
(`camellia`, MediaTek MT6833). The source baseline comes from
[MT6833-Mainline/linux-mt6833 at e1f1db0](https://github.com/MT6833-Mainline/linux-mt6833/commit/e1f1db0c92b6bc235a24c62f7bac72108c89fcd2).

The Deepin Live test image booted with six CPUs and a working display,
FT8722 touchscreen and USB serial console. The onboard Wi-Fi scanned,
associated, obtained a DHCP lease and reached an HTTPS endpoint. The test
image enabled Wi-Fi after the desktop display manager started.

## Build the kernel and modules

Build on a Linux filesystem that supports case-sensitive paths and symlinks.
Use Clang/LLVM and the standard Linux kernel build dependencies.

```sh
build="$(pwd)/out"
make O="$build" ARCH=arm64 LLVM=1 camellia_deepin_defconfig
make O="$build" ARCH=arm64 LLVM=1 -j"$(nproc)" Image modules
make O="$build" ARCH=arm64 LLVM=1 M="$PWD/camellia-connectivity/conn" \
  -j"$(nproc)" MTK_COMBO_CHIP=SOC2_1X1 WLAN_CHIP_ID=6833 \
  CONFIG_MTK_COMBO_WIFI_HIF=axi CONFIG_MTK_PLATFORM=mt6833 \
  TARGET_BUILD_VARIANT=userdebug CONFIG_MTK_COMBO_WIFI=m \
  MTK_WLAN_SERVICE=yes MTK_ANDROID_WMT=y MTK_ANDROID_EMI=y modules
```

The committed configuration removes the local path to the earlier built-in
initramfs. The hardware-tested Android boot image loaded the Deepin initramfs
separately. `camellia/camellia-deepin-wifi-test6.dts` is the textual form of
the embedded device tree. Its `/chosen` initrd addresses describe that
test image and must be set to match the initramfs used for a new boot image.

`camellia/` contains the device tree overlays and Deepin Live integration
sources. `camellia-connectivity/` contains the Wi-Fi driver source based on
[Dodaskot/a22x-mainline at 1348376](https://github.com/Dodaskot/a22x-mainline/tree/134837651f2c4b2ae2206c354cb3ae3dcc5c1cfb),
with the Camellia and Linux 6.18 changes applied.

An actual phone boot also needs a device-specific boot shim, the Deepin Live
userspace and the hardware firmware. Obtain the touchscreen and MediaTek
connectivity firmware from the device's matching vendor firmware. The
repository contains source files and excludes the ROM, ISO and build outputs.
