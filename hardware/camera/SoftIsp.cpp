/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86SoftIsp"

#include "SoftIsp.h"

#include <jpeglib.h>
#include <log/log.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <csetjmp>
#include <cstring>
#include <thread>
#include <vector>

namespace m86::camera {

namespace {

inline uint8_t clampU8(int32_t v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline int32_t clamp10(int32_t v) {
    return v < 0 ? 0 : (v > 1023 ? 1023 : v);
}

// Read 10-bit unpacked Bayer quad at even coordinates (qx, qy).
inline void readQuad(const uint16_t* row0, const uint16_t* row1, uint32_t qx, BayerOrder order,
                     int32_t& r, int32_t& g, int32_t& b) {
    int32_t p00 = static_cast<int32_t>(row0[qx] & 0x3ff) - 64;
    int32_t p01 = static_cast<int32_t>(row0[qx + 1] & 0x3ff) - 64;
    int32_t p10 = static_cast<int32_t>(row1[qx] & 0x3ff) - 64;
    int32_t p11 = static_cast<int32_t>(row1[qx + 1] & 0x3ff) - 64;
    if (p00 < 0) p00 = 0;
    if (p01 < 0) p01 = 0;
    if (p10 < 0) p10 = 0;
    if (p11 < 0) p11 = 0;

    if (order == BayerOrder::RGGB) {
        r = p00;
        g = (p01 + p10) >> 1;
        b = p11;
    } else {
        // GRBG (OV5670)
        g = (p00 + p11) >> 1;
        r = p01;
        b = p10;
    }
}

struct MemJpegDest {
    jpeg_destination_mgr pub;
    uint8_t* outBuf;
    size_t maxBytes;
    size_t written;
    bool overflow;
};

void memInitDest(j_compress_ptr cinfo) {
    auto* dest = reinterpret_cast<MemJpegDest*>(cinfo->dest);
    dest->pub.next_output_byte = dest->outBuf;
    dest->pub.free_in_buffer = dest->maxBytes;
    dest->written = 0;
    dest->overflow = false;
}

boolean memEmptyOutput(j_compress_ptr cinfo) {
    auto* dest = reinterpret_cast<MemJpegDest*>(cinfo->dest);
    dest->overflow = true;
    dest->written = dest->maxBytes;
    dest->pub.next_output_byte = dest->outBuf;
    dest->pub.free_in_buffer = dest->maxBytes;
    return TRUE;
}

void memTermDest(j_compress_ptr cinfo) {
    auto* dest = reinterpret_cast<MemJpegDest*>(cinfo->dest);
    if (!dest->overflow) {
        dest->written = dest->maxBytes - dest->pub.free_in_buffer;
    }
}

struct JpegErrorMgr {
    jpeg_error_mgr pub;
    jmp_buf env;
};

void jpegErrorExit(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegErrorMgr*>(cinfo->err);
    longjmp(err->env, 1);
}

// Build a minimal valid EXIF APP1 payload with Make, Model, and Orientation.
std::vector<uint8_t> buildExifApp1(int32_t orientationDeg) {
    uint16_t orientVal = 1;
    switch (((orientationDeg % 360) + 360) % 360) {
        case 90:
            orientVal = 6;
            break;
        case 180:
            orientVal = 3;
            break;
        case 270:
            orientVal = 8;
            break;
        default:
            orientVal = 1;
            break;
    }

    static constexpr const char kMake[] = "Meizu";   // 6 bytes incl NUL
    static constexpr const char kModel[] = "PRO 5";  // 6 bytes incl NUL

    std::vector<uint8_t> buf;
    buf.reserve(96);

    auto pushU16 = [&](uint16_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xff));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    };
    auto pushU32 = [&](uint32_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xff));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
        buf.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
        buf.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
    };

    // "Exif\0\0"
    buf.insert(buf.end(), {'E', 'x', 'i', 'f', 0, 0});
    // TIFF header (offset 0 = start of TIFF): "II", 42, IFD0 offset = 8
    buf.push_back('I');
    buf.push_back('I');
    pushU16(42);
    pushU32(8);

    // IFD0: 3 entries (Make=0x010F, Model=0x0110, Orientation=0x0112)
    // Layout: 2 (count) + 3*12 (entries) + 4 (next IFD=0) = 42 bytes -> strings at TIFF offset 50
    constexpr uint32_t kMakeOff = 8 + 2 + 3 * 12 + 4;  // 50
    constexpr uint32_t kModelOff = kMakeOff + sizeof(kMake);

    pushU16(3);
    // Tag 0x010F Make (ASCII, count 6, offset kMakeOff)
    pushU16(0x010F);
    pushU16(2);
    pushU32(sizeof(kMake));
    pushU32(kMakeOff);
    // Tag 0x0110 Model (ASCII, count 6, offset kModelOff)
    pushU16(0x0110);
    pushU16(2);
    pushU32(sizeof(kModel));
    pushU32(kModelOff);
    // Tag 0x0112 Orientation (SHORT, count 1, inline value)
    pushU16(0x0112);
    pushU16(3);
    pushU32(1);
    pushU16(orientVal);
    pushU16(0);
    // Next IFD offset = 0
    pushU32(0);

    buf.insert(buf.end(), kMake, kMake + sizeof(kMake));
    buf.insert(buf.end(), kModel, kModel + sizeof(kModel));
    return buf;
}

}  // namespace

