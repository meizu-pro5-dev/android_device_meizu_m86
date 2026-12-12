/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86CamMeta"

#include "MetadataHelper.h"

#include <log/log.h>
#include <algorithm>
#include <cstring>

namespace m86::camera {

using aidl::android::hardware::camera::device::CameraMetadata;
using aidl::android::hardware::camera::device::RequestTemplate;

namespace {

size_t bytesForData(uint32_t tag, size_t count) {
    int type = get_camera_metadata_tag_type(tag);
    if (type < 0) return count * 8;
    return calculate_camera_metadata_entry_data_size(type, count);
}

}  // namespace

CameraMeta::CameraMeta() : CameraMeta(128, 4096) {}

CameraMeta::CameraMeta(size_t entryCap, size_t dataCap) {
    mBuf = allocate_camera_metadata(entryCap, dataCap);
}

CameraMeta::CameraMeta(const CameraMeta& other) {
    if (other.mBuf) {
        mBuf = clone_camera_metadata(other.mBuf);
    }
}

CameraMeta& CameraMeta::operator=(const CameraMeta& other) {
    if (this != &other) {
        clear();
        if (other.mBuf) {
            mBuf = clone_camera_metadata(other.mBuf);
        }
    }
    return *this;
}

CameraMeta::CameraMeta(CameraMeta&& other) noexcept : mBuf(other.mBuf) {
    other.mBuf = nullptr;
}

CameraMeta& CameraMeta::operator=(CameraMeta&& other) noexcept {
    if (this != &other) {
        clear();
        mBuf = other.mBuf;
        other.mBuf = nullptr;
    }
    return *this;
}

CameraMeta::~CameraMeta() {
    clear();
}

void CameraMeta::clear() {
    if (mBuf) {
        free_camera_metadata(mBuf);
        mBuf = nullptr;
    }
}

bool CameraMeta::ensureCapacity(size_t extraEntries, size_t extraDataBytes) {
    if (!mBuf) {
        mBuf = allocate_camera_metadata(std::max<size_t>(64, extraEntries * 2),
                                        std::max<size_t>(2048, extraDataBytes * 2));
        return mBuf != nullptr;
    }
    size_t curEntries = get_camera_metadata_entry_count(mBuf);
    size_t capEntries = get_camera_metadata_entry_capacity(mBuf);
    size_t curData = get_camera_metadata_data_count(mBuf);
    size_t capData = get_camera_metadata_data_capacity(mBuf);

    if (curEntries + extraEntries <= capEntries && curData + extraDataBytes <= capData) {
        return true;
    }

    size_t newEntries = std::max(capEntries * 2, curEntries + extraEntries + 32);
    size_t newData = std::max(capData * 2, curData + extraDataBytes + 2048);
    camera_metadata_t* grown = allocate_camera_metadata(newEntries, newData);
    if (!grown) return false;
    if (append_camera_metadata(grown, mBuf) != 0) {
        free_camera_metadata(grown);
        return false;
    }
    free_camera_metadata(mBuf);
    mBuf = grown;
    return true;
}

bool CameraMeta::updateRaw(uint32_t tag, const void* data, size_t count) {
    size_t dataBytes = bytesForData(tag, count);
    if (!ensureCapacity(1, dataBytes)) return false;

    camera_metadata_entry_t existing;
    if (find_camera_metadata_entry(mBuf, tag, &existing) == 0) {
        int rc = update_camera_metadata_entry(mBuf, existing.index, data, count, nullptr);
        if (rc != 0) {
            if (!ensureCapacity(4, dataBytes + 512)) return false;
            if (find_camera_metadata_entry(mBuf, tag, &existing) == 0) {
                rc = update_camera_metadata_entry(mBuf, existing.index, data, count, nullptr);
            }
        }
        return rc == 0;
    }

    int rc = add_camera_metadata_entry(mBuf, tag, data, count);
    if (rc != 0) {
        if (!ensureCapacity(4, dataBytes + 512)) return false;
        rc = add_camera_metadata_entry(mBuf, tag, data, count);
    }
    return rc == 0;
}

bool CameraMeta::update(uint32_t tag, const uint8_t* data, size_t count) {
    return updateRaw(tag, data, count);
}
bool CameraMeta::update(uint32_t tag, const int32_t* data, size_t count) {
    return updateRaw(tag, data, count);
}
bool CameraMeta::update(uint32_t tag, const int64_t* data, size_t count) {
    return updateRaw(tag, data, count);
}
bool CameraMeta::update(uint32_t tag, const float* data, size_t count) {
    return updateRaw(tag, data, count);
}
bool CameraMeta::update(uint32_t tag, const camera_metadata_rational_t* data, size_t count) {
    return updateRaw(tag, data, count);
}

bool CameraMeta::find(uint32_t tag, camera_metadata_ro_entry_t* entry) const {
    if (!mBuf || !entry) return false;
    return find_camera_metadata_ro_entry(mBuf, tag, entry) == 0;
}

void CameraMeta::toAidl(CameraMetadata* out) const {
    if (!out) return;
    if (!mBuf) {
        out->metadata.clear();
        return;
    }
    sort_camera_metadata(mBuf);
    size_t sz = get_camera_metadata_size(mBuf);
    const auto* rawBytes = reinterpret_cast<const uint8_t*>(mBuf);
    out->metadata.assign(rawBytes, rawBytes + sz);
}

bool CameraMeta::fromAidl(const CameraMetadata& in) {
    if (in.metadata.empty()) {
        clear();
        return true;
    }
    return fromBytes(in.metadata.data(), in.metadata.size());
}

bool CameraMeta::fromBytes(const uint8_t* data, size_t size) {
    if (!data || size == 0) {
        clear();
        return true;
    }
    const auto* rawMeta = reinterpret_cast<const camera_metadata_t*>(data);
    if (validate_camera_metadata_structure(rawMeta, &size) != 0) {
        ALOGE("Invalid camera_metadata_t payload (%zu bytes)", size);
        return false;
    }
    camera_metadata_t* copy = clone_camera_metadata(rawMeta);
    if (!copy) return false;
    clear();
    mBuf = copy;
    return true;
}

std::vector<StreamSize> getSupportedStreamSizes(const CameraHwInfo& info) {
    if (info.isRear) {
        // IMX230: Mode 0 5344x4016 (21.5 MP @ 24 fps) on-demand for >5.3 MP stills,
        // Mode 2 3856x2170 (4K UHD @ 30 fps) for 4K video, and Mode 3 2672x2002 (30 fps)
        // for fast full-FoV preview & 1080p video.
        return {
            {5344, 4016, true},
            {5328, 3000, true},
            {4000, 3000, true},
            {3264, 2448, true},
            {2672, 2000, true},
            {3840, 2160, false},
            {1920, 1440, false},
            {1920, 1080, false},
            {1440, 1080, false},
            {1280, 960, false},
            {1280, 720, false},
            {720, 480, false},
            {640, 480, false},
            {320, 240, false},
            {176, 144, false},
        };
    }
    // OV5670 native 5 MP 2592x1944 (30 fps) + fast 1296x972 2x2 binned mode.
    return {
        {2592, 1944, true},
        {1920, 1440, false},
        {1920, 1080, false},
        {1440, 1080, false},
        {1280, 960, false},
        {1280, 720, false},
        {720, 480, false},
        {640, 480, false},
        {320, 240, false},
        {176, 144, false},
    };
}

bool isStreamFormatAndSizeSupported(const CameraHwInfo& info, int32_t halFormat,
                                    int32_t width, int32_t height) {
    bool isBlob = (halFormat == HAL_PIXEL_FORMAT_BLOB);
    bool isYuv = (halFormat == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED ||
                  halFormat == HAL_PIXEL_FORMAT_YCbCr_420_888 ||
                  halFormat == HAL_PIXEL_FORMAT_YV12);
    if (!isBlob && !isYuv) return false;

    for (const auto& s : getSupportedStreamSizes(info)) {
        if (s.width == width && s.height == height) {
            if (s.jpegOnly && !isBlob) return false;
            return true;
        }
    }
    return false;
}

CameraMeta buildStaticCharacteristics(const CameraHwInfo& info, bool flashReady) {
    CameraMeta m(192, 16384);

    const uint8_t hwLevel = ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED;
    m.update(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &hwLevel, 1);

    const uint8_t caps[] = {
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE,
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR,
    };
    m.update(ANDROID_REQUEST_AVAILABLE_CAPABILITIES, caps, 2);

    const uint8_t facing = info.isRear ? ANDROID_LENS_FACING_BACK : ANDROID_LENS_FACING_FRONT;
    m.update(ANDROID_LENS_FACING, &facing, 1);

    const int32_t orientation = info.sensorOrientation;
    m.update(ANDROID_SENSOR_ORIENTATION, &orientation, 1);

    const int32_t activeW = info.isRear ? 5344 : 2592;
    const int32_t activeH = info.isRear ? 4016 : 1944;
    const int32_t activeArr[] = {0, 0, activeW, activeH};
    const int32_t pixelArr[] = {activeW, activeH};
    m.update(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, activeArr, 4);
    m.update(ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, activeArr, 4);
    m.update(ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixelArr, 2);

    const int32_t blackLevel[] = {64, 64, 64, 64};
    m.update(ANDROID_SENSOR_BLACK_LEVEL_PATTERN, blackLevel, 4);
    const int32_t whiteLevel = 1023;
    m.update(ANDROID_SENSOR_INFO_WHITE_LEVEL, &whiteLevel, 1);
    const uint8_t cfa = info.isRear ? ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB
                                    : ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG;
    m.update(ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, &cfa, 1);

    const int64_t expRangeNs[] = {50000LL, 500000000LL};  // 1/20000 s .. 1/2 s
    m.update(ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, expRangeNs, 2);
    const int32_t sensRange[] = {100, 1600};
    m.update(ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, sensRange, 2);
    const int32_t maxAnalogSens = 1600;
    m.update(ANDROID_SENSOR_MAX_ANALOG_SENSITIVITY, &maxAnalogSens, 1);

    const float physSize[] = {info.isRear ? 5.99f : 2.90f, info.isRear ? 4.49f : 2.18f};
    m.update(ANDROID_SENSOR_INFO_PHYSICAL_SIZE, physSize, 2);

    const float focalLen[] = {info.isRear ? 4.20f : 2.60f};
    m.update(ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, focalLen, 1);
    const float aperture[] = {info.isRear ? 2.2f : 2.0f};
    m.update(ANDROID_LENS_INFO_AVAILABLE_APERTURES, aperture, 1);
    const float filterDensity = 0.0f;
    m.update(ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES, &filterDensity, 1);

    const float minFocusDist = info.hasAf ? 10.0f : 0.0f;
    const float hyperfocalDist = info.hasAf ? 0.5f : 0.0f;
    m.update(ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &minFocusDist, 1);
    m.update(ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, &hyperfocalDist, 1);
    const uint8_t focusCal = info.hasAf
                                     ? ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_APPROXIMATE
                                     : ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED;
    m.update(ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, &focusCal, 1);
    const uint8_t oisMode = ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF;
    m.update(ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, &oisMode, 1);
    const int32_t shadingMapSize[] = {1, 1};
    m.update(ANDROID_LENS_INFO_SHADING_MAP_SIZE, shadingMapSize, 2);

    // Flash / Torch capabilities
    const bool hasFlash = info.hasFlash && flashReady;
    const uint8_t flashAvail = hasFlash ? ANDROID_FLASH_INFO_AVAILABLE_TRUE
                                        : ANDROID_FLASH_INFO_AVAILABLE_FALSE;
    m.update(ANDROID_FLASH_INFO_AVAILABLE, &flashAvail, 1);
    if (hasFlash) {
        const int32_t maxStrength = 10;
        const int32_t defStrength = 5;
        m.update(ANDROID_FLASH_INFO_STRENGTH_MAXIMUM_LEVEL, &maxStrength, 1);
        m.update(ANDROID_FLASH_INFO_STRENGTH_DEFAULT_LEVEL, &defStrength, 1);
    }

    // 3A control modes
    const uint8_t ctrlModes[] = {ANDROID_CONTROL_MODE_OFF, ANDROID_CONTROL_MODE_AUTO};
    m.update(ANDROID_CONTROL_AVAILABLE_MODES, ctrlModes, 2);

    if (hasFlash) {
        const uint8_t aeModes[] = {
            ANDROID_CONTROL_AE_MODE_OFF,
            ANDROID_CONTROL_AE_MODE_ON,
            ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH,
            ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH,
        };
        m.update(ANDROID_CONTROL_AE_AVAILABLE_MODES, aeModes, 4);
    } else {
        const uint8_t aeModes[] = {ANDROID_CONTROL_AE_MODE_OFF, ANDROID_CONTROL_AE_MODE_ON};
        m.update(ANDROID_CONTROL_AE_AVAILABLE_MODES, aeModes, 2);
    }

    const int32_t fpsRanges[] = {15, 30, 30, 30};
    m.update(ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, fpsRanges, 4);

    const uint8_t antibanding[] = {
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO,
    };
    m.update(ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, antibanding, 4);

    const int32_t aeCompRange[] = {-6, 6};
    const camera_metadata_rational_t aeCompStep[] = {{1, 3}};
    m.update(ANDROID_CONTROL_AE_COMPENSATION_RANGE, aeCompRange, 2);
    m.update(ANDROID_CONTROL_AE_COMPENSATION_STEP, aeCompStep, 1);

    const uint8_t lockTrue = ANDROID_CONTROL_AE_LOCK_AVAILABLE_TRUE;
    const uint8_t awbLockTrue = ANDROID_CONTROL_AWB_LOCK_AVAILABLE_TRUE;
    m.update(ANDROID_CONTROL_AE_LOCK_AVAILABLE, &lockTrue, 1);
    m.update(ANDROID_CONTROL_AWB_LOCK_AVAILABLE, &awbLockTrue, 1);

    const uint8_t awbModes[] = {
        ANDROID_CONTROL_AWB_MODE_OFF,
        ANDROID_CONTROL_AWB_MODE_AUTO,
        ANDROID_CONTROL_AWB_MODE_INCANDESCENT,
        ANDROID_CONTROL_AWB_MODE_FLUORESCENT,
        ANDROID_CONTROL_AWB_MODE_DAYLIGHT,
        ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT,
        ANDROID_CONTROL_AWB_MODE_TWILIGHT,
        ANDROID_CONTROL_AWB_MODE_SHADE,
    };
    m.update(ANDROID_CONTROL_AWB_AVAILABLE_MODES, awbModes, 8);

    if (info.hasAf) {
        const uint8_t afModes[] = {
            ANDROID_CONTROL_AF_MODE_OFF,
            ANDROID_CONTROL_AF_MODE_AUTO,
            ANDROID_CONTROL_AF_MODE_MACRO,
            ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
            ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE,
        };
        m.update(ANDROID_CONTROL_AF_AVAILABLE_MODES, afModes, 5);
    } else {
        const uint8_t afModes[] = {ANDROID_CONTROL_AF_MODE_OFF};
        m.update(ANDROID_CONTROL_AF_AVAILABLE_MODES, afModes, 1);
    }

    const uint8_t effectOff = ANDROID_CONTROL_EFFECT_MODE_OFF;
    m.update(ANDROID_CONTROL_AVAILABLE_EFFECTS, &effectOff, 1);
    const uint8_t sceneDisabled = ANDROID_CONTROL_SCENE_MODE_DISABLED;
    m.update(ANDROID_CONTROL_AVAILABLE_SCENE_MODES, &sceneDisabled, 1);
    const uint8_t vstabOff = ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    m.update(ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, &vstabOff, 1);
    const int32_t maxRegions[] = {1, 0, info.hasAf ? 1 : 0};
    m.update(ANDROID_CONTROL_MAX_REGIONS, maxRegions, 3);

    // Zoom
    const float maxZoom = 4.0f;
    const float zoomRange[] = {1.0f, 4.0f};
    m.update(ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &maxZoom, 1);
    m.update(ANDROID_CONTROL_ZOOM_RATIO_RANGE, zoomRange, 2);
    const uint8_t cropType = ANDROID_SCALER_CROPPING_TYPE_FREEFORM;
    m.update(ANDROID_SCALER_CROPPING_TYPE, &cropType, 1);

    // Stream configurations, min frame durations, stall durations
    std::vector<int32_t> streamCfgs;
    std::vector<int64_t> minDurs;
    std::vector<int64_t> stallDurs;

    const auto sizes = getSupportedStreamSizes(info);
    const int32_t allFmts[] = {
        HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,
        HAL_PIXEL_FORMAT_YCbCr_420_888,
        HAL_PIXEL_FORMAT_BLOB,
    };
    for (const auto& s : sizes) {
        for (int32_t fmt : allFmts) {
            if (s.jpegOnly && fmt != HAL_PIXEL_FORMAT_BLOB) continue;
            streamCfgs.push_back(fmt);
            streamCfgs.push_back(s.width);
            streamCfgs.push_back(s.height);
            streamCfgs.push_back(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT);

            const bool isHighResStill = (fmt == HAL_PIXEL_FORMAT_BLOB) &&
                                        (s.width > 2672 || s.height > 2002);
            int64_t frameDurNs = isHighResStill ? 41666667LL : 33333333LL;
            minDurs.push_back(fmt);
            minDurs.push_back(s.width);
            minDurs.push_back(s.height);
            minDurs.push_back(frameDurNs);

            int64_t stallNs = 0LL;
            if (fmt == HAL_PIXEL_FORMAT_BLOB) {
                stallNs = isHighResStill ? 600000000LL : 80000000LL;
            }
            stallDurs.push_back(fmt);
            stallDurs.push_back(s.width);
            stallDurs.push_back(s.height);
            stallDurs.push_back(stallNs);
        }
    }
    m.update(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, streamCfgs.data(), streamCfgs.size());
    m.update(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, minDurs.data(), minDurs.size());
    m.update(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stallDurs.data(), stallDurs.size());

    // JPEG & misc
    const int32_t thumbSizes[] = {0, 0, 176, 144, 240, 180, 320, 240};
    m.update(ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, thumbSizes, 8);
    const int32_t jpegMax = kJpegMaxSizeBytes;
    m.update(ANDROID_JPEG_MAX_SIZE, &jpegMax, 1);

    const int64_t maxFrameDur = 550000000LL;  // >= max exposure time (500 ms)
    m.update(ANDROID_SENSOR_INFO_MAX_FRAME_DURATION, &maxFrameDur, 1);
    const uint8_t tsSource = ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN;
    m.update(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, &tsSource, 1);
    const uint8_t readoutTs = ANDROID_SENSOR_READOUT_TIMESTAMP_NOT_SUPPORTED;
    m.update(ANDROID_SENSOR_READOUT_TIMESTAMP, &readoutTs, 1);
    const int32_t tpOff = ANDROID_SENSOR_TEST_PATTERN_MODE_OFF;
    m.update(ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES, &tpOff, 1);

    const uint8_t offByte = 0;
    m.update(ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, &offByte, 1);
    m.update(ANDROID_EDGE_AVAILABLE_EDGE_MODES, &offByte, 1);
    m.update(ANDROID_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES, &offByte, 1);
    m.update(ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, &offByte, 1);
    m.update(ANDROID_SHADING_AVAILABLE_MODES, &offByte, 1);
    m.update(ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, &offByte, 1);
    const int32_t zeroI32 = 0;
    m.update(ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, &zeroI32, 1);
    m.update(ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, &offByte, 1);
    m.update(ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES, &offByte, 1);

    const int32_t maxOutStreams[] = {/*RAW*/ 0, /*Processed*/ 3, /*Stall*/ 1};
    m.update(ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, maxOutStreams, 3);
    const int32_t maxInStreams = 0;
    m.update(ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS, &maxInStreams, 1);
    const int32_t partialCount = 1;
    m.update(ANDROID_REQUEST_PARTIAL_RESULT_COUNT, &partialCount, 1);
    const uint8_t pipeMaxDepth = 4;
    m.update(ANDROID_REQUEST_PIPELINE_MAX_DEPTH, &pipeMaxDepth, 1);
    const int32_t syncLatency = ANDROID_SYNC_MAX_LATENCY_UNKNOWN;
    m.update(ANDROID_SYNC_MAX_LATENCY, &syncLatency, 1);

    std::vector<int32_t> reqKeys = {
        ANDROID_BLACK_LEVEL_LOCK,
        ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE,
        ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
        ANDROID_CONTROL_AE_LOCK,
        ANDROID_CONTROL_AE_MODE,
        ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
        ANDROID_CONTROL_AE_REGIONS,
        ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
        ANDROID_CONTROL_AF_MODE,
        ANDROID_CONTROL_AF_TRIGGER,
        ANDROID_CONTROL_AWB_LOCK,
        ANDROID_CONTROL_AWB_MODE,
        ANDROID_CONTROL_CAPTURE_INTENT,
        ANDROID_CONTROL_EFFECT_MODE,
        ANDROID_CONTROL_MODE,
        ANDROID_CONTROL_SCENE_MODE,
        ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
        ANDROID_CONTROL_ZOOM_RATIO,
        ANDROID_FLASH_MODE,
        ANDROID_JPEG_ORIENTATION,
        ANDROID_JPEG_QUALITY,
        ANDROID_JPEG_THUMBNAIL_QUALITY,
        ANDROID_JPEG_THUMBNAIL_SIZE,
        ANDROID_LENS_APERTURE,
        ANDROID_LENS_FILTER_DENSITY,
        ANDROID_LENS_FOCAL_LENGTH,
        ANDROID_LENS_FOCUS_DISTANCE,
        ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
        ANDROID_NOISE_REDUCTION_MODE,
        ANDROID_SCALER_CROP_REGION,
        ANDROID_SENSOR_EXPOSURE_TIME,
        ANDROID_SENSOR_FRAME_DURATION,
        ANDROID_SENSOR_SENSITIVITY,
        ANDROID_SENSOR_TEST_PATTERN_MODE,
        ANDROID_STATISTICS_FACE_DETECT_MODE,
        ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
    };
    if (info.hasAf) {
        reqKeys.push_back(ANDROID_CONTROL_AF_REGIONS);
    }
    m.update(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, reqKeys.data(), reqKeys.size());

    std::vector<int32_t> resKeys = {
        ANDROID_BLACK_LEVEL_LOCK,
        ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE,
        ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
        ANDROID_CONTROL_AE_LOCK,
        ANDROID_CONTROL_AE_MODE,
        ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
        ANDROID_CONTROL_AE_REGIONS,
        ANDROID_CONTROL_AE_STATE,
        ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
        ANDROID_CONTROL_AF_MODE,
        ANDROID_CONTROL_AF_STATE,
        ANDROID_CONTROL_AF_TRIGGER,
        ANDROID_CONTROL_AWB_LOCK,
        ANDROID_CONTROL_AWB_MODE,
        ANDROID_CONTROL_AWB_STATE,
        ANDROID_CONTROL_CAPTURE_INTENT,
        ANDROID_CONTROL_EFFECT_MODE,
        ANDROID_CONTROL_MODE,
        ANDROID_CONTROL_SCENE_MODE,
        ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
        ANDROID_CONTROL_ZOOM_RATIO,
        ANDROID_FLASH_MODE,
        ANDROID_FLASH_STATE,
        ANDROID_JPEG_ORIENTATION,
        ANDROID_JPEG_QUALITY,
        ANDROID_JPEG_THUMBNAIL_QUALITY,
        ANDROID_JPEG_THUMBNAIL_SIZE,
        ANDROID_LENS_APERTURE,
        ANDROID_LENS_FILTER_DENSITY,
        ANDROID_LENS_FOCAL_LENGTH,
        ANDROID_LENS_FOCUS_DISTANCE,
        ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
        ANDROID_LENS_STATE,
        ANDROID_NOISE_REDUCTION_MODE,
        ANDROID_REQUEST_PIPELINE_DEPTH,
        ANDROID_SCALER_CROP_REGION,
        ANDROID_SENSOR_EXPOSURE_TIME,
        ANDROID_SENSOR_FRAME_DURATION,
        ANDROID_SENSOR_SENSITIVITY,
        ANDROID_SENSOR_TIMESTAMP,
        ANDROID_STATISTICS_FACE_DETECT_MODE,
        ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
        ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
        ANDROID_STATISTICS_SCENE_FLICKER,
    };
    if (info.hasAf) {
        resKeys.push_back(ANDROID_CONTROL_AF_REGIONS);
    }
    m.update(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, resKeys.data(), resKeys.size());

    std::vector<int32_t> charKeys = {
        ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
        ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES,
        ANDROID_CONTROL_AE_AVAILABLE_MODES,
        ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES,
        ANDROID_CONTROL_AE_COMPENSATION_RANGE,
        ANDROID_CONTROL_AE_COMPENSATION_STEP,
        ANDROID_CONTROL_AE_LOCK_AVAILABLE,
        ANDROID_CONTROL_AF_AVAILABLE_MODES,
        ANDROID_CONTROL_AVAILABLE_EFFECTS,
        ANDROID_CONTROL_AVAILABLE_MODES,
        ANDROID_CONTROL_AVAILABLE_SCENE_MODES,
        ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
        ANDROID_CONTROL_AWB_AVAILABLE_MODES,
        ANDROID_CONTROL_AWB_LOCK_AVAILABLE,
        ANDROID_CONTROL_MAX_REGIONS,
        ANDROID_CONTROL_ZOOM_RATIO_RANGE,
        ANDROID_EDGE_AVAILABLE_EDGE_MODES,
        ANDROID_FLASH_INFO_AVAILABLE,
        ANDROID_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES,
        ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL,
        ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES,
        ANDROID_JPEG_MAX_SIZE,
        ANDROID_LENS_FACING,
        ANDROID_LENS_INFO_AVAILABLE_APERTURES,
        ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES,
        ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,
        ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
        ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
        ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE,
        ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE,
        ANDROID_LENS_INFO_SHADING_MAP_SIZE,
        ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES,
        ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS,
        ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS,
        ANDROID_REQUEST_PARTIAL_RESULT_COUNT,
        ANDROID_REQUEST_PIPELINE_MAX_DEPTH,
        ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,
        ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
        ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
        ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
        ANDROID_SCALER_CROPPING_TYPE,
        ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES,
        ANDROID_SENSOR_BLACK_LEVEL_PATTERN,
        ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
        ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,
        ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE,
        ANDROID_SENSOR_INFO_MAX_FRAME_DURATION,
        ANDROID_SENSOR_INFO_PHYSICAL_SIZE,
        ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,
        ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,
        ANDROID_SENSOR_INFO_SENSITIVITY_RANGE,
        ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE,
        ANDROID_SENSOR_INFO_WHITE_LEVEL,
        ANDROID_SENSOR_MAX_ANALOG_SENSITIVITY,
        ANDROID_SENSOR_ORIENTATION,
        ANDROID_SHADING_AVAILABLE_MODES,
        ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES,
        ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES,
        ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES,
        ANDROID_STATISTICS_INFO_MAX_FACE_COUNT,
        ANDROID_SYNC_MAX_LATENCY,
    };
    if (hasFlash) {
        charKeys.push_back(ANDROID_FLASH_INFO_STRENGTH_DEFAULT_LEVEL);
        charKeys.push_back(ANDROID_FLASH_INFO_STRENGTH_MAXIMUM_LEVEL);
    }
    m.update(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, charKeys.data(), charKeys.size());

    return m;
}

CameraMeta buildDefaultRequestSettings(const CameraHwInfo& info, RequestTemplate tpl) {
    CameraMeta m(64, 2048);

    uint8_t intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
    uint8_t afMode = info.hasAf ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE
                                : ANDROID_CONTROL_AF_MODE_OFF;
    uint8_t ctrlMode = ANDROID_CONTROL_MODE_AUTO;
    uint8_t aeMode = ANDROID_CONTROL_AE_MODE_ON;
    uint8_t awbMode = ANDROID_CONTROL_AWB_MODE_AUTO;
    int32_t fpsRange[2] = {15, 30};

    switch (tpl) {
        case RequestTemplate::PREVIEW:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
            break;
        case RequestTemplate::STILL_CAPTURE:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
            break;
        case RequestTemplate::VIDEO_RECORD:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
            afMode = info.hasAf ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO
                                : ANDROID_CONTROL_AF_MODE_OFF;
            fpsRange[0] = 30;
            fpsRange[1] = 30;
            break;
        case RequestTemplate::VIDEO_SNAPSHOT:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
            afMode = info.hasAf ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO
                                : ANDROID_CONTROL_AF_MODE_OFF;
            break;
        case RequestTemplate::ZERO_SHUTTER_LAG:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_ZERO_SHUTTER_LAG;
            break;
        case RequestTemplate::MANUAL:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_MANUAL;
            ctrlMode = ANDROID_CONTROL_MODE_OFF;
            aeMode = ANDROID_CONTROL_AE_MODE_OFF;
            awbMode = ANDROID_CONTROL_AWB_MODE_OFF;
            afMode = ANDROID_CONTROL_AF_MODE_OFF;
            break;
        default:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
            break;
    }

    const uint8_t offByte = 0;
    const int32_t zeroI32 = 0;
    const uint8_t antibanding = ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO;
    const uint8_t jpegQual = 92;
    const int32_t thumbSize[] = {320, 240};
    const float zoom = 1.0f;
    const float focusDist = 0.0f;
    const float aperture = info.isRear ? 2.2f : 2.0f;
    const float focalLen = info.isRear ? 4.20f : 2.60f;
    const float filterDensity = 0.0f;
    const int64_t defExpNs = 16666667LL;
    const int64_t defFrameDurNs = 33333333LL;
    const int32_t defIso = 200;
    const int32_t activeW = info.isRear ? 5344 : 2592;
    const int32_t activeH = info.isRear ? 4016 : 1944;
    const int32_t cropRegion[] = {0, 0, activeW, activeH};
    const int32_t emptyRegion[] = {0, 0, 0, 0, 0};

    m.update(ANDROID_BLACK_LEVEL_LOCK, &offByte, 1);
    m.update(ANDROID_COLOR_CORRECTION_ABERRATION_MODE, &offByte, 1);
    m.update(ANDROID_CONTROL_AE_ANTIBANDING_MODE, &antibanding, 1);
    m.update(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &zeroI32, 1);
    m.update(ANDROID_CONTROL_AE_LOCK, &offByte, 1);
    m.update(ANDROID_CONTROL_AE_MODE, &aeMode, 1);
    m.update(ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &offByte, 1);
    m.update(ANDROID_CONTROL_AE_REGIONS, emptyRegion, 5);
    m.update(ANDROID_CONTROL_AE_TARGET_FPS_RANGE, fpsRange, 2);
    m.update(ANDROID_CONTROL_AF_MODE, &afMode, 1);
    if (info.hasAf) {
        m.update(ANDROID_CONTROL_AF_REGIONS, emptyRegion, 5);
    }
    m.update(ANDROID_CONTROL_AF_TRIGGER, &offByte, 1);
    m.update(ANDROID_CONTROL_AWB_LOCK, &offByte, 1);
    m.update(ANDROID_CONTROL_AWB_MODE, &awbMode, 1);
    m.update(ANDROID_CONTROL_CAPTURE_INTENT, &intent, 1);
    m.update(ANDROID_CONTROL_EFFECT_MODE, &offByte, 1);
    m.update(ANDROID_CONTROL_MODE, &ctrlMode, 1);
    m.update(ANDROID_CONTROL_SCENE_MODE, &offByte, 1);
    m.update(ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, &offByte, 1);
    m.update(ANDROID_CONTROL_ZOOM_RATIO, &zoom, 1);
    m.update(ANDROID_FLASH_MODE, &offByte, 1);
    m.update(ANDROID_JPEG_ORIENTATION, &zeroI32, 1);
    m.update(ANDROID_JPEG_QUALITY, &jpegQual, 1);
    m.update(ANDROID_JPEG_THUMBNAIL_QUALITY, &jpegQual, 1);
    m.update(ANDROID_JPEG_THUMBNAIL_SIZE, thumbSize, 2);
    m.update(ANDROID_LENS_APERTURE, &aperture, 1);
    m.update(ANDROID_LENS_FILTER_DENSITY, &filterDensity, 1);
    m.update(ANDROID_LENS_FOCAL_LENGTH, &focalLen, 1);
    m.update(ANDROID_LENS_FOCUS_DISTANCE, &focusDist, 1);
    m.update(ANDROID_LENS_OPTICAL_STABILIZATION_MODE, &offByte, 1);
    m.update(ANDROID_NOISE_REDUCTION_MODE, &offByte, 1);
    m.update(ANDROID_SCALER_CROP_REGION, cropRegion, 4);
    m.update(ANDROID_SENSOR_EXPOSURE_TIME, &defExpNs, 1);
    m.update(ANDROID_SENSOR_FRAME_DURATION, &defFrameDurNs, 1);
    m.update(ANDROID_SENSOR_SENSITIVITY, &defIso, 1);
    m.update(ANDROID_SENSOR_TEST_PATTERN_MODE, &zeroI32, 1);
    m.update(ANDROID_STATISTICS_FACE_DETECT_MODE, &offByte, 1);
    m.update(ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE, &offByte, 1);

    return m;
}

}  // namespace m86::camera
