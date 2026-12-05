PRODUCT_NO_CAMERA := true
TARGET_NO_TELEPHONY := true
$(call inherit-product, $(SRC_TARGET_DIR)/product/generic_no_telephony.mk)

# Bring-up devices can connect over USB before Android displays a prompt.
ifeq ($(TARGET_BUILD_VARIANT),userdebug)
WITH_ADB_INSECURE := true
endif

$(call inherit-product, vendor/lineage/config/common_mobile_full.mk)
$(call inherit-product, vendor/lineage/config/wifionly.mk)
$(call inherit-product, frameworks/native/build/phone-xhdpi-1024-dalvik-heap.mk)
$(call inherit-product, device/jiabo/z1/wifi/wifi.mk)
$(call inherit-product, device/jiabo/z1/fm/fm.mk)

PRODUCT_PACKAGES += android.hardware.bluetooth-service.mt6572 z1-radio-nvram z1-usb-controller
PRODUCT_PACKAGES += Z1FrameworkOverlay Z1SystemUIOverlay
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml

PRODUCT_SOURCE_ROOT_DIRS += -kernel/aic/mt6580 -bootable/deprecated-ota
TARGET_SUPPORTS_32_BIT_APPS := true
TARGET_SUPPORTS_64_BIT_APPS := false
PRODUCT_ENABLE_UFFD_GC := false
PRODUCT_USE_DYNAMIC_PARTITIONS := false
PRODUCT_BUILD_SUPER_PARTITION := false
PRODUCT_BUILD_BOOT_IMAGE := true
PRODUCT_BUILD_RECOVERY_IMAGE := true
PRODUCT_BUILD_CACHE_IMAGE := false
PRODUCT_BUILD_VENDOR_IMAGE := true
USE_SOONG_DEFINED_SYSTEM_IMAGE := false

# Fit the full system in the 1280 MiB ext4 partition with room for adb remount.
# ART can compile SystemUI from the APK on the device.
$(call add-product-dex-preopt-module-config,SystemUI,disable)

# Load the inline network BPF programs on the native ARMv7 debug port.
$(call soong_config_set,jiabo_z1,native_arm32_kernel,true)

# Use the source-built software HALs on this board without a supported TEE.
PRODUCT_PACKAGES += \
    android.hardware.security.keymint-service.nonsecure \
    com.android.hardware.gatekeeper.nonsecure

# The panel scans out through simpledrm. Mali imports minigbm DMA-BUFs.
$(call soong_config_set,minigbm,platform,generic)
PRODUCT_PACKAGES += \
    init_first_stage \
    e2fsck_ramdisk \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.graphics.allocator-service.minigbm \
    mapper.minigbm \
    gralloc.minigbm \
    vulkan.pastel \
    com.android.hardware.audio \
    android.hardware.power-service.example \
    android.hardware.thermal-service.mt6572 \
    android.hardware.health-service.example.z1

$(call inherit-product, hardware/interfaces/audio/aidl/default/audio_effects.mk)

PRODUCT_COPY_FILES += \
    device/jiabo/z1/rootdir/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml

ifneq ($(wildcard vendor/jiabo/z1-gpu/gpu-vendor.mk),)
$(call inherit-product, vendor/jiabo/z1-gpu/gpu-vendor.mk)
PRODUCT_VENDOR_PROPERTIES += ro.hardware.egl=z1mali ro.opengles.version=131072 debug.renderengine.backend=skiaglthreaded
else
PRODUCT_VENDOR_PROPERTIES += ro.hardware.egl=angle
endif

PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.vulkan=pastel \
    ro.hardware.gralloc=minigbm \
    ro.sf.lcd_density=120 \
    vendor.hwc.drm.device=/dev/dri/card0 \
    vendor.hwc.drm.backlight_min=12 \
    ro.vendor.hwc.use_overlay_planes=false

# Load the private vendor Codec2 store when the original libraries are staged.
# The stock bridge uses a debug-build capability, so user builds keep software.
ifneq ($(filter eng userdebug,$(TARGET_BUILD_VARIANT)),)
ifneq ($(wildcard vendor/jiabo/z1-codec/vcodec-vendor.mk),)
$(call inherit-product, vendor/jiabo/z1-codec/vcodec-vendor.mk)
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service.mt6572 \
    mt6572-codec-worker \
    mt6572-encoder-worker \
    z1-codec2-seccomp-ext \
    media_codecs_mt6572
endif
endif

$(call inherit-product-if-exists, vendor/jiabo/z1-ffmpeg/ffmpeg-vendor.mk)

# Use AIDL Codec2 and the framework encoder input surface.
PRODUCT_VENDOR_PROPERTIES += \
    media.c2.hal.selection=aidl \
    debug.stagefright.c2inputsurface=-1

PRODUCT_SYSTEM_PROPERTIES += \
    persist.sys.usb.config=adb \
    lineage.updater.uri=https://ota.fuquan.moe/api/v2/devices/{device}/builds

PRODUCT_COPY_FILES += \
    device/jiabo/z1/rootdir/init.metadata.z1.rc:$(TARGET_COPY_OUT_SYSTEM)/etc/init/00-metadata.z1.rc \
    frameworks/native/data/etc/android.software.app_widgets.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.app_widgets.xml \
    device/jiabo/z1/rootdir/fstab.mt6572:$(TARGET_COPY_OUT_RAMDISK)/fstab.mt6572 \
    device/jiabo/z1/rootdir/fstab.mt6572:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.mt6572 \
    device/jiabo/z1/rootdir/init.health.z1.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.health.z1.rc \
    device/jiabo/z1/rootdir/init.mt6572.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.mt6572.rc \
    device/jiabo/z1/rootdir/ueventd.mt6572.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml

PRODUCT_NAME := lineage_z1
PRODUCT_DEVICE := z1
PRODUCT_BRAND := Jiabo
PRODUCT_MODEL := Z1
PRODUCT_MANUFACTURER := Jiabo
PRODUCT_CHARACTERISTICS := default
PRODUCT_LOCALES := en_US zh_CN
