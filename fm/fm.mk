# The MT6627 DSP patch and coefficients are shared across Z1 units.
z1_fm_firmware := vendor/jiabo/z1-wireless/firmware/mt6627
ifneq ($(wildcard $(z1_fm_firmware)/mt6627_fm_v1_patch.bin),)
PRODUCT_COPY_FILES += \
    $(z1_fm_firmware)/mt6627_fm_v1_patch.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/mt6627/mt6627_fm_v1_patch.bin \
    $(z1_fm_firmware)/mt6627_fm_v1_coeff.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/mt6627/mt6627_fm_v1_coeff.bin
endif

PRODUCT_PACKAGES += FMRadio Z1HeadphoneOverlay

# Keep the board's tuner settings with its boot image.
PRODUCT_COPY_FILES += \
    device/jiabo/z1/fm/fm.prop:$(TARGET_COPY_OUT_RAMDISK)/system/etc/ramdisk/build.prop
