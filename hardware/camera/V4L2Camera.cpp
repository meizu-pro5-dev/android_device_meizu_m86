/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86V4L2Cam"

#include "V4L2Camera.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/v4l2-controls.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <log/log.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>

#ifndef MEDIA_BUS_FMT_SRGGB10_1X10
#define MEDIA_BUS_FMT_SRGGB10_1X10 0x300f
#endif
#ifndef MEDIA_BUS_FMT_SGRBG10_1X10
#define MEDIA_BUS_FMT_SGRBG10_1X10 0x300a
#endif

namespace m86::camera {

namespace {

constexpr uint32_t kNumV4L2Buffers = 4;

std::string readTrimmedFile(const std::string& path) {
    std::ifstream ifs(path);
    std::string line;
    if (!std::getline(ifs, line)) return {};
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ::ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

}  // namespace

std::vector<CameraHwInfo> V4L2Camera::discoverCameras() {
    std::string rearVideo, rearCsis, rearSensor;
    std::string frontVideo, frontCsis, frontSensor;

    DIR* dir = ::opendir("/sys/class/video4linux");
    if (!dir) {
        ALOGE("Failed to open /sys/class/video4linux: %s", strerror(errno));
        return {};
    }

    struct dirent* ent;
    while ((ent = ::readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string node = ent->d_name;
        std::string name = readTrimmedFile("/sys/class/video4linux/" + node + "/name");
        std::string devPath = "/dev/" + node;

        if (name == "fimc-bns.14020000.fimc-bns") {
            rearVideo = devPath;
        } else if (name == "csis-14000000.csis") {
            rearCsis = devPath;
        } else if (name.rfind("imx230", 0) == 0) {
            rearSensor = devPath;
        } else if (name == "fimc-bns.14030000.fimc-bns") {
            frontVideo = devPath;
        } else if (name == "csis-14010000.csis") {
            frontCsis = devPath;
        } else if (name.rfind("ov5670", 0) == 0) {
            frontSensor = devPath;
        }
    }
    ::closedir(dir);

    std::vector<CameraHwInfo> result;
    if (!rearVideo.empty() && !rearCsis.empty() && !rearSensor.empty()) {
        CameraHwInfo rear;
        rear.cameraId = 0;
        rear.isRear = true;
        rear.videoDev = rearVideo;
        rear.csisSubdev = rearCsis;
        rear.sensorSubdev = rearSensor;
        rear.sensorName = "Sony IMX230";
        rear.mbusCode = MEDIA_BUS_FMT_SRGGB10_1X10;
        rear.pixFmt = V4L2_PIX_FMT_SRGGB10;
        rear.bayer = BayerOrder::RGGB;
        rear.nativeWidth = 5344;
        rear.nativeHeight = 4016;
        rear.sensorOrientation = 90;
        rear.hasFlash = true;
        rear.hasAf = true;
        result.push_back(rear);
        ALOGI("Discovered Rear Camera 0 (IMX230): video=%s csis=%s sensor=%s",
              rearVideo.c_str(), rearCsis.c_str(), rearSensor.c_str());
    } else {
        ALOGW("Rear camera (IMX230) incomplete: video=%s csis=%s sensor=%s",
              rearVideo.c_str(), rearCsis.c_str(), rearSensor.c_str());
    }

    if (!frontVideo.empty() && !frontCsis.empty() && !frontSensor.empty()) {
        CameraHwInfo front;
        front.cameraId = 1;
        front.isRear = false;
        front.videoDev = frontVideo;
        front.csisSubdev = frontCsis;
        front.sensorSubdev = frontSensor;
        front.sensorName = "OmniVision OV5670";
        front.mbusCode = MEDIA_BUS_FMT_SGRBG10_1X10;
        front.pixFmt = V4L2_PIX_FMT_SGRBG10;
        front.bayer = BayerOrder::GRBG;
        front.nativeWidth = 2592;
        front.nativeHeight = 1944;
        front.sensorOrientation = 270;
        front.hasFlash = false;
        front.hasAf = false;
        result.push_back(front);
        ALOGI("Discovered Front Camera 1 (OV5670): video=%s csis=%s sensor=%s",
              frontVideo.c_str(), frontCsis.c_str(), frontSensor.c_str());
    } else {
        ALOGW("Front camera (OV5670) incomplete: video=%s csis=%s sensor=%s",
              frontVideo.c_str(), frontCsis.c_str(), frontSensor.c_str());
    }

    return result;
}

V4L2Camera::V4L2Camera(const CameraHwInfo& info) : mInfo(info) {}

V4L2Camera::~V4L2Camera() {
    close();
}

bool V4L2Camera::open() {
    if (mVideoFd >= 0) return true;

    mVideoFd = ::open(mInfo.videoDev.c_str(), O_RDWR | O_CLOEXEC);
    if (mVideoFd < 0) {
        ALOGE("open(%s) failed: %s", mInfo.videoDev.c_str(), strerror(errno));
        return false;
    }

    mCsisFd = ::open(mInfo.csisSubdev.c_str(), O_RDWR | O_CLOEXEC);
    if (mCsisFd < 0) {
        ALOGE("open(%s) failed: %s", mInfo.csisSubdev.c_str(), strerror(errno));
        close();
        return false;
    }

    mSensorFd = ::open(mInfo.sensorSubdev.c_str(), O_RDWR | O_CLOEXEC);
    if (mSensorFd < 0) {
        ALOGE("open(%s) failed: %s", mInfo.sensorSubdev.c_str(), strerror(errno));
        close();
        return false;
    }

    querySensorControls();
    if (mInfo.hasAf) {
        discoverVl6180();
    }
    return true;
}

void V4L2Camera::close() {
    stopStream();
    if (mSensorFd >= 0) {
        ::close(mSensorFd);
        mSensorFd = -1;
    }
    if (mCsisFd >= 0) {
        ::close(mCsisFd);
        mCsisFd = -1;
    }
    if (mVideoFd >= 0) {
        ::close(mVideoFd);
        mVideoFd = -1;
    }
}

bool V4L2Camera::setSubdevFmt(int fd, uint32_t pad, uint32_t& w, uint32_t& h, uint32_t code) {
    struct v4l2_subdev_format fmt {};
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    fmt.pad = pad;
    fmt.format.width = w;
    fmt.format.height = h;
    fmt.format.code = code;
    fmt.format.field = V4L2_FIELD_NONE;

    if (xioctl(fd, VIDIOC_SUBDEV_S_FMT, &fmt) < 0) {
        ALOGE("VIDIOC_SUBDEV_S_FMT(pad=%u, %ux%u, 0x%x) failed: %s", pad, w, h, code,
              strerror(errno));
        return false;
    }
    w = fmt.format.width;
    h = fmt.format.height;
    return true;
}

void V4L2Camera::discoverVl6180() {
    mVl6180DistPath.clear();
    DIR* dir = ::opendir("/sys/bus/iio/devices");
    if (!dir) return;
    struct dirent* ent;
    while ((ent = ::readdir(dir)) != nullptr) {
        if (std::strncmp(ent->d_name, "iio:device", 10) != 0) continue;
        std::string base = std::string("/sys/bus/iio/devices/") + ent->d_name;
        if (readTrimmedFile(base + "/name") == "vl6180") {
            mVl6180DistPath = base + "/in_distance_raw";
            ALOGI("Cam%d discovered VL6180 Laser ToF: %s", mInfo.cameraId, mVl6180DistPath.c_str());
            break;
        }
    }
    ::closedir(dir);
}

int32_t V4L2Camera::readVl6180DistanceMm() {
    if (mVl6180DistPath.empty()) return -1;
    std::string val = readTrimmedFile(mVl6180DistPath);
    if (val.empty()) return -1;
    char* end = nullptr;
    long mm = std::strtol(val.c_str(), &end, 10);
    if (!end || end == val.c_str()) return -1;
    return static_cast<int32_t>(mm);
}

void V4L2Camera::querySensorControls() {
    struct v4l2_queryctrl qc {};
    qc.id = V4L2_CID_EXPOSURE;
    if (xioctl(mSensorFd, VIDIOC_QUERYCTRL, &qc) == 0) {
        mExpMin = qc.minimum;
        mExpMax = qc.maximum;
        mDefaultExpMax = qc.maximum;
        mCurExp = std::clamp(qc.maximum / 2, mExpMin, mExpMax);
    }

    memset(&qc, 0, sizeof(qc));
    qc.id = V4L2_CID_ANALOGUE_GAIN;
    if (xioctl(mSensorFd, VIDIOC_QUERYCTRL, &qc) == 0) {
        mGainMin = qc.minimum;
        mGainMax = qc.maximum;
    }

    memset(&qc, 0, sizeof(qc));
    qc.id = V4L2_CID_VBLANK;
    if (xioctl(mSensorFd, VIDIOC_QUERYCTRL, &qc) == 0) {
        mVblankMin = qc.minimum;
        mVblankMax = qc.maximum;
        mVblankDef = qc.default_value;
        mCurVblank = mVblankDef;
        if (mHeight > 0 && mHeight + mVblankDef > 20) {
            mDefaultExpMax = std::min(mExpMax, static_cast<int32_t>(mHeight) + mVblankDef - 20);
        }
    }

    int32_t hb = 0;
    if (getCtrl(mSensorFd, V4L2_CID_HBLANK, hb)) {
        mHblank = hb;
    }
    int64_t pr = 0;
    if (getExtCtrl64(mSensorFd, V4L2_CID_PIXEL_RATE, pr) && pr > 0) {
        mPixelRate = pr;
    }

    if (mPixelRate > 0 && mWidth + static_cast<uint32_t>(std::max(0, mHblank)) > 0) {
        mLineTimeNs = static_cast<double>(mWidth + static_cast<uint32_t>(std::max(0, mHblank))) *
                      1e9 / static_cast<double>(mPixelRate);
    } else {
        mLineTimeNs = mInfo.isRear ? 15811.0 : 16667.0;
    }

    ALOGI("Cam%d controls: %ux%u exp=[%d..%d] vblank=[%d..%d def=%d] lineNs=%.1f gain=[%d..%d]",
          mInfo.cameraId, mWidth, mHeight, mExpMin, mDefaultExpMax, mVblankMin, mVblankMax,
          mVblankDef, mLineTimeNs, mGainMin, mGainMax);
}

bool V4L2Camera::setCtrl(int fd, uint32_t id, int32_t value) {
    if (fd < 0) return false;
    struct v4l2_control ctrl {};
    ctrl.id = id;
    ctrl.value = value;
    if (xioctl(fd, VIDIOC_S_CTRL, &ctrl) < 0) {
        return false;
    }
    return true;
}

bool V4L2Camera::getCtrl(int fd, uint32_t id, int32_t& value) {
    if (fd < 0) return false;
    struct v4l2_control ctrl {};
    ctrl.id = id;
    if (xioctl(fd, VIDIOC_G_CTRL, &ctrl) < 0) {
        return false;
    }
    value = ctrl.value;
    return true;
}

bool V4L2Camera::getExtCtrl64(int fd, uint32_t id, int64_t& value) {
    if (fd < 0) return false;
    struct v4l2_ext_control ec {};
    ec.id = id;
    struct v4l2_ext_controls ecs {};
    ecs.which = V4L2_CTRL_WHICH_CUR_VAL;
    ecs.count = 1;
    ecs.controls = &ec;
    if (xioctl(fd, VIDIOC_G_EXT_CTRLS, &ecs) < 0) {
        return false;
    }
    value = ec.value64;
    return true;
}

int64_t V4L2Camera::getCurExposureNs() const {
    return std::max<int64_t>(50000LL,
                             static_cast<int64_t>(std::llround(mCurExp * mLineTimeNs)));
}

int64_t V4L2Camera::getCurFrameDurationNs() const {
    int64_t totalLines = static_cast<int64_t>(mHeight) + std::max(0, mCurVblank);
    if (totalLines <= 0) return 33333333LL;
    return static_cast<int64_t>(std::llround(totalLines * mLineTimeNs));
}

int32_t V4L2Camera::getCurIso() const {
    return std::clamp(static_cast<int32_t>(std::lround(mCurGain * 100.0f)), 100, 1600);
}

void V4L2Camera::setExposureAndGain(int32_t exposureLines, float gainLinear) {
    if (mSensorFd < 0) return;

    // Restore default vblank (30 fps / 24 fps) when auto-AE runs within default frame length
    if (mVblankMax > mVblankMin && mCurVblank != mVblankDef && exposureLines <= mDefaultExpMax) {
        if (setCtrl(mSensorFd, V4L2_CID_VBLANK, mVblankDef)) {
            mCurVblank = mVblankDef;
            mExpMax = mDefaultExpMax;
        }
    }

    int32_t exp = std::clamp(exposureLines, mExpMin, mExpMax);
    float gain = std::clamp(gainLinear, 1.0f, 15.5f);

    if (exp != mCurExp) {
        if (setCtrl(mSensorFd, V4L2_CID_EXPOSURE, exp)) {
            mCurExp = exp;
        }
    }

    int32_t gainCode;
    if (mInfo.isRear) {
        // IMX230 SMIA hyperbolic gain code: gain = 512 / (512 - code), 0..480
        gainCode = static_cast<int32_t>(std::lround(512.0f - (512.0f / gain)));
    } else {
        // OV5670 real gain format in 1/128 steps: 128 = 1.0x .. 2047 = 15.99x
        gainCode = static_cast<int32_t>(std::lround(gain * 128.0f));
    }
    gainCode = std::clamp(gainCode, mGainMin, mGainMax);
    if (std::fabs(gain - mCurGain) > 0.02f) {
        if (setCtrl(mSensorFd, V4L2_CID_ANALOGUE_GAIN, gainCode)) {
            mCurGain = gain;
        }
    }
}

void V4L2Camera::setExposureNsAndGain(int64_t exposureNs, float gainLinear) {
    if (mSensorFd < 0) return;

    int64_t clampedNs = std::clamp<int64_t>(exposureNs, 50000LL, 500000000LL);
    int32_t reqLines = std::max(mExpMin, static_cast<int32_t>(std::llround(
                                                 static_cast<double>(clampedNs) / mLineTimeNs)));

    // Extend VBLANK dynamically if requested exposure exceeds the default frame length
    if (mVblankMax > mVblankMin && mHeight > 0) {
        int32_t neededVblank = std::max(mVblankDef,
                                        reqLines + 20 - static_cast<int32_t>(mHeight));
        neededVblank = std::clamp(neededVblank, mVblankMin, mVblankMax);
        if (neededVblank != mCurVblank) {
            if (setCtrl(mSensorFd, V4L2_CID_VBLANK, neededVblank)) {
                mCurVblank = neededVblank;
                mExpMax = static_cast<int32_t>(mHeight) + mCurVblank - 20;
            }
        }
    }

    setExposureAndGain(reqLines, gainLinear);
}

void V4L2Camera::setAutoFocus(bool continuousAuto, int32_t manualPos, bool forceWrite) {
    if (!mInfo.hasAf || mSensorFd < 0) return;
    if (continuousAuto != mLastAfAuto || forceWrite) {
        setCtrl(mSensorFd, V4L2_CID_FOCUS_AUTO, continuousAuto ? 1 : 0);
        mLastAfAuto = continuousAuto;
    }
    if (!continuousAuto && manualPos >= 0 && (manualPos != mLastAfPos || forceWrite)) {
        int32_t clamped = std::clamp(manualPos, 0, 1023);
        setCtrl(mSensorFd, V4L2_CID_FOCUS_ABSOLUTE, clamped);
        mLastAfPos = clamped;
    }
}

int32_t V4L2Camera::getFocusPos() {
    if (!mInfo.hasAf || mSensorFd < 0) return 0;
    int32_t val = mLastAfPos;
    if (getCtrl(mSensorFd, V4L2_CID_FOCUS_ABSOLUTE, val)) {
        mLastAfPos = std::clamp(val, 0, 1023);
    }
    return mLastAfPos;
}

bool V4L2Camera::startStream(uint32_t reqWidth, uint32_t reqHeight, uint32_t numBuffers,
                             bool keepExposureAndFocus) {
    if (mVideoFd < 0 && !open()) return false;
    if (mStreaming) {
        if (mWidth == reqWidth && mHeight == reqHeight) return true;
        stopStream();
    }

    uint32_t w = reqWidth;
    uint32_t h = reqHeight;

    // 1. Sensor subdev pad 0
    if (!setSubdevFmt(mSensorFd, 0, w, h, mInfo.mbusCode)) {
        return false;
    }
    // 2. CSIS sink pad 0 (propagates automatically to source pad 1)
    uint32_t csisW = w, csisH = h;
    if (!setSubdevFmt(mCsisFd, 0, csisW, csisH, mInfo.mbusCode)) {
        return false;
    }
    if (csisW != w || csisH != h) {
        ALOGW("Cam%d CSIS adjusted %ux%u -> %ux%u", mInfo.cameraId, w, h, csisW, csisH);
        w = csisW;
        h = csisH;
    }

    // 3. FIMC-BNS video capture node
    struct v4l2_format vfmt {};
    vfmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    vfmt.fmt.pix.width = w;
    vfmt.fmt.pix.height = h;
    vfmt.fmt.pix.pixelformat = mInfo.pixFmt;
    vfmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(mVideoFd, VIDIOC_S_FMT, &vfmt) < 0) {
        ALOGE("VIDIOC_S_FMT(%ux%u, 0x%x) failed: %s", w, h, mInfo.pixFmt, strerror(errno));
        return false;
    }

    mWidth = vfmt.fmt.pix.width;
    mHeight = vfmt.fmt.pix.height;
    mBytesPerLine = vfmt.fmt.pix.bytesperline;
    mSizeImage = vfmt.fmt.pix.sizeimage;

    // Re-query exposure, vblank, hblank, pixel_rate after sensor mode switch
    querySensorControls();
    mCurExp = -1;
    mCurGain = -1.0f;
    if (!keepExposureAndFocus) {
        // Start with balanced indoor exposure (75% of max lines, 2.5x gain)
        setExposureAndGain(std::max(mExpMin, (mDefaultExpMax * 3) / 4), 2.5f);
        if (mInfo.hasAf) {
            setCtrl(mSensorFd, V4L2_CID_FOCUS_AUTO, 1);
            mLastAfAuto = true;
        }
    }

    // 4. Allocate MMAP buffers
    struct v4l2_requestbuffers req {};
    req.count = std::clamp(numBuffers, 3u, kNumV4L2Buffers);
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mVideoFd, VIDIOC_REQBUFS, &req) < 0 || req.count < 3) {
        ALOGE("VIDIOC_REQBUFS failed (count=%u): %s", req.count, strerror(errno));
        return false;
    }

