#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#

LOCAL_PATH := device/meizu/m86

# Vendor firmware & proprietary files (minimal set: Wi-Fi, BT, MFC, ES705, Modem)
$(call inherit-product-if-exists, vendor/meizu/m86/m86-vendor.mk)

# Screen density (1080x1920 5.7" AMOLED)
PRODUCT_AAPT_CONFIG := normal xhdpi xxhdpi
PRODUCT_AAPT_PREF_CONFIG := xxhdpi

# Force SkiaGL for Mali-T760 (Panfrost OpenGL ES 3.1, no conformant Vulkan)
PRODUCT_VENDOR_PROPERTIES += \
    debug.hwui.renderer=skiagl \
    ro.hardware.egl=mesa \
    ro.hardware.gralloc=minigbm

# Init scripts & fstab
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/init/init.m86.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.m86.rc \
    $(LOCAL_PATH)/init/ueventd.m86.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc \
    $(LOCAL_PATH)/configs/fstab.m86:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.m86

# Overlays
DEVICE_PACKAGE_OVERLAYS += $(LOCAL_PATH)/overlay

# TODO (Bring-up Phase 1):
#   - Mesa Panfrost + minigbm + drm_hwcomposer packages
#   - AIDL health / light / power / vibrator / usb HALs
# TODO (Bring-up Phase 2):
#   - Wi-Fi (brcmfmac) + Bluetooth (btlinux)
#   - Audio (WM8998 + TFA9890 + ES9018K2M)
#   - Video (v4l2_codec2 -> s5p-mfc v9)
#   - Sensors (IIO AIDL HAL) & Camera (libcamera / V4L2 AIDL)
