$(call inherit-product-if-exists, vendor/jiabo/z1-wireless/wireless-vendor.mk)

PRODUCT_PACKAGES += \
    Z1NetworkStackOverlay \
    android.hardware.wifi-service \
    libwifi-hal-mt6572 \
    mt6572-wmt-dispatcher \
    wpa_supplicant \
    wpa_cli

PRODUCT_VENDOR_PROPERTIES += wifi.interface=wlan0

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml \
    device/jiabo/z1/wifi/vendor_hal.xml:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/vendor_hals/mt6572.xml \
    device/jiabo/z1/wifi/wpa_supplicant.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant.conf \
    device/jiabo/z1/wifi/wpa_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant_overlay.conf \
    device/jiabo/z1/wifi/init.mt6572.wifi.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.mt6572.wifi.rc \
    external/wireless-regdb/regulatory.db:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db \
    external/wireless-regdb/regulatory.db.p7s:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db.p7s
