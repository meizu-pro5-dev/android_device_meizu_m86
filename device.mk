#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#
# Meizu PRO 5 (m86 / Exynos 7420) — Android 17 (LineageOS 24.0 cp2a) Device Configuration
#

LOCAL_PATH := device/meizu/m86

# Non-A/B partition configuration
$(call inherit-product, $(SRC_TARGET_DIR)/product/non_ab_device.mk)

# Shipped with Android 5.1 (API 22); keeps pure FBE v2 valid without mandatory metadata_encryption
PRODUCT_SHIPPING_API_LEVEL := 22

# Dalvik / ART heap configuration for 4 GiB RAM (without this ART defaults to 16 MiB growth limit -> SystemUI OOM)
$(call inherit-product, frameworks/native/build/phone-xhdpi-4096-dalvik-heap.mk)

# Mainline 6.6.144-m86-a17 kernel (Clang 18 + LLD RELR, non-GKI); keep full FCM 202604 HAL VINTF
# enforcement while skipping kernel-config matrix check (FCM 202604 expects 6.18 GKI).
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# Vendor firmware & Mesa3D Panfrost GLES 3.1 + panvk-v5 Vulkan 1.3 (arm64 + arm)
$(call inherit-product, vendor/meizu/m86/m86-vendor.mk)
$(call inherit-product-if-exists, vendor/meizu/m86/mesa/mesa.mk)

# Soong namespaces
PRODUCT_SOONG_NAMESPACES += \
    $(LOCAL_PATH) \
    external/v4l2_codec2 \
    hardware/google/interfaces \
    hardware/google/pixel \
    hardware/google/pixel/pixelstats \
    hardware/google/pixel/power-libperfmgr \
    hardware/google/pixel/thermal \
    vendor/meizu/m86 \
    vendor/meizu/m86/mesa

# Screen density (1080x1920 5.7" AMOLED, 420 dpi / xxhdpi assets)
PRODUCT_AAPT_CONFIG := normal
PRODUCT_AAPT_PREF_CONFIG := xxhdpi

# Runtime Resource Overlays (vendor RROs)
PRODUCT_PACKAGES += \
    M86FrameworksOverlay \
    M86TetheringOverlay \
    M86SystemUIOverlay \
    M86WifiOverlay \
    M86SettingsOverlay \
    M86LineageSdkOverlay \
    M86LineageSettingsProviderOverlay \
    M86SimpleDeviceConfigOverlay \
    M86ImsOverlay \
    M86TelephonyImsOverlay \
    M86CarrierConfigOverlay

# Speed profile services to reduce RAM & storage footprint, and speed-compile hot UI/IME apps
PRODUCT_SYSTEM_SERVER_COMPILER_FILTER := speed-profile
PRODUCT_USE_PROFILE_FOR_BOOT_IMAGE := true
PRODUCT_DEXPREOPT_SPEED_APPS += \
    SystemUI \
    Launcher3QuickStep \
    TrebuchetQuickStep \
    LatinIME

# Init scripts, ueventd, and fstab
# Install fstab.m86 into BOTH first-stage ramdisk (/fstab.m86) and /vendor/etc/fstab.m86
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/fstab.m86:$(TARGET_COPY_OUT_RAMDISK)/fstab.m86 \
    $(LOCAL_PATH)/configs/fstab.m86:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.m86 \
    $(LOCAL_PATH)/init/init.m86.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.m86.rc \
    $(LOCAL_PATH)/init/init.m86.power.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.m86.power.rc \
    $(LOCAL_PATH)/init/init.m86.usb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.m86.usb.rc \
    $(LOCAL_PATH)/init/init.m86.tee.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.m86.tee.rc \
    $(LOCAL_PATH)/init/init.m86.modem.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.m86.modem.rc \
    $(LOCAL_PATH)/init/ueventd.m86.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc

# Unified native vendor identity tool (reads private slots 0/1/2 for serial, Wi-Fi MAC, BT BDADDR)
PRODUCT_PACKAGES += \
    m86-identity

