#!/bin/sh
set -eu

bundle=$(dirname "$(realpath "$0")")
release=$(uname -r)
test -d /proc/device-tree/soc/camera-receiver@1a004000
for module in "$bundle"/modules/*.ko; do
    vermagic=$(modinfo -F vermagic "$module")
    if [ "${vermagic%% *}" != "$release" ]; then
        printf 'Module %s does not match kernel %s\n' "$module" "$release" >&2
        exit 1
    fi
done

install -d -m 0755 "/usr/local/lib/camellia-camera/$release"
install -m 0644 "$bundle"/modules/*.ko "/usr/local/lib/camellia-camera/$release/"
install -D -m 0755 "$bundle/camellia-camera.py" /usr/local/bin/camellia-camera
install -D -m 0755 "$bundle/camellia-camera-load" /usr/local/libexec/camellia-camera-load
install -D -m 0644 "$bundle/camellia-camera.service" /etc/systemd/system/camellia-camera.service
install -D -m 0644 "$bundle/camellia-camera.desktop" /usr/local/share/applications/camellia-camera.desktop
systemctl daemon-reload
systemctl enable --now camellia-camera.service
