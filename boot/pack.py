#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

import argparse
import struct
import subprocess
import tempfile
from pathlib import Path


def prepend_mtk_header(path, name, payload):
    header = struct.pack("<II32s", 0x58881688, len(payload), name).ljust(512, b"\xff")
    path.write_bytes(header + payload)


def main():
    parser = argparse.ArgumentParser(description="Package a Z1 boot image for the stock LK.")
    parser.add_argument("mkbootimg", type=Path)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("ramdisk", type=Path)
    parser.add_argument("system_map", type=Path)
    parser.add_argument("partition_size", type=lambda value: int(value, 0))
    parser.add_argument("output", type=Path)
    parser.add_argument("--recovery", action="store_true")
    parser.add_argument("--base", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--second_offset", type=lambda value: int(value, 0), required=True)
    args, mkbootimg_args = parser.parse_known_args()

    if "c0108000 T _text" not in args.system_map.read_text().splitlines():
        parser.error("Z1 kernel must be linked with TEXT_OFFSET=0x00108000")

    kernel = args.kernel.read_bytes()
    magic, start, end = struct.unpack_from("<III", kernel, 0x24)
    dtb_offset = end - start
    if magic != 0x016F2818 or dtb_offset < 0x30 or kernel[dtb_offset:dtb_offset + 4] != b"\xd0\x0d\xfe\xed":
        parser.error("expected an ARM zImage with the Z1 DTB appended")
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temporary:
        work = Path(temporary)
        ramdisk_name = b"RECOVERY" if args.recovery else b"ROOTFS"
        prepend_mtk_header(work / "kernel", b"KERNEL", kernel)
        prepend_mtk_header(work / "ramdisk", ramdisk_name, args.ramdisk.read_bytes())
        image = work / "boot.img"
        subprocess.run(
            [str(args.mkbootimg), "--kernel", str(work / "kernel"),
             "--ramdisk", str(work / "ramdisk"), "--output", str(image),
             "--base", hex(args.base), *mkbootimg_args],
            check=True,
        )
        # New mkbootimg leaves second_addr zero when there is no second stage.
        with image.open("r+b") as stream:
            stream.seek(28)
            stream.write(struct.pack("<I", args.base + args.second_offset))
        if image.stat().st_size > args.partition_size:
            parser.error(f"boot image is {image.stat().st_size} bytes, partition is {args.partition_size}")
        image.replace(args.output)


if __name__ == "__main__":
    main()
