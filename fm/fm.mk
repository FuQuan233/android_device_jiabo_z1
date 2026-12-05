# The MT6627 DSP patch and coefficients are shared across Z1 units.
z1_fm_firmware := vendor/jiabo/z1-wireless/firmware/mt6627
ifneq ($(wildcard $(z1_fm_firmware)/mt6627_fm_v1_patch.bin),)
PRODUCT_COPY_FILES += \
    $(z1_fm_firmware)/mt6627_fm_v1_patch.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/mt6627/mt6627_fm_v1_patch.bin \
    $(z1_fm_firmware)/mt6627_fm_v1_coeff.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/mt6627/mt6627_fm_v1_coeff.bin
endif

PRODUCT_PACKAGES += FMRadio Z1HeadphoneOverlay

# Publish the tuner settings through the Android property build rules.
PRODUCT_SYSTEM_PROPERTIES += \
    ro.fm.chip=26151 \
    ro.fm.band=1 \
    ro.fm.low_band=875 \
    ro.fm.high_band=1080 \
    ro.fm.seek_space=1 \
    ro.fm.max_scan_num=40
