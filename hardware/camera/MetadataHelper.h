/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "V4L2Camera.h"

#include <aidl/android/hardware/camera/device/CameraMetadata.h>
#include <aidl/android/hardware/camera/device/RequestTemplate.h>
#include <system/camera_metadata.h>
#include <system/graphics.h>

#include <cstdint>
#include <vector>

namespace m86::camera {

struct StreamSize {
    int32_t width;
    int32_t height;
    bool jpegOnly = false;
};

// Lightweight pure-NDK RAII wrapper around libcamera_metadata (no HIDL deps).
class CameraMeta {
  public:
    CameraMeta();
    explicit CameraMeta(size_t entryCap, size_t dataCap);
    CameraMeta(const CameraMeta& other);
    CameraMeta& operator=(const CameraMeta& other);
    CameraMeta(CameraMeta&& other) noexcept;
    CameraMeta& operator=(CameraMeta&& other) noexcept;
    ~CameraMeta();

    bool isEmpty() const { return mBuf == nullptr || get_camera_metadata_entry_count(mBuf) == 0; }
    const camera_metadata_t* raw() const { return mBuf; }
    void clear();

    bool update(uint32_t tag, const uint8_t* data, size_t count);
    bool update(uint32_t tag, const int32_t* data, size_t count);
    bool update(uint32_t tag, const int64_t* data, size_t count);
    bool update(uint32_t tag, const float* data, size_t count);
    bool update(uint32_t tag, const camera_metadata_rational_t* data, size_t count);

    bool find(uint32_t tag, camera_metadata_ro_entry_t* entry) const;

    void toAidl(aidl::android::hardware::camera::device::CameraMetadata* out) const;
    bool fromAidl(const aidl::android::hardware::camera::device::CameraMetadata& in);
    bool fromBytes(const uint8_t* data, size_t size);

  private:
    bool updateRaw(uint32_t tag, const void* data, size_t count);
    bool ensureCapacity(size_t extraEntries, size_t extraDataBytes);

    camera_metadata_t* mBuf = nullptr;
};

constexpr int32_t kJpegMaxSizeBytes = 16 * 1024 * 1024;  // 16 MiB (21.5 MP JPEG headroom)

std::vector<StreamSize> getSupportedStreamSizes(const CameraHwInfo& info);
bool isStreamFormatAndSizeSupported(const CameraHwInfo& info, int32_t halFormat,
                                    int32_t width, int32_t height);

CameraMeta buildStaticCharacteristics(const CameraHwInfo& info, bool flashReady);
CameraMeta buildDefaultRequestSettings(
        const CameraHwInfo& info,
        aidl::android::hardware::camera::device::RequestTemplate tpl);

}  // namespace m86::camera
