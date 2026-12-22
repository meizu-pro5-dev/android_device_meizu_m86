/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86SoftIsp"

#include "SoftIsp.h"

#include <fcntl.h>
#include <jpeglib.h>
#include <linux/videodev2.h>
#include <log/log.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <system/camera_metadata_tags.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <numeric>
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

inline int32_t blSub10(uint16_t raw) {
    int32_t v = static_cast<int32_t>(raw & 0x3ff) - 64;
    return v > 0 ? v : 0;
}

// Gentle 3x3 linear-space sRGB CCM (each row sums to 256 so neutral greys stay exact).
inline void applyCcm10(int32_t r, int32_t g, int32_t b,
                       int32_t& outR, int32_t& outG, int32_t& outB) {
    outR = clamp10((340 * r - 64 * g - 20 * b + 128) >> 8);
    outG = clamp10((-32 * r + 320 * g - 32 * b + 128) >> 8);
    outB = clamp10((-20 * r - 64 * g + 340 * b + 128) >> 8);
}

// Read 10-bit unpacked Bayer quad at even coordinates (qx, qy).
inline void readQuad(const uint16_t* row0, const uint16_t* row1, uint32_t qx, BayerOrder order,
                     int32_t& r, int32_t& g, int32_t& b) {
    int32_t p00 = blSub10(row0[qx]);
    int32_t p01 = blSub10(row0[qx + 1]);
    int32_t p10 = blSub10(row1[qx]);
    int32_t p11 = blSub10(row1[qx + 1]);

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

struct TiffEntry {
    uint16_t tag;
    uint16_t type;    // 2=ASCII, 3=SHORT, 4=LONG, 5=RATIONAL, 7=UNDEFINED
    uint32_t count;
    uint32_t inlineVal;  // Used when total byte size <= 4
    std::vector<uint8_t> extData;
};

size_t tiffTypeSize(uint16_t type) {
    switch (type) {
        case 2:
        case 7:
            return 1;
        case 3:
            return 2;
        case 4:
            return 4;
        case 5:
            return 8;
        default:
            return 1;
    }
}

TiffEntry makeAsciiEntry(uint16_t tag, const char* str) {
    size_t len = std::strlen(str) + 1;
    TiffEntry e{tag, 2, static_cast<uint32_t>(len), 0, {}};
    if (len <= 4) {
        uint32_t v = 0;
        std::memcpy(&v, str, len);
        e.inlineVal = v;
    } else {
        e.extData.assign(reinterpret_cast<const uint8_t*>(str),
                         reinterpret_cast<const uint8_t*>(str) + len);
    }
    return e;
}

TiffEntry makeShortEntry(uint16_t tag, uint16_t val) {
    return TiffEntry{tag, 3, 1, static_cast<uint32_t>(val), {}};
}

TiffEntry makeLongEntry(uint16_t tag, uint32_t val) {
    return TiffEntry{tag, 4, 1, val, {}};
}

TiffEntry makeRationalEntry(uint16_t tag, uint32_t num, uint32_t den) {
    if (den == 0) den = 1;
    uint32_t g = std::gcd(num, den);
    if (g > 1) {
        num /= g;
        den /= g;
    }
    TiffEntry e{tag, 5, 1, 0, std::vector<uint8_t>(8)};
    e.extData[0] = static_cast<uint8_t>(num & 0xff);
    e.extData[1] = static_cast<uint8_t>((num >> 8) & 0xff);
    e.extData[2] = static_cast<uint8_t>((num >> 16) & 0xff);
    e.extData[3] = static_cast<uint8_t>((num >> 24) & 0xff);
    e.extData[4] = static_cast<uint8_t>(den & 0xff);
    e.extData[5] = static_cast<uint8_t>((den >> 8) & 0xff);
    e.extData[6] = static_cast<uint8_t>((den >> 16) & 0xff);
    e.extData[7] = static_cast<uint8_t>((den >> 24) & 0xff);
    return e;
}

TiffEntry makeUndef4Entry(uint16_t tag, const char four[4]) {
    uint32_t v = 0;
    std::memcpy(&v, four, 4);
    return TiffEntry{tag, 7, 4, v, {}};
}

// Build a spec-compliant EXIF APP1 block (IFD0 + Exif SubIFD + optional IFD1 JPEG thumbnail).
std::vector<uint8_t> buildExifApp1(const IspSettings& settings, uint32_t imgW, uint32_t imgH,
                                   const std::vector<uint8_t>& thumbJpeg) {
    uint16_t orientVal = 1;
    switch (((settings.jpegOrientation % 360) + 360) % 360) {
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

    char dateBuf[24] = "2026:01:01 00:00:00";
    time_t now = ::time(nullptr);
    struct tm tmLocal {};
    if (localtime_r(&now, &tmLocal)) {
        std::snprintf(dateBuf, sizeof(dateBuf), "%04d:%02d:%02d %02d:%02d:%02d",
                      tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
                      tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
    }

    const ExifInfo& ex = settings.exif;
    const uint32_t expUs = static_cast<uint32_t>(
            std::clamp<int64_t>(ex.exposureTimeNs / 1000LL, 50LL, 50000000LL));
    const uint32_t fNum10 = static_cast<uint32_t>(std::lround(ex.fNumber * 10.0f));
    const uint32_t fl100 = static_cast<uint32_t>(std::lround(ex.focalLengthMm * 100.0f));
    const uint16_t isoVal = static_cast<uint16_t>(std::clamp(ex.iso, 50, 6400));
    const uint16_t flashVal = ex.flashFired ? 0x0001 : 0x0000;
    const uint16_t wbVal = ex.awbManual ? 1 : 0;
    const uint16_t fl35Val = static_cast<uint16_t>(std::clamp(ex.focalLength35mm, 10, 200));

    // Strictly ascending tag order per TIFF 6.0 / EXIF 2.32
    std::vector<TiffEntry> ifd0 = {
        makeAsciiEntry(0x010F, "Meizu"),
        makeAsciiEntry(0x0110, "PRO 5"),
        makeShortEntry(0x0112, orientVal),
        makeAsciiEntry(0x0131, "LineageOS 24.0"),
        makeAsciiEntry(0x0132, dateBuf),
        makeLongEntry(0x8769, 0),  // ExifIFDPointer (patched below)
    };

    std::vector<TiffEntry> exifIfd = {
        makeRationalEntry(0x829A, expUs, 1000000u),
        makeRationalEntry(0x829D, fNum10, 10u),
        makeShortEntry(0x8827, isoVal),
        makeUndef4Entry(0x9000, "0232"),
        makeAsciiEntry(0x9003, dateBuf),
        makeAsciiEntry(0x9004, dateBuf),
        makeShortEntry(0x9209, flashVal),
        makeRationalEntry(0x920A, fl100, 100u),
        makeShortEntry(0xA001, 1),  // sRGB
        makeLongEntry(0xA002, imgW),
        makeLongEntry(0xA003, imgH),
        makeShortEntry(0xA403, wbVal),
        makeShortEntry(0xA405, fl35Val),
    };

    // Include thumbnail in IFD1 only if total APP1 stays safely inside 64 KiB JPEG marker limit
    const bool includeThumb = !thumbJpeg.empty() && thumbJpeg.size() <= 58000;
    std::vector<TiffEntry> ifd1;
    if (includeThumb) {
        ifd1 = {
            makeShortEntry(0x0103, 6),  // JPEG compression
            makeLongEntry(0x0201, 0),   // JPEGInterchangeFormat offset (patched below)
            makeLongEntry(0x0202, static_cast<uint32_t>(thumbJpeg.size())),
        };
    }

    // Build TIFF body in a byte vector (offset 0 = "II")
    std::vector<uint8_t> tiff;
    tiff.reserve(512 + (includeThumb ? thumbJpeg.size() : 0));

    auto pushU16 = [&](uint16_t v) {
        tiff.push_back(static_cast<uint8_t>(v & 0xff));
        tiff.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    };
    auto pushU32 = [&](uint32_t v) {
        tiff.push_back(static_cast<uint8_t>(v & 0xff));
        tiff.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
        tiff.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
        tiff.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
    };
    auto patchU32 = [&](size_t off, uint32_t v) {
        tiff[off + 0] = static_cast<uint8_t>(v & 0xff);
        tiff[off + 1] = static_cast<uint8_t>((v >> 8) & 0xff);
        tiff[off + 2] = static_cast<uint8_t>((v >> 16) & 0xff);
        tiff[off + 3] = static_cast<uint8_t>((v >> 24) & 0xff);
    };

    // Helper to serialize an IFD + its external data; returns {nextIfdFieldOffset, pointerPatches}
    auto writeIfd = [&](const std::vector<TiffEntry>& entries,
                        size_t* nextIfdPatchOff,
                        uint16_t patchTag, size_t* tagValuePatchOff) {
        if (tiff.size() & 1u) tiff.push_back(0);
        pushU16(static_cast<uint16_t>(entries.size()));
        std::vector<std::pair<size_t, size_t>> extPatches;  // (valueFieldOffset, entryIdx)
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            pushU16(e.tag);
            pushU16(e.type);
            pushU32(e.count);
            size_t valOff = tiff.size();
            if (patchTag != 0 && e.tag == patchTag && tagValuePatchOff) {
                *tagValuePatchOff = valOff;
            }
            size_t totalBytes = tiffTypeSize(e.type) * e.count;
            if (totalBytes <= 4) {
                pushU32(e.inlineVal);
            } else {
                extPatches.push_back({valOff, i});
                pushU32(0);
            }
        }
        if (nextIfdPatchOff) *nextIfdPatchOff = tiff.size();
        pushU32(0);  // Next IFD offset

        for (const auto& p : extPatches) {
            if (tiff.size() & 1u) tiff.push_back(0);
            patchU32(p.first, static_cast<uint32_t>(tiff.size()));
            const auto& d = entries[p.second].extData;
            tiff.insert(tiff.end(), d.begin(), d.end());
        }
    };

    // TIFF header: "II", 42, IFD0 at offset 8
    tiff.push_back('I');
    tiff.push_back('I');
    pushU16(42);
    pushU32(8);

    size_t ifd0NextOff = 0;
    size_t exifPtrOff = 0;
    writeIfd(ifd0, &ifd0NextOff, 0x8769, &exifPtrOff);

    if (tiff.size() & 1u) tiff.push_back(0);
    patchU32(exifPtrOff, static_cast<uint32_t>(tiff.size()));
    writeIfd(exifIfd, nullptr, 0, nullptr);

    if (includeThumb) {
        if (tiff.size() & 1u) tiff.push_back(0);
        patchU32(ifd0NextOff, static_cast<uint32_t>(tiff.size()));
        size_t thumbPtrOff = 0;
        writeIfd(ifd1, nullptr, 0x0201, &thumbPtrOff);
        if (tiff.size() & 1u) tiff.push_back(0);
        patchU32(thumbPtrOff, static_cast<uint32_t>(tiff.size()));
        tiff.insert(tiff.end(), thumbJpeg.begin(), thumbJpeg.end());
    }

    std::vector<uint8_t> app1;
    app1.reserve(6 + tiff.size());
    app1.insert(app1.end(), {'E', 'x', 'i', 'f', 0, 0});
    app1.insert(app1.end(), tiff.begin(), tiff.end());
    return app1;
}

std::vector<uint8_t> encodeThumbnailJpeg(const RawFrame& frame, BayerOrder order,
                                         uint32_t cropX, uint32_t cropY,
                                         uint32_t cropW, uint32_t cropH,
                                         int32_t rScale, int32_t gScale, int32_t bScale,
                                         const uint8_t srgbLut[1024],
                                         uint32_t thumbW, uint32_t thumbH, int32_t quality) {
    if (thumbW < 16 || thumbH < 16 || thumbW > 512 || thumbH > 512) return {};

    std::vector<uint8_t> out(60000);
    jpeg_compress_struct cinfo {};
    JpegErrorMgr jerr {};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;
    if (setjmp(jerr.env)) {
        jpeg_destroy_compress(&cinfo);
        return {};
    }

    jpeg_create_compress(&cinfo);
    MemJpegDest dest {};
    dest.outBuf = out.data();
    dest.maxBytes = out.size();
    dest.pub.init_destination = memInitDest;
    dest.pub.empty_output_buffer = memEmptyOutput;
    dest.pub.term_destination = memTermDest;
    cinfo.dest = &dest.pub;

    cinfo.image_width = thumbW;
    cinfo.image_height = thumbH;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, std::clamp(quality, 50, 92), TRUE);
    cinfo.dct_method = JDCT_IFAST;
    jpeg_start_compress(&cinfo, TRUE);

    const uint32_t maxQy = (frame.height >= 2) ? (frame.height - 2) : 0;
    const uint32_t maxQx = (frame.width >= 2) ? (frame.width - 2) : 0;
    std::vector<uint16_t> r0(frame.width), r1(frame.width);
    const size_t rowBytes = static_cast<size_t>(frame.width) * sizeof(uint16_t);
    std::vector<uint8_t> rgbRow(static_cast<size_t>(thumbW) * 3);

    for (uint32_t dy = 0; dy < thumbH; ++dy) {
        uint32_t sy = cropY + static_cast<uint32_t>((static_cast<uint64_t>(dy) * cropH) / thumbH);
        sy = std::min(maxQy, sy & ~1u);
        const uint16_t* s0 = frame.data + static_cast<size_t>(sy) * frame.stridePixels;
        std::memcpy(r0.data(), s0, rowBytes);
        std::memcpy(r1.data(), s0 + frame.stridePixels, rowBytes);

        for (uint32_t dx = 0; dx < thumbW; ++dx) {
            uint32_t sx = cropX + static_cast<uint32_t>((static_cast<uint64_t>(dx) * cropW) / thumbW);
            uint32_t qx = std::min(maxQx, sx & ~1u);
            int32_t r, g, b;
            readQuad(r0.data(), r1.data(), qx, order, r, g, b);
            int32_t cr, cg, cb;
            applyCcm10(clamp10((r * rScale) >> 8), clamp10((g * gScale) >> 8),
                       clamp10((b * bScale) >> 8), cr, cg, cb);
            rgbRow[dx * 3 + 0] = srgbLut[cr];
            rgbRow[dx * 3 + 1] = srgbLut[cg];
            rgbRow[dx * 3 + 2] = srgbLut[cb];
        }
        JSAMPROW ptr = rgbRow.data();
        jpeg_write_scanlines(&cinfo, &ptr, 1);
        if (dest.overflow) break;
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    if (dest.overflow || dest.written == 0) return {};
    out.resize(dest.written);
    return out;
}

template <bool IsRggb>
void render1to1Slice(const RawFrame& frame, uint32_t cropX, uint32_t cropY,
                     uint32_t dstW, uint32_t pairBegin, uint32_t pairEnd,
                     const int16_t rGainLut[1024], const int16_t gGainLut[1024],
                     const int16_t bGainLut[1024], const uint8_t gSrgbLut[1024],
                     const uint8_t srgbLut[1024],
                     uint8_t* yBase, uint8_t* cbBase, uint8_t* crBase,
                     size_t yStride, size_t cStride, size_t cStep) {
    const size_t rowBytes = static_cast<size_t>(dstW) * sizeof(uint16_t);
    uint16_t stackR0[4096];
    uint16_t stackR1[4096];
    std::vector<uint16_t> heapR0, heapR1;
    uint16_t* r0 = stackR0;
    uint16_t* r1 = stackR1;
    if (dstW > 4096u) {
        heapR0.resize(dstW);
        heapR1.resize(dstW);
        r0 = heapR0.data();
        r1 = heapR1.data();
    }

    for (uint32_t p = pairBegin; p < pairEnd; ++p) {
        const uint32_t dy = p * 2;
        const uint16_t* s0 = frame.data + static_cast<size_t>(cropY + dy) * frame.stridePixels + cropX;
        std::memcpy(r0, s0, rowBytes);
        std::memcpy(r1, s0 + frame.stridePixels, rowBytes);

        uint8_t* yOut0 = yBase + static_cast<size_t>(dy) * yStride;
        uint8_t* yOut1 = yOut0 + yStride;
        uint8_t* cbOut = cbBase + static_cast<size_t>(p) * cStride;
        uint8_t* crOut = crBase + static_cast<size_t>(p) * cStride;

        size_t cIdx = 0;
        for (uint32_t dx = 0; dx + 1 < dstW; dx += 2, cIdx += cStep) {
            const uint32_t raw00 = r0[dx] & 0x3ffu;
            const uint32_t raw01 = r0[dx + 1] & 0x3ffu;
            const uint32_t raw10 = r1[dx] & 0x3ffu;
            const uint32_t raw11 = r1[dx + 1] & 0x3ffu;

            int32_t rLin, gLin, bLin, dG;
            if constexpr (IsRggb) {
                rLin = rGainLut[raw00];
                gLin = (gGainLut[raw01] + gGainLut[raw10]) >> 1;
                bLin = bGainLut[raw11];
                dG = (static_cast<int32_t>(gSrgbLut[raw01]) -
                      static_cast<int32_t>(gSrgbLut[raw10])) >> 2;
            } else {
                gLin = (gGainLut[raw00] + gGainLut[raw11]) >> 1;
                rLin = rGainLut[raw01];
                bLin = bGainLut[raw10];
                dG = (static_cast<int32_t>(gSrgbLut[raw00]) -
                      static_cast<int32_t>(gSrgbLut[raw11])) >> 2;
            }

            int32_t cr, cg, cb;
            applyCcm10(rLin, gLin, bLin, cr, cg, cb);
            const int32_t R = srgbLut[cr];
            const int32_t G = srgbLut[cg];
            const int32_t B = srgbLut[cb];

            const int32_t baseY = (77 * R + 150 * G + 29 * B + 128) >> 8;
            const uint8_t yBaseU8 = clampU8(baseY);
            const uint8_t yA = clampU8(baseY + dG);
            const uint8_t yB = clampU8(baseY - dG);

            if constexpr (IsRggb) {
                yOut0[dx]     = yBaseU8;
                yOut0[dx + 1] = yA;
                yOut1[dx]     = yB;
                yOut1[dx + 1] = yBaseU8;
            } else {
                yOut0[dx]     = yA;
                yOut0[dx + 1] = yBaseU8;
                yOut1[dx]     = yBaseU8;
                yOut1[dx + 1] = yB;
            }
            cbOut[cIdx] = clampU8(((-43 * R - 85 * G + 128 * B + 128) >> 8) + 128);
            crOut[cIdx] = clampU8(((128 * R - 107 * G - 21 * B + 128) >> 8) + 128);
        }
    }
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
    mGainR = 1.45f;
    mGainB = 1.32f;
    mFrameCount = 0;
}

void SoftIsp::computeCropRect(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH,
                              const IspSettings& settings, uint32_t& cropX, uint32_t& cropY,
                              uint32_t& cropW, uint32_t& cropH) const {
    if (srcW < 4 || srcH < 4 || dstW == 0 || dstH == 0) {
        cropX = cropY = 0;
        cropW = srcW;
        cropH = srcH;
        return;
    }

    // Start from optional SCALER_CROP_REGION if active and zoomRatio isn't overriding it
    uint32_t baseX = 0, baseY = 0, baseW = srcW, baseH = srcH;
    float z = std::clamp(settings.zoomRatio, 1.0f, 4.0f);
    if (settings.cropRoi.valid && z <= 1.01f) {
        float nx0 = std::clamp(settings.cropRoi.x0, 0.0f, 0.95f);
        float ny0 = std::clamp(settings.cropRoi.y0, 0.0f, 0.95f);
        float nx1 = std::clamp(settings.cropRoi.x1, nx0 + 0.05f, 1.0f);
        float ny1 = std::clamp(settings.cropRoi.y1, ny0 + 0.05f, 1.0f);
        baseX = static_cast<uint32_t>(nx0 * srcW) & ~1u;
        baseY = static_cast<uint32_t>(ny0 * srcH) & ~1u;
        baseW = std::max(16u, static_cast<uint32_t>((nx1 - nx0) * srcW) & ~1u);
        baseH = std::max(16u, static_cast<uint32_t>((ny1 - ny0) * srcH) & ~1u);
        baseW = std::min(baseW, srcW - baseX);
        baseH = std::min(baseH, srcH - baseY);
    }

    // Aspect-match inside base rect
    uint64_t lhs = static_cast<uint64_t>(baseW) * dstH;
    uint64_t rhs = static_cast<uint64_t>(dstW) * baseH;
    if (lhs > rhs) {
        cropH = baseH;
        cropW = static_cast<uint32_t>((static_cast<uint64_t>(baseH) * dstW) / dstH);
    } else {
        cropW = baseW;
        cropH = static_cast<uint32_t>((static_cast<uint64_t>(baseW) * dstH) / dstW);
    }

    if (z > 1.01f) {
        cropW = std::max(16u, static_cast<uint32_t>(cropW / z));
        cropH = std::max(16u, static_cast<uint32_t>(cropH / z));
    }

    cropW = std::min(baseW, std::max(4u, cropW & ~1u));
    cropH = std::min(baseH, std::max(4u, cropH & ~1u));
    cropX = (baseX + (baseW - cropW) / 2) & ~1u;
    cropY = (baseY + (baseH - cropH) / 2) & ~1u;
    if (cropX + cropW > srcW) cropX = (srcW - cropW) & ~1u;
    if (cropY + cropH > srcH) cropY = (srcH - cropH) & ~1u;
}

double SoftIsp::computeFocusMetric(const RawFrame& frame, BayerOrder order,
                                   const NormRect& roi) const {
    if (!frame.data || frame.width < 32 || frame.height < 32) return 0.0;

    float nx0 = 0.36f, ny0 = 0.36f, nx1 = 0.64f, ny1 = 0.64f;
    if (roi.valid) {
        nx0 = std::clamp(roi.x0, 0.05f, 0.90f);
        ny0 = std::clamp(roi.y0, 0.05f, 0.90f);
        nx1 = std::clamp(roi.x1, nx0 + 0.08f, 0.95f);
        ny1 = std::clamp(roi.y1, ny0 + 0.08f, 0.95f);
    }

    uint32_t x0 = (static_cast<uint32_t>(nx0 * frame.width) & ~1u);
    uint32_t y0 = (static_cast<uint32_t>(ny0 * frame.height) & ~1u);
    uint32_t x1 = std::min(frame.width - 4, static_cast<uint32_t>(nx1 * frame.width) & ~1u);
    uint32_t y1 = std::min(frame.height - 4, static_cast<uint32_t>(ny1 * frame.height) & ~1u);
    if (x1 <= x0 + 8 || y1 <= y0 + 8) return 0.0;

    const uint32_t spanW = x1 - x0 + 4;
    const size_t copyBytes = static_cast<size_t>(spanW) * sizeof(uint16_t);
    // Stride to ~48 rows inside ROI for <0.6 ms latency even at 4K
    const uint32_t yStep = std::max(2u, ((y1 - y0) / 48u) & ~1u);
    const uint32_t gOff = (order == BayerOrder::RGGB) ? 1u : 0u;  // Gr column parity on even row

    std::vector<uint16_t> curRow(spanW), nextRow(spanW);
    double sumGradSq = 0.0;
    double sumG = 0.0;
    uint64_t samples = 0;

    for (uint32_t y = y0; y + 2 < y1; y += yStep) {
        const uint16_t* s0 = frame.data + static_cast<size_t>(y) * frame.stridePixels + x0;
        const uint16_t* s2 = frame.data + static_cast<size_t>(y + 2) * frame.stridePixels + x0;
        std::memcpy(curRow.data(), s0, copyBytes);
        std::memcpy(nextRow.data(), s2, copyBytes);

        for (uint32_t x = gOff; x + 2 < spanW; x += 2) {
            int32_t g0 = blSub10(curRow[x]);
            int32_t gx = blSub10(curRow[x + 2]);
            int32_t gy = blSub10(nextRow[x]);
            int32_t dx = gx - g0;
            int32_t dy = gy - g0;
            sumGradSq += static_cast<double>(dx * dx + dy * dy);
            sumG += static_cast<double>(g0);
            samples++;
        }
    }

    if (samples == 0) return 0.0;
    double meanG = sumG / static_cast<double>(samples);
    return (sumGradSq / static_cast<double>(samples)) / (meanG * meanG + 64.0);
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
            if (g > 18 && r < 900 && g < 900 && b < 900) {
                awbR += r;
                awbG += g;
                awbB += b;
                awbCount++;
            }
        }
    }

    if (count == 0) return out;

    float meanG = static_cast<float>(sumG) / count;

    // Optional weighted AE metering inside tapped AE_REGIONS ROI (70% ROI + 30% global)
    if (settings.aeRoi.valid) {
        uint32_t rx0 = static_cast<uint32_t>(std::clamp(settings.aeRoi.x0, 0.0f, 0.95f) * frame.width) & ~1u;
        uint32_t ry0 = static_cast<uint32_t>(std::clamp(settings.aeRoi.y0, 0.0f, 0.95f) * frame.height) & ~1u;
        uint32_t rx1 = std::min(frame.width - 2,
                                static_cast<uint32_t>(std::clamp(settings.aeRoi.x1, 0.05f, 1.0f) * frame.width) & ~1u);
        uint32_t ry1 = std::min(frame.height - 2,
                                static_cast<uint32_t>(std::clamp(settings.aeRoi.y1, 0.05f, 1.0f) * frame.height) & ~1u);
        if (rx1 > rx0 + 4 && ry1 > ry0 + 4) {
            const uint32_t rxs = std::max(2u, ((rx1 - rx0) / 16u) & ~1u);
            const uint32_t rys = std::max(2u, ((ry1 - ry0) / 16u) & ~1u);
            uint64_t rSum = 0;
            uint32_t rCnt = 0;
            for (uint32_t y = ry0; y + 1 < ry1; y += rys) {
                const uint16_t* row0 = frame.data + static_cast<size_t>(y) * frame.stridePixels;
                const uint16_t* row1 = row0 + frame.stridePixels;
                for (uint32_t x = rx0; x + 1 < rx1; x += rxs) {
                    int32_t r, g, b;
                    readQuad(row0, row1, x, order, r, g, b);
                    rSum += g;
                    rCnt++;
                }
            }
            if (rCnt > 0) {
                float roiMean = static_cast<float>(rSum) / rCnt;
                meanG = 0.70f * roiMean + 0.30f * meanG;
            }
        }
    }

    out.meanLuma = meanG;

    // AWB: preset color temperatures or smooth grey-world EMA
    if (settings.awbMode != ANDROID_CONTROL_AWB_MODE_AUTO &&
        settings.awbMode != ANDROID_CONTROL_AWB_MODE_OFF) {
        switch (settings.awbMode) {
            case ANDROID_CONTROL_AWB_MODE_INCANDESCENT:
                mGainR = 1.08f;
                mGainB = 2.15f;
                break;
            case ANDROID_CONTROL_AWB_MODE_FLUORESCENT:
                mGainR = 1.35f;
                mGainB = 1.65f;
                break;
            case ANDROID_CONTROL_AWB_MODE_DAYLIGHT:
                mGainR = 1.60f;
                mGainB = 1.28f;
                break;
            case ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT:
                mGainR = 1.78f;
                mGainB = 1.18f;
                break;
            case ANDROID_CONTROL_AWB_MODE_TWILIGHT:
                mGainR = 1.70f;
                mGainB = 1.35f;
                break;
            case ANDROID_CONTROL_AWB_MODE_SHADE:
                mGainR = 1.92f;
                mGainB = 1.10f;
                break;
            default:
                break;
        }
        out.awbConverged = true;
    } else if (settings.awbEnabled && awbCount >= 64 && awbR > 0 && awbB > 0) {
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
            const float step = std::clamp(std::pow(ratio, 0.45f), 0.65f, 1.55f);
            float totalProduct = static_cast<float>(std::max(1, curExp)) * std::max(1.0f, curGain);
            float desiredProduct = totalProduct * step;

            const float minProd = static_cast<float>(std::max(1, minExp));
            const float maxProd = static_cast<float>(std::max(1, maxExp)) * 15.5f;
            desiredProduct = std::clamp(desiredProduct, minProd, maxProd);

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
    computeCropRect(frame.width, frame.height, dstW, dstH, settings,
                    cropX, cropY, cropW, cropH);

    // Snap near-1:1 crops (e.g. IMX230 3856x2170 -> 4K UHD 3840x2160) to exact 1:1
    // center crop so the inner loop runs branchless without per-pixel index indirection.
    if (!settings.cropRoi.valid && settings.zoomRatio <= 1.01f &&
        cropW >= dstW && cropH >= dstH &&
        (cropW - dstW) <= 16u && (cropH - dstH) <= 16u &&
        frame.width >= dstW && frame.height >= dstH) {
        cropW = dstW;
        cropH = dstH;
        cropX = ((frame.width - dstW) / 2u) & ~1u;
        cropY = ((frame.height - dstH) / 2u) & ~1u;
    }

    // Fixed-point 8-bit AWB gains including 1023/959 black-level normalization,
    // folded into L1-resident 1024-entry LUTs once per frame.
    const int32_t gScale = 273;  // 256 * 1023 / 959
    const int32_t rScale = static_cast<int32_t>(std::lround(gScale * mGainR));
    const int32_t bScale = static_cast<int32_t>(std::lround(gScale * mGainB));

    int16_t rGainLut[1024];
    int16_t gGainLut[1024];
    int16_t bGainLut[1024];
    uint8_t gSrgbLut[1024];
    for (int i = 0; i < 1024; ++i) {
        int32_t v = (i > 64) ? (i - 64) : 0;
        rGainLut[i] = static_cast<int16_t>(clamp10((v * rScale) >> 8));
        int32_t gg = clamp10((v * gScale) >> 8);
        gGainLut[i] = static_cast<int16_t>(gg);
        bGainLut[i] = static_cast<int16_t>(clamp10((v * bScale) >> 8));
        gSrgbLut[i] = mSrgbLut[gg];
    }

    auto* yBase = static_cast<uint8_t*>(ycbcr.y);
    auto* cbBase = static_cast<uint8_t*>(ycbcr.cb);
    auto* crBase = static_cast<uint8_t*>(ycbcr.cr);
    const size_t yStride = ycbcr.ystride;
    const size_t cStride = ycbcr.cstride;
    const size_t cStep = ycbcr.chroma_step;

    const bool exact1to1 = (cropW == dstW && cropH == dstH &&
                            cropX + dstW <= frame.width && cropY + dstH <= frame.height);
    const uint32_t totalPairs = dstH / 2;
    uint32_t numThreads = 1u;
    if (dstW * dstH >= 1920u * 1080u && totalPairs >= 12u) {
        numThreads = 6u;
    } else if (dstW * dstH >= 320u * 240u && totalPairs >= 8u) {
        numThreads = 4u;
    }

    auto runParallel = [&](auto&& fn) {
        if (numThreads == 1u) {
            fn(0u, totalPairs);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(numThreads - 1);
            for (uint32_t t = 0; t < numThreads - 1; ++t) {
                const uint32_t b = (totalPairs * t) / numThreads;
                const uint32_t e = (totalPairs * (t + 1)) / numThreads;
                workers.emplace_back(fn, b, e);
            }
            fn((totalPairs * (numThreads - 1)) / numThreads, totalPairs);
            for (auto& w : workers) {
                w.join();
            }
        }
    };

    if (exact1to1) {
        if (order == BayerOrder::RGGB) {
            runParallel([&](uint32_t b, uint32_t e) {
                render1to1Slice<true>(frame, cropX, cropY, dstW, b, e,
                                      rGainLut, gGainLut, bGainLut, gSrgbLut, mSrgbLut,
                                      yBase, cbBase, crBase, yStride, cStride, cStep);
            });
        } else {
            runParallel([&](uint32_t b, uint32_t e) {
                render1to1Slice<false>(frame, cropX, cropY, dstW, b, e,
                                       rGainLut, gGainLut, bGainLut, gSrgbLut, mSrgbLut,
                                       yBase, cbBase, crBase, yStride, cStride, cStep);
            });
        }
        return;
    }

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

    const size_t copyBytes = static_cast<size_t>(copyW) * sizeof(uint16_t);

    auto quadToSrgb = [&](int32_t r, int32_t g, int32_t b,
                          int32_t& R, int32_t& G, int32_t& B) {
        int32_t cr, cg, cb;
        applyCcm10(clamp10((r * rScale) >> 8), clamp10((g * gScale) >> 8),
                   clamp10((b * bScale) >> 8), cr, cg, cb);
        R = mSrgbLut[cr];
        G = mSrgbLut[cg];
        B = mSrgbLut[cb];
    };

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

            if (sy1 == sy0) {
                for (uint32_t dx = 0; dx + 1 < dstW; dx += 2) {
                    const uint32_t qx0 = xLocalQuad[dx];
                    const uint32_t qx1 = xLocalQuad[dx + 1];
                    const size_t cIdx = static_cast<size_t>(dx >> 1) * cStep;

                    if (qx1 == qx0) {
                        const uint32_t raw00 = r0a[qx0] & 0x3ffu;
                        const uint32_t raw01 = r0a[qx0 + 1] & 0x3ffu;
                        const uint32_t raw10 = r0b[qx0] & 0x3ffu;
                        const uint32_t raw11 = r0b[qx0 + 1] & 0x3ffu;

                        int32_t rLin, gLin, bLin, dG;
                        if (order == BayerOrder::RGGB) {
                            rLin = rGainLut[raw00];
                            gLin = (gGainLut[raw01] + gGainLut[raw10]) >> 1;
                            bLin = bGainLut[raw11];
                            dG = (static_cast<int32_t>(gSrgbLut[raw01]) -
                                  static_cast<int32_t>(gSrgbLut[raw10])) >> 2;
                        } else {
                            gLin = (gGainLut[raw00] + gGainLut[raw11]) >> 1;
                            rLin = rGainLut[raw01];
                            bLin = bGainLut[raw10];
                            dG = (static_cast<int32_t>(gSrgbLut[raw00]) -
                                  static_cast<int32_t>(gSrgbLut[raw11])) >> 2;
                        }
                        int32_t cr, cg, cb;
                        applyCcm10(rLin, gLin, bLin, cr, cg, cb);
                        const int32_t R = mSrgbLut[cr];
                        const int32_t G = mSrgbLut[cg];
                        const int32_t B = mSrgbLut[cb];

                        const int32_t baseY = (77 * R + 150 * G + 29 * B + 128) >> 8;
                        const uint8_t yBaseU8 = clampU8(baseY);
                        const uint8_t yA = clampU8(baseY + dG);
                        const uint8_t yB = clampU8(baseY - dG);

                        if (order == BayerOrder::RGGB) {
                            yOut0[dx]     = yBaseU8;
                            yOut0[dx + 1] = yA;
                            yOut1[dx]     = yB;
                            yOut1[dx + 1] = yBaseU8;
                        } else {
                            yOut0[dx]     = yA;
                            yOut0[dx + 1] = yBaseU8;
                            yOut1[dx]     = yBaseU8;
                            yOut1[dx + 1] = yB;
                        }
                        cbOut[cIdx] = clampU8(((-43 * R - 85 * G + 128 * B + 128) >> 8) + 128);
                        crOut[cIdx] = clampU8(((128 * R - 107 * G - 21 * B + 128) >> 8) + 128);
                    } else {
                        int32_t r00, g00, b00, r01, g01, b01;
                        readQuad(r0a, r0b, qx0, order, r00, g00, b00);
                        readQuad(r0a, r0b, qx1, order, r01, g01, b01);
                        int32_t sr0, sg0, sb0, sr1, sg1, sb1;
                        quadToSrgb(r00, g00, b00, sr0, sg0, sb0);
                        quadToSrgb(r01, g01, b01, sr1, sg1, sb1);

                        const uint8_t y0 = clampU8((77 * sr0 + 150 * sg0 + 29 * sb0 + 128) >> 8);
                        const uint8_t y1 = clampU8((77 * sr1 + 150 * sg1 + 29 * sb1 + 128) >> 8);
                        yOut0[dx] = y0;
                        yOut0[dx + 1] = y1;
                        yOut1[dx] = y0;
                        yOut1[dx + 1] = y1;

                        const int32_t avgR = (sr0 + sr1 + 1) >> 1;
                        const int32_t avgG = (sg0 + sg1 + 1) >> 1;
                        const int32_t avgB = (sb0 + sb1 + 1) >> 1;
                        cbOut[cIdx] = clampU8(((-43 * avgR - 85 * avgG + 128 * avgB + 128) >> 8) + 128);
                        crOut[cIdx] = clampU8(((128 * avgR - 107 * avgG - 21 * avgB + 128) >> 8) + 128);
                    }
                }
            } else {
                for (uint32_t dx = 0; dx + 1 < dstW; dx += 2) {
                    const uint32_t qx0 = xLocalQuad[dx];
                    const uint32_t qx1 = xLocalQuad[dx + 1];

                    int32_t r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;
                    readQuad(r0a, r0b, qx0, order, r00, g00, b00);
                    readQuad(r1a, r1b, qx0, order, r10, g10, b10);
                    if (qx1 == qx0) {
                        r01 = r00; g01 = g00; b01 = b00;
                        r11 = r10; g11 = g10; b11 = b10;
                    } else {
                        readQuad(r0a, r0b, qx1, order, r01, g01, b01);
                        readQuad(r1a, r1b, qx1, order, r11, g11, b11);
                    }

                    int32_t R00, G00, B00, R01, G01, B01, R10, G10, B10, R11, G11, B11;
                    quadToSrgb(r00, g00, b00, R00, G00, B00);
                    quadToSrgb(r10, g10, b10, R10, G10, B10);
                    if (qx1 == qx0) {
                        R01 = R00; G01 = G00; B01 = B00;
                        R11 = R10; G11 = G10; B11 = B10;
                    } else {
                        quadToSrgb(r01, g01, b01, R01, G01, B01);
                        quadToSrgb(r11, g11, b11, R11, G11, B11);
                    }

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
        }
    };

    runParallel(renderSlice);
}

// Locate the Exynos 7420 s5p-jpeg V4L2 M2M hardware encoder node (CAPTURE = JPEG).
int openHwJpegEncoder() {
    for (int idx = 0; idx < 16; ++idx) {
        char path[32];
        std::snprintf(path, sizeof(path), "/dev/video%d", idx);
        int fd = ::open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        v4l2_capability cap {};
        if (::ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 &&
            std::strncmp(reinterpret_cast<const char*>(cap.driver), "s5p-jpeg", 8) == 0 &&
            ((cap.device_caps & V4L2_CAP_VIDEO_M2M) != 0)) {
            bool capHasJpeg = false;
            for (uint32_t fi = 0; fi < 16; ++fi) {
                v4l2_fmtdesc fdesc {};
                fdesc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                fdesc.index = fi;
                if (::ioctl(fd, VIDIOC_ENUM_FMT, &fdesc) != 0) break;
                if (fdesc.pixelformat == V4L2_PIX_FMT_JPEG) {
                    capHasJpeg = true;
                    break;
                }
            }
            if (capHasJpeg) return fd;
        }
        ::close(fd);
    }
    return -1;
}

size_t tryHwJpegEncode(const RawFrame& frame, BayerOrder order, const IspSettings& settings,
                       uint32_t cropX, uint32_t cropY, uint32_t cropW, uint32_t cropH,
                       int32_t rScale, int32_t gScale, int32_t bScale,
                       const uint8_t* srgbLut,
                       const std::vector<uint8_t>& exif,
                       uint32_t dstW, uint32_t dstH, uint8_t* dstBuf, size_t maxJpegBytes) {
    // Exynos s5p-jpeg YUYV 4:2:2 requires 16x8 alignment.
    if ((dstW & 15u) != 0 || (dstH & 7u) != 0) return 0;

    int fd = openHwJpegEncoder();
    if (fd < 0) return 0;

    void* outMap = MAP_FAILED;
    void* capMap = MAP_FAILED;
    size_t outMapLen = 0;
    size_t capMapLen = 0;
    bool outStreamOn = false;
    bool capStreamOn = false;

    auto cleanup = [&]() {
        v4l2_buf_type tOut = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        v4l2_buf_type tCap = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (outStreamOn) ::ioctl(fd, VIDIOC_STREAMOFF, &tOut);
        if (capStreamOn) ::ioctl(fd, VIDIOC_STREAMOFF, &tCap);
        if (outMap != MAP_FAILED) ::munmap(outMap, outMapLen);
        if (capMap != MAP_FAILED) ::munmap(capMap, capMapLen);
        ::close(fd);
    };

    v4l2_format fmtOut {};
    fmtOut.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    fmtOut.fmt.pix.width = dstW;
    fmtOut.fmt.pix.height = dstH;
    fmtOut.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmtOut.fmt.pix.field = V4L2_FIELD_NONE;
    if (::ioctl(fd, VIDIOC_S_FMT, &fmtOut) != 0 ||
        fmtOut.fmt.pix.width != dstW || fmtOut.fmt.pix.height != dstH ||
        fmtOut.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        cleanup();
        return 0;
    }

    v4l2_format fmtCap {};
    fmtCap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmtCap.fmt.pix.width = dstW;
    fmtCap.fmt.pix.height = dstH;
    fmtCap.fmt.pix.pixelformat = V4L2_PIX_FMT_JPEG;
    fmtCap.fmt.pix.field = V4L2_FIELD_NONE;
    fmtCap.fmt.pix.sizeimage = static_cast<uint32_t>(
            std::min<size_t>(maxJpegBytes, static_cast<size_t>(dstW) * dstH));
    if (::ioctl(fd, VIDIOC_S_FMT, &fmtCap) != 0 ||
        fmtCap.fmt.pix.pixelformat != V4L2_PIX_FMT_JPEG) {
        cleanup();
        return 0;
    }

    v4l2_control ctrl {};
    ctrl.id = V4L2_CID_JPEG_COMPRESSION_QUALITY;
    ctrl.value = std::clamp(settings.jpegQuality, 50, 98);
    (void)::ioctl(fd, VIDIOC_S_CTRL, &ctrl);

    v4l2_requestbuffers reqOut {};
    reqOut.count = 1;
    reqOut.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    reqOut.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(fd, VIDIOC_REQBUFS, &reqOut) != 0 || reqOut.count < 1) {
        cleanup();
        return 0;
    }

    v4l2_requestbuffers reqCap {};
    reqCap.count = 1;
    reqCap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    reqCap.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(fd, VIDIOC_REQBUFS, &reqCap) != 0 || reqCap.count < 1) {
        cleanup();
        return 0;
    }

    v4l2_buffer qOut {};
    qOut.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    qOut.memory = V4L2_MEMORY_MMAP;
    qOut.index = 0;
    if (::ioctl(fd, VIDIOC_QUERYBUF, &qOut) != 0) {
        cleanup();
        return 0;
    }
    outMapLen = qOut.length;
    outMap = ::mmap(nullptr, outMapLen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, qOut.m.offset);
    if (outMap == MAP_FAILED) {
        cleanup();
        return 0;
    }

    v4l2_buffer qCap {};
    qCap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    qCap.memory = V4L2_MEMORY_MMAP;
    qCap.index = 0;
    if (::ioctl(fd, VIDIOC_QUERYBUF, &qCap) != 0) {
        cleanup();
        return 0;
    }
    capMapLen = qCap.length;
    capMap = ::mmap(nullptr, capMapLen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, qCap.m.offset);
    if (capMap == MAP_FAILED) {
        cleanup();
        return 0;
    }

    const uint32_t maxSx = frame.width - 2;
    const uint32_t maxSy = frame.height - 2;
    const uint32_t stride = frame.stridePixels;
    const uint32_t copyX0 = (cropX > 0) ? (cropX - 1) : 0;
    const uint32_t copyEnd = std::min(frame.width, cropX + cropW + 2);
    const uint32_t copyW = copyEnd - copyX0;
    const size_t copyBytes = static_cast<size_t>(copyW) * sizeof(uint16_t);
    const uint32_t yuyvStride = fmtOut.fmt.pix.bytesperline ? fmtOut.fmt.pix.bytesperline
                                                            : (dstW * 2u);
    auto* yuyvBase = static_cast<uint8_t*>(outMap);

    std::vector<uint32_t> xLocal(dstW);
    for (uint32_t dx = 0; dx < dstW; ++dx) {
        uint32_t sx = cropX + static_cast<uint32_t>((static_cast<uint64_t>(dx) * cropW) / dstW);
        sx = std::clamp(sx, 1u, maxSx);
        xLocal[dx] = sx - copyX0;
    }

    auto demosaicYuyvBand = [&](uint32_t yBegin, uint32_t yEnd) {
        std::vector<uint16_t> rowBuf[3];
        uint32_t cachedY[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
        for (int i = 0; i < 3; ++i) rowBuf[i].resize(copyW);

        auto getRow = [&](uint32_t y) -> const uint16_t* {
            uint32_t slot = y % 3;
            if (cachedY[slot] != y) {
                std::memcpy(rowBuf[slot].data(),
                            frame.data + static_cast<size_t>(y) * stride + copyX0, copyBytes);
                cachedY[slot] = y;
            }
            return rowBuf[slot].data();
        };

        auto sampleRgb = [&](const uint16_t* rPrev, const uint16_t* rCur, const uint16_t* rNext,
                             uint32_t lx, bool oddY, int32_t& outR, int32_t& outG, int32_t& outB) {
            const bool oddX = ((lx + copyX0) & 1u) != 0;
            int32_t r = 0, g = 0, b = 0;
            const int32_t c = blSub10(rCur[lx]);
            const int32_t n = blSub10(rPrev[lx]);
            const int32_t s = blSub10(rNext[lx]);
            const int32_t w = blSub10(rCur[lx - 1]);
            const int32_t e = blSub10(rCur[lx + 1]);
            const int32_t nw = blSub10(rPrev[lx - 1]);
            const int32_t ne = blSub10(rPrev[lx + 1]);
            const int32_t sw = blSub10(rNext[lx - 1]);
            const int32_t se = blSub10(rNext[lx + 1]);

            if (order == BayerOrder::RGGB) {
                if (!oddY && !oddX) {
                    r = c; g = (n + s + w + e) >> 2; b = (nw + ne + sw + se) >> 2;
                } else if (!oddY && oddX) {
                    r = (w + e) >> 1; g = c; b = (n + s) >> 1;
                } else if (oddY && !oddX) {
                    r = (n + s) >> 1; g = c; b = (w + e) >> 1;
                } else {
                    r = (nw + ne + sw + se) >> 2; g = (n + s + w + e) >> 2; b = c;
                }
            } else {
                if (!oddY && !oddX) {
                    r = (w + e) >> 1; g = c; b = (n + s) >> 1;
                } else if (!oddY && oddX) {
                    r = c; g = (n + s + w + e) >> 2; b = (nw + ne + sw + se) >> 2;
                } else if (oddY && !oddX) {
                    r = (nw + ne + sw + se) >> 2; g = (n + s + w + e) >> 2; b = c;
                } else {
                    r = (n + s) >> 1; g = c; b = (w + e) >> 1;
                }
            }
            int32_t cr, cg, cb;
            applyCcm10(clamp10((r * rScale) >> 8), clamp10((g * gScale) >> 8),
                       clamp10((b * bScale) >> 8), cr, cg, cb);
            outR = srgbLut[cr];
            outG = srgbLut[cg];
            outB = srgbLut[cb];
        };

        for (uint32_t dy = yBegin; dy < yEnd; ++dy) {
            uint32_t sy = cropY + static_cast<uint32_t>((static_cast<uint64_t>(dy) * cropH) / dstH);
            sy = std::clamp(sy, 1u, maxSy);
            const bool oddY = (sy & 1u) != 0;
            const uint16_t* rPrev = getRow(sy - 1);
            const uint16_t* rCur = getRow(sy);
            const uint16_t* rNext = getRow(sy + 1);
            uint8_t* dstRow = yuyvBase + static_cast<size_t>(dy) * yuyvStride;

            for (uint32_t dx = 0; dx < dstW; dx += 2) {
                int32_t r0, g0, b0, r1, g1, b1;
                sampleRgb(rPrev, rCur, rNext, xLocal[dx], oddY, r0, g0, b0);
                sampleRgb(rPrev, rCur, rNext, xLocal[dx + 1], oddY, r1, g1, b1);

                const int32_t y0 = (77 * r0 + 150 * g0 + 29 * b0 + 128) >> 8;
                const int32_t y1 = (77 * r1 + 150 * g1 + 29 * b1 + 128) >> 8;
                const int32_t rm = (r0 + r1) >> 1;
                const int32_t gm = (g0 + g1) >> 1;
                const int32_t bm = (b0 + b1) >> 1;
                const int32_t u = ((-43 * rm - 85 * gm + 128 * bm + 128) >> 8) + 128;
                const int32_t v = ((128 * rm - 107 * gm - 21 * bm + 128) >> 8) + 128;

                dstRow[dx * 2 + 0] = clampU8(y0);
                dstRow[dx * 2 + 1] = clampU8(u);
                dstRow[dx * 2 + 2] = clampU8(y1);
                dstRow[dx * 2 + 3] = clampU8(v);
            }
        }
    };

    const uint32_t numThreads = (dstW * dstH >= 1280u * 720u) ? 4u : 1u;
    if (numThreads == 1u) {
        demosaicYuyvBand(0, dstH);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(numThreads - 1);
        for (uint32_t t = 0; t < numThreads - 1; ++t) {
            uint32_t b = (dstH * t) / numThreads;
            uint32_t e = (dstH * (t + 1)) / numThreads;
            workers.emplace_back(demosaicYuyvBand, b, e);
        }
        demosaicYuyvBand((dstH * (numThreads - 1)) / numThreads, dstH);
        for (auto& w : workers) w.join();
    }

    qOut.bytesused = fmtOut.fmt.pix.sizeimage;
    if (::ioctl(fd, VIDIOC_QBUF, &qOut) != 0 || ::ioctl(fd, VIDIOC_QBUF, &qCap) != 0) {
        cleanup();
        return 0;
    }

    v4l2_buf_type tOut = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    v4l2_buf_type tCap = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (::ioctl(fd, VIDIOC_STREAMON, &tOut) != 0) {
        cleanup();
        return 0;
    }
    outStreamOn = true;
    if (::ioctl(fd, VIDIOC_STREAMON, &tCap) != 0) {
        cleanup();
        return 0;
    }
    capStreamOn = true;

    pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    int pr = ::poll(&pfd, 1, 1500);
    if (pr <= 0 || !(pfd.revents & POLLIN)) {
        ALOGW("s5p-jpeg HW encode poll timeout/err (%d), falling back to libjpeg", pr);
        cleanup();
        return 0;
    }

    v4l2_buffer dqCap {};
    dqCap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    dqCap.memory = V4L2_MEMORY_MMAP;
    v4l2_buffer dqOut {};
    dqOut.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    dqOut.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(fd, VIDIOC_DQBUF, &dqCap) != 0) {
        cleanup();
        return 0;
    }
    (void)::ioctl(fd, VIDIOC_DQBUF, &dqOut);

    const auto* hwBytes = static_cast<const uint8_t*>(capMap);
    size_t hwLen = dqCap.bytesused;
    // Exynos s5p-jpeg pads bitstream length to 4-byte boundary with trailing 0x00.
    while (hwLen > 4 && hwBytes[hwLen - 1] == 0x00 &&
           !(hwBytes[hwLen - 2] == 0xFF && hwBytes[hwLen - 1] == 0xD9)) {
        --hwLen;
    }
    size_t totalOut = 0;

    if (hwLen >= 4 && hwBytes[0] == 0xFF && hwBytes[1] == 0xD8 &&
        hwBytes[hwLen - 2] == 0xFF && hwBytes[hwLen - 1] == 0xD9) {
        const bool hasExif = !exif.empty() && exif.size() + 2 <= 65535;
        const size_t exifBlock = hasExif ? (4 + exif.size()) : 0;
        if (hwLen + exifBlock <= maxJpegBytes) {
            dstBuf[0] = 0xFF;
            dstBuf[1] = 0xD8;
            size_t pos = 2;
            if (hasExif) {
                const uint16_t segLen = static_cast<uint16_t>(exif.size() + 2);
                dstBuf[pos++] = 0xFF;
                dstBuf[pos++] = 0xE1;
                dstBuf[pos++] = static_cast<uint8_t>((segLen >> 8) & 0xFF);
                dstBuf[pos++] = static_cast<uint8_t>(segLen & 0xFF);
                std::memcpy(dstBuf + pos, exif.data(), exif.size());
                pos += exif.size();
            }
            std::memcpy(dstBuf + pos, hwBytes + 2, hwLen - 2);
            totalOut = pos + (hwLen - 2);
            ALOGI("s5p-jpeg HW encoded %ux%u JPEG (%zu bytes)", dstW, dstH, totalOut);
        }
    }

    cleanup();
    return totalOut;
}

