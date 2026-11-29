#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <cstdint>
#include <string>
#include <vector>

struct IsoBoxInfo
{
    char type[5]{};
    uint64_t offset = 0;
    uint64_t size = 0;
    bool is64BitSize = false;
};

struct CrmThumbEntry
{
    int format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int flip = 0;
    uint64_t offset = 0;
    uint32_t length = 0;
};

struct CrmProbeReport
{
    uint64_t fileSize = 0;
    bool isFtypCrx = false;
    bool hasMoov = false;
    std::string majorBrand;
    std::vector<std::string> compatibleBrands;
    std::vector<IsoBoxInfo> topBoxes;

    int librawOpenRc = -1;
    int librawUnpackRc = -1;
    int librawProcessRc = -1;

    std::string make;
    std::string model;
    std::string lens;
    std::string decoderName;
    uint32_t rawCount = 0;
    uint32_t selectedFrame = 0;
    uint16_t rawWidth = 0;
    uint16_t rawHeight = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t outWidth = 0;
    uint16_t outHeight = 0;
    int colors = 0;
    int flip = 0;
    short canonQuality = -1;
    int canonLog = -1;
    uint16_t customGammaFlags = 0; // CMT3 tag 0x4041 (e.g. 0x8002=CLog, 2=HDR, 1=SDR)
    uint32_t customGammaId = 0;    // CMT3 tag 0x4032[1] (0x19=CLog2, 0x24=CLog3, 0x26=PQ, 0x27=HLG, 0x2E=Canon709, 0x10=BT.709)
    bool hasFlatEmbeddedPreview = false;
    float isoSpeed = 0.0f;
    float shutter = 0.0f;
    float aperture = 0.0f;
    float focalLen = 0.0f;
    float camMul[4]{};

    std::vector<CrmThumbEntry> embeddedThumbs;

    double openMs = 0.0;
    double unpackMs = 0.0;
    double processMs = 0.0;
};

struct CrmDecodeOptions
{
    uint32_t frameIndex = 0;
    uint32_t maxFrames = 0;      // 0 = LibRaw default, >0 caps stsc/stsz parse (e.g. 1 for thumbnail)
    bool halfSize = true;
    bool decodeImage = false;
    bool tryEmbeddedThumb = false;
    bool skipFlatEmbeddedThumb = false; // If true, bypass embedded JPEG when CLog/PQ flat preview is detected
    int demosaicQuality = 2;     // 0=linear, 2=PPG, 3=AHD
    int highlightMode = 2;       // 0=clip, 2=blend, 5=rebuild
    int noAutoBright = 0;
    bool scanTopBoxes = true;
};

struct CrmImageBGR24
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    bool fromEmbeddedThumb = false;
    std::vector<uint8_t> pixels;
};

struct CrmFastPreviewInfo
{
    bool isFtypCrx = false;
    bool hasMoov = false;
    int canonLog = 0;
    uint16_t customGammaFlags = 0;
    uint32_t customGammaId = 0;
    bool hasFlatEmbeddedPreview = false;
    uint16_t exifOrientation = 0;
    uint64_t thumbOffset = 0;
    uint32_t thumbLength = 0;
};

/**
 * Fast header-only check verifying that stream starts with an ISO-BMFF 'ftypcrx ' box.
 */
bool QuickProbeFtypCrx(IStream* stream);

void ComputeScaledSizeForMaxDim(uint32_t srcW, uint32_t srcH, UINT maxDim, UINT& outW, UINT& outH);

/**
 * Pure ISO-BMFF container scan extracting CMT1/CMT3 metadata and PRVW/THMB JPEG bounds
 * without loading or invoking LibRaw.
 */
bool ScanCrmFastPreview(IStream* stream, CrmFastPreviewInfo& outInfo);

/**
 * Decodes the embedded JPEG preview located by ScanCrmFastPreview directly into a scaled 32-bpp BGRA
 * DIB bitmap via a single WIC pipeline, applying a calibrated CLog2/CLog3/PQ/HLG viewing LUT in-place
 * on the scaled pixels when requested.
 */
HRESULT DecodeEmbeddedPreviewToHBitmap(
    IStream* stream,
    const CrmFastPreviewInfo& info,
    UINT maxDim,
    bool applyFlatViewingLut,
    HBITMAP* phbmp);

/**
 * Inspects top-level ISO-BMFF boxes (when requested) without buffering file payloads,
 * then opens and optionally decodes a frame or embedded preview via heap-allocated LibRaw.
 */
HRESULT ProbeAndDecodeCrmStream(
    IStream* stream,
    const CrmDecodeOptions& opts,
    CrmProbeReport& outReport,
    CrmImageBGR24* outImage);
