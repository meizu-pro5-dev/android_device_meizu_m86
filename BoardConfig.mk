#
# Copyright (C) 2026 Meizu PRO 5 Mainline Project
# SPDX-License-Identifier: Apache-2.0
#
# Meizu PRO 5 (m86 / Exynos 7420) BoardConfig skeleton
# Boot contract values come directly from pro5-mainline-workspace bootlib.py.
#

DEVICE_PATH := device/meizu/m86

# Architecture (Exynos 7420: ARMv8.0 4x Cortex-A57 + 4x Cortex-A53, 4 KiB pages only)
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_VARIANT := cortex-a53
TARGET_CPU_VARIANT_RUNTIME := cortex-a53

TARGET_BOARD_PLATFORM := exynos7420
TARGET_BOOTLOADER_BOARD_NAME := m86
TARGET_NO_BOOTLOADER := true

# Kernel (decoupled prebuilt mainline 6.6 Image + /vendor/lib/modules/*.ko)
TARGET_KERNEL_ARCH := arm64
TARGET_KERNEL_HEADER_ARCH := arm64
TARGET_FORCE_PREBUILT_KERNEL := true
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/Image
BOARD_KERNEL_IMAGE_NAME := Image
BOARD_VENDOR_KERNEL_MODULES := $(wildcard $(DEVICE_PATH)/prebuilt/modules/*.ko)

# Measured PRO 5 S-Boot boot.img contract (header v0)
BOARD_KERNEL_PAGESIZE := 4096
BOARD_KERNEL_BASE := 0x40000000
BOARD_MKBOOTIMG_ARGS := --kernel_offset 0x00080000 --ramdisk_offset 0x02000000 --tags_offset 0x00000100
BOARD_BOOTIMAGE_PARTITION_SIZE := 25161728

# Kernel cmdline (permissive during initial bring-up; switch to enforcing once policies settle)
BOARD_KERNEL_CMDLINE := androidboot.hardware=m86 androidboot.selinux=permissive

# Display / Open-Source Graphics (DECON7 DRM/KMS + Mesa Panfrost Mali-T760 GLES 3.1)
TARGET_USES_HWC2 := true
# Mali-T760 Midgard lacks conformant Vulkan: force SkiaGL in vendor/system props

# Filesystems & Partitions (TODO: finalize after choosing super-repartition vs userdata-loop layout)
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_COPY_OUT_VENDOR := vendor

# SELinux
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/private

# VINTF
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifests/manifest.xml