# Task profiles override (keep SurfaceFlinger & RenderEngine on foreground cpuset,
# and stub SCHED_QOS_* profiles queried by Pixel power-libperfmgr on non-Pixel kernels)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/task_profiles.json:$(TARGET_COPY_OUT_VENDOR)/etc/task_profiles.json

# Input keylayouts & touchscreen IDC
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/keylayout/gpio-keys.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/gpio-keys.kl \
    $(LOCAL_PATH)/configs/keylayout/fpc1155-mback.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/fpc1155-mback.kl \
    $(LOCAL_PATH)/configs/keylayout/uinput-fpc.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/uinput-fpc.kl \
    $(LOCAL_PATH)/configs/idc/Meizu_PRO_5_ST_FTS.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/Meizu_PRO_5_ST_FTS.idc

# Graphics: minigbm (AIDL IAllocator V3 + native mapper@5.0 + CrOS gralloc0 for Mesa u_gralloc) + drm_hwcomposer (AIDL HWC3 V5)
# + custom PRO 5 AIDL IMemtrack V1 (Panfrost panfrost_meminfo).
# Mesa3D Panfrost EGL/GLES3.1 + panvk-v5 Vulkan 1.3 libraries are pulled in by vendor/meizu/m86/mesa/mesa.mk.
PRODUCT_PACKAGES += \
    android.hardware.graphics.allocator-service.minigbm \
    mapper.minigbm \
    gralloc.minigbm \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.memtrack-service.m86 \
    libdrm

# Native Android 17 DisplayDeviceConfig (S6E3FA3 calibrated brightness curve, HBM & auto-brightness)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/display/display_id_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/displayconfig/display_id_0.xml

# Health (AIDL IHealth V5 + charger mode + Lineage ChargingControl AIDL HAL)
PRODUCT_PACKAGES += \
    android.hardware.health-service.example \
    vendor.lineage.health-service.default

# Power (Pixel AIDL IPower V7 + libperfmgr + ADPF tuned for PRO 5 policy0/policy4 topology)
# plus custom PRO 5 AIDL IPowerStats V2 (cpuidle/devfreq/S2R + BQ27532 energy meter)
PRODUCT_PACKAGES += \
    android.hardware.power-service.pixel-libperfmgr \
    android.hardware.power.stats-service.m86

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/power/powerhint.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json

# Thermal (Pixel AIDL IThermal V3 + netlink trip notifications + thermal_symlinks)
PRODUCT_PACKAGES += \
    android.hardware.thermal-service.pixel \
    pixelatoms-cpp \
    thermal_symlinks

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/thermal/thermal_info_config.json:$(TARGET_COPY_OUT_VENDOR)/etc/thermal_info_config.json

PRODUCT_VENDOR_PROPERTIES += \
    persist.vendor.enable.thermal.genl=true

# Sensors (AOSP AIDL ISensors MultiHAL + PRO 5 IIO sub-HAL: m86-cwmcu, isl29125, pa12203001)
PRODUCT_PACKAGES += \
    android.hardware.sensors-service.multihal \
    sensors.m86-iio \
    hals.conf.m86

# USB (custom PRO 5 Type-C AIDL IUsb V4 over FUSB302 /sys/class/typec)
PRODUCT_PACKAGES += \
    android.hardware.usb-service.m86

# Light (custom PRO 5 AIDL ILights V2: m86-panel backlight + m86:white:breath LED)
PRODUCT_PACKAGES += \
    android.hardware.light-service.m86

# Vibrator (custom PRO 5 AIDL IVibrator V2: drv260x EV_FF FF_RUMBLE)
PRODUCT_PACKAGES += \
    android.hardware.vibrator-service.m86

# Lineage Touch AIDL HAL (IKeyDisabler over FPC1155 mBack capacitive Back key)
PRODUCT_PACKAGES += \
    vendor.lineage.touch-service.m86