    mBuffers.resize(req.count);
    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(mVideoFd, VIDIOC_QUERYBUF, &buf) < 0) {
            ALOGE("VIDIOC_QUERYBUF(%u) failed: %s", i, strerror(errno));
            stopStream();
            return false;
        }
        void* p = ::mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, mVideoFd,
                         buf.m.offset);
        if (p == MAP_FAILED) {
            ALOGE("mmap(%u, %u) failed: %s", i, buf.length, strerror(errno));
            stopStream();
            return false;
        }
        mBuffers[i] = {p, buf.length};
    }

    for (uint32_t i = 0; i < mBuffers.size(); ++i) {
        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(mVideoFd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("Initial VIDIOC_QBUF(%u) failed: %s", i, strerror(errno));
            stopStream();
            return false;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(mVideoFd, VIDIOC_STREAMON, &type) < 0) {
        ALOGE("VIDIOC_STREAMON failed: %s", strerror(errno));
        stopStream();
        return false;
    }

    mStreaming = true;
    ALOGI("Cam%d streaming started: %ux%u bpl=%u size=%u bufs=%zu", mInfo.cameraId, mWidth,
          mHeight, mBytesPerLine, mSizeImage, mBuffers.size());
    return true;
}

void V4L2Camera::stopStream() {
    if (mVideoFd >= 0 && mStreaming) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(mVideoFd, VIDIOC_STREAMOFF, &type) < 0) {
            ALOGW("VIDIOC_STREAMOFF failed: %s", strerror(errno));
        }
        mStreaming = false;
    }

    for (auto& b : mBuffers) {
        if (b.addr && b.addr != MAP_FAILED) {
            ::munmap(b.addr, b.length);
        }
    }
    mBuffers.clear();

    if (mVideoFd >= 0) {
        struct v4l2_requestbuffers req {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        xioctl(mVideoFd, VIDIOC_REQBUFS, &req);
    }
}

