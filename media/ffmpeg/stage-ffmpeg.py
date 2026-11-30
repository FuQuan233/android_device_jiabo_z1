#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the pinned ARMv7 FFmpeg subset and stage it for the Z1 Android build."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess

FFMPEG_TAG = "n8.1.3"
FFMPEG_REV = "1041abdc962f4cc4f394aa8de9dc5236c0c3b9e7"
FAMILIES = {
    "avutil": [],
    "avcodec": ["avutil"],
    "avformat": ["avcodec", "avutil"],
    "swresample": ["avutil"],
    "swscale": ["avutil"],
}
DECODERS = ",".join((
    "vc1", "wmv3", "wmv1", "wmv2", "mjpeg", "msmpeg4v3", "mpeg4", "ape",
    "wmav1", "wmav2", "wmapro", "wmalossless", "adpcm_ima_wav", "adpcm_ms",
    "rv30", "rv40", "cook", "gsm", "gsm_ms",
))


def run(*args, cwd=None, env=None):
    subprocess.run(args, cwd=cwd, env=env, check=True)


def checkout(work, name, url, tag, expected):
    source = work / name
    if not source.exists():
        run("git", "clone", "--depth=1", "--branch", tag, url, source)
    revision = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
    if revision != expected:
        raise SystemExit(f"{source} is at {revision}, expected {expected}")
    return source


def build_vorbis(work, compiler, toolchain, jobs):
    prefix = work / "xiph-armv7"
    dependencies = (
        ("ogg", "v1.3.6", "be05b13e98b048f0b5a0f5fa8ce514d56db5f822"),
        ("vorbis", "v1.3.7", "0657aee69dec8508a0011f47f3b69d7538e9d262"),
    )
    licenses = []
    for name, tag, revision in dependencies:
        source = checkout(work, name, f"https://github.com/xiph/{name}.git", tag, revision)
        build = work / f"{name}-build"
        run("cmake", "-S", source, "-B", build, "-DCMAKE_SYSTEM_NAME=Linux",
            "-DCMAKE_SYSTEM_PROCESSOR=arm", f"-DCMAKE_C_COMPILER={compiler}",
            f"-DCMAKE_AR={toolchain / 'llvm-ar'}", f"-DCMAKE_RANLIB={toolchain / 'llvm-ranlib'}",
            "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
            "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_TESTING=OFF",
            f"-DCMAKE_INSTALL_PREFIX={prefix}", "-DCMAKE_INSTALL_LIBDIR=lib",
            f"-DCMAKE_PREFIX_PATH={prefix}")
        run("cmake", "--build", build, "--parallel", str(jobs))
        run("cmake", "--install", build)
        licenses.append((source / "COPYING", f"COPYING.{name}"))
    return prefix, licenses


def main():
    android = Path(__file__).resolve().parents[5]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("toolchain_bin", type=lambda path: Path(path).resolve(),
                        help="Android NDK LLVM bin folder")
    parser.add_argument("--work-dir", type=lambda path: Path(path).resolve(),
                        default=android / "out/z1-ffmpeg")
    parser.add_argument("-j", type=int, default=min(os.cpu_count() or 1, 24))
    args = parser.parse_args()
    toolchain = args.toolchain_bin
    compiler = toolchain / "armv7a-linux-androideabi29-clang"
    if not compiler.is_file():
        parser.error(f"missing NDK compiler {compiler}")

    work = args.work_dir
    work.mkdir(parents=True, exist_ok=True)
    source = checkout(work, "ffmpeg-8.1.3", "https://github.com/FFmpeg/FFmpeg.git",
                      FFMPEG_TAG, FFMPEG_REV)
    xiph, licenses = build_vorbis(work, compiler, toolchain, args.j)
    ffmpeg_env = dict(os.environ, PKG_CONFIG_PATH="", PKG_CONFIG_LIBDIR=str(xiph / "lib/pkgconfig"))

    build = work / "ffmpeg-armv7"
    install = build / "install"
    build.mkdir(exist_ok=True)
    run(source / "configure", f"--prefix={install}", "--build-suffix=_z1",
        "--target-os=android", "--arch=arm", "--cpu=cortex-a7",
        "--enable-cross-compile", "--enable-neon", "--enable-pic",
        "--enable-shared", "--disable-static", "--disable-symver",
        "--disable-debug", "--disable-doc", "--disable-programs",
        "--disable-avdevice", "--disable-avfilter", "--disable-network",
        "--disable-autodetect", "--disable-everything", "--enable-pthreads",
        f"--cc={compiler}", f"--ar={toolchain / 'llvm-ar'}",
        f"--ranlib={toolchain / 'llvm-ranlib'}",
        f"--nm={toolchain / 'llvm-nm'}", f"--strip={toolchain / 'llvm-strip'}",
        f"--enable-decoder={DECODERS}",
        "--enable-libvorbis", "--pkg-config-flags=--static", "--extra-libs=-lm",
        "--enable-encoder=adpcm_ima_wav,adpcm_ms,libvorbis",
        "--enable-demuxer=asf,ape,avi,rm,wav",
        "--enable-parser=vc1,mjpeg,mpeg4video", cwd=build, env=ffmpeg_env)
    run("make", f"-j{args.j}", cwd=build)
    run("make", "install", cwd=build)

    vendor = android / "vendor/jiabo/z1-ffmpeg"
    lib_dir = vendor / "lib"
    lib_dir.mkdir(parents=True, exist_ok=True)
    shutil.copytree(install / "include", vendor / "include", dirs_exist_ok=True)
    shutil.copyfile(source / "COPYING.LGPLv2.1", vendor / "COPYING.LGPLv2.1")
    for source_license, name in licenses:
        shutil.copyfile(source_license, vendor / name)
    modules = []
    for library, dependencies in FAMILIES.items():
        name = f"lib{library}_z1"
        shutil.copyfile(install / f"lib/{name}.so", lib_dir / f"{name}.so")
        deps = ", ".join(f'"lib{dep}_z1"' for dep in dependencies)
        modules.append(f'''cc_prebuilt_library_shared {{
    name: "{name}",
    licenses: ["jiabo_z1_ffmpeg_license"],
    vendor_available: true,
    compile_multilib: "32",
    srcs: ["lib/{name}.so"],
    export_include_dirs: ["include"],
    shared_libs: [{deps}],
    strip: {{ none: true }},
}}''')

    (vendor / "Android.bp").write_text('''// Generated by stage-ffmpeg.py.
license {
    name: "jiabo_z1_ffmpeg_license",
    package_name: "FFmpeg",
    license_kinds: ["SPDX-license-identifier-LGPL-2.1", "SPDX-license-identifier-BSD-3-Clause"],
    license_text: ["COPYING.LGPLv2.1", "COPYING.ogg", "COPYING.vorbis"],
}

''' + "\n\n".join(modules) + "\n")
    (vendor / "ffmpeg-vendor.mk").write_text(
        "$(call soong_config_set,z1_media,ffmpeg_available,true)\n"
        "PRODUCT_PACKAGES += android.hardware.media.c2-service.z1-software libz1_ffmpeg_extractor\n")
    print(f"Staged FFmpeg {FFMPEG_TAG} at {vendor}")


if __name__ == "__main__":
    main()
