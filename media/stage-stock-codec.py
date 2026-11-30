#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Stage the verified 32-bit stock Z1 codec libraries from an extracted system/lib."""

import argparse
import hashlib
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stock_lib_directory", type=Path)
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    android = here.parents[3]
    vendor = android / "vendor/jiabo/z1-codec"
    sources = []
    for entry in (here / "stock-codec.sha256").read_text().splitlines():
        expected, name = entry.split()
        source = args.stock_lib_directory / name
        if not source.is_file() or hashlib.sha256(source.read_bytes()).hexdigest() != expected:
            parser.error(f"missing or mismatched stock library {source}")
        sources.append(source)

    vendor.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=vendor) as directory:
        staging = Path(directory)
        properties = ["// Generated from verified stock Z1 libraries.", "soong_namespace {}"]
        modules = []
        for source in sources:
            shutil.copyfile(source, staging / source.name)
            module = f"z1-codec-{source.stem}"
            modules.append(module)
            properties.append(f"""
cc_prebuilt_library_shared {{
    name: "{module}",
    stem: "{source.stem}",
    srcs: ["proprietary/{source.name}"],
    vendor: true,
    compile_multilib: "32",
    relative_install_path: "mt6572-codec",
    strip: {{ none: true }},
    check_elf_files: false,
}}
""")
        (staging / "Android.bp").write_text("\n".join(properties))
        (staging / "vcodec-vendor.mk").write_text(
            "PRODUCT_SOONG_NAMESPACES += vendor/jiabo/z1-codec\n"
            "PRODUCT_PACKAGES += " + " ".join(modules) + "\n"
        )
        proprietary = vendor / "proprietary"
        proprietary.mkdir(exist_ok=True)
        for source in sources:
            (staging / source.name).replace(proprietary / source.name)
        (staging / "Android.bp").replace(vendor / "Android.bp")
        (staging / "vcodec-vendor.mk").replace(vendor / "vcodec-vendor.mk")


if __name__ == "__main__":
    main()
