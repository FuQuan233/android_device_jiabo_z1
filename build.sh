#!/usr/bin/env bash

# Invoke Android's m with the Z1 product selected, from any working directory.
script_path=$(realpath -- "${BASH_SOURCE[0]}") || exit 1
cd -- "$(dirname -- "$script_path")/../../.." || exit 1

# Keep all Z1 builds in the standard output tree with Android's default Ninja.
unset TOP OUT_DIR OUT_DIR_COMMON_BASE DIST_DIR SOONG_NINJA
# Keep Soong's analysis heap within the development machine's memory budget.
export GOGC="${GOGC:-55}"
export GOMEMLIMIT="${GOMEMLIMIT:-23GiB}"
source build/envsetup.sh || exit 1
lunch lineage_z1-cp2a-userdebug || exit 1
# Leave RAM for concurrent Java and R8 jobs. A caller's -j can override this.
m -j16 "$@"
