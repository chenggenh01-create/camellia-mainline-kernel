# Camellia mainline kernel

Linux 7.4-rc5 for the Xiaomi Redmi Note 10 5G / POCO M3 Pro 5G
(`camellia`, MediaTek MT6833). This branch merges
[upstream Linux v7.4-rc5](https://github.com/torvalds/linux/tree/v7.4-rc5)
with the Camellia port based on
[MT6833-Mainline/linux-mt6833 at e1f1db0](https://github.com/MT6833-Mainline/linux-mt6833/commit/e1f1db0c92b6bc235a24c62f7bac72108c89fcd2).
The phone test results below were recorded on the Linux 6.18.0-rc1 port.

The Deepin Live test image booted with six CPUs and a working display,
FT8722 touchscreen and USB serial console. The onboard Wi-Fi scanned,
associated, obtained a DHCP lease and reached an HTTPS endpoint. The test
image enabled Wi-Fi after the desktop display manager started.

The power update adds the MT6359 battery gauge and MT6360 USB charger.
The tested image reported battery capacity, voltage and current in Deepin.
Unplugging and reconnecting USB updated both the taskbar and Control Center.
The driver preserves the bootloader's charging settings. Deepin 25
uses the `Mains` power-supply type to monitor external power, so the Camellia
overlay reports its USB input as `Mains` for that desktop version.

Deepin Live also supports the internal speaker on the tested FS1815 revision
`0x0012` variant. Playback uses the MT6833 AFE and MT6359 line output. ALSA
UCM exposes the internal speaker as a PipeWire output. The tested phone played
a clear test tone, and the amplifier powered down when the playback stream
closed.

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
separately. `camellia/camellia-deepin-power4.dts` is the textual form of
the device tree in the latest tested image. Its `/chosen` initrd addresses
must be set to match the initramfs used for a new boot image.

To package power support in the Deepin initramfs, pass a directory containing
`mfd-core.ko`, `mt6360-core.ko`, `mt6360-adc.ko`,
`mt6360_charger.ko`, and `mt6359-fuel-gauge.ko` from the same kernel build
as the fourth argument to `camellia/build_camellia_deepin_archive.sh`.
The first three arguments are the workspace, output archive and Wi-Fi bundle.
The workspace also needs the Alpine aarch64 minirootfs and matching
touchscreen firmware named in the script.

For the rear flashlight, add `leds-mt6360.ko` from
`$build/drivers/leds/flash/` to the power bundle. Apply the flashlight
overlay to the boot DTB after adding the MT6360 power node. Here
`$boot_dtb` is the path to the prepared boot DTB.

```sh
cpp -nostdinc -undef -x assembler-with-cpp -I include camellia/camellia-torch.dts |
  dtc -q -@ -I dts -O dtb -o "$build/camellia-torch.dtbo"
fdtoverlay -i "$boot_dtb" -o "$build/camellia-with-torch.dtb" "$build/camellia-torch.dtbo"
```

Use `camellia-with-torch.dtb` when packaging the boot image. The Flashlight
app requires GTK 3 and `python3-gi`. The `live-apps` archive option adds a
desktop shortcut. Both LED channels default to off and the desktop switch
was verified on the phone.

### Rear camera on Deepin

The QTech OV48B rear main camera sends RAW10 from SENINF3 through camera
mux 6 to CAMSV4. The V4L2 driver exposes 1000×750 YUYV video and the
Camera app provides a preview and saves JPEG photos. The front camera
has not been tested.

After building the kernel and modules, run the camera build script with
the prepared Deepin boot DTB compiled with symbols. It needs the PMIC
VCAMIO regulator, the I²C and clock labels from the Deepin overlays, and
the simple framebuffer node. The receiver overlay gives simpledrm a
reference to the MMSYS clocks shared with the camera so the physical
display can continue scanning out when the camera goes idle.

```sh
bash camellia/camera/build-camera.sh "$build" "$boot_dtb" "$build/camera"
```

Package the boot image with `$build/camera/camellia-camera.dtb` and the
matching kernel. Copy the `$build/camera` directory onto Deepin and run
`sudo sh install-camera.sh` from that directory. The service loads the
modules at boot and creates `/dev/camellia-rear-camera` for members of
the `video` group. The app requires GTK 3, `python3-gi` and FFmpeg.

For speaker support, pass the kernel build directory as the fifth argument
to the archive script. It includes the three speaker modules and the ALSA
UCM profile. Build the speaker DTB from the power4 device tree:

```sh
dtc -q -I dts -O dtb -o "$build/camellia-power4.dtb" camellia/camellia-deepin-power4.dts
camellia/build_camellia_speaker_dtb.sh "$build/camellia-power4.dtb" "$build/camellia-speaker.dtb"
```

Set the speaker DTB's initrd addresses to match the new archive. Its boot
arguments enable the Deepin Live user setup before LightDM autologin.
The AFE adaptation draws on the A22x work linked below. The FS1815
initialization follows the music preset from the
[Xiaomi Camellia vendor kernel](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/4b6c276ac99cad51bf4d0bd6ea12a32847403b42/sound/soc/mediatek/fs1815n).

For the physical buttons, add `--keys` to the DTB command and pass the kernel
build directory as the sixth argument to the archive script. The MT6359 handles
power and volume up, and the MT6833 keypad handles volume down. All three
buttons were verified on the phone in Deepin Live.

Add `--backlight` to the DTB command for the LM3697 display variant. The
Camellia kernel configuration enables the driver at boot. It preserves the
firmware's panel settings and exposes brightness through Linux's backlight
class. The Deepin Control Center slider was verified on the phone.

For automatic rotation, add `--rotation` to the DTB command and pass
`rotation` as the seventh archive argument. The kernel exposes the SPI
ICM-40607 accelerometer through IIO. The Deepin image needs
`iio-sensor-proxy` and `python3-dbus`. A user service reads the sensor
orientation and applies it through Deepin's Display1 interface. Xorg uses
the modesetting driver on simpledrm. Portrait, both landscape directions,
touch alignment and hardware brightness were verified on the phone.

For screen blanking, add `--screen-off` to the DTB command and pass
`screen-off` as the eighth archive argument, after `rotation`. The DTB
option includes the LM3697 overlay and links its backlight to simpledrm.
The Deepin image needs GTK 3, `python3-gi`, `python3-dbus`, `xset` and
`libXss.so.1`. The Display Controls window switches automatic rotation
and screen blanking independently. With blanking enabled, X11 idle time
triggers screen-off after 60 seconds on USB power or battery. Selecting
Lock Screen from the power menu blanks the display separately from the
idle setting. A short power-button press wakes the lock screen.

Add `--90hz` to the DTB command to enable the 90 Hz boot mode. The
simpledrm driver checks the bootloader's DSI timings and changes the
vertical front porch at a frame boundary. On the tested phone, DSI frame
completion and Deepin's 1080 × 2400 mode both reported 90 Hz after a reboot.

For Mali-G57 acceleration, build the kernel and modules with
`camellia_deepin_defconfig`. Add `--keys --rotation --screen-off` to the
speaker DTB command. The following command prepares the GPU boot DTB and module bundle.

```sh
camellia/build_camellia_gpu.sh "$build" "$build/camellia-speaker.dtb" \
  "$build/camellia-gpu.dtb" "$build/gpu-bundle" "$wifi_bundle"
```

Here `wifi_bundle` points to the same bundle used for the Deepin archive.
Pass the GPU bundle as the ninth argument to
`camellia/build_camellia_deepin_archive.sh` and use the generated
`camellia-gpu.dtb` for the boot image. The Live service applies the GPU
overlay after loading the PMIC regulator driver. Xorg enables glamor with
Mesa Panfrost. Direct OpenGL acceleration was verified on the phone.
Panfrost scales the GPU between 390, 596 and 700 MHz using the
`simple_ondemand` governor. The MFG clock switches to the 218.4 MHz
reference during PLL rate changes. On the tested phone, sustained OpenGL
rendering raised the GPU to 700 MHz and it returned to 390 MHz at idle.

For a persistent Live root, apply `camellia/camellia-persistent-ufs.dts`
as an overlay to the boot DTB before preparing the GPU bundle. Pass
`camellia.persistence=<UUID>,<offset-GiB>,<size-GiB>` in the boot arguments
to select an existing ext4 volume inside `userdata`. For example, the
tested 8 GiB layout uses `camellia.persistence=<UUID>,63,8`. The shorter
`camellia.persistence=<UUID>` form selects the original 4 GiB layout at
offset 48 GiB. Use the UUID and range of the volume provisioned on the
phone. The volume must contain `upper` and `work` directories. The
initramfs checks the partition capacity, ISO size and volume UUID before
mounting it. If the preceding persistent boot did not complete, the next boot
uses a temporary write layer. The `.boot-in-progress` marker in the
persistence volume must be cleared before retrying a failed boot.

For the tested 32 GiB layout, keep the source configuration at offset
63 GiB with an 8 GiB size. Add
`camellia.persistence-expand=<userdata-PARTUUID>,<new-ext4-UUID>` to select
the expanded volume. Use a new UUID for the ext4 copy. The helper
checks the partition identity and size and requires all destination
extents to be empty before copying. It checks and grows the copy before
assigning its new UUID. Later boots use that UUID to find the copy.
The original 8 GiB volume remains available as a fallback.

Add `camellia.defer-wireless` to start wireless 60 seconds after the
service starts. Pass `live-apps` as the tenth archive argument to include
the Deepin package source and create desktop shortcuts for system apps.
With persistence and the GPU bundle enabled, GPU initialization waits 50
seconds before LightDM starts. This gives other boot services time to settle
while still enabling Xorg glamor for the first desktop session.

The Camellia kernel configuration enables POSIX message queues so systemd
can mount `/dev/mqueue` for Deepin's Lastore backend. On the tested phone,
memory integrity tests also found errors in the physical address range
`0xa7000000` through `0xa9ffffff`. Apply the RAM reservation overlay after
preparing the boot DTB and use the resulting DTB when packaging the image.

```sh
dtc -q -@ -I dts -O dtb -o "$build/camellia-ram-reservation.dtbo" \
  camellia/camellia-ram-reservation.dts
fdtoverlay -i "$build/camellia-gpu.dtb" -o "$build/camellia-gpu-reserved.dtb" \
  "$build/camellia-ram-reservation.dtbo"
```

Deepin also stores the KWin effects mode per user. If window animations
are disabled, run the following as the logged-in desktop user to select
full OpenGL effects and check the compositor renderer.

```sh
dde-dconfig set -a org.kde.kwin -r org.kde.kwin.compositing -k user_type -v 1
busctl --user call org.kde.KWin /KWin org.kde.KWin supportInformation
```

The tested X11 session reported active OpenGL compositing and `Mali-G57
(Panfrost)` as the renderer. Deepin saves the setting in the persistent
volume when one is mounted.

For the Deepin App Store package `netease.cloud.music.otohime` (NetEase
Cloud Music), an application-specific software rendering option resolved
repeated Chromium GPU subprocess failures in version `3.1.41.2`. Copy the
package's `entries/applications/open-orpheus.desktop` into
`~/.local/share/applications/open-orpheus.desktop` under the desktop user's
home directory and set its `Exec` line to the following.

```ini
Exec=/opt/apps/netease.cloud.music.otohime/files/open-orpheus --disable-gpu --disable-gpu-compositing
```

The package files live under `/opt/apps/netease.cloud.music.otohime/`.
If the desktop shortcut points to a missing system launcher, point it to
the per-user copy. KWin continues to use Panfrost for desktop compositing.

`camellia/` contains the device tree overlays and Deepin Live integration
sources. `camellia-connectivity/` contains the Wi-Fi driver source based on
[Dodaskot/a22x-mainline at 1348376](https://github.com/Dodaskot/a22x-mainline/tree/134837651f2c4b2ae2206c354cb3ae3dcc5c1cfb),
with the Camellia and Linux 6.18 changes applied.

An actual phone boot also needs a device-specific boot shim, the Deepin Live
userspace and the hardware firmware. Obtain the touchscreen and MediaTek
connectivity firmware from the device's matching vendor firmware. The
repository contains source files and excludes the ROM, ISO and build outputs.