SoftIsp::SoftIsp() {
    // Standard sRGB electro-optical transfer function LUT (10-bit linear -> 8-bit sRGB)
    for (int i = 0; i < 1024; ++i) {
        double x = static_cast<double>(i) / 1023.0;
        double y = (x <= 0.0031308) ? (12.92 * x) : (1.055 * std::pow(x, 1.0 / 2.4) - 0.055);
        int v = static_cast<int>(std::lround(y * 255.0));
        mSrgbLut[i] = clampU8(v);
    }
    reset();
}

void SoftIsp::reset() {
    mGainR = 1.40f;
    mGainB = 1.30f;
    mFrameCount = 0;
}

void SoftIsp::computeCropRect(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH,
                              float zoomRatio, uint32_t& cropX, uint32_t& cropY,
                              uint32_t& cropW, uint32_t& cropH) const {
    if (srcW < 4 || srcH < 4 || dstW == 0 || dstH == 0) {
        cropX = cropY = 0;
        cropW = srcW;
        cropH = srcH;
        return;
    }

    uint64_t lhs = static_cast<uint64_t>(srcW) * dstH;
    uint64_t rhs = static_cast<uint64_t>(dstW) * srcH;
    if (lhs > rhs) {
        cropH = srcH;
        cropW = static_cast<uint32_t>((static_cast<uint64_t>(srcH) * dstW) / dstH);
    } else {
        cropW = srcW;
        cropH = static_cast<uint32_t>((static_cast<uint64_t>(srcW) * dstH) / dstW);
    }

    float z = std::clamp(zoomRatio, 1.0f, 4.0f);
    if (z > 1.01f) {
        cropW = std::max(16u, static_cast<uint32_t>(cropW / z));
        cropH = std::max(16u, static_cast<uint32_t>(cropH / z));
    }

    cropW = std::min(srcW, std::max(4u, cropW & ~1u));
    cropH = std::min(srcH, std::max(4u, cropH & ~1u));
    cropX = ((srcW - cropW) / 2) & ~1u;
    cropY = ((srcH - cropH) / 2) & ~1u;
}

