#!/usr/bin/env python3
"""Read the Camellia Bluetooth address from the phone's factory NVRAM."""

import subprocess
import sys


def main():
    nvram = subprocess.check_output(
        ["debugfs", "-R", "cat /APCFG/APRDEB/BT_Addr", "/dev/disk/by-partlabel/nvdata"],
        stderr=subprocess.DEVNULL,
        timeout=5,
    )
    # MT6631's BT radio record starts with the address in display order.
    address = nvram[:6]
    if len(nvram) != 440 or address[0] & 1 or address == bytes(6):
        raise ValueError("invalid BT_Addr record")
    print(address.hex(":").upper())


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.SubprocessError, ValueError):
        sys.exit("Could not read a valid Camellia Bluetooth address from nvdata")
