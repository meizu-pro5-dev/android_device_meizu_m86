#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#
# Meizu PRO 5 (m86 / Exynos 7420) — Android 17 (LineageOS 24.0 cp2a) BoardConfig
# Phase 1 bring-up contract: physical GPT partitions, EROFS lz4hc, dual-ABI
# (arm64-v8a + armeabi-v7a), prebuilt mainline 6.6.144 kernel, pure AIDL HALs.
#

DEVICE_PATH := device/meizu/m86

# Architecture: Exynos 7420 (4x Cortex-A57 + 4x Cortex-A53, ARMv8.0, 4 KiB pages)
# Dual 64+32-bit ABI (matches core_64_bit.mk).
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_ABI2 :=
TARGET_CPU_VARIANT := generic
TARGET_CPU_VARIANT_RUNTIME := cortex-a57

TARGET_2ND_ARCH := arm
TARGET_2ND_ARCH_VARIANT := armv8-a
TARGET_2ND_CPU_ABI := armeabi-v7a
TARGET_2ND_CPU_ABI2 := armeabi
TARGET_2ND_CPU_VARIANT := generic
TARGET_2ND_CPU_VARIANT_RUNTIME := cortex-a53
TARGET_NR_CPUS := 8

# Platform
BOARD_VENDOR := meizu
TARGET_BOARD_PLATFORM := exynos7420
TARGET_SOC := exynos7420
TARGET_BOOTLOADER_BOARD_NAME := m86
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true

# Non-A/B physical GPT device (NO dynamic partitions / NO super)
AB_OTA_UPDATER := false