AeAwbResult SoftIsp::updateStatsAndControl(const RawFrame& frame, BayerOrder order,
                                           const IspSettings& settings,
                                           int32_t curExp, int32_t minExp, int32_t maxExp,
                                           float curGain) {
    AeAwbResult out;
    out.nextExposureLines = curExp;
    out.nextGainLinear = curGain;

    if (!frame.data || frame.width < 16 || frame.height < 16) return out;
    mFrameCount++;

    // Sample a 32x24 grid across the central 80% of the sensor
    const uint32_t xStart = (frame.width / 10) & ~1u;
    const uint32_t xEnd = (frame.width - frame.width / 10) & ~1u;
    const uint32_t yStart = (frame.height / 10) & ~1u;
    const uint32_t yEnd = (frame.height - frame.height / 10) & ~1u;
    const uint32_t xStep = std::max(2u, ((xEnd - xStart) / 32) & ~1u);
    const uint32_t yStep = std::max(2u, ((yEnd - yStart) / 24) & ~1u);

    uint64_t sumG = 0;
    uint32_t count = 0;
    uint32_t awbCount = 0;
    uint64_t awbR = 0, awbG = 0, awbB = 0;

    for (uint32_t y = yStart; y + 1 < yEnd; y += yStep) {
        const uint16_t* row0 = frame.data + static_cast<size_t>(y) * frame.stridePixels;
        const uint16_t* row1 = row0 + frame.stridePixels;
        for (uint32_t x = xStart; x + 1 < xEnd; x += xStep) {
            int32_t r, g, b;
            readQuad(row0, row1, x, order, r, g, b);
            sumG += g;
            count++;
            // Exclude near-black and clipped highlights from grey-world AWB
            if (g > 18 && r < 900 && g < 900 && b < 900) {
                awbR += r;
                awbG += g;
                awbB += b;
                awbCount++;
            }
        }
    }

    if (count == 0) return out;

    const float meanG = static_cast<float>(sumG) / count;
    out.meanLuma = meanG;

    // Grey-world AWB (smooth EMA, only when enough non-clipped midtone pixels exist)
    if (settings.awbEnabled && awbCount >= 64 && awbR > 0 && awbB > 0) {
        float targetR = std::clamp(static_cast<float>(awbG) / static_cast<float>(awbR), 0.85f, 2.5f);
        float targetB = std::clamp(static_cast<float>(awbG) / static_cast<float>(awbB), 0.85f, 2.5f);
        const float alpha = (mFrameCount <= 4) ? 0.5f : 0.12f;
        mGainR = mGainR * (1.0f - alpha) + targetR * alpha;
        mGainB = mGainB * (1.0f - alpha) + targetB * alpha;
        out.awbConverged = (std::fabs(targetR - mGainR) < 0.15f &&
                            std::fabs(targetB - mGainB) < 0.15f);
    }

    // Damped AE/AGC loop targeting linear green ~155/959 (~0.45 sRGB mid-grey)
    if (settings.aeEnabled) {
        const float targetLuma = 155.0f * std::pow(2.0f, std::clamp(settings.aeCompEv, -2.0f, 2.0f));
        const float curLuma = std::max(meanG, 2.0f);
        const float ratio = targetLuma / curLuma;

        if (ratio < 0.86f || ratio > 1.16f) {
            // Damp step size so exposure settles smoothly in 4-6 frames without hunting
            const float step = std::clamp(std::pow(ratio, 0.45f), 0.65f, 1.55f);
            float totalProduct = static_cast<float>(std::max(1, curExp)) * std::max(1.0f, curGain);
            float desiredProduct = totalProduct * step;

            const float minProd = static_cast<float>(std::max(1, minExp));
            const float maxProd = static_cast<float>(std::max(1, maxExp)) * 15.5f;
            desiredProduct = std::clamp(desiredProduct, minProd, maxProd);

            // Prefer increasing exposure lines up to maxExp (keeping 30 fps) before raising gain
            if (desiredProduct <= static_cast<float>(maxExp)) {
                out.nextExposureLines = std::clamp(static_cast<int32_t>(std::lround(desiredProduct)),
                                                   minExp, maxExp);
                out.nextGainLinear = 1.0f;
            } else {
                out.nextExposureLines = maxExp;
                out.nextGainLinear = std::clamp(desiredProduct / static_cast<float>(maxExp),
                                                1.0f, 15.5f);
            }
            bool atLimit = (out.nextExposureLines == curExp &&
                            std::fabs(out.nextGainLinear - curGain) < 0.05f);
            out.aeConverged = atLimit || (ratio > 0.78f && ratio < 1.28f);
        } else {
            out.aeConverged = true;
        }
    }

    return out;
}

