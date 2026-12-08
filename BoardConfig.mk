TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv7-a-neon
TARGET_CPU_VARIANT := cortex-a7
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_BOARD_PLATFORM := mt6572
TARGET_BOOTLOADER_BOARD_NAME := J72_Z1
TARGET_NO_BOOTLOADER := true
TARGET_NO_RECOVERY := false
TARGET_RECOVERY_FSTAB := device/jiabo/z1/rootdir/recovery.fstab
AB_OTA_UPDATER := false
BOARD_OTA_USE_TWRP_UPDATER := true

# The stock LK loads a v0 image with MediaTek KERNEL and ROOTFS subheaders.
BOARD_BOOT_HEADER_VERSION := 0
BOARD_KERNEL_BASE := 0x10000000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_KERNEL_IMAGE_NAME := zImage
BOARD_KERNEL_APPEND_DTBS := mediatek/mt6572-jiabo-z1.dtb
BOARD_MKBOOTIMG_ARGS := --kernel_offset 0x00008000 --ramdisk_offset 0x01000000 \
    --second_offset 0x00f00000 --tags_offset 0x00000100
BOARD_CUSTOM_BOOTIMG_MK := device/jiabo/z1/boot/bootimg.mk
# Keep the MediaTek subheaders emitted by the device's boot image packer in OTA builds.
BOARD_COPY_BOOT_IMAGE_TO_TARGET_FILES := true

TARGET_KERNEL_SOURCE := kernel/aic/mt6580
TARGET_KERNEL_ARCH := arm
TARGET_KERNEL_CONFIG := jiabo_z1_defconfig jiabo_z1_android17.config
MERGE_ALL_KERNEL_CONFIGS_AT_ONCE := true
TARGET_KERNEL_CLANG_PATH := $(abspath prebuilts/clang/host/linux-x86/clang-r547379)
TARGET_KERNEL_LIBC_SYSROOT_USE := host
TARGET_KERNEL_MIXED_MODE := false
# The first MiB of DRAM belongs to the firmware on Z1.
TARGET_KERNEL_ADDITIONAL_FLAGS := -j24 TEXT_OFFSET=0x00108000
# Use the host XZ Utils for the ARM filter in Kbuild's zImage compressor.
BOARD_KERNEL_XZ := /usr/bin/xz
TARGET_KERNEL_ADDITIONAL_FLAGS += XZ=$(BOARD_KERNEL_XZ)

# Z1 eMMC GPT layout.
BOARD_BOOTIMAGE_PARTITION_SIZE := 33554432
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 33554432
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 1342177280
BOARD_VENDORIMAGE_PARTITION_SIZE := 201326592
BOARD_CACHEIMAGE_PARTITION_SIZE := 35651584
BOARD_USERDATAIMAGE_PARTITION_SIZE := 2187198464
BOARD_FLASH_BLOCK_SIZE := 131072
# The stock partition table has no metadata partition.
BOARD_ROOT_EXTRA_FOLDERS += metadata
TARGET_USERIMAGES_USE_EXT4 := true
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_SYSTEMIMAGE_EXTFS_INODE_COUNT := 16384
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_COPY_OUT_VENDOR := vendor
TARGET_COPY_OUT_PRODUCT := system/product
TARGET_COPY_OUT_SYSTEM_EXT := system/system_ext
BOARD_AVB_ENABLE := false
DEVICE_MANIFEST_FILE := device/jiabo/z1/manifest.xml
DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE += device/jiabo/z1/framework_compatibility_matrix.xml
BOARD_SEPOLICY_DIRS += device/jiabo/z1/sepolicy/vendor
BOARD_SEPOLICY_M4DEFS += jiabo_z1_twrp=true
$(call soong_config_set,jiabo_z1,permissive_recovery,true)

BOARD_WPA_SUPPLICANT_DRIVER := NL80211
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_mt6572
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true
WIFI_HAL_INTERFACE_COMBINATIONS := {{{STA}, 1}}
WIFI_DRIVER_STATE_CTRL_PARAM := "/dev/wmtWifi"
WIFI_DRIVER_STATE_ON := "1"
WIFI_DRIVER_STATE_OFF := "0"

BUILD_BROKEN_NINJA_USES_ENV_VARS += GOGC GOMEMLIMIT

# The shared checkout still evaluates TWRP's Soong plugins for ROM products.
BUILD_BROKEN_PLUGIN_VALIDATION += \
    soong-libaosprecovery_defaults \
    soong-libminuitwrp_defaults \
    soong-libguitwrp_defaults
TW_THEME := watch_mdpi
TARGET_SCREEN_WIDTH := 240
TARGET_SCREEN_HEIGHT := 320
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888
TW_EXTRA_LANGUAGES := true
TW_DEFAULT_LANGUAGE := zh_CN
TW_BRIGHTNESS_PATH := /sys/class/backlight/backlight/brightness
TW_MAX_BRIGHTNESS := 255
TW_DEFAULT_BRIGHTNESS := 128
TW_CUSTOM_BATTERY_PATH := /sys/class/power_supply/mt6323-battery
TW_USE_LEGACY_BATTERY_SERVICES := true
TW_NO_HAPTICS := true
TW_NO_LEGACY_PROPS := true
TW_EXCLUDE_DEFAULT_USB_INIT := true
TW_SKIP_ADDITIONAL_FSTAB := true
TW_EXCLUDE_MTP := true
TW_EXCLUDE_APEX := true
TW_EXCLUDE_TWRPAPP := true
TW_EXCLUDE_NANO := true
TW_EXCLUDE_BASH := true
TW_EXCLUDE_PYTHON := true
TW_NO_EXFAT := true
TW_INCLUDE_NTFS_3G := false
include vendor/twrp/config/BoardConfigSoong.mk

BOARD_RECOVERY_IMAGE_PREPARE = \
    cp device/jiabo/z1/recovery/init.rc $(TARGET_RECOVERY_ROOT_OUT)/system/etc/init/hw/init.rc && \
    cp device/jiabo/z1/recovery/usb-controller.sh $(TARGET_RECOVERY_ROOT_OUT)/system/bin/z1-recovery-usb-controller && \
    ln -sf /proc/mounts $(TARGET_RECOVERY_ROOT_OUT)/system/etc/mtab && \
    sed -i -e 's/^ro\.secure=.*/ro.secure=0/' -e '/^ro\.adb\.secure\.recovery=/d' \
        $(TARGET_RECOVERY_ROOT_OUT)/prop.default && \
    printf '%s\n' 'ro.adb.secure.recovery=0' >> $(TARGET_RECOVERY_ROOT_OUT)/prop.default