size_t SoftIsp::renderToJpeg(const RawFrame& frame, BayerOrder order, const IspSettings& settings,
                             uint32_t dstW, uint32_t dstH, uint8_t* dstBuf,
                             size_t maxJpegBytes) const {
    if (!frame.data || !dstBuf || maxJpegBytes < 4096 || dstW < 4 || dstH < 4) return 0;

    uint32_t cropX, cropY, cropW, cropH;
    computeCropRect(frame.width, frame.height, dstW, dstH, settings,
                    cropX, cropY, cropW, cropH);

    const int32_t gScale = 273;
    const int32_t rScale = static_cast<int32_t>(std::lround(gScale * mGainR));
    const int32_t bScale = static_cast<int32_t>(std::lround(gScale * mGainB));

    // Encode optional EXIF thumbnail before starting main JPEG compress
    std::vector<uint8_t> thumbJpeg;
    if (settings.exif.thumbW >= 16 && settings.exif.thumbH >= 16) {
        thumbJpeg = encodeThumbnailJpeg(
                frame, order, cropX, cropY, cropW, cropH, rScale, gScale, bScale, mSrgbLut,
                static_cast<uint32_t>(settings.exif.thumbW),
                static_cast<uint32_t>(settings.exif.thumbH), settings.exif.thumbQuality);
    }

    auto exif = buildExifApp1(settings, dstW, dstH, thumbJpeg);
    if (size_t hwBytes = tryHwJpegEncode(frame, order, settings, cropX, cropY, cropW, cropH,
                                         rScale, gScale, bScale, mSrgbLut, exif,
                                         dstW, dstH, dstBuf, maxJpegBytes);
        hwBytes > 0) {
        return hwBytes;
    }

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

    // Emit full EXIF APP1 (Make, Model, DateTime, Exposure, ISO, FNumber, FocalLength, Thumbnail)
    jpeg_write_marker(&cinfo, JPEG_APP0 + 1, exif.data(), static_cast<unsigned int>(exif.size()));

    const uint32_t maxSx = frame.width - 2;
    const uint32_t maxSy = frame.height - 2;
    const uint32_t stride = frame.stridePixels;
    const uint32_t copyX0 = (cropX > 0) ? (cropX - 1) : 0;
    const uint32_t copyEnd = std::min(frame.width, cropX + cropW + 2);
    const uint32_t copyW = copyEnd - copyX0;
    const size_t copyBytes = static_cast<size_t>(copyW) * sizeof(uint16_t);

    std::vector<uint32_t> xLocal(dstW);
    for (uint32_t dx = 0; dx < dstW; ++dx) {
        uint32_t sx = cropX + static_cast<uint32_t>((static_cast<uint64_t>(dx) * cropW) / dstW);
        sx = std::clamp(sx, 1u, maxSx);
        xLocal[dx] = sx - copyX0;
    }

    // Parallel 64-row strip demosaic (4 threads -> ~0.35 s for 21.5 MP 5344x4016 JPEG!)
    constexpr uint32_t kStripRows = 64;
    const size_t rgbRowBytes = static_cast<size_t>(dstW) * 3;
    std::vector<uint8_t> stripRgb(static_cast<size_t>(kStripRows) * rgbRowBytes);
    std::vector<JSAMPROW> rowPtrs(kStripRows);

    auto demosaicBand = [&](uint32_t stripY0, uint32_t localBegin, uint32_t localEnd) {
        std::vector<uint16_t> rowBuf[3];
        uint32_t cachedY[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
        for (int i = 0; i < 3; ++i) rowBuf[i].resize(copyW);

        auto getRow = [&](uint32_t y) -> const uint16_t* {
            uint32_t slot = y % 3;
            if (cachedY[slot] != y) {
                std::memcpy(rowBuf[slot].data(),
                            frame.data + static_cast<size_t>(y) * stride + copyX0, copyBytes);
                cachedY[slot] = y;
            }
            return rowBuf[slot].data();
        };

        for (uint32_t ly = localBegin; ly < localEnd; ++ly) {
            const uint32_t dy = stripY0 + ly;
            uint32_t sy = cropY + static_cast<uint32_t>((static_cast<uint64_t>(dy) * cropH) / dstH);
            sy = std::clamp(sy, 1u, maxSy);
            const bool oddY = (sy & 1u) != 0;

            const uint16_t* rPrev = getRow(sy - 1);
            const uint16_t* rCur = getRow(sy);
            const uint16_t* rNext = getRow(sy + 1);
            uint8_t* dstRow = stripRgb.data() + static_cast<size_t>(ly) * rgbRowBytes;

            for (uint32_t dx = 0; dx < dstW; ++dx) {
                const uint32_t lx = xLocal[dx];
                const bool oddX = ((lx + copyX0) & 1u) != 0;

                int32_t r = 0, g = 0, b = 0;
                const int32_t c = blSub10(rCur[lx]);
                const int32_t n = blSub10(rPrev[lx]);
                const int32_t s = blSub10(rNext[lx]);
                const int32_t w = blSub10(rCur[lx - 1]);
                const int32_t e = blSub10(rCur[lx + 1]);
                const int32_t nw = blSub10(rPrev[lx - 1]);
                const int32_t ne = blSub10(rPrev[lx + 1]);
                const int32_t sw = blSub10(rNext[lx - 1]);
                const int32_t se = blSub10(rNext[lx + 1]);

                if (order == BayerOrder::RGGB) {
                    if (!oddY && !oddX) {
                        r = c;
                        g = (n + s + w + e) >> 2;
                        b = (nw + ne + sw + se) >> 2;
                    } else if (!oddY && oddX) {
                        r = (w + e) >> 1;
                        g = c;
                        b = (n + s) >> 1;
                    } else if (oddY && !oddX) {
                        r = (n + s) >> 1;
                        g = c;
                        b = (w + e) >> 1;
                    } else {
                        r = (nw + ne + sw + se) >> 2;
                        g = (n + s + w + e) >> 2;
                        b = c;
                    }
                } else {
                    if (!oddY && !oddX) {
                        r = (w + e) >> 1;
                        g = c;
                        b = (n + s) >> 1;
                    } else if (!oddY && oddX) {
                        r = c;
                        g = (n + s + w + e) >> 2;
                        b = (nw + ne + sw + se) >> 2;
                    } else if (oddY && !oddX) {
                        r = (nw + ne + sw + se) >> 2;
                        g = (n + s + w + e) >> 2;
                        b = c;
                    } else {
                        r = (n + s) >> 1;
                        g = c;
                        b = (w + e) >> 1;
                    }
                }

                int32_t cr, cg, cb;
                applyCcm10(clamp10((r * rScale) >> 8), clamp10((g * gScale) >> 8),
                           clamp10((b * bScale) >> 8), cr, cg, cb);
                dstRow[dx * 3 + 0] = mSrgbLut[cr];
                dstRow[dx * 3 + 1] = mSrgbLut[cg];
                dstRow[dx * 3 + 2] = mSrgbLut[cb];
            }
        }
    };

    const uint32_t numThreads = (dstW * dstH >= 1280u * 720u) ? 4u : 1u;
    for (uint32_t stripY0 = 0; stripY0 < dstH && !dest.overflow; stripY0 += kStripRows) {
        const uint32_t stripH = std::min(kStripRows, dstH - stripY0);
        if (numThreads == 1u || stripH < 8u) {
            demosaicBand(stripY0, 0, stripH);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(numThreads - 1);
            for (uint32_t t = 0; t < numThreads - 1; ++t) {
                uint32_t b = (stripH * t) / numThreads;
                uint32_t e = (stripH * (t + 1)) / numThreads;
                workers.emplace_back(demosaicBand, stripY0, b, e);
            }
            demosaicBand(stripY0, (stripH * (numThreads - 1)) / numThreads, stripH);
            for (auto& w : workers) {
                w.join();
            }
        }

        for (uint32_t ly = 0; ly < stripH; ++ly) {
            rowPtrs[ly] = stripRgb.data() + static_cast<size_t>(ly) * rgbRowBytes;
        }
        uint32_t written = 0;
        while (written < stripH && !dest.overflow) {
            written += jpeg_write_scanlines(&cinfo, rowPtrs.data() + written, stripH - written);
        }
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
