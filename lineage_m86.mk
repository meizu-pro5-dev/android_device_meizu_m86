#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)
$(call inherit-product, vendor/lineage/config/common_full_phone.mk)

$(call inherit-product, device/meizu/m86/device.mk)

PRODUCT_NAME := lineage_m86
PRODUCT_DEVICE := m86
PRODUCT_BRAND := Meizu
PRODUCT_MODEL := PRO 5
PRODUCT_MANUFACTURER := Meizu
