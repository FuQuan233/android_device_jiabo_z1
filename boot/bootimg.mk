ifeq ($(BUILDING_BOOT_IMAGE),true)
z1_boot_packer := device/jiabo/z1/boot/pack.py
z1_kernel_obj := $(TARGET_OUT_INTERMEDIATES)/KERNEL_OBJ
z1_kernel_image := $(z1_kernel_obj)/arch/arm/boot/$(BOARD_KERNEL_IMAGE_NAME)

# Track build inputs in Ninja as well as in Kbuild. Documentation and
# self-tests do not participate in this kernel build.
z1_kernel_sources := $(shell git -C $(TARGET_KERNEL_SOURCE) ls-files -co --exclude-standard -- . ':!Documentation' ':!tools/testing')
z1_kernel_deleted := $(shell git -C $(TARGET_KERNEL_SOURCE) ls-files --deleted)
$(z1_kernel_image): $(addprefix $(TARGET_KERNEL_SOURCE)/,$(filter-out $(z1_kernel_deleted),$(z1_kernel_sources))) device/jiabo/z1/BoardConfig.mk

$(INSTALLED_BOOTIMAGE_TARGET): PRIVATE_Z1_PACK := $(z1_boot_packer)
$(INSTALLED_BOOTIMAGE_TARGET): PRIVATE_Z1_SYSTEM_MAP := $(z1_kernel_obj)/System.map
$(INSTALLED_BOOTIMAGE_TARGET): $(INSTALLED_KERNEL_TARGET) $(INSTALLED_RAMDISK_TARGET) $(MKBOOTIMG) $(z1_boot_packer) device/jiabo/z1/BoardConfig.mk
	$(call pretty,"Target Z1 boot image: $@")
	$(hide) python3 $(PRIVATE_Z1_PACK) $(MKBOOTIMG) $(INSTALLED_KERNEL_TARGET) $(INSTALLED_RAMDISK_TARGET) \
	    $(PRIVATE_Z1_SYSTEM_MAP) $(BOARD_BOOTIMAGE_PARTITION_SIZE) $@ \
	    --header_version $(BOARD_BOOT_HEADER_VERSION) --base $(BOARD_KERNEL_BASE) \
	    --pagesize $(BOARD_KERNEL_PAGESIZE) $(BOARD_MKBOOTIMG_ARGS)

$(call declare-container-license-metadata,$(INSTALLED_BOOTIMAGE_TARGET),SPDX-license-identifier-GPL-2.0-only SPDX-license-identifier-Apache-2.0,restricted notice,$(BUILD_SYSTEM)/LINUX_KERNEL_COPYING build/soong/licenses/LICENSE,"Boot Image",boot)
$(call declare-container-license-deps,$(INSTALLED_BOOTIMAGE_TARGET),$(INSTALLED_KERNEL_TARGET) $(INSTALLED_RAMDISK_TARGET),$(PRODUCT_OUT)/:/)
UNMOUNTED_NOTICE_VENDOR_DEPS += $(INSTALLED_BOOTIMAGE_TARGET)

ifneq ($(INSTALLED_RECOVERYIMAGE_TARGET),)
# Recovery's relink rule otherwise treats its source libraries as order-only.
$(TARGET_RECOVERY_ROOT_OUT)/relink_libraries-timestamp: $(TARGET_OUT_SHARED_LIBRARIES)/libminuitwrp.so
$(INTERNAL_RECOVERY_RAMDISK_FILES_TIMESTAMP): device/jiabo/z1/recovery/init.rc device/jiabo/z1/recovery/usb-controller.sh
$(INSTALLED_RECOVERYIMAGE_TARGET): PRIVATE_Z1_PACK := $(z1_boot_packer)
$(INSTALLED_RECOVERYIMAGE_TARGET): PRIVATE_Z1_SYSTEM_MAP := $(z1_kernel_obj)/System.map
$(INSTALLED_RECOVERYIMAGE_TARGET): PRIVATE_Z1_RECOVERY_RAMDISK := $(recovery_ramdisk)
$(INSTALLED_RECOVERYIMAGE_TARGET): $(recoveryimage-deps) $(z1_boot_packer) device/jiabo/z1/BoardConfig.mk
	$(call pretty,"Target Z1 recovery image: $@")
	$(hide) python3 $(PRIVATE_Z1_PACK) $(MKBOOTIMG) $(INSTALLED_KERNEL_TARGET) $(PRIVATE_Z1_RECOVERY_RAMDISK) \
	    $(PRIVATE_Z1_SYSTEM_MAP) $(BOARD_RECOVERYIMAGE_PARTITION_SIZE) $@ --recovery \
	    --header_version $(BOARD_BOOT_HEADER_VERSION) --base $(BOARD_KERNEL_BASE) \
	    --pagesize $(BOARD_KERNEL_PAGESIZE) $(BOARD_MKBOOTIMG_ARGS)
endif
endif