# KeyMint (Hybrid pure-AIDL V4 + TrustZone HAT verifier), TEE Gatekeeper (07061000.tlbin),
# and Class 3 STRONG Fingerprint HAL (FPC1150B 0401.tlbin + 0702.tlbin Secure SPI4 + mBack)
PRODUCT_PACKAGES += \
    android.hardware.security.keymint-service.m86 \
    android.hardware.gatekeeper-service.m86 \
    android.hardware.biometrics.fingerprint-service.m86

# Audio (Meizu PRO 5 ALSA + ES9018K2M Hi-Fi 2.0 AIDL HAL & Settings UI)
PRODUCT_PACKAGES += \
    android.hardware.audio.service-aidl.m86 \
    android.hardware.audio.effect.service-aidl.m86 \
    m86-audio-vendor-ext \
    libbundleaidl \
    libdownmixaidl \
    libdynamicsprocessingaidl \
    libhapticgeneratoraidl \
    libloudnessenhanceraidl \
    libpreprocessingaidl \
    libreverbaidl \
    libvisualizeraidl \
    aidl_audio_set_configurations_bfbs \
    aidl_default_audio_set_configurations_json \
    aidl_audio_set_scenarios_bfbs \
    aidl_default_audio_set_scenarios_json \
    hfp_codec_capabilities_xml \
    M86Parts \
    privapp-permissions-m86parts.xml

# System-owned props (must live in /system/build.prop so init, not vendor_init, sets them under Enforcing)
PRODUCT_SYSTEM_PROPERTIES += \
    ro.audio.ihaladaptervendorextension_enabled=true \
    ro.sf.blurs_are_expensive=0 \
    persist.vendor.recovery_update=false

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/audio/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    $(LOCAL_PATH)/configs/audio/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml \
    frameworks/av/services/audiopolicy/config/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml \
    frameworks/av/services/audiopolicy/config/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/usb_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/usb_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration_7_0.xml

# Media / Codec2 (Exynos 7420 s5p-mfc v9 pure-AIDL V4L2 Codec2 + software fallback)
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service.m86 \
    libc2plugin_store \
    m86_c2_test

PRODUCT_VENDOR_PROPERTIES += \
    media.c2.hal.selection=aidl

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/media/media_codecs.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs.xml \
    $(LOCAL_PATH)/configs/media/media_codecs_c2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_c2.xml \
    $(LOCAL_PATH)/configs/media/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml \
    $(LOCAL_PATH)/configs/media/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_vendor.xml \
    $(LOCAL_PATH)/configs/seccomp/android.hardware.media.c2-extended-seccomp_policy:$(TARGET_COPY_OUT_VENDOR)/etc/seccomp_policy/android.hardware.media.c2-extended-seccomp_policy

# Camera (Sony IMX230 rear + OmniVision OV5670 front + LM3644 flash, pure-AIDL ICameraProvider)
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-service.m86 \
    Aperture \
    m86_cam_test

# DRM (ClearKey AIDL)
PRODUCT_PACKAGES += \
    android.hardware.drm-service.clearkey

# Wi-Fi (BCM43455 PCIe via brcmfmac + standard nl80211)
PRODUCT_PACKAGES += \
    android.hardware.wifi-service \
    libwifi-hal-m86 \
    wpa_supplicant \
    hostapd \
    libwpa_client \
    wificond

# Standard nl80211 wpa_supplicant config, vendor HAL descriptor, and signed regdb
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/wifi/wpa_supplicant.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant.conf \
    $(LOCAL_PATH)/configs/wifi/wpa_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant_overlay.conf \
    $(LOCAL_PATH)/configs/wifi/p2p_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/p2p_supplicant_overlay.conf \
    $(LOCAL_PATH)/configs/wifi/vendor_hals/m86.xml:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/vendor_hals/m86.xml \
    $(LOCAL_PATH)/configs/wifi/regulatory.db:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db \
    $(LOCAL_PATH)/configs/wifi/regulatory.db.p7s:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db.p7s

# Bluetooth (BCM43455 serdev UART4 -> btlinux AIDL IBluetoothHci V1)
PRODUCT_PACKAGES += \
    android.hardware.bluetooth-service.default

