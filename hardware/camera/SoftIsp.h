/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "V4L2Camera.h"

#include <cstdint>
#include <system/graphics.h>

namespace m86::camera {

struct NormRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 1.0f;
    float y1 = 1.0f;
    bool valid = false;
};

struct ExifInfo {
    int64_t exposureTimeNs = 16666667LL;
    int32_t iso = 200;
    float focalLengthMm = 4.20f;
    int32_t focalLength35mm = 25;
    float fNumber = 2.2f;
    bool flashFired = false;
    bool awbManual = false;
    int32_t thumbW = 0;
    int32_t thumbH = 0;
    int32_t thumbQuality = 85;
};

struct IspSettings {
    bool aeEnabled = true;
    bool awbEnabled = true;
    uint8_t awbMode = 1;         // ANDROID_CONTROL_AWB_MODE_AUTO
    float aeCompEv = 0.0f;       // Exposure compensation in EV steps
    float zoomRatio = 1.0f;      // 1.0 .. 4.0
    NormRect cropRoi;            // Optional SCALER_CROP_REGION normalized [0..1]
    NormRect aeRoi;              // Optional weighted AE metering region [0..1]
    int32_t jpegQuality = 92;    // 1 .. 100
    int32_t jpegOrientation = 0; // 0, 90, 180, 270
    ExifInfo exif;
};

struct AeAwbResult {
    int32_t nextExposureLines = 800;
    float nextGainLinear = 2.0f;
    bool aeConverged = true;
    bool awbConverged = true;
    float meanLuma = 0.0f;
};

class SoftIsp {
  public:
    SoftIsp();

    void reset();

    // Update AE/AWB from sparse grid statistics of the current RAW10 frame.
    AeAwbResult updateStatsAndControl(const RawFrame& frame, BayerOrder order,
                                      const IspSettings& settings,
                                      int32_t curExp, int32_t minExp, int32_t maxExp,
                                      float curGain);

    // Fast normalized Tenengrad/gradient focus sharpness score for CDAF inside ROI.
    double computeFocusMetric(const RawFrame& frame, BayerOrder order,
                              const NormRect& roi) const;

    // Direct aspect-cropped Bayer10 -> YCbCr (NV12 / NV21 / YV12 / I420)
    void renderToYCbCr(const RawFrame& frame, BayerOrder order, const IspSettings& settings,
                       uint32_t dstW, uint32_t dstH, const android_ycbcr& ycbcr) const;

    // Multi-threaded 3x3 bilinear-demosaiced Bayer10 -> JPEG with full EXIF APP1 + thumbnail.
    // Returns encoded JPEG byte count, or 0 on error.
    size_t renderToJpeg(const RawFrame& frame, BayerOrder order, const IspSettings& settings,
                        uint32_t dstW, uint32_t dstH, uint8_t* dstBuf, size_t maxJpegBytes) const;

  private:
    void computeCropRect(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH,
                         const IspSettings& settings, uint32_t& cropX, uint32_t& cropY,
                         uint32_t& cropW, uint32_t& cropH) const;

    uint8_t mSrgbLut[1024];
    float mGainR = 1.45f;
    float mGainB = 1.35f;
    uint32_t mFrameCount = 0;
};

}  // namespace m86::camera