# Kernel: prebuilt ACK 6.6.144-m86-a17 Image (CONFIG_M86_BUILTIN_DTB=y, PRO5-INITRD-r3)
# Intentionally leave TARGET_KERNEL_SOURCE and TARGET_PREBUILT_KERNEL_HEADERS unset
# so Soong uses bionic's per-arch UAPI headers for 64-bit and 32-bit builds (avoids
# arm64 sigcontext.h __uint128_t breakage on 32-bit clang).
TARGET_KERNEL_ARCH := arm64
TARGET_KERNEL_HEADER_ARCH := arm64
TARGET_LINUX_KERNEL_VERSION := 6.6
TARGET_FORCE_PREBUILT_KERNEL := true
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/Image
BOARD_KERNEL_IMAGE_NAME := Image
BOARD_VENDOR_KERNEL_MODULES := $(wildcard $(DEVICE_PATH)/prebuilt/modules/*.ko)
# Explicit topological load list for K18 modular TEE (mcDrvModule), audio/BT,
# Wi-Fi, Phase 3A s5p-mfc v9 video codec, Phase 3B camera stack (imx230 MUST
# precede ov5670 so gpv6-2 XBOOTLDO powers on before ov5670 probes), and
# Shannon 333 baseband stack (exynos-mipi-lli-mphy -> mipi-lli ->
# modem_spi_boot -> modem_if; matches init.m86.rc & init.m86.modem.rc
# vendor_modprobe).
# Excludes wireguard, snd-seq*, and dns_resolver.
BOARD_VENDOR_KERNEL_MODULES_LOAD := \
    mcDrvModule.ko \
    m86-fp-secbuf.ko \
    mc.ko \
    videodev.ko \
    videobuf2-common.ko \
    videobuf2-memops.ko \
    videobuf2-dma-contig.ko \
    videobuf2-v4l2.ko \
    v4l2-async.ko \
    v4l2-cci.ko \
    v4l2-fwnode.ko \
    v4l2-dv-timings.ko \
    v4l2-mem2mem.ko \
    s5p-mfc.ko \
    s5p-jpeg.ko \
    imx-mipi-csis.ko \
    fimc-bns.ko \
    imx230.ko \
    ov5670.ko \
    arizona.ko \
    arizona-ldo1.ko \
    arizona-micsupp.ko \
    arizona-i2c.ko \
    snd-soc-arizona.ko \
    snd-soc-wm8998.ko \
    snd-soc-es705.ko \
    snd-soc-tfa989x.ko \
    snd-soc-es9018k2m.ko \
    snd-soc-m86-wm8998.ko \
    ecc.ko \
    ecdh_generic.ko \
    cmac.ko \
    bluetooth.ko \
    btbcm.ko \
    hci_uart.ko \
    rfcomm.ko \
    bnep.ko \
    hidp.ko \
    cfg80211.ko \
    brcmutil.ko \
    brcmfmac.ko \
    brcmfmac-wcc.ko \
    brcmfmac-cyw.ko \
    brcmfmac-bca.ko \
    exynos-mipi-lli-mphy.ko \
    mipi-lli.ko \
    modem_spi_boot.ko \
    modem_if.ko \
    m86-bcm47531-gps.ko

# S-Boot v0 boot.img contract (verified against live /dev/sda26 backup-sda26-bootimg.img:
# kernel_addr=0x40080000, ramdisk_addr=0x42000000, tags_addr=0x40000100, page_size=4096).
BOARD_BOOTIMG_HEADER_VERSION := 0
BOARD_KERNEL_PAGESIZE := 4096
BOARD_KERNEL_BASE := 0x40000000
BOARD_KERNEL_OFFSET := 0x00080000
BOARD_RAMDISK_OFFSET := 0x02000000
BOARD_KERNEL_TAGS_OFFSET := 0x00000100
BOARD_MKBOOTIMG_ARGS := \
    --kernel_offset $(BOARD_KERNEL_OFFSET) \
    --ramdisk_offset $(BOARD_RAMDISK_OFFSET) \
    --tags_offset $(BOARD_KERNEL_TAGS_OFFSET)
BOARD_RAMDISK_USE_XZ := true

# Kernel cmdline (merged with builtin exynos7420-m86.dts /chosen/bootargs by PRO5-INITRD-r3).
# Physical UART2 (0x14c30000 / ttySAC0) is unwired on PRO 5 and disabled in DTS;
# omit console=ttySAC0 and earlycon so Android does not show a persistent serial
# console warning. Kernel crash/boot logs remain available via ramoops@f9480000
# (/sys/fs/pstore/console-ramoops-0).
BOARD_KERNEL_CMDLINE := \
    log_buf_len=4M \
    androidboot.hardware=m86 \
    androidboot.boot_devices=soc@0/15570000.ufs \
    androidboot.selinux=permissive \
    androidboot.init_fatal_reboot_target=recovery \
    androidboot.wificountrycode=US \
    firmware_class.path=/vendor/firmware \
    loop.max_part=7

# Physical GPT Partitions (UFS 15570000.ufs, 4 KiB sectors; NO dynamic partitions / NO super)
#   sda26 bootimg  = 24 MiB (25,161,728 B safety margin = 24 MiB - 4 KiB)
#   sda27 recovery = 32 MiB (33,554,432 B)
#   sda41 system   =  8 GiB (8,589,934,592 B) -> / (EROFS lz4hc,9)
#   sda42 custom   = 512 MiB (536,870,912 B)  -> /vendor (EROFS lz4hc,9)
#   sda43 cache    = 512 MiB (536,870,912 B)  -> /metadata (ext4; no cache.img built)
#   sda44 userdata = ~49 GiB (52,613,349,376 B) -> /data (ext4)
BOARD_FLASH_BLOCK_SIZE := 262144
BOARD_BOOTIMAGE_PARTITION_SIZE := 25161728
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 33554432
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 8589934592
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := erofs
TARGET_COPY_OUT_VENDOR := vendor
BOARD_VENDORIMAGE_PARTITION_SIZE := 536870912
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_EROFS_COMPRESSOR := lz4hc,9

# sda43 (cache) is mounted as /metadata; do NOT define BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE.
# BOARD_CACHEIMAGE_PARTITION_SIZE is preserved for non-A/B OTA misc_info.txt via build/make/0002.
BOARD_USES_METADATA_PARTITION := true
BOARD_CACHEIMAGE_PARTITION_SIZE := 536870912

BOARD_USERDATAIMAGE_PARTITION_SIZE := 52613349376
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true
BOARD_HAS_LARGE_FILESYSTEM := true

# Shannon 333 NV partitions (sda22 efs -> /mnt/vendor/efs, sda30 mnv -> /mnt/vendor/mnv)
# use vendor-owned mountpoints created in init.m86.rc on fs so any GSI system.img mounts cleanly
# without requiring custom rootfs directories.

# Recovery (separate physical sda27 partition)
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/configs/fstab.m86
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888
TARGET_OTA_ASSERT_DEVICE := m86

# Display (5.7" 1080x1920 AMOLED, 420 dpi)
TARGET_SCREEN_DENSITY := 420
HWUI_COMPILE_FOR_PERF := true

# Graphics: DECON7 exynos-drm + minigbm + drm_hwcomposer + Mesa Panfrost GLES 3.1 / panvk-v5 Vulkan 1.3
M86_USE_VULKAN_RENDERER ?= true
TARGET_USES_HWC2 := true
TARGET_USES_VULKAN := $(M86_USE_VULKAN_RENDERER)
NUM_FRAMEBUFFER_SURFACE_BUFFERS := 3

# Wi-Fi (BCM43455 PCIe via mainline brcmfmac over standard nl80211; uses stock
# ANDROID_LIB_STUB in wpa_supplicant — leaving BOARD_WPA_SUPPLICANT_PRIVATE_LIB
# unset avoids cross-namespace/AOSP-header coupling while kernel K8
# brcmf_cfg80211_suspend handles suspend RX filtering automatically — and
# device-local libwifi-hal-m86 loaded via /vendor/etc/wifi/vendor_hals/m86.xml).
# WIFI_HAL_INTERFACE_COMBINATIONS selects chip mode kV3 so WifiChip's dynamic
# reload via m86_wifi_get_supported_iface_concurrency_matrix() stays aligned
# with current_mode_id_ (kV3).
BOARD_WLAN_DEVICE := wlan0
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_HOSTAPD_DRIVER := NL80211
WPA_SUPPLICANT_VERSION := VER_0_8_X
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true
WIFI_HAL_INTERFACE_COMBINATIONS := {{{STA}, 1}, {{P2P}, 1}}, {{{AP}, 1}}

# Bluetooth (BCM43455 UART4 serdev hci_bcm -> AOSP btlinux AIDL HAL)
BOARD_HAVE_BLUETOOTH := true

# Properties
BOARD_PROPERTY_OVERRIDES_SPLIT_ENABLED := true
TARGET_SYSTEM_PROP += $(DEVICE_PATH)/system.prop
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop

# LMKD stats logging
TARGET_LMKD_STATS_LOG := true

# Dexpreopt
ifeq ($(HOST_OS),linux)
  ifneq ($(TARGET_BUILD_VARIANT),eng)
    WITH_DEXPREOPT_BOOT_IMG_AND_SYSTEM_SERVER_ONLY ?= false
    WITH_DEXPREOPT := true
  endif
endif

# SELinux (permissive during Phase 1/2 bring-up)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/private
SELINUX_IGNORE_NEVERALLOWS := true

# Lineage Health AIDL HAL (ChargingControl over dual-BQ25892 m86-charger-main)
# LineageOS 24.0 removed legacy TARGET_HEALTH_CHARGING_CONTROL_* Make flags in
# favor of direct lineage_health Soong config variables (with real booleans).
$(call soong_config_set,lineage_health,charging_control_charging_path,/sys/class/power_supply/m86-charger-main/charging_enabled)
$(call soong_config_set,lineage_health,charging_control_charging_enabled,1)
$(call soong_config_set,lineage_health,charging_control_charging_disabled,0)
$(call soong_config_set_bool,lineage_health,charging_control_supports_bypass,true)
$(call soong_config_set_bool,lineage_health,charging_control_supports_toggle,true)
$(call soong_config_set_bool,lineage_health,charging_control_supports_deadline,false)

# VINTF (Android 17 FCM 202604, pure AIDL; PRODUCT_ENFORCE_VINTF_MANIFEST is
# always true in AOSP and PRODUCT_ENFORCE_VINTF_MANIFEST_OVERRIDE is obsolete)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifests/manifest.xml
DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE += $(DEVICE_PATH)/manifests/framework_compatibility_matrix.xml

# Vendor security patch level
VENDOR_SECURITY_PATCH := 2026-04-05
