#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#

# Pure AIDL FCM 202604: prevent base_vendor.mk from pulling legacy HIDL CAS@1.2
# (which overrides com.android.hardware.cas and fails check_vintf_all) or OMX@1.0
# when PRODUCT_SHIPPING_API_LEVEL := 22 (must be set before full_base_telephony.mk).
TARGET_REQUIRES_HIDL_CAS_HAL := false
TARGET_SUPPORTS_OMX_SERVICE := false

# Inherit dual-ABI (64-bit + 32-bit) core product configuration
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)

# Phase 1 userdebug bring-up: keep ro.debuggable=1 and ro.adb.secure=0
# (LineageOS common.mk sets PRODUCT_NOT_DEBUGGABLE_IN_USERDEBUG unless WITH_ADB_INSECURE is defined)
WITH_ADB_INSECURE := true

# Inherit LineageOS phone configuration
$(call inherit-product, vendor/lineage/config/common_full_phone.mk)

# Inherit Meizu PRO 5 device configuration
$(call inherit-product, device/meizu/m86/device.mk)

# Screen & Boot Animation (5.7" 1080x1920 AMOLED, xxhdpi 480 dpi)
TARGET_SCREEN_HEIGHT := 1920
TARGET_SCREEN_WIDTH := 1080
TARGET_BOOTANIMATION_HALF_RES := true

PRODUCT_NAME := lineage_m86
PRODUCT_DEVICE := m86
PRODUCT_BRAND := Meizu
PRODUCT_MODEL := PRO 5
PRODUCT_MANUFACTURER := Meizu

PRODUCT_GMS_CLIENTID_BASE := android-meizu
