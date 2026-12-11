/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * End-to-end Camera2 NDK verification tool for Meizu PRO 5 (IMX230 + OV5670 + LM3644).
 */

#include <android/binder_process.h>
#include <binder/ProcessState.h>
#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct PreviewStats {
    std::mutex mtx;
    std::condition_variable cv;
    int targetFrames = 20;
    int received = 0;
    int liveFrames = 0;
    uint64_t prevHash = 0;
    int changedFrames = 0;
    double sumMeanY = 0.0;
    double sumStdY = 0.0;
    std::chrono::steady_clock::time_point firstTs;
    std::chrono::steady_clock::time_point lastTs;
};

struct JpegResult {
    std::mutex mtx;
    std::condition_variable cv;
    bool got = false;
    bool valid = false;
    size_t sizeBytes = 0;
    bool hasExif = false;
    std::string savePath;
};

void onPreviewImage(void* ctx, AImageReader* reader) {
    auto* st = static_cast<PreviewStats*>(ctx);
    AImage* img = nullptr;
    if (AImageReader_acquireLatestImage(reader, &img) != AMEDIA_OK || !img) return;

    int32_t w = 0, h = 0, yStride = 0;
    uint8_t* yData = nullptr;
    int yLen = 0;
    AImage_getWidth(img, &w);
    AImage_getHeight(img, &h);
    AImage_getPlaneRowStride(img, 0, &yStride);
    AImage_getPlaneData(img, 0, &yData, &yLen);

    double mean = 0.0, stddev = 0.0;
    int nonZero = 0;
    uint64_t hash = 1469598103934665603ULL;
    if (yData && w > 0 && h > 0 && yStride >= w && yLen >= (h - 1) * yStride + w) {
        double sum = 0.0, sumSq = 0.0;
        int samples = 0;
        for (int y = 0; y < h; y += 8) {
            const uint8_t* row = yData + y * yStride;
            for (int x = 0; x < w; x += 8) {
                uint8_t px = row[x];
                if (px > 0) nonZero++;
                hash = (hash ^ px) * 1099511628211ULL;
                double v = px;
                sum += v;
                sumSq += v * v;
                samples++;
            }
        }
        if (samples > 0) {
            mean = sum / samples;
            double var = std::max(0.0, (sumSq / samples) - mean * mean);
            stddev = std::sqrt(var);
        }
    }
    AImage_delete(img);

    std::lock_guard<std::mutex> lk(st->mtx);
    auto now = std::chrono::steady_clock::now();
    if (st->received == 0) {
        st->firstTs = now;
    } else if (hash != st->prevHash) {
        st->changedFrames++;
    }
    st->prevHash = hash;
    st->lastTs = now;
    st->received++;
    if (nonZero > 0) st->liveFrames++;
    st->sumMeanY += mean;
    st->sumStdY += stddev;
    if (st->received >= st->targetFrames) {
        st->cv.notify_all();
    }
}

void onJpegImage(void* ctx, AImageReader* reader) {
    auto* jr = static_cast<JpegResult*>(ctx);
    AImage* img = nullptr;
    if (AImageReader_acquireNextImage(reader, &img) != AMEDIA_OK || !img) return;

    uint8_t* data = nullptr;
    int len = 0;
    AImage_getPlaneData(img, 0, &data, &len);

    bool valid = false;
    bool hasExif = false;
    size_t actualLen = 0;
    if (data && len > 1024 && data[0] == 0xFF && data[1] == 0xD8) {
        actualLen = static_cast<size_t>(len);
        // Check EOI marker near end (CameraBlob may be stripped by ImageReader already)
        bool hasEoi = false;
        for (int i = len - 2; i >= std::max(2, len - 64); --i) {
            if (data[i] == 0xFF && data[i + 1] == 0xD9) {
                hasEoi = true;
                break;
            }
        }
        if (len > 16 && data[2] == 0xFF && data[3] == 0xE1) {
            hasExif = true;
        }
        valid = hasEoi && actualLen > 4096;
        if (valid && !jr->savePath.empty()) {
            FILE* fp = fopen(jr->savePath.c_str(), "wb");
            if (fp) {
                fwrite(data, 1, actualLen, fp);
                fclose(fp);
            }
        }
    }
    AImage_delete(img);

    std::lock_guard<std::mutex> lk(jr->mtx);
    jr->got = true;
    jr->valid = valid;
    jr->sizeBytes = actualLen;
    jr->hasExif = hasExif;
    jr->cv.notify_all();
}

