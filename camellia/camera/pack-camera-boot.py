#!/usr/bin/env python3
"""Replace the embedded kernel and DTB in a tested Camellia Deepin boot image."""

import argparse
import importlib.util
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("packer", type=Path)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("dtb", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--image", type=Path)
    args = parser.parse_args()
    if args.output.resolve() == args.baseline.resolve():
        parser.error("output must be separate from the baseline")

    spec = importlib.util.spec_from_file_location("pack_mainline_boot", args.packer)
    packer = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(packer)

    raw = args.baseline.read_bytes()
    header = packer.BootHeader(raw)
    previous_kernel, previous_ramdisk, previous_second, previous_dt = header.sections(raw)
    _, payload = packer.load_payload(args.baseline)
    shim, previous_image, _ = packer.split_payload(payload)
    image = args.image.read_bytes() if args.image else previous_image
    dtb = args.dtb.read_bytes()
    shim = packer.patch_shim(bytearray(shim), len(image), len(dtb), packer.align(len(dtb), 16), True)
    payload = packer.build_payload(bytes(shim), image, dtb)
    kernel, compressed_size = packer.make_kernel_slot(payload, len(previous_kernel))
    start = packer.align(header.header_size, header.page_size)
    end = start + header.kernel_size
    if raw[start:end] != previous_kernel or len(kernel) != len(previous_kernel):
        raise ValueError("Unexpected kernel geometry")
    result = raw[:start] + kernel + raw[end:]
    _, ramdisk, second, dt = header.sections(result)
    if (ramdisk, second, dt) != (previous_ramdisk, previous_second, previous_dt):
        raise ValueError("Another boot image section changed")
    args.output.write_bytes(result)
    _, payload = packer.load_payload(args.output)
    _, embedded_image, embedded_dtb = packer.split_payload(payload)
    if (embedded_image, embedded_dtb) != (image, dtb):
        raise ValueError("Embedded kernel or DTB differs from the inputs")
    print(f"Kernel gzip {compressed_size} bytes, embedded DTB {len(dtb)} bytes")


if __name__ == "__main__":
    main()
