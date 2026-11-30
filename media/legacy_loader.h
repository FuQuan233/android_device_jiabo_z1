/* SPDX-License-Identifier: Apache-2.0 */
#ifndef Z1_LEGACY_CODEC_LOADER_H
#define Z1_LEGACY_CODEC_LOADER_H

#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>

#define Z1_CODEC_LIBDIR "/vendor/lib/mt6572-codec"

/* The workers link the compatibility bridge globally. Load original
 * dependencies by absolute path because Android init uses secure exec.
 */
static inline void *load_legacy_codec(void)
{
    if (!dlopen("/vendor/lib/libz1_vcodec_bridge.so", RTLD_NOW | RTLD_GLOBAL)) {
        fprintf(stderr, "MT6572 codec bridge: %s\n", dlerror());
        return NULL;
    }
    static const char *const names[] = {
        "libstdc++.so", "liblog.so", "libcutils.so", "libz.so",
        "libgccdemangle.so", "libaed.so", "libcorkscrew.so",
        "libutils.so", "libbinder.so", "libsched.so", "libm4u.so",
        "libvcodec_oal.so", "libvcodec_utility.so", "libh264dec_customize.so",
        "libvcodecdrv.so",
    };
    void *driver = NULL;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[128];
        snprintf(path, sizeof(path), "%s/%s", Z1_CODEC_LIBDIR, names[i]);
        driver = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
        if (!driver) {
            fprintf(stderr, "MT6572 codec dependency %s: %s\n", path, dlerror());
            return NULL;
        }
    }
    return driver;
}

#endif