void SoftIsp::renderToYCbCr(const RawFrame& frame, BayerOrder order, const IspSettings& settings,
                            uint32_t dstW, uint32_t dstH, const android_ycbcr& ycbcr) const {
    if (!frame.data || !ycbcr.y || !ycbcr.cb || !ycbcr.cr || dstW < 2 || dstH < 2) return;

    uint32_t cropX, cropY, cropW, cropH;
    computeCropRect(frame.width, frame.height, dstW, dstH, settings.zoomRatio,
                    cropX, cropY, cropW, cropH);

    // Fixed-point 8-bit AWB gains including 1023/959 black-level normalization
    const int32_t gScale = 273;  // 256 * 1023 / 959
    const int32_t rScale = static_cast<int32_t>(std::lround(gScale * mGainR));
    const int32_t bScale = static_cast<int32_t>(std::lround(gScale * mGainB));

    // Precompute local even Bayer quad X coordinates inside [cropX, cropX + copyW)
    const uint32_t copyW = std::min(frame.width - cropX, cropW + 2);
    if (copyW < 2) return;
    const uint32_t maxLocalQx = copyW - 2;
    const uint32_t maxQy = (frame.height >= 2) ? (frame.height - 2) : 0;

    std::vector<uint32_t> xLocalQuad(dstW);
    for (uint32_t dx = 0; dx < dstW; ++dx) {
        uint32_t sx = cropX + static_cast<uint32_t>((static_cast<uint64_t>(dx) * cropW) / dstW);
        uint32_t qx = (sx & ~1u);
        uint32_t localQx = (qx >= cropX) ? (qx - cropX) : 0;
        xLocalQuad[dx] = std::min(maxLocalQx, localQx);
    }

    auto* yBase = static_cast<uint8_t*>(ycbcr.y);
    auto* cbBase = static_cast<uint8_t*>(ycbcr.cb);
    auto* crBase = static_cast<uint8_t*>(ycbcr.cr);
    const size_t yStride = ycbcr.ystride;
    const size_t cStride = ycbcr.cstride;
    const size_t cStep = ycbcr.chroma_step;
    const size_t copyBytes = static_cast<size_t>(copyW) * sizeof(uint16_t);

    // Stage each needed DMA row through a tiny L1-cache-resident buffer using NEON memcpy
    // (vb2_dma_contig MMAP buffers are uncached MT_NORMAL_NC on ARM64; random scalar loads
    // from NC memory are ~10x slower than burst memcpy + L1 demosaic).
    auto renderSlice = [&](uint32_t pairBegin, uint32_t pairEnd) {
        std::vector<uint16_t> b0r0(copyW), b0r1(copyW), b1r0(copyW), b1r1(copyW);
        uint32_t cachedSy0 = UINT32_MAX;
        uint32_t cachedSy1 = UINT32_MAX;

        for (uint32_t p = pairBegin; p < pairEnd; ++p) {
            const uint32_t dy = p * 2;
            uint32_t sy0 = cropY + static_cast<uint32_t>((static_cast<uint64_t>(dy) * cropH) / dstH);
            uint32_t sy1 = cropY + static_cast<uint32_t>((static_cast<uint64_t>(dy + 1) * cropH) / dstH);
            sy0 = std::min(maxQy, sy0 & ~1u);
            sy1 = std::min(maxQy, sy1 & ~1u);

            if (sy0 != cachedSy0) {
                if (sy0 == cachedSy1) {
                    b0r0.swap(b1r0);
                    b0r1.swap(b1r1);
                    cachedSy1 = cachedSy0;
                    cachedSy0 = sy0;
                } else {
                    const uint16_t* s0r0 = frame.data + static_cast<size_t>(sy0) * frame.stridePixels + cropX;
                    const uint16_t* s0r1 = s0r0 + frame.stridePixels;
                    std::memcpy(b0r0.data(), s0r0, copyBytes);
                    std::memcpy(b0r1.data(), s0r1, copyBytes);
                    cachedSy0 = sy0;
                }
            }

            if (sy1 != sy0 && sy1 != cachedSy1) {
                const uint16_t* s1r0 = frame.data + static_cast<size_t>(sy1) * frame.stridePixels + cropX;
                const uint16_t* s1r1 = s1r0 + frame.stridePixels;
                std::memcpy(b1r0.data(), s1r0, copyBytes);
                std::memcpy(b1r1.data(), s1r1, copyBytes);
                cachedSy1 = sy1;
            }

            const uint16_t* r0a = b0r0.data();
            const uint16_t* r0b = b0r1.data();
            const uint16_t* r1a = (sy1 == sy0) ? r0a : b1r0.data();
            const uint16_t* r1b = (sy1 == sy0) ? r0b : b1r1.data();

            uint8_t* yOut0 = yBase + static_cast<size_t>(dy) * yStride;
            uint8_t* yOut1 = yOut0 + yStride;
            uint8_t* cbOut = cbBase + static_cast<size_t>(p) * cStride;
            uint8_t* crOut = crBase + static_cast<size_t>(p) * cStride;

            for (uint32_t dx = 0; dx + 1 < dstW; dx += 2) {
                const uint32_t qx0 = xLocalQuad[dx];
                const uint32_t qx1 = xLocalQuad[dx + 1];

                int32_t r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;
                readQuad(r0a, r0b, qx0, order, r00, g00, b00);
                if (qx1 == qx0) {
                    r01 = r00; g01 = g00; b01 = b00;
                } else {
                    readQuad(r0a, r0b, qx1, order, r01, g01, b01);
                }

                if (sy1 == sy0) {
                    r10 = r00; g10 = g00; b10 = b00;
                    r11 = r01; g11 = g01; b11 = b01;
                } else {
                    readQuad(r1a, r1b, qx0, order, r10, g10, b10);
                    if (qx1 == qx0) {
                        r11 = r10; g11 = g10; b11 = b10;
                    } else {
                        readQuad(r1a, r1b, qx1, order, r11, g11, b11);
                    }
                }

                const int32_t R00 = mSrgbLut[clamp10((r00 * rScale) >> 8)];
                const int32_t G00 = mSrgbLut[clamp10((g00 * gScale) >> 8)];
                const int32_t B00 = mSrgbLut[clamp10((b00 * bScale) >> 8)];

                const int32_t R01 = mSrgbLut[clamp10((r01 * rScale) >> 8)];
                const int32_t G01 = mSrgbLut[clamp10((g01 * gScale) >> 8)];
                const int32_t B01 = mSrgbLut[clamp10((b01 * bScale) >> 8)];

                const int32_t R10 = mSrgbLut[clamp10((r10 * rScale) >> 8)];
                const int32_t G10 = mSrgbLut[clamp10((g10 * gScale) >> 8)];
                const int32_t B10 = mSrgbLut[clamp10((b10 * bScale) >> 8)];

                const int32_t R11 = mSrgbLut[clamp10((r11 * rScale) >> 8)];
                const int32_t G11 = mSrgbLut[clamp10((g11 * gScale) >> 8)];
                const int32_t B11 = mSrgbLut[clamp10((b11 * bScale) >> 8)];

                yOut0[dx]     = clampU8((77 * R00 + 150 * G00 + 29 * B00 + 128) >> 8);
                yOut0[dx + 1] = clampU8((77 * R01 + 150 * G01 + 29 * B01 + 128) >> 8);
                yOut1[dx]     = clampU8((77 * R10 + 150 * G10 + 29 * B10 + 128) >> 8);
                yOut1[dx + 1] = clampU8((77 * R11 + 150 * G11 + 29 * B11 + 128) >> 8);

                const int32_t avgR = (R00 + R01 + R10 + R11 + 2) >> 2;
                const int32_t avgG = (G00 + G01 + G10 + G11 + 2) >> 2;
                const int32_t avgB = (B00 + B01 + B10 + B11 + 2) >> 2;

                const size_t cIdx = static_cast<size_t>(dx >> 1) * cStep;
                cbOut[cIdx] = clampU8(((-43 * avgR - 85 * avgG + 128 * avgB + 128) >> 8) + 128);
                crOut[cIdx] = clampU8(((128 * avgR - 107 * avgG - 21 * avgB + 128) >> 8) + 128);
            }
        }
    };

    const uint32_t totalPairs = dstH / 2;
    const uint32_t numThreads = (dstW * dstH >= 320 * 240 && totalPairs >= 8) ? 4u : 1u;
    if (numThreads == 1u) {
        renderSlice(0, totalPairs);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(numThreads - 1);
        for (uint32_t t = 0; t < numThreads - 1; ++t) {
            const uint32_t b = (totalPairs * t) / numThreads;
            const uint32_t e = (totalPairs * (t + 1)) / numThreads;
            workers.emplace_back(renderSlice, b, e);
        }
        renderSlice((totalPairs * (numThreads - 1)) / numThreads, totalPairs);
        for (auto& w : workers) {
            w.join();
        }
    }
}

