/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace m86::camera {

enum class BayerOrder {
    RGGB,  // IMX230 (rear)
    GRBG,  // OV5670 (front)
};

struct CameraHwInfo {
    int32_t cameraId = -1;     // 0 = rear IMX230, 1 = front OV5670
    bool isRear = true;
    std::string videoDev;      // /dev/video2 or /dev/video3
    std::string csisSubdev;    // /dev/v4l-subdev0 or /dev/v4l-subdev2
    std::string sensorSubdev;  // /dev/v4l-subdev1 or /dev/v4l-subdev3
    std::string sensorName;
    uint32_t mbusCode = 0;
    uint32_t pixFmt = 0;
    BayerOrder bayer = BayerOrder::RGGB;
    uint32_t nativeWidth = 0;
    uint32_t nativeHeight = 0;
    int32_t sensorOrientation = 90;
    bool hasFlash = false;
    bool hasAf = false;
};

struct RawFrame {
    const uint16_t* data = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stridePixels = 0;  // bytesperline / 2
    uint32_t bufferIndex = 0;
    int64_t timestampNs = 0;
};

class V4L2Camera {
  public:
    explicit V4L2Camera(const CameraHwInfo& info);
    ~V4L2Camera();

    static std::vector<CameraHwInfo> discoverCameras();

    bool open();
    void close();
    bool isOpen() const { return mVideoFd >= 0; }

    bool startStream(uint32_t reqWidth, uint32_t reqHeight, uint32_t numBuffers = 4,
                     bool keepExposureAndFocus = false);
    void stopStream();
    bool isStreaming() const { return mStreaming; }

    bool dequeueFrame(RawFrame& out, int timeoutMs = 1000);
    bool requeueFrame(uint32_t index);

    void setExposureAndGain(int32_t exposureLines, float gainLinear);
    void setExposureNsAndGain(int64_t exposureNs, float gainLinear);
    void setAutoFocus(bool continuousAuto, int32_t manualPos = -1, bool forceWrite = false);
    int32_t getFocusPos();
    bool isAutoFocusContinuous() const { return mLastAfAuto; }
    int32_t readVl6180DistanceMm();

    int32_t getExposureMin() const { return mExpMin; }
    int32_t getExposureMax() const { return mDefaultExpMax; }
    int32_t getCurExposure() const { return mCurExp; }
    int64_t getCurExposureNs() const;
    int64_t getCurFrameDurationNs() const;
    float getCurGain() const { return mCurGain; }
    int32_t getCurIso() const;
    uint32_t getStreamWidth() const { return mWidth; }
    uint32_t getStreamHeight() const { return mHeight; }
    const CameraHwInfo& info() const { return mInfo; }

  private:
    struct MmapBuf {
        void* addr = nullptr;
        size_t length = 0;
    };

    bool setSubdevFmt(int fd, uint32_t pad, uint32_t& w, uint32_t& h, uint32_t code);
    void querySensorControls();
    bool setCtrl(int fd, uint32_t id, int32_t value);
    bool getCtrl(int fd, uint32_t id, int32_t& value);
    bool getExtCtrl64(int fd, uint32_t id, int64_t& value);
    void discoverVl6180();

    CameraHwInfo mInfo;
    int mVideoFd = -1;
    int mCsisFd = -1;
    int mSensorFd = -1;
    bool mStreaming = false;

    uint32_t mWidth = 0;
    uint32_t mHeight = 0;
    uint32_t mBytesPerLine = 0;
    uint32_t mSizeImage = 0;
    std::vector<MmapBuf> mBuffers;

    int32_t mExpMin = 4;
    int32_t mExpMax = 2000;
    int32_t mDefaultExpMax = 2000;
    int32_t mCurExp = 800;
    int32_t mVblankMin = 0;
    int32_t mVblankMax = 0;
    int32_t mVblankDef = 0;
    int32_t mCurVblank = 0;
    int32_t mHblank = 0;
    int64_t mPixelRate = 0;
    double mLineTimeNs = 15811.0;

    float mCurGain = 2.0f;
    int32_t mGainMin = 0;
    int32_t mGainMax = 480;
    bool mLastAfAuto = true;
    int32_t mLastAfPos = 236;
    std::string mVl6180DistPath;
};

}  // namespace m86::camera
