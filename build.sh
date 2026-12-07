#!/usr/bin/env bash

# Invoke Android's m with the Z1 product selected, from any working directory.
script_path=$(realpath -- "${BASH_SOURCE[0]}") || exit 1
cd -- "$(dirname -- "$script_path")/../../.." || exit 1

# Keep all Z1 builds in the standard output tree with Android's default Ninja.
unset TOP OUT_DIR OUT_DIR_COMMON_BASE DIST_DIR SOONG_NINJA
source build/envsetup.sh || exit 1
lunch lineage_z1-cp2a-userdebug || exit 1
m -j24 "$@"