bool V4L2Camera::dequeueFrame(RawFrame& out, int timeoutMs) {
    if (!mStreaming || mVideoFd < 0) return false;

    struct pollfd pfd {};
    pfd.fd = mVideoFd;
    pfd.events = POLLIN;
    int pr = TEMP_FAILURE_RETRY(::poll(&pfd, 1, timeoutMs));
    if (pr <= 0) {
        ALOGW("Cam%d poll timeout/err (pr=%d, errno=%d)", mInfo.cameraId, pr, errno);
        return false;
    }

    struct v4l2_buffer buf {};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mVideoFd, VIDIOC_DQBUF, &buf) < 0) {
        ALOGE("Cam%d VIDIOC_DQBUF failed: %s", mInfo.cameraId, strerror(errno));
        return false;
    }
    if (buf.index >= mBuffers.size()) {
        ALOGE("Cam%d invalid buffer index %u", mInfo.cameraId, buf.index);
        return false;
    }

    out.data = reinterpret_cast<const uint16_t*>(mBuffers[buf.index].addr);
    out.width = mWidth;
    out.height = mHeight;
    out.stridePixels = mBytesPerLine / 2;
    out.bufferIndex = buf.index;
    out.timestampNs = static_cast<int64_t>(buf.timestamp.tv_sec) * 1000000000LL +
                      static_cast<int64_t>(buf.timestamp.tv_usec) * 1000LL;
    return true;
}

bool V4L2Camera::requeueFrame(uint32_t index) {
    if (!mStreaming || mVideoFd < 0 || index >= mBuffers.size()) return false;
    struct v4l2_buffer buf {};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = index;
    return xioctl(mVideoFd, VIDIOC_QBUF, &buf) == 0;
}

}  // namespace m86::camera
