/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * End-to-end hardware Codec2 verification tool for Exynos 7420 s5p-mfc v9
 * (c2.v4l2.avc.{encoder,decoder}, c2.v4l2.hevc.{encoder,decoder}, and MP4 playback).
 */

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

#include <android/binder_process.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>

namespace {

constexpr int32_t kColorFormatNV12 = 21;            // COLOR_FormatYUV420SemiPlanar
constexpr int32_t kColorFormatFlexible = 0x7f420888; // COLOR_FormatYUV420Flexible

struct EncodedChunk {
    std::vector<uint8_t> data;
    int64_t ptsUs;
    uint32_t flags;
};

static bool validateAnnexBChunk(const EncodedChunk& c, const char* mime, size_t idx,
                                int& idrCount) {
    const auto& d = c.data;
    if (d.size() < 5) {
        printf("[FAIL] chunk[%zu] too short (%zu bytes)\n", idx, d.size());
        return false;
    }
    bool hasStartCode = (d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 1) ||
                        (d[0] == 0 && d[1] == 0 && d[2] == 1);
    if (!hasStartCode) {
        printf("[FAIL] chunk[%zu] missing Annex-B start code: %02x %02x %02x %02x %02x (len=%zu)\n",
               idx, d[0], d[1], d[2], d[3], d[4], d.size());
        return false;
    }
    // Detect >=64-byte zero holes (guards against SysMMU / DMA-BUF cache regressions)
    size_t zrun = 0;
    for (size_t i = 0; i < d.size(); ++i) {
        if (d[i] == 0) {
            if (++zrun >= 64) {
                printf("[FAIL] chunk[%zu] has >=64-byte zero hole around offset 0x%zx (len=%zu)\n",
                       idx, i + 1 - zrun, d.size());
                return false;
            }
        } else {
            zrun = 0;
        }
    }
    // Verify H.264 IDR NAL (type 5) presence on keyframes
    if (strcmp(mime, "video/avc") == 0) {
        for (size_t i = 0; i + 4 < d.size(); ++i) {
            if (d[i] == 0 && d[i + 1] == 0 &&
                ((d[i + 2] == 0 && d[i + 3] == 1 && i + 4 < d.size()) ||
                 (d[i + 2] == 1))) {
                size_t hdr = (d[i + 2] == 1) ? (i + 3) : (i + 4);
                uint8_t nalType = d[hdr] & 0x1f;
                if (nalType == 5) {
                    idrCount++;
                    break;
                }
            }
        }
    }
    return true;
}

static void fillSyntheticNV12(uint8_t* dst, int w, int h, int frameIdx) {
    // Y plane: moving diagonal gradient
    for (int y = 0; y < h; ++y) {
        uint8_t* row = dst + y * w;
        for (int x = 0; x < w; ++x) {
            row[x] = static_cast<uint8_t>(16 + ((x + y + frameIdx * 11) % 219));
        }
    }
    // UV plane: alternating color tint
    uint8_t* uv = dst + w * h;
    for (int y = 0; y < h / 2; ++y) {
        uint8_t* row = uv + y * w;
        for (int x = 0; x < w; x += 2) {
            row[x] = static_cast<uint8_t>(64 + ((x / 8 + frameIdx * 5) % 128));
            row[x + 1] = static_cast<uint8_t>(64 + ((y / 4 + frameIdx * 7) % 128));
        }
    }
}

static bool testSurfaceDecode(const char* label, const char* mime,
                              const char* decName, int width, int height,
                              const std::vector<EncodedChunk>& chunks,
                              int expectedFrames);

static bool testEncodeAndDecode(const char* label, const char* mime,
                                const char* encName, const char* decName,
                                int width, int height, int numFrames, int bitrate) {
    printf("=== Testing %s %dx%d (%d frames @ %d Mbps) ===\n",
           label, width, height, numFrames, bitrate / 1000000);

    // 1. Hardware Encode
    AMediaCodec* enc = AMediaCodec_createCodecByName(encName);
    if (!enc) {
        printf("[FAIL] Could not create encoder %s\n", encName);
        return false;
    }

    AMediaFormat* encFmt = AMediaFormat_new();
    AMediaFormat_setString(encFmt, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(encFmt, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(encFmt, AMEDIAFORMAT_KEY_HEIGHT, height);
    AMediaFormat_setInt32(encFmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorFormatNV12);
    AMediaFormat_setInt32(encFmt, AMEDIAFORMAT_KEY_BIT_RATE, bitrate);
    AMediaFormat_setInt32(encFmt, AMEDIAFORMAT_KEY_FRAME_RATE, 30);
    AMediaFormat_setInt32(encFmt, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 10);

    media_status_t st = AMediaCodec_configure(
            enc, encFmt, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    AMediaFormat_delete(encFmt);
    if (st != AMEDIA_OK) {
        printf("[FAIL] %s configure failed: %d\n", encName, st);
        AMediaCodec_delete(enc);
        return false;
    }
    if ((st = AMediaCodec_start(enc)) != AMEDIA_OK) {
        printf("[FAIL] %s start failed: %d\n", encName, st);
        AMediaCodec_delete(enc);
        return false;
    }

    std::vector<EncodedChunk> chunks;
    size_t totalBytes = 0;
    int keyFrames = 0;
    int sent = 0;
    bool inputEos = false;
    bool outputEos = false;
    auto t0 = std::chrono::steady_clock::now();

    for (int iter = 0; iter < 500 && !outputEos; ++iter) {
        if (!inputEos) {
            ssize_t inIdx = AMediaCodec_dequeueInputBuffer(enc, 10000);
            if (inIdx >= 0) {
                size_t bufSize = 0;
                uint8_t* buf = AMediaCodec_getInputBuffer(enc, inIdx, &bufSize);
                if (sent < numFrames) {
                    size_t needed = static_cast<size_t>(width) * height * 3 / 2;
                    if (!buf || bufSize < needed) {
                        printf("[FAIL] %s input buffer too small (%zu < %zu)\n",
                               encName, bufSize, needed);
                        AMediaCodec_stop(enc);
                        AMediaCodec_delete(enc);
                        return false;
                    }
                    if (sent == numFrames / 2) {
                        // Explicitly verify V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME (e_frame_insertion)
                        AMediaFormat* syncParam = AMediaFormat_new();
                        AMediaFormat_setInt32(syncParam, "request-sync", 0);
                        AMediaCodec_setParameters(enc, syncParam);
                        AMediaFormat_delete(syncParam);
                    }
                    fillSyntheticNV12(buf, width, height, sent);
                    int64_t ptsUs = static_cast<int64_t>(sent) * 33333;
                    uint32_t flags = (sent == numFrames - 1)
                            ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0;
                    AMediaCodec_queueInputBuffer(enc, inIdx, 0, needed, ptsUs, flags);
                    sent++;
                    if (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) inputEos = true;
                }
            }
        }

        AMediaCodecBufferInfo info{};
        ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(enc, &info, 20000);
        if (outIdx >= 0) {
            size_t outCap = 0;
            uint8_t* outBuf = AMediaCodec_getOutputBuffer(enc, outIdx, &outCap);
            if (outBuf && info.size > 0) {
                EncodedChunk c;
                c.data.assign(outBuf + info.offset, outBuf + info.offset + info.size);
                c.ptsUs = info.presentationTimeUs;
                c.flags = info.flags;
                totalBytes += info.size;
                if (info.flags & 1 /* BUFFER_FLAG_KEY_FRAME */) keyFrames++;
                chunks.push_back(std::move(c));
            }
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outputEos = true;
            AMediaCodec_releaseOutputBuffer(enc, outIdx, false);
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    double encMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    AMediaCodec_stop(enc);
    AMediaCodec_delete(enc);

    if (!outputEos || chunks.empty() || totalBytes < 4096 || keyFrames < 2) {
        printf("[FAIL] %s encode incomplete: eos=%d chunks=%zu bytes=%zu keyframes=%d (expected >=2)\n",
               encName, outputEos, chunks.size(), totalBytes, keyFrames);
        return false;
    }
    int idrCount = 0;
    for (size_t i = 0; i < chunks.size(); ++i) {
        if (!validateAnnexBChunk(chunks[i], mime, i, idrCount)) {
            return false;
        }
    }
    if (strcmp(mime, "video/avc") == 0 && idrCount < 2) {
        printf("[FAIL] %s produced only %d IDR NALs (expected >=2; check MFCv9 open_gop)\n",
               encName, idrCount);
        return false;
    }
    printf("[OK]   %s encoded %d frames -> %zu chunks (%zu bytes, %d keyframes, Annex-B & 0-hole OK) in %.1f ms (%.1f fps)\n",
           encName, numFrames, chunks.size(), totalBytes, keyFrames,
           encMs, numFrames * 1000.0 / (encMs > 0.1 ? encMs : 0.1));

    // 2. Hardware Decode the encoded bitstream
    AMediaCodec* dec = AMediaCodec_createCodecByName(decName);
    if (!dec) {
        printf("[FAIL] Could not create decoder %s\n", decName);
        return false;
    }

    AMediaFormat* decFmt = AMediaFormat_new();
    AMediaFormat_setString(decFmt, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(decFmt, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(decFmt, AMEDIAFORMAT_KEY_HEIGHT, height);
    AMediaFormat_setInt32(decFmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorFormatFlexible);

    st = AMediaCodec_configure(dec, decFmt, nullptr, nullptr, 0);
    AMediaFormat_delete(decFmt);
    if (st != AMEDIA_OK) {
        printf("[FAIL] %s configure failed: %d\n", decName, st);
        AMediaCodec_delete(dec);
        return false;
    }
    if ((st = AMediaCodec_start(dec)) != AMEDIA_OK) {
        printf("[FAIL] %s start failed: %d\n", decName, st);
        AMediaCodec_delete(dec);
        return false;
    }

    size_t chunkIdx = 0;
    bool decInEos = false;
    bool decOutEos = false;
    int decodedFrames = 0;
    int nonZeroFrames = 0;
    auto td0 = std::chrono::steady_clock::now();

    for (int iter = 0; iter < 800 && !decOutEos; ++iter) {
        if (!decInEos) {
            ssize_t inIdx = AMediaCodec_dequeueInputBuffer(dec, 10000);
            if (inIdx >= 0) {
                if (chunkIdx < chunks.size()) {
                    const auto& c = chunks[chunkIdx++];
                    size_t cap = 0;
                    uint8_t* dst = AMediaCodec_getInputBuffer(dec, inIdx, &cap);
                    if (!dst || cap < c.data.size()) {
                        printf("[FAIL] %s input buffer too small\n", decName);
                        AMediaCodec_stop(dec);
                        AMediaCodec_delete(dec);
                        return false;
                    }
                    memcpy(dst, c.data.data(), c.data.size());
                    uint32_t f = (c.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG)
                            ? AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG : 0;
                    AMediaCodec_queueInputBuffer(dec, inIdx, 0, c.data.size(), c.ptsUs, f);
                } else {
                    AMediaCodec_queueInputBuffer(
                            dec, inIdx, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    decInEos = true;
                }
            }
        }

        AMediaCodecBufferInfo info{};
        ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(dec, &info, 20000);
        if (outIdx >= 0) {
            size_t outCap = 0;
            uint8_t* outBuf = AMediaCodec_getOutputBuffer(dec, outIdx, &outCap);
            if (outBuf && info.size > 0) {
                decodedFrames++;
                uint64_t sum = 0;
                size_t sampleLen = std::min<size_t>(info.size, 4096);
                for (size_t k = 0; k < sampleLen; ++k) sum += outBuf[info.offset + k];
                if (sum > 0) nonZeroFrames++;
            }
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) decOutEos = true;
            AMediaCodec_releaseOutputBuffer(dec, outIdx, false);
        } else if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* outFmt = AMediaCodec_getOutputFormat(dec);
            if (outFmt) {
                int32_t ow = 0, oh = 0;
                AMediaFormat_getInt32(outFmt, AMEDIAFORMAT_KEY_WIDTH, &ow);
                AMediaFormat_getInt32(outFmt, AMEDIAFORMAT_KEY_HEIGHT, &oh);
                printf("[INFO] %s output format changed: %dx%d\n", decName, ow, oh);
                AMediaFormat_delete(outFmt);
            }
        }
    }

    auto td1 = std::chrono::steady_clock::now();
    double decMs = std::chrono::duration<double, std::milli>(td1 - td0).count();
    AMediaCodec_stop(dec);
    AMediaCodec_delete(dec);

    if (!decOutEos || decodedFrames < numFrames - 2 || nonZeroFrames == 0) {
        printf("[FAIL] %s decode incomplete: eos=%d decoded=%d/%d nonZero=%d\n",
               decName, decOutEos, decodedFrames, numFrames, nonZeroFrames);
        return false;
    }
    printf("[OK]   %s decoded %d/%d non-zero frames (eos=1) in %.1f ms (%.1f fps)\n",
           decName, decodedFrames, numFrames, decMs,
           decodedFrames * 1000.0 / (decMs > 0.1 ? decMs : 0.1));

    // Also verify real Surface (IGBA / C2IgbaBlockPool) output via legacy OMX alias
    const char* omxAlias = (strcmp(mime, "video/hevc") == 0)
                                   ? "OMX.Exynos.HEVC.Decoder"
                                   : "OMX.Exynos.AVC.Decoder";
    if (!testSurfaceDecode(label, mime, omxAlias, width, height, chunks, numFrames)) {
        return false;
    }
    return true;
}

static bool testSurfaceDecode(const char* label, const char* mime,
                              const char* decName, int width, int height,
                              const std::vector<EncodedChunk>& chunks,
                              int expectedFrames) {
    printf("=== Testing %s Surface Decode via %s (%dx%d) ===\n",
           label, decName, width, height);

    AImageReader* reader = nullptr;
    media_status_t mst = AImageReader_new(width, height, AIMAGE_FORMAT_PRIVATE, 12, &reader);
    if (mst != AMEDIA_OK || !reader) {
        printf("[FAIL] AImageReader_new failed: %d\n", mst);
        return false;
    }
    ANativeWindow* window = nullptr;
    mst = AImageReader_getWindow(reader, &window);
    if (mst != AMEDIA_OK || !window) {
        printf("[FAIL] AImageReader_getWindow failed: %d\n", mst);
        AImageReader_delete(reader);
        return false;
    }

    AMediaCodec* dec = AMediaCodec_createCodecByName(decName);
    if (!dec) {
        printf("[FAIL] Could not create surface decoder %s\n", decName);
        AImageReader_delete(reader);
        return false;
    }

    AMediaFormat* decFmt = AMediaFormat_new();
    AMediaFormat_setString(decFmt, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(decFmt, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(decFmt, AMEDIAFORMAT_KEY_HEIGHT, height);
    mst = AMediaCodec_configure(dec, decFmt, window, nullptr, 0);
    AMediaFormat_delete(decFmt);
    if (mst != AMEDIA_OK || AMediaCodec_start(dec) != AMEDIA_OK) {
        printf("[FAIL] %s surface configure/start failed: %d\n", decName, mst);
        AMediaCodec_delete(dec);
        AImageReader_delete(reader);
        return false;
    }

    size_t sendIdx = 0;
    bool inEos = false;
    bool outEos = false;
    int renderedFrames = 0;
    int acquiredImages = 0;
    auto t0 = std::chrono::steady_clock::now();

    for (int iter = 0; iter < 600 && !outEos; ++iter) {
        if (!inEos) {
            ssize_t inIdx = AMediaCodec_dequeueInputBuffer(dec, 5000);
            if (inIdx >= 0) {
                if (sendIdx < chunks.size()) {
                    size_t cap = 0;
                    uint8_t* dst = AMediaCodec_getInputBuffer(dec, inIdx, &cap);
                    const auto& c = chunks[sendIdx];
                    if (dst && c.data.size() <= cap) {
                        memcpy(dst, c.data.data(), c.data.size());
                        AMediaCodec_queueInputBuffer(dec, inIdx, 0, c.data.size(), c.ptsUs, c.flags);
                    }
                    sendIdx++;
                } else {
                    AMediaCodec_queueInputBuffer(
                            dec, inIdx, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    inEos = true;
                }
            }
        }
        AMediaCodecBufferInfo info{};
        ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(dec, &info, 15000);
        if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* outFmt = AMediaCodec_getOutputFormat(dec);
            int32_t ow = 0, oh = 0;
            AMediaFormat_getInt32(outFmt, AMEDIAFORMAT_KEY_WIDTH, &ow);
            AMediaFormat_getInt32(outFmt, AMEDIAFORMAT_KEY_HEIGHT, &oh);
            printf("[INFO] %s surface output format changed: %dx%d\n", decName, ow, oh);
            AMediaFormat_delete(outFmt);
        } else if (outIdx >= 0) {
            bool hasFrame = (info.size > 0);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outEos = true;
            AMediaCodec_releaseOutputBuffer(dec, outIdx, hasFrame);
            if (hasFrame) {
                renderedFrames++;
                AImage* img = nullptr;
                while (AImageReader_acquireNextImage(reader, &img) == AMEDIA_OK && img) {
                    acquiredImages++;
                    AImage_delete(img);
                    img = nullptr;
                }
            }
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    double decMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    AImage* img = nullptr;
    while (AImageReader_acquireNextImage(reader, &img) == AMEDIA_OK && img) {
        acquiredImages++;
        AImage_delete(img);
        img = nullptr;
    }

    AMediaCodec_stop(dec);
    AMediaCodec_delete(dec);
    AImageReader_delete(reader);

    if (renderedFrames < expectedFrames / 2 || !outEos) {
        printf("[FAIL] %s surface decode failed: rendered=%d/%d acquired=%d eos=%d\n",
               decName, renderedFrames, expectedFrames, acquiredImages, outEos);
        return false;
    }
    printf("[OK]   %s surface-decoded %d/%d frames (acquired=%d, eos=1) in %.1f ms (%.1f fps)\n",
           decName, renderedFrames, expectedFrames, acquiredImages, decMs,
           renderedFrames * 1000.0 / decMs);
    return true;
}

static bool testDecodeFile(const char* path, const char* decName, bool useSurface) {
    printf("=== Testing MP4 file decode (%s via %s) ===\n", path, decName);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("[FAIL] Could not open %s\n", path);
        return false;
    }
    off_t sz = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);

    AMediaExtractor* ex = AMediaExtractor_new();
    media_status_t st = AMediaExtractor_setDataSourceFd(ex, fd, 0, sz);
    close(fd);
    if (st != AMEDIA_OK) {
        printf("[FAIL] AMediaExtractor_setDataSourceFd failed: %d\n", st);
        AMediaExtractor_delete(ex);
        return false;
    }

    size_t trackCount = AMediaExtractor_getTrackCount(ex);
    AMediaFormat* fmt = nullptr;
    for (size_t i = 0; i < trackCount; ++i) {
        AMediaFormat* tf = AMediaExtractor_getTrackFormat(ex, i);
        const char* mime = nullptr;
        if (AMediaFormat_getString(tf, AMEDIAFORMAT_KEY_MIME, &mime) &&
            mime && strncmp(mime, "video/", 6) == 0) {
            AMediaExtractor_selectTrack(ex, i);
            fmt = tf;
            printf("[INFO] Selected video track %zu (%s)\n", i, mime);
            break;
        }
        AMediaFormat_delete(tf);
    }
    if (!fmt) {
        printf("[FAIL] No video track found in %s\n", path);
        AMediaExtractor_delete(ex);
        return false;
    }

    AMediaCodec* dec = AMediaCodec_createCodecByName(decName);
    if (!dec) {
        printf("[FAIL] Could not create %s\n", decName);
        AMediaFormat_delete(fmt);
        AMediaExtractor_delete(ex);
        return false;
    }

    AImageReader* reader = nullptr;
    ANativeWindow* window = nullptr;
    if (useSurface) {
        int32_t w = 1920, h = 1080;
        AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &w);
        AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &h);
        if (AImageReader_new(w, h, AIMAGE_FORMAT_PRIVATE, 12, &reader) != AMEDIA_OK ||
            AImageReader_getWindow(reader, &window) != AMEDIA_OK || !window) {
            printf("[FAIL] Could not create AImageReader surface (%dx%d)\n", w, h);
            AMediaCodec_delete(dec);
            if (reader) AImageReader_delete(reader);
            AMediaFormat_delete(fmt);
            AMediaExtractor_delete(ex);
            return false;
        }
    }

    st = AMediaCodec_configure(dec, fmt, window, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK || AMediaCodec_start(dec) != AMEDIA_OK) {
        printf("[FAIL] %s configure/start failed: %d\n", decName, st);
        AMediaCodec_delete(dec);
        if (reader) AImageReader_delete(reader);
        AMediaExtractor_delete(ex);
        return false;
    }

    bool inEos = false;
    bool outEos = false;
    int decodedFrames = 0;
    for (int iter = 0; iter < 2000 && !outEos; ++iter) {
        if (!inEos) {
            ssize_t inIdx = AMediaCodec_dequeueInputBuffer(dec, 10000);
            if (inIdx >= 0) {
                size_t cap = 0;
                uint8_t* dst = AMediaCodec_getInputBuffer(dec, inIdx, &cap);
                ssize_t sampleSize = AMediaExtractor_readSampleData(ex, dst, cap);
                if (sampleSize < 0) {
                    AMediaCodec_queueInputBuffer(
                            dec, inIdx, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    inEos = true;
                } else {
                    int64_t pts = AMediaExtractor_getSampleTime(ex);
                    AMediaCodec_queueInputBuffer(dec, inIdx, 0, sampleSize, pts, 0);
                    AMediaExtractor_advance(ex);
                }
            }
        }
        AMediaCodecBufferInfo info{};
        ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(dec, &info, 20000);
        if (outIdx >= 0) {
            bool hasFrame = (info.size > 0);
            if (hasFrame) decodedFrames++;
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outEos = true;
            AMediaCodec_releaseOutputBuffer(dec, outIdx, useSurface && hasFrame);
            if (reader && hasFrame) {
                AImage* img = nullptr;
                while (AImageReader_acquireNextImage(reader, &img) == AMEDIA_OK && img) {
                    AImage_delete(img);
                    img = nullptr;
                }
            }
        }
    }

    if (reader) {
        AImage* img = nullptr;
        while (AImageReader_acquireNextImage(reader, &img) == AMEDIA_OK && img) {
            AImage_delete(img);
            img = nullptr;
        }
    }
    AMediaCodec_stop(dec);
    AMediaCodec_delete(dec);
    if (reader) AImageReader_delete(reader);
    AMediaExtractor_delete(ex);

    if (!outEos || decodedFrames == 0) {
        printf("[FAIL] File decode failed: eos=%d frames=%d\n", outEos, decodedFrames);
        return false;
    }
    printf("[OK]   Decoded %d frames from %s via %s (%s, eos=1)\n",
           decodedFrames, path, decName, useSurface ? "surface" : "bytebuffer");
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    // Codec2 AIDL delivers onWorkDone() callbacks asynchronously over binder;
    // a binder thread pool is mandatory for native AMediaCodec clients.
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    if (argc == 3 && strcmp(argv[1], "--file") == 0) {
        return testDecodeFile(argv[2], "c2.v4l2.avc.decoder", false) ? 0 : 1;
    }
    if (argc == 3 && strcmp(argv[1], "--surface-file") == 0) {
        return testDecodeFile(argv[2], "OMX.Exynos.AVC.Decoder", true) ? 0 : 1;
    }

    bool ok = true;
    ok &= testEncodeAndDecode("H.264 1080p", "video/avc",
                              "c2.v4l2.avc.encoder", "c2.v4l2.avc.decoder",
                              1920, 1080, 24, 8000000);
    ok &= testEncodeAndDecode("HEVC 1080p", "video/hevc",
                              "c2.v4l2.hevc.encoder", "c2.v4l2.hevc.decoder",
                              1920, 1080, 24, 8000000);
    ok &= testEncodeAndDecode("H.264 4K UHD", "video/avc",
                              "c2.v4l2.avc.encoder", "c2.v4l2.avc.decoder",
                              3840, 2160, 16, 32000000);
    ok &= testEncodeAndDecode("HEVC 4K UHD", "video/hevc",
                              "c2.v4l2.hevc.encoder", "c2.v4l2.hevc.decoder",
                              3840, 2160, 16, 24000000);
    if (ok) {
        printf("[PASS] m86_c2_test: s5p-mfc v9 1080p + 4K H.264 & HEVC + forced-keyframe passed\n");
        return 0;
    }
    printf("[FAIL] m86_c2_test: one or more Codec2 tests failed\n");
    return 1;
}