size_t SoftIsp::renderToJpeg(const RawFrame& frame, BayerOrder order, const IspSettings& settings,
                             uint32_t dstW, uint32_t dstH, uint8_t* dstBuf,
                             size_t maxJpegBytes) const {
    if (!frame.data || !dstBuf || maxJpegBytes < 4096 || dstW < 4 || dstH < 4) return 0;

    uint32_t cropX, cropY, cropW, cropH;
    computeCropRect(frame.width, frame.height, dstW, dstH, settings.zoomRatio,
                    cropX, cropY, cropW, cropH);

    const int32_t gScale = 273;
    const int32_t rScale = static_cast<int32_t>(std::lround(gScale * mGainR));
    const int32_t bScale = static_cast<int32_t>(std::lround(gScale * mGainB));

    jpeg_compress_struct cinfo {};
    JpegErrorMgr jerr {};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    if (setjmp(jerr.env)) {
        jpeg_destroy_compress(&cinfo);
        ALOGE("libjpeg fatal error during still capture encoding");
        return 0;
    }

    jpeg_create_compress(&cinfo);

    MemJpegDest dest {};
    dest.outBuf = dstBuf;
    dest.maxBytes = maxJpegBytes;
    dest.pub.init_destination = memInitDest;
    dest.pub.empty_output_buffer = memEmptyOutput;
    dest.pub.term_destination = memTermDest;
    cinfo.dest = &dest.pub;

    cinfo.image_width = dstW;
    cinfo.image_height = dstH;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;

    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, std::clamp(settings.jpegQuality, 50, 98), TRUE);
    cinfo.dct_method = JDCT_IFAST;

    jpeg_start_compress(&cinfo, TRUE);

    // Emit minimal EXIF APP1 (Make, Model, Orientation)
    auto exif = buildExifApp1(settings.jpegOrientation);
    jpeg_write_marker(&cinfo, JPEG_APP0 + 1, exif.data(), static_cast<unsigned int>(exif.size()));

    std::vector<uint8_t> rgbLine(static_cast<size_t>(dstW) * 3);
    const uint32_t maxSx = frame.width - 2;
    const uint32_t maxSy = frame.height - 2;
    const uint32_t stride = frame.stridePixels;

    // 3-row rolling L1 cache so each uncached DMA row is copied via NEON memcpy at most once
    std::vector<uint16_t> rowBuf[3];
    uint32_t cachedY[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
    for (int i = 0; i < 3; ++i) rowBuf[i].resize(frame.width);
    const size_t rowBytes = static_cast<size_t>(frame.width) * sizeof(uint16_t);

    auto getRow = [&](uint32_t y) -> const uint16_t* {
        uint32_t slot = y % 3;
        if (cachedY[slot] != y) {
            std::memcpy(rowBuf[slot].data(), frame.data + static_cast<size_t>(y) * stride,
                        rowBytes);
            cachedY[slot] = y;
        }
        return rowBuf[slot].data();
    };

    auto blSub = [](uint16_t raw) -> int32_t {
        int32_t v = static_cast<int32_t>(raw & 0x3ff) - 64;
        return v > 0 ? v : 0;
    };

    std::vector<uint32_t> xMap(dstW);
    for (uint32_t dx = 0; dx < dstW; ++dx) {
        uint32_t sx = cropX + static_cast<uint32_t>((static_cast<uint64_t>(dx) * cropW) / dstW);
        xMap[dx] = std::clamp(sx, 1u, maxSx);
    }

    for (uint32_t dy = 0; dy < dstH; ++dy) {
        uint32_t sy = cropY + static_cast<uint32_t>((static_cast<uint64_t>(dy) * cropH) / dstH);
        sy = std::clamp(sy, 1u, maxSy);
        const bool oddY = (sy & 1u) != 0;

        const uint16_t* rPrev = getRow(sy - 1);
        const uint16_t* rCur = getRow(sy);
        const uint16_t* rNext = getRow(sy + 1);

        for (uint32_t dx = 0; dx < dstW; ++dx) {
            const uint32_t sx = xMap[dx];
            const bool oddX = (sx & 1u) != 0;

            // Full 3x3 bilinear Bayer demosaic for crisp full-res still photos
            int32_t r = 0, g = 0, b = 0;
            const int32_t c = blSub(rCur[sx]);
            const int32_t n = blSub(rPrev[sx]);
            const int32_t s = blSub(rNext[sx]);
            const int32_t w = blSub(rCur[sx - 1]);
            const int32_t e = blSub(rCur[sx + 1]);
            const int32_t nw = blSub(rPrev[sx - 1]);
            const int32_t ne = blSub(rPrev[sx + 1]);
            const int32_t sw = blSub(rNext[sx - 1]);
            const int32_t se = blSub(rNext[sx + 1]);

            if (order == BayerOrder::RGGB) {
                if (!oddY && !oddX) {
                    // R site
                    r = c;
                    g = (n + s + w + e) >> 2;
                    b = (nw + ne + sw + se) >> 2;
                } else if (!oddY && oddX) {
                    // Gr site (R left/right, B up/down)
                    r = (w + e) >> 1;
                    g = c;
                    b = (n + s) >> 1;
                } else if (oddY && !oddX) {
                    // Gb site (B left/right, R up/down)
                    r = (n + s) >> 1;
                    g = c;
                    b = (w + e) >> 1;
                } else {
                    // B site
                    r = (nw + ne + sw + se) >> 2;
                    g = (n + s + w + e) >> 2;
                    b = c;
                }
            } else {
                // GRBG
                if (!oddY && !oddX) {
                    // Gr site (R left/right, B up/down)
                    r = (w + e) >> 1;
                    g = c;
                    b = (n + s) >> 1;
                } else if (!oddY && oddX) {
                    // R site
                    r = c;
                    g = (n + s + w + e) >> 2;
                    b = (nw + ne + sw + se) >> 2;
                } else if (oddY && !oddX) {
                    // B site
                    r = (nw + ne + sw + se) >> 2;
                    g = (n + s + w + e) >> 2;
                    b = c;
                } else {
                    // Gb site (B left/right, R up/down)
                    r = (n + s) >> 1;
                    g = c;
                    b = (w + e) >> 1;
                }
            }

            rgbLine[dx * 3 + 0] = mSrgbLut[clamp10((r * rScale) >> 8)];
            rgbLine[dx * 3 + 1] = mSrgbLut[clamp10((g * gScale) >> 8)];
            rgbLine[dx * 3 + 2] = mSrgbLut[clamp10((b * bScale) >> 8)];
        }

        JSAMPROW rowPtr = rgbLine.data();
        jpeg_write_scanlines(&cinfo, &rowPtr, 1);
        if (dest.overflow) break;
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    if (dest.overflow) {
        ALOGE("JPEG output overflowed buffer (%zu bytes)", maxJpegBytes);
        return 0;
    }
    return dest.written;
}

}  // namespace m86::camera