# NFC (NXP PN547/PN65T NCI 1.0 over /dev/pn544 -> NXP AIDL INfc V1 + com.android.nfcservices APEX)
PRODUCT_PACKAGES += \
    android.hardware.nfc-service.nxp \
    com.android.nfc_extras

# Cellular Baseband & Pure-AIDL V5 IRadio HAL (Shannon 333 via m86-cpboot +
# m86-rfsd + Flyme 8 libsitril.so + libsitril_compat_shim +
# android.hardware.radio-service.m86).
# LineageOS already provides /product/etc/apns-conf.xml (6,900 APNs).
PRODUCT_PACKAGES += \
    m86-cpboot \
    m86-net-tune \
    m86-rfsd \
    libsitril_compat_shim \
    android.hardware.radio-service.m86

# VoLTE / IMS (native Android 17 ImsService + VINTF Stable AIDL to Shannon 333 AIMS)
PRODUCT_PACKAGES += \
    M86ImsService \
    privapp-permissions-m86ims.xml

# Hardware GPS / GNSS (Broadcom BCM47531 via Flyme 8 gpsd + libgps_compat_shim +
# pure-AIDL V4 android.hardware.gnss-service.m86; auto-installs init.m86.gps.rc & VINTF fragment)
PRODUCT_PACKAGES += \
    libgps_compat_shim \
    android.hardware.gnss-service.m86 \
    m86_gps_xml \
    m86_gps_conf

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/nfc/libnfc-nci.conf:$(TARGET_COPY_OUT_VENDOR)/etc/libnfc-nci.conf \
    $(LOCAL_PATH)/configs/nfc/libnfc-nxp.conf:$(TARGET_COPY_OUT_VENDOR)/etc/libnfc-nxp.conf

# Hardware feature permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/handheld_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/handheld_core_hardware.xml \
    frameworks/native/data/etc/android.hardware.camera.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml \
    frameworks/native/data/etc/android.hardware.camera.autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.autofocus.xml \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash-autofocus.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.fingerprint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.fingerprint.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml \
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml \
    frameworks/native/data/etc/android.hardware.telephony.gsm.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.gsm.xml \
    frameworks/native/data/etc/android.hardware.telephony.ims.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.ims.xml \
    frameworks/native/data/etc/android.hardware.location.gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.location.gps.xml \
    frameworks/native/data/etc/android.hardware.nfc.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.xml \
    frameworks/native/data/etc/android.hardware.nfc.hce.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.hce.xml \
    frameworks/native/data/etc/android.hardware.nfc.hcef.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.hcef.xml \
    frameworks/native/data/etc/com.android.nfc_extras.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/com.android.nfc_extras.xml \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.compass.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml \
    frameworks/native/data/etc/android.hardware.sensor.stepcounter.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.stepcounter.xml \
    frameworks/native/data/etc/android.hardware.sensor.stepdetector.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.stepdetector.xml \
    frameworks/native/data/etc/android.software.freeform_window_management.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.freeform_window_management.xml \
    frameworks/native/data/etc/android.software.picture_in_picture.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.picture_in_picture.xml \
    frameworks/native/data/etc/android.software.midi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.midi.xml \
    frameworks/native/data/etc/android.hardware.vulkan.version-1_3.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.version-1_3.xml \
    frameworks/native/data/etc/android.hardware.vulkan.level-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.level-0.xml \
    frameworks/native/data/etc/android.hardware.vulkan.compute-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.compute-0.xml

# Phase 2D Stage 1/2/3 TEE, Gatekeeper/KeyMint & Fingerprint probes + hung-task detector on debug builds
# (reboots on 120s I/O deadlock instead of silent hang)
ifneq ($(TARGET_BUILD_VARIANT),user)
PRODUCT_PACKAGES += \
    m86_tee_probe \
    m86_gk_km_test \
    m86_fp_test

PRODUCT_SYSTEM_PROPERTIES += \
    ro.khungtask.enable=true \
    ro.khungtask.timeout=120
endif