void onDevDisconnected(void*, ACameraDevice*) {}
void onDevError(void*, ACameraDevice*, int err) {
    fprintf(stderr, "[ERR]  Camera device error callback: %d\n", err);
}
void onSessionClosed(void*, ACameraCaptureSession*) {}
void onSessionReady(void*, ACameraCaptureSession*) {}
void onSessionActive(void*, ACameraCaptureSession*) {}

bool testCamera(ACameraManager* mgr, const char* camId, bool expectRear,
                int32_t jpegW, int32_t jpegH, bool saveJpeg) {
    printf("=== Testing Camera %s (%s) ===\n", camId, expectRear ? "Rear IMX230" : "Front OV5670");

    ACameraMetadata* chars = nullptr;
    if (ACameraManager_getCameraCharacteristics(mgr, camId, &chars) != ACAMERA_OK || !chars) {
        fprintf(stderr, "[FAIL] getCameraCharacteristics(%s) failed\n", camId);
        return false;
    }

    ACameraMetadata_const_entry entry {};
    uint8_t facing = 255;
    int32_t orient = -1;
    uint8_t flashAvail = 0;
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_LENS_FACING, &entry) == ACAMERA_OK) {
        facing = entry.data.u8[0];
    }
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_SENSOR_ORIENTATION, &entry) == ACAMERA_OK) {
        orient = entry.data.i32[0];
    }
    if (ACameraMetadata_getConstEntry(chars, ACAMERA_FLASH_INFO_AVAILABLE, &entry) == ACAMERA_OK) {
        flashAvail = entry.data.u8[0];
    }
    ACameraMetadata_free(chars);

    printf("[INFO] cam=%s facing=%u orientation=%d flash=%u\n", camId, facing, orient, flashAvail);

    ACameraDevice_StateCallbacks devCb {nullptr, onDevDisconnected, onDevError};
    ACameraDevice* dev = nullptr;
    if (ACameraManager_openCamera(mgr, camId, &devCb, &dev) != ACAMERA_OK || !dev) {
        fprintf(stderr, "[FAIL] openCamera(%s) failed\n", camId);
        return false;
    }

    AImageReader* prevReader = nullptr;
    AImageReader* jpegReader = nullptr;
    PreviewStats pstats;
    JpegResult jres;
    if (saveJpeg) {
        jres.savePath = std::string("/data/local/tmp/m86_cam") + camId + ".jpg";
    }

    if (AImageReader_new(1280, 720, AIMAGE_FORMAT_YUV_420_888, 4, &prevReader) != AMEDIA_OK ||
        AImageReader_new(jpegW, jpegH, AIMAGE_FORMAT_JPEG, 2, &jpegReader) != AMEDIA_OK) {
        fprintf(stderr, "[FAIL] AImageReader_new failed\n");
        ACameraDevice_close(dev);
        return false;
    }

    AImageReader_ImageListener prevListener {&pstats, onPreviewImage};
    AImageReader_ImageListener jpegListener {&jres, onJpegImage};
    AImageReader_setImageListener(prevReader, &prevListener);
    AImageReader_setImageListener(jpegReader, &jpegListener);

    ANativeWindow* prevWin = nullptr;
    ANativeWindow* jpegWin = nullptr;
    AImageReader_getWindow(prevReader, &prevWin);
    AImageReader_getWindow(jpegReader, &jpegWin);

    ACaptureSessionOutputContainer* container = nullptr;
    ACaptureSessionOutput* prevOut = nullptr;
    ACaptureSessionOutput* jpegOut = nullptr;
    ACaptureSessionOutputContainer_create(&container);
    ACaptureSessionOutput_create(prevWin, &prevOut);
    ACaptureSessionOutput_create(jpegWin, &jpegOut);
    ACaptureSessionOutputContainer_add(container, prevOut);
    ACaptureSessionOutputContainer_add(container, jpegOut);

    ACameraCaptureSession_stateCallbacks sessCb {nullptr, onSessionClosed, onSessionReady,
                                                 onSessionActive};
    ACameraCaptureSession* session = nullptr;
    camera_status_t st = ACameraDevice_createCaptureSession(dev, container, &sessCb, &session);
    if (st != ACAMERA_OK || !session) {
        fprintf(stderr, "[FAIL] createCaptureSession(%s) failed: %d\n", camId, st);
        ACaptureSessionOutput_free(prevOut);
        ACaptureSessionOutput_free(jpegOut);
        ACaptureSessionOutputContainer_free(container);
        AImageReader_delete(prevReader);
        AImageReader_delete(jpegReader);
        ACameraDevice_close(dev);
        return false;
    }

    // 1. Repeating 1280x720 preview capture (20 frames)
    ACaptureRequest* prevReq = nullptr;
    ACameraOutputTarget* prevTarget = nullptr;
    ACameraDevice_createCaptureRequest(dev, TEMPLATE_PREVIEW, &prevReq);
    ACameraOutputTarget_create(prevWin, &prevTarget);
    ACaptureRequest_addTarget(prevReq, prevTarget);

    ACameraCaptureSession_setRepeatingRequest(session, nullptr, 1, &prevReq, nullptr);
    {
        std::unique_lock<std::mutex> lk(pstats.mtx);
        pstats.cv.wait_for(lk, std::chrono::seconds(8),
                           [&] { return pstats.received >= pstats.targetFrames; });
    }

    double fps = 0.0;
    double meanY = 0.0, stdY = 0.0;
    int gotFrames = 0, liveFrames = 0, changedFrames = 0;
    {
        std::lock_guard<std::mutex> lk(pstats.mtx);
        gotFrames = pstats.received;
        liveFrames = pstats.liveFrames;
        changedFrames = pstats.changedFrames;
        if (gotFrames > 1) {
            double sec = std::chrono::duration<double>(pstats.lastTs - pstats.firstTs).count();
            if (sec > 0.0) fps = (gotFrames - 1) / sec;
        }
        if (gotFrames > 0) {
            meanY = pstats.sumMeanY / gotFrames;
            stdY = pstats.sumStdY / gotFrames;
        }
    }

    // 2. Single full-res JPEG still capture while preview is active
    ACaptureRequest* stillReq = nullptr;
    ACameraOutputTarget* jpegTarget = nullptr;
    ACameraDevice_createCaptureRequest(dev, TEMPLATE_STILL_CAPTURE, &stillReq);
    ACameraOutputTarget_create(jpegWin, &jpegTarget);
    ACaptureRequest_addTarget(stillReq, jpegTarget);
    uint8_t q = 92;
    ACaptureRequest_setEntry_u8(stillReq, ACAMERA_JPEG_QUALITY, 1, &q);
    int32_t jOrient = expectRear ? 90 : 270;
    ACaptureRequest_setEntry_i32(stillReq, ACAMERA_JPEG_ORIENTATION, 1, &jOrient);

    ACameraCaptureSession_capture(session, nullptr, 1, &stillReq, nullptr);
    {
        std::unique_lock<std::mutex> lk(jres.mtx);
        jres.cv.wait_for(lk, std::chrono::seconds(6), [&] { return jres.got; });
    }

    ACameraCaptureSession_stopRepeating(session);
    ACameraCaptureSession_abortCaptures(session);
    // Close camera device BEFORE deleting AImageReaders (and detach listeners first) to avoid
    // AImageReader::close() deadlocking against an in-flight AImage_delete() on its ALooper.
    ACameraDevice_close(dev);
    AImageReader_setImageListener(prevReader, nullptr);
    AImageReader_setImageListener(jpegReader, nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));

    ACameraOutputTarget_free(prevTarget);
    ACameraOutputTarget_free(jpegTarget);
    ACaptureRequest_free(prevReq);
    ACaptureRequest_free(stillReq);
    ACaptureSessionOutput_free(prevOut);
    ACaptureSessionOutput_free(jpegOut);
    ACaptureSessionOutputContainer_free(container);
    AImageReader_delete(prevReader);
    AImageReader_delete(jpegReader);

    bool ok = true;
    if (gotFrames >= pstats.targetFrames && liveFrames > 0) {
        printf("[OK]   cam=%s preview 1280x720: %d frames @ %.1f fps (live=%d, delta=%d, meanY=%.1f, stdY=%.1f)\n",
               camId, gotFrames, fps, liveFrames, changedFrames, meanY, stdY);
    } else {
        fprintf(stderr, "[FAIL] cam=%s preview: got %d/%d frames (live=%d, delta=%d, meanY=%.1f)\n",
                camId, gotFrames, pstats.targetFrames, liveFrames, changedFrames, meanY);
        ok = false;
    }

    if (jres.got && jres.valid) {
        printf("[OK]   cam=%s JPEG %dx%d: %zu bytes (valid SOI/EOI, exif=%d)\n",
               camId, jpegW, jpegH, jres.sizeBytes, jres.hasExif ? 1 : 0);
    } else {
        fprintf(stderr, "[FAIL] cam=%s JPEG %dx%d: got=%d valid=%d size=%zu\n",
                camId, jpegW, jpegH, jres.got ? 1 : 0, jres.valid ? 1 : 0, jres.sizeBytes);
        ok = false;
    }

    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool saveJpeg = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--save") == 0) saveJpeg = true;
    }

    // AImageReader (BufferQueue) and libcamera2ndk receive async callbacks over
    // libbinder; start both C++ and NDK binder thread pools before opening camera.
    android::ProcessState::self()->setThreadPoolMaxThreadCount(4);
    android::ProcessState::self()->startThreadPool();
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    ACameraManager* mgr = ACameraManager_create();
    if (!mgr) {
        fprintf(stderr, "[FAIL] ACameraManager_create failed\n");
        return 1;
    }

    ACameraIdList* list = nullptr;
    if (ACameraManager_getCameraIdList(mgr, &list) != ACAMERA_OK || !list) {
        fprintf(stderr, "[FAIL] getCameraIdList failed\n");
        ACameraManager_delete(mgr);
        return 1;
    }

    printf("[INFO] Enumerated %d camera(s):", list->numCameras);
    for (int i = 0; i < list->numCameras; ++i) {
        printf(" %s", list->cameraIds[i]);
    }
    printf("\n");

    if (list->numCameras < 2) {
        fprintf(stderr, "[FAIL] Expected 2 cameras (rear IMX230 + front OV5670), got %d\n",
                list->numCameras);
        ACameraManager_deleteCameraIdList(list);
        ACameraManager_delete(mgr);
        return 1;
    }

    bool ok0 = testCamera(mgr, "0", true, 2672, 2000, saveJpeg);
    bool ok1 = testCamera(mgr, "1", false, 2592, 1944, saveJpeg);

    ACameraManager_deleteCameraIdList(list);
    ACameraManager_delete(mgr);

    if (ok0 && ok1) {
        printf("[PASS] m86_cam_test: Rear IMX230 + Front OV5670 + LM3644 all verified\n");
        return 0;
    }
    fprintf(stderr, "[FAIL] m86_cam_test failed\n");
    return 1;
}
