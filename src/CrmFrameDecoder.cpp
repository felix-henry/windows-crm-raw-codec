#include "CrmFrameDecoder.h"
#include "CrmIsoBmff.h"

#include <libraw/libraw.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#ifdef _OPENMP
#include <omp.h>
#endif

namespace
{
double ElapsedMs(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq)
{
    return (freq.QuadPart > 0)
               ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart))
               : 0.0;
}

void WriteBE32Raw(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

void WriteBE64Raw(uint8_t* p, uint64_t v)
{
    WriteBE32Raw(p, static_cast<uint32_t>(v >> 32));
    WriteBE32Raw(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

/**
 * Virtual in-memory LibRaw datastream combining a patched single-frame ftyp+moov+mdat header
 * with a zero-copy pointer to the caller's raw CRX frame payload.
 */
class TemplateFrameDatastream final : public LibRaw_abstract_datastream
{
public:
    void Reset(const std::vector<uint8_t>& header, const uint8_t* frameData, size_t frameSize)
    {
        headerPtr_ = header.data();
        headerSize_ = header.size();
        framePtr_ = frameData;
        frameSize_ = frameSize;
        totalSize_ = static_cast<INT64>(headerSize_ + frameSize_);
        cursor_ = 0;
    }

    int valid() override { return (headerPtr_ && headerSize_ > 0 && framePtr_ && frameSize_ > 0) ? 1 : 0; }

    int read(void* ptr, size_t size, size_t nmemb) override
    {
        if (!ptr || size == 0 || nmemb == 0)
            return 0;
        const uint64_t wantBytes = static_cast<uint64_t>(size) * static_cast<uint64_t>(nmemb);
        if (cursor_ >= totalSize_)
            return 0;

        const uint64_t avail = static_cast<uint64_t>(totalSize_ - cursor_);
        const uint64_t toCopy = (std::min)(wantBytes, avail);
        const size_t wholeItems = static_cast<size_t>(toCopy / size);
        const size_t copyBytes = wholeItems * size;

        auto* dst = static_cast<uint8_t*>(ptr);
        size_t done = 0;
        while (done < copyBytes)
        {
            const uint64_t pos = static_cast<uint64_t>(cursor_);
            if (pos < headerSize_)
            {
                const size_t part = static_cast<size_t>((std::min<uint64_t>)(copyBytes - done, headerSize_ - pos));
                std::memcpy(dst + done, headerPtr_ + pos, part);
                cursor_ += static_cast<INT64>(part);
                done += part;
            }
            else
            {
                const size_t frameOff = static_cast<size_t>(pos - headerSize_);
                const size_t part = static_cast<size_t>((std::min<uint64_t>)(copyBytes - done, frameSize_ - frameOff));
                std::memcpy(dst + done, framePtr_ + frameOff, part);
                cursor_ += static_cast<INT64>(part);
                done += part;
            }
        }
        return static_cast<int>(wholeItems);
    }

    int seek(INT64 offset, int whence) override
    {
        INT64 target = cursor_;
        if (whence == SEEK_SET)
            target = offset;
        else if (whence == SEEK_CUR)
            target = cursor_ + offset;
        else if (whence == SEEK_END)
            target = totalSize_ + offset;
        else
            return -1;

        if (target < 0)
            return -1;
        cursor_ = (target > totalSize_) ? totalSize_ : target;
        return 0;
    }

    INT64 tell() override { return cursor_; }
    INT64 size() override { return totalSize_; }

    int get_char() override
    {
        uint8_t ch = 0;
        return (read(&ch, 1, 1) == 1) ? static_cast<int>(ch) : -1;
    }

    char* gets(char* str, int sz) override
    {
        if (!str || sz <= 0 || cursor_ >= totalSize_)
            return nullptr;
        int i = 0;
        while (i + 1 < sz)
        {
            const int c = get_char();
            if (c < 0)
                break;
            str[i++] = static_cast<char>(c);
            if (c == '\n')
                break;
        }
        str[i] = '\0';
        return (i > 0) ? str : nullptr;
    }

    int scanf_one(const char*, void*) override { return 0; }
    int eof() override { return cursor_ >= totalSize_ ? 1 : 0; }
    int jpeg_src(void*) override { return -1; }
    void buffering_off() override {}
    void buffering_on() override {}
    bool is_buffered() override { return false; }
    int lock() override { return 1; }
    void unlock() override {}
    const char* fname() override { return nullptr; }
#ifdef LIBRAW_WIN32_UNICODEPATHS
    const wchar_t* wfname() override { return nullptr; }
#endif

private:
    const uint8_t* headerPtr_ = nullptr;
    size_t headerSize_ = 0;
    const uint8_t* framePtr_ = nullptr;
    size_t frameSize_ = 0;
    INT64 totalSize_ = 0;
    INT64 cursor_ = 0;
};

struct ColorPipelineTables
{
    bool initialized = false;
    bool isLogOrHdr = false;
    CrmResolvedColorPolicy policy{};
    std::shared_ptr<const CrmCubeLut> customCubeLut;
    float black[4]{};
    float scale[4]{};
    float matrix[3][3]{}; // camera RGB -> linear working gamut (Rec.709 or Rec.2020)
    uint8_t bayerQuadColor[4]{}; // colors for (0,0),(0,1),(1,0),(1,1) relative to active top/left margin: 0=R,1=G,2=B
    std::vector<uint8_t> gammaLut8;   // 4096 entries -> [0..255]
    std::vector<uint16_t> gammaLut10; // 4096 entries -> [0..1023]
};

constexpr size_t kGammaLutSize = 4096;

void BuildGammaLuts(const CrmResolvedColorPolicy& pol, ColorPipelineTables& tbl)
{
    tbl.gammaLut8.resize(kGammaLutSize);
    tbl.gammaLut10.resize(kGammaLutSize);
    for (size_t i = 0; i < kGammaLutSize; ++i)
    {
        const float lin = static_cast<float>(i) / static_cast<float>(kGammaLutSize - 1);
        const float encoded = EncodeLinearComponent(lin, pol.encodeCurve, pol.exposureBoost, pol.shoulderFactor);
        tbl.gammaLut8[i] = static_cast<uint8_t>((std::min)(255L, (std::max)(0L, std::lround(encoded * 255.0f))));
        tbl.gammaLut10[i] = static_cast<uint16_t>((std::min)(1023L, (std::max)(0L, std::lround(encoded * 1023.0f))));
    }
}

void ComputeSafeActiveCrop(
    const LibRaw& processor,
    uint32_t neededSrcW,
    uint32_t neededSrcH,
    uint32_t& outLeft,
    uint32_t& outTop)
{
    const auto& sizes = processor.imgdata.sizes;
    uint32_t rawLeft = (sizes.raw_inset_crops[0].cleft > 0 && sizes.raw_inset_crops[0].cwidth > 0)
                           ? static_cast<uint32_t>(sizes.raw_inset_crops[0].cleft)
                           : static_cast<uint32_t>(sizes.left_margin);
    uint32_t rawTop = (sizes.raw_inset_crops[0].ctop > 0 && sizes.raw_inset_crops[0].cheight > 0)
                          ? static_cast<uint32_t>(sizes.raw_inset_crops[0].ctop)
                          : static_cast<uint32_t>(sizes.top_margin);
    const uint32_t maxLeft = (sizes.raw_width > neededSrcW) ? (sizes.raw_width - neededSrcW) : 0u;
    const uint32_t maxTop = (sizes.raw_height > neededSrcH) ? (sizes.raw_height - neededSrcH) : 0u;
    outLeft = (std::min)(rawLeft, maxLeft);
    outTop = (std::min)(rawTop, maxTop);
}

void PopulateColorTables(
    LibRaw& processor,
    uint32_t cropLeft,
    uint32_t cropTop,
    const CrmFrameDecoderConfig& cfg,
    ColorPipelineTables& tbl)
{
    const auto& sizes = processor.imgdata.sizes;
    const auto& color = processor.imgdata.color;
    const auto& canon = processor.imgdata.makernotes.canon;

    // Normalize Bayer color indices for the 2x2 quad anchored at active crop top/left
    const int baseRow = (cropTop >= sizes.top_margin) ? static_cast<int>(cropTop - sizes.top_margin) : static_cast<int>(cropTop);
    const int baseCol = (cropLeft >= sizes.left_margin) ? static_cast<int>(cropLeft - sizes.left_margin) : static_cast<int>(cropLeft);
    int rawQuadCh[4]{0, 1, 3, 2};
    for (int dy = 0; dy < 2; ++dy)
    {
        for (int dx = 0; dx < 2; ++dx)
        {
            const int c = processor.COLOR(baseRow + dy, baseCol + dx);
            rawQuadCh[dy * 2 + dx] = (c >= 0 && c <= 3) ? c : 1;
            tbl.bayerQuadColor[dy * 2 + dx] = static_cast<uint8_t>((c == 3) ? 1 : ((c >= 0 && c <= 2) ? c : 1));
        }
    }

    const float baseBlack = static_cast<float>(color.black);
    const float maxVal = static_cast<float>((color.maximum > color.black) ? color.maximum : 16383u);
    const bool skipCamMul = (canon.Quality == 130);

    float refGreen = (color.cam_mul[1] > 0.0f) ? color.cam_mul[1] : 1024.0f;
    float wb[4]{1.0f, 1.0f, 1.0f, 1.0f};
    if (!skipCamMul && color.cam_mul[0] > 0.0f && color.cam_mul[2] > 0.0f)
    {
        wb[0] = color.cam_mul[0] / refGreen;
        wb[1] = 1.0f;
        wb[2] = color.cam_mul[2] / refGreen;
        wb[3] = (color.cam_mul[3] > 0.0f) ? (color.cam_mul[3] / refGreen) : 1.0f;
    }

    float cblackRepeat[4]{0.0f, 0.0f, 0.0f, 0.0f};
    if (color.cblack[4] > 0 && color.cblack[5] > 0 && color.cblack[4] <= 2 && color.cblack[5] <= 2)
    {
        for (int dy = 0; dy < 2; ++dy)
        {
            for (int dx = 0; dx < 2; ++dx)
            {
                const int r = (baseRow + dy) % static_cast<int>(color.cblack[4]);
                const int col = (baseCol + dx) % static_cast<int>(color.cblack[5]);
                const int ch4 = rawQuadCh[dy * 2 + dx];
                cblackRepeat[ch4] = static_cast<float>(color.cblack[6 + r * static_cast<int>(color.cblack[5]) + col]);
            }
        }
    }

    for (int c = 0; c < 4; ++c)
    {
        const float effBlack = baseBlack + static_cast<float>(color.cblack[c]) + cblackRepeat[c];
        const float range = (std::max)(1.0f, maxVal - effBlack);
        tbl.black[c] = effBlack;
        tbl.scale[c] = wb[c] / range;
    }

    // Use LibRaw's rgb_cam 3x3 (camera RGB -> sRGB/Rec.709 linear), normalizing row sums
    bool hasMatrix = false;
    for (int r = 0; r < 3; ++r)
    {
        float rowSum = 0.0f;
        for (int c = 0; c < 3; ++c)
        {
            tbl.matrix[r][c] = color.rgb_cam[r][c];
            rowSum += tbl.matrix[r][c];
            if (std::fabs(tbl.matrix[r][c]) > 1e-4f)
                hasMatrix = true;
        }
        if (hasMatrix && std::fabs(rowSum) > 1e-4f)
        {
            for (int c = 0; c < 3; ++c)
                tbl.matrix[r][c] /= rowSum;
        }
    }
    if (!hasMatrix)
    {
        std::memset(tbl.matrix, 0, sizeof(tbl.matrix));
        tbl.matrix[0][0] = tbl.matrix[1][1] = tbl.matrix[2][2] = 1.0f;
    }

    const bool hasValidCube = (cfg.customCubeLut && cfg.customCubeLut->IsValid());
    tbl.policy = ResolveColorPolicy(
        cfg.gammaId,
        cfg.gammaFlags,
        cfg.logLutMode,
        hasValidCube,
        cfg.outputFormat == CrmOutputPixelFormat::RGB32);
    tbl.isLogOrHdr = tbl.policy.isLogOrHdr;
    tbl.customCubeLut = tbl.policy.applyCubeLut ? cfg.customCubeLut : nullptr;

    if (tbl.policy.signaling.useBt2020Gamut)
    {
        float mat2020[3][3]{};
        MultiplyMatrix3x3Rec709ToRec2020(tbl.matrix, mat2020);
        std::memcpy(tbl.matrix, mat2020, sizeof(tbl.matrix));
    }

    BuildGammaLuts(tbl.policy, tbl);
    tbl.initialized = true;
}

inline void CameraRgbToEncodedNorm(
    float rCam,
    float gCam,
    float bCam,
    const ColorPipelineTables& tbl,
    float& outR,
    float& outG,
    float& outB)
{
    const float rLin = tbl.matrix[0][0] * rCam + tbl.matrix[0][1] * gCam + tbl.matrix[0][2] * bCam;
    const float gLin = tbl.matrix[1][0] * rCam + tbl.matrix[1][1] * gCam + tbl.matrix[1][2] * bCam;
    const float bLin = tbl.matrix[2][0] * rCam + tbl.matrix[2][1] * gCam + tbl.matrix[2][2] * bCam;

    outR = EncodeLinearComponent(rLin, tbl.policy.encodeCurve, tbl.policy.exposureBoost, tbl.policy.shoulderFactor);
    outG = EncodeLinearComponent(gLin, tbl.policy.encodeCurve, tbl.policy.exposureBoost, tbl.policy.shoulderFactor);
    outB = EncodeLinearComponent(bLin, tbl.policy.encodeCurve, tbl.policy.exposureBoost, tbl.policy.shoulderFactor);

    if (tbl.customCubeLut)
        SampleCubeLutTrilinear(*tbl.customCubeLut, outR, outG, outB, outR, outG, outB);
}

inline uint8_t FloatToSrgb8(float lin, const uint8_t* lut)
{
    const float c = (lin <= 0.0f) ? 0.0f : ((lin >= 1.0f) ? 1.0f : lin);
    const size_t idx = static_cast<size_t>(c * static_cast<float>(kGammaLutSize - 1) + 0.5f);
    return lut[idx];
}

inline uint16_t FloatToSrgb10(float lin, const uint16_t* lut)
{
    const float c = (lin <= 0.0f) ? 0.0f : ((lin >= 1.0f) ? 1.0f : lin);
    const size_t idx = static_cast<size_t>(c * static_cast<float>(kGammaLutSize - 1) + 0.5f);
    return lut[idx];
}

inline void CameraRgbToDisplayRgb8(
    float rCam,
    float gCam,
    float bCam,
    const ColorPipelineTables& tbl,
    uint8_t& outR,
    uint8_t& outG,
    uint8_t& outB)
{
    if (!tbl.customCubeLut && tbl.policy.encodeCurve == CrmTransferCurve::Srgb)
    {
        const float rLin = tbl.matrix[0][0] * rCam + tbl.matrix[0][1] * gCam + tbl.matrix[0][2] * bCam;
        const float gLin = tbl.matrix[1][0] * rCam + tbl.matrix[1][1] * gCam + tbl.matrix[1][2] * bCam;
        const float bLin = tbl.matrix[2][0] * rCam + tbl.matrix[2][1] * gCam + tbl.matrix[2][2] * bCam;
        outR = FloatToSrgb8(rLin, tbl.gammaLut8.data());
        outG = FloatToSrgb8(gLin, tbl.gammaLut8.data());
        outB = FloatToSrgb8(bLin, tbl.gammaLut8.data());
        return;
    }

    float rf = 0.0f, gf = 0.0f, bf = 0.0f;
    CameraRgbToEncodedNorm(rCam, gCam, bCam, tbl, rf, gf, bf);
    outR = static_cast<uint8_t>((std::min)(255L, (std::max)(0L, std::lround(rf * 255.0f))));
    outG = static_cast<uint8_t>((std::min)(255L, (std::max)(0L, std::lround(gf * 255.0f))));
    outB = static_cast<uint8_t>((std::min)(255L, (std::max)(0L, std::lround(bf * 255.0f))));
}

inline void CameraRgbToDisplayRgb10(
    float rCam,
    float gCam,
    float bCam,
    const ColorPipelineTables& tbl,
    uint16_t& outR,
    uint16_t& outG,
    uint16_t& outB)
{
    if (!tbl.customCubeLut && tbl.policy.encodeCurve == CrmTransferCurve::Srgb)
    {
        const float rLin = tbl.matrix[0][0] * rCam + tbl.matrix[0][1] * gCam + tbl.matrix[0][2] * bCam;
        const float gLin = tbl.matrix[1][0] * rCam + tbl.matrix[1][1] * gCam + tbl.matrix[1][2] * bCam;
        const float bLin = tbl.matrix[2][0] * rCam + tbl.matrix[2][1] * gCam + tbl.matrix[2][2] * bCam;
        outR = FloatToSrgb10(rLin, tbl.gammaLut10.data());
        outG = FloatToSrgb10(gLin, tbl.gammaLut10.data());
        outB = FloatToSrgb10(bLin, tbl.gammaLut10.data());
        return;
    }

    float rf = 0.0f, gf = 0.0f, bf = 0.0f;
    CameraRgbToEncodedNorm(rCam, gCam, bCam, tbl, rf, gf, bf);
    outR = static_cast<uint16_t>((std::min)(1023L, (std::max)(0L, std::lround(rf * 1023.0f))));
    outG = static_cast<uint16_t>((std::min)(1023L, (std::max)(0L, std::lround(gf * 1023.0f))));
    outB = static_cast<uint16_t>((std::min)(1023L, (std::max)(0L, std::lround(bf * 1023.0f))));
}

inline void SampleHalfQuadCamRgb(
    const uint16_t* raw,
    uint32_t rawPitchU16,
    uint32_t sx,
    uint32_t sy,
    const ColorPipelineTables& tbl,
    float& outR,
    float& outG,
    float& outB)
{
    float sum[3]{0.0f, 0.0f, 0.0f};
    int cnt[3]{0, 0, 0};

    const uint16_t* r0 = raw + static_cast<size_t>(sy) * rawPitchU16 + sx;
    const uint16_t* r1 = r0 + rawPitchU16;
    const uint16_t samples[4]{r0[0], r0[1], r1[0], r1[1]};
    for (int k = 0; k < 4; ++k)
    {
        const uint8_t ch = tbl.bayerQuadColor[k];
        const float v = (static_cast<float>(samples[k]) - tbl.black[ch]) * tbl.scale[ch];
        sum[ch] += (v > 0.0f) ? v : 0.0f;
        ++cnt[ch];
    }
    outR = cnt[0] ? (sum[0] / static_cast<float>(cnt[0])) : 0.0f;
    outG = cnt[1] ? (sum[1] / static_cast<float>(cnt[1])) : 0.0f;
    outB = cnt[2] ? (sum[2] / static_cast<float>(cnt[2])) : 0.0f;
}

inline void SampleQuarterCellCamRgb(
    const uint16_t* raw,
    uint32_t rawPitchU16,
    uint32_t sx,
    uint32_t sy,
    const ColorPipelineTables& tbl,
    float& outR,
    float& outG,
    float& outB)
{
    float r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;
    SampleHalfQuadCamRgb(raw, rawPitchU16, sx, sy, tbl, r00, g00, b00);
    SampleHalfQuadCamRgb(raw, rawPitchU16, sx + 2, sy, tbl, r01, g01, b01);
    SampleHalfQuadCamRgb(raw, rawPitchU16, sx, sy + 2, tbl, r10, g10, b10);
    SampleHalfQuadCamRgb(raw, rawPitchU16, sx + 2, sy + 2, tbl, r11, g11, b11);
    outR = 0.25f * (r00 + r01 + r10 + r11);
    outG = 0.25f * (g00 + g01 + g10 + g11);
    outB = 0.25f * (b00 + b01 + b10 + b11);
}

inline void SampleFullPixelCamRgb(
    const uint16_t* raw,
    uint32_t rawPitchU16,
    uint32_t rawW,
    uint32_t rawH,
    uint32_t x,
    uint32_t y,
    uint32_t topMargin,
    uint32_t leftMargin,
    const ColorPipelineTables& tbl,
    float& outR,
    float& outG,
    float& outB)
{
    const uint32_t rx = (std::min)(x, rawW - 2);
    const uint32_t ry = (std::min)(y, rawH - 2);
    const int qx = static_cast<int>((rx - leftMargin) & 1u);
    const int qy = static_cast<int>((ry - topMargin) & 1u);
    const uint8_t ch = tbl.bayerQuadColor[qy * 2 + qx];

    auto valAt = [&](int xx, int yy, uint8_t colorCh) -> float {
        const uint32_t cx = static_cast<uint32_t>((std::max)(0, (std::min)(xx, static_cast<int>(rawW) - 1)));
        const uint32_t cy = static_cast<uint32_t>((std::max)(0, (std::min)(yy, static_cast<int>(rawH) - 1)));
        const float v = (static_cast<float>(raw[static_cast<size_t>(cy) * rawPitchU16 + cx]) - tbl.black[colorCh]) * tbl.scale[colorCh];
        return (v > 0.0f) ? v : 0.0f;
    };

    const int ix = static_cast<int>(rx);
    const int iy = static_cast<int>(ry);
    const float center = valAt(ix, iy, ch);

    if (ch == 1)
    {
        // Green pixel: R & B lie along horizontal vs vertical neighbors depending on row parity
        const int hCh = tbl.bayerQuadColor[qy * 2 + (1 - qx)];
        const float hAvg = 0.5f * (valAt(ix - 1, iy, static_cast<uint8_t>(hCh)) + valAt(ix + 1, iy, static_cast<uint8_t>(hCh)));
        const float vAvg = 0.5f * (valAt(ix, iy - 1, static_cast<uint8_t>(2 - hCh)) + valAt(ix, iy + 1, static_cast<uint8_t>(2 - hCh)));
        outG = center;
        if (hCh == 0)
        {
            outR = hAvg;
            outB = vAvg;
        }
        else
        {
            outR = vAvg;
            outB = hAvg;
        }
    }
    else
    {
        const float gAvg = 0.25f * (
            valAt(ix - 1, iy, 1) + valAt(ix + 1, iy, 1) +
            valAt(ix, iy - 1, 1) + valAt(ix, iy + 1, 1));
        const uint8_t oppCh = static_cast<uint8_t>(2 - ch);
        const float oppAvg = 0.25f * (
            valAt(ix - 1, iy - 1, oppCh) + valAt(ix + 1, iy - 1, oppCh) +
            valAt(ix - 1, iy + 1, oppCh) + valAt(ix + 1, iy + 1, oppCh));
        outG = gAvg;
        if (ch == 0)
        {
            outR = center;
            outB = oppAvg;
        }
        else
        {
            outR = oppAvg;
            outB = center;
        }
    }
}

__declspec(noinline) void ConvertRawToOutputImage(
    const LibRaw& processor,
    const CrmFrameDecoderConfig& cfg,
    const ColorPipelineTables& tbl,
    uint32_t leftM,
    uint32_t topM,
    bool allowOpenMp,
    CrmDecodedFrame& outFrame)
{
    const auto& sizes = processor.imgdata.sizes;
    const uint16_t* raw = processor.imgdata.rawdata.raw_image;
    const uint32_t rawPitchU16 = (sizes.raw_pitch > 0) ? (sizes.raw_pitch / 2u) : sizes.raw_width;
    const CrmProxyScale scale = cfg.proxyScale;
    const CrmOutputPixelFormat fmt = cfg.outputFormat;

    const uint32_t refW = (cfg.srcWidth > 0) ? (std::min)(cfg.srcWidth, static_cast<uint32_t>(sizes.raw_width)) : sizes.raw_width;
    const uint32_t refH = (cfg.srcHeight > 0) ? (std::min)(cfg.srcHeight, static_cast<uint32_t>(sizes.raw_height)) : sizes.raw_height;
    uint32_t outW = 0;
    uint32_t outH = 0;
    ComputeProxyOutputDimensions(refW, refH, scale, outW, outH);
    outFrame.width = outW;
    outFrame.height = outH;
    outFrame.format = fmt;

    if (!raw || outW < 2 || outH < 2)
    {
        outFrame.hr = E_FAIL;
        return;
    }

    auto sampleCamRgb = [&](uint32_t ox, uint32_t oy, float& r, float& g, float& b) {
        if (scale == CrmProxyScale::Half)
            SampleHalfQuadCamRgb(raw, rawPitchU16, leftM + ox * 2u, topM + oy * 2u, tbl, r, g, b);
        else if (scale == CrmProxyScale::Quarter)
            SampleQuarterCellCamRgb(raw, rawPitchU16, leftM + ox * 4u, topM + oy * 4u, tbl, r, g, b);
        else
            SampleFullPixelCamRgb(raw, rawPitchU16, sizes.raw_width, sizes.raw_height, leftM + ox, topM + oy, topM, leftM, tbl, r, g, b);
    };

    if (fmt == CrmOutputPixelFormat::RGB32)
    {
        outFrame.stride = outW * 4u;
        outFrame.data.resize(static_cast<size_t>(outFrame.stride) * outH);
        uint8_t* dstBase = outFrame.data.data();

#ifdef _OPENMP
#pragma omp parallel for if (allowOpenMp) schedule(static)
#endif
        for (int oy = 0; oy < static_cast<int>(outH); ++oy)
        {
            uint8_t* row = dstBase + static_cast<size_t>(oy) * outFrame.stride;
            for (uint32_t ox = 0; ox < outW; ++ox)
            {
                float rCam, gCam, bCam;
                sampleCamRgb(ox, static_cast<uint32_t>(oy), rCam, gCam, bCam);
                uint8_t r8, g8, b8;
                CameraRgbToDisplayRgb8(rCam, gCam, bCam, tbl, r8, g8, b8);
                row[ox * 4u + 0] = b8;
                row[ox * 4u + 1] = g8;
                row[ox * 4u + 2] = r8;
                row[ox * 4u + 3] = 255;
            }
        }
        outFrame.hr = S_OK;
        return;
    }

    if (fmt == CrmOutputPixelFormat::NV12)
    {
        const bool useBt2020Yuv = (tbl.policy.signaling.yuvMatrix == MFVideoTransferMatrix_BT2020_10);
        outFrame.stride = outW;
        const size_t yBytes = static_cast<size_t>(outW) * outH;
        const size_t uvBytes = static_cast<size_t>(outW) * (outH / 2u);
        outFrame.data.resize(yBytes + uvBytes);
        uint8_t* yPlane = outFrame.data.data();
        uint8_t* uvPlane = yPlane + yBytes;
        const int halfH = static_cast<int>(outH / 2u);

        auto rgbToY8 = [useBt2020Yuv](uint8_t r, uint8_t g, uint8_t b) -> uint8_t {
            if (useBt2020Yuv)
                return static_cast<uint8_t>(16 + ((57 * r + 148 * g + 13 * b + 128) >> 8));
            return static_cast<uint8_t>(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8));
        };

#ifdef _OPENMP
#pragma omp parallel for if (allowOpenMp) schedule(static)
#endif
        for (int by = 0; by < halfH; ++by)
        {
            const uint32_t y0 = static_cast<uint32_t>(by) * 2u;
            const uint32_t y1 = y0 + 1u;
            uint8_t* yRow0 = yPlane + static_cast<size_t>(y0) * outW;
            uint8_t* yRow1 = yPlane + static_cast<size_t>(y1) * outW;
            uint8_t* uvRow = uvPlane + static_cast<size_t>(by) * outW;

            for (uint32_t bx = 0; bx < outW / 2u; ++bx)
            {
                const uint32_t x0 = bx * 2u;
                const uint32_t x1 = x0 + 1u;
                uint8_t r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;
                float rC, gC, bC;
                sampleCamRgb(x0, y0, rC, gC, bC);
                CameraRgbToDisplayRgb8(rC, gC, bC, tbl, r00, g00, b00);
                sampleCamRgb(x1, y0, rC, gC, bC);
                CameraRgbToDisplayRgb8(rC, gC, bC, tbl, r01, g01, b01);
                sampleCamRgb(x0, y1, rC, gC, bC);
                CameraRgbToDisplayRgb8(rC, gC, bC, tbl, r10, g10, b10);
                sampleCamRgb(x1, y1, rC, gC, bC);
                CameraRgbToDisplayRgb8(rC, gC, bC, tbl, r11, g11, b11);

                yRow0[x0] = rgbToY8(r00, g00, b00);
                yRow0[x1] = rgbToY8(r01, g01, b01);
                yRow1[x0] = rgbToY8(r10, g10, b10);
                yRow1[x1] = rgbToY8(r11, g11, b11);

                const int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
                const int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
                const int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;
                const int u = useBt2020Yuv
                    ? (128 + ((-31 * rAvg - 81 * gAvg + 112 * bAvg + 128) >> 8))
                    : (128 + ((-26 * rAvg - 87 * gAvg + 112 * bAvg + 128) >> 8));
                const int v = useBt2020Yuv
                    ? (128 + ((112 * rAvg - 103 * gAvg - 9 * bAvg + 128) >> 8))
                    : (128 + ((112 * rAvg - 102 * gAvg - 10 * bAvg + 128) >> 8));
                uvRow[x0] = static_cast<uint8_t>((std::min)(240, (std::max)(16, u)));
                uvRow[x1] = static_cast<uint8_t>((std::min)(240, (std::max)(16, v)));
            }
        }
        outFrame.hr = S_OK;
        return;
    }

    // P010: 10-bit 4:2:0 MSB-aligned (val10 << 6)
    const bool useBt2020Yuv = (tbl.policy.signaling.yuvMatrix == MFVideoTransferMatrix_BT2020_10);
    outFrame.stride = outW * 2u;
    const size_t yBytes = static_cast<size_t>(outFrame.stride) * outH;
    const size_t uvBytes = static_cast<size_t>(outFrame.stride) * (outH / 2u);
    outFrame.data.resize(yBytes + uvBytes);
    auto* yPlane = reinterpret_cast<uint16_t*>(outFrame.data.data());
    auto* uvPlane = reinterpret_cast<uint16_t*>(outFrame.data.data() + yBytes);
    const int halfH = static_cast<int>(outH / 2u);

    auto rgbToY10 = [useBt2020Yuv](uint16_t r, uint16_t g, uint16_t b) -> uint16_t {
        const int yVal = useBt2020Yuv
            ? (64 + ((230 * r + 594 * g + 52 * b + 512) >> 10))
            : (64 + ((186 * r + 627 * g + 63 * b + 512) >> 10));
        return static_cast<uint16_t>((std::min)(940, (std::max)(64, yVal)) << 6);
    };

#ifdef _OPENMP
#pragma omp parallel for if (allowOpenMp) schedule(static)
#endif
    for (int by = 0; by < halfH; ++by)
    {
        const uint32_t y0 = static_cast<uint32_t>(by) * 2u;
        const uint32_t y1 = y0 + 1u;
        uint16_t* yRow0 = yPlane + static_cast<size_t>(y0) * outW;
        uint16_t* yRow1 = yPlane + static_cast<size_t>(y1) * outW;
        uint16_t* uvRow = uvPlane + static_cast<size_t>(by) * outW;

        for (uint32_t bx = 0; bx < outW / 2u; ++bx)
        {
            const uint32_t x0 = bx * 2u;
            const uint32_t x1 = x0 + 1u;
            uint16_t r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;
            float rC, gC, bC;
            sampleCamRgb(x0, y0, rC, gC, bC);
            CameraRgbToDisplayRgb10(rC, gC, bC, tbl, r00, g00, b00);
            sampleCamRgb(x1, y0, rC, gC, bC);
            CameraRgbToDisplayRgb10(rC, gC, bC, tbl, r01, g01, b01);
            sampleCamRgb(x0, y1, rC, gC, bC);
            CameraRgbToDisplayRgb10(rC, gC, bC, tbl, r10, g10, b10);
            sampleCamRgb(x1, y1, rC, gC, bC);
            CameraRgbToDisplayRgb10(rC, gC, bC, tbl, r11, g11, b11);

            yRow0[x0] = rgbToY10(r00, g00, b00);
            yRow0[x1] = rgbToY10(r01, g01, b01);
            yRow1[x0] = rgbToY10(r10, g10, b10);
            yRow1[x1] = rgbToY10(r11, g11, b11);

            const int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
            const int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
            const int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;
            const int u10 = useBt2020Yuv
                ? (512 + ((-125 * rAvg - 321 * gAvg + 446 * bAvg + 512) >> 10))
                : (512 + ((-103 * rAvg - 346 * gAvg + 449 * bAvg + 512) >> 10));
            const int v10 = useBt2020Yuv
                ? (512 + ((446 * rAvg - 410 * gAvg - 36 * bAvg + 512) >> 10))
                : (512 + ((449 * rAvg - 408 * gAvg - 41 * bAvg + 512) >> 10));
            uvRow[x0] = static_cast<uint16_t>((std::min)(960, (std::max)(64, u10)) << 6);
            uvRow[x1] = static_cast<uint16_t>((std::min)(960, (std::max)(64, v10)) << 6);
        }
    }
    outFrame.hr = S_OK;
}

} // namespace

void ComputeProxyOutputDimensions(
    uint32_t srcWidth,
    uint32_t srcHeight,
    CrmProxyScale scale,
    uint32_t& outWidth,
    uint32_t& outHeight)
{
    uint32_t div = 1u;
    if (scale == CrmProxyScale::Half)
        div = 2u;
    else if (scale == CrmProxyScale::Quarter)
        div = 4u;

    outWidth = (srcWidth / div) & ~1u;
    outHeight = (srcHeight / div) & ~1u;
    if (outWidth < 2u)
        outWidth = 2u;
    if (outHeight < 2u)
        outHeight = 2u;
}

struct CrmWorkerDecoder::Impl
{
    CrmFrameDecoderConfig cfg{};
    std::vector<uint8_t> headerCopy;
    std::unique_ptr<LibRaw> processor;
    std::unique_ptr<TemplateFrameDatastream> datastream;
    ColorPipelineTables tables;
};

CrmWorkerDecoder::CrmWorkerDecoder()
    : impl_(std::make_unique<Impl>())
{
}

CrmWorkerDecoder::~CrmWorkerDecoder() = default;

HRESULT CrmWorkerDecoder::Configure(const CrmFrameDecoderConfig& cfg)
{
    if (cfg.singleFrameTemplate.size() < 48 ||
        cfg.stszSizeOffset + 4 > cfg.singleFrameTemplate.size() ||
        cfg.mdatSizeOffset + 8 > cfg.singleFrameTemplate.size())
    {
        return E_INVALIDARG;
    }

    impl_->cfg = cfg;
    impl_->headerCopy = cfg.singleFrameTemplate;
    impl_->tables.initialized = false;
    if (!impl_->processor)
        impl_->processor = std::make_unique<LibRaw>(LIBRAW_OPTIONS_NO_DATAERR_CALLBACK);
    if (!impl_->datastream)
        impl_->datastream = std::make_unique<TemplateFrameDatastream>();
    return S_OK;
}

HRESULT CrmWorkerDecoder::DecodeFrame(
    const uint8_t* frameBytes,
    size_t frameSize,
    int64_t pts100ns,
    int64_t duration100ns,
    uint64_t sequence,
    bool allowOpenMpConvert,
    CrmDecodedFrame& outFrame)
{
    outFrame = {};
    outFrame.sequence = sequence;
    outFrame.pts100ns = pts100ns;
    outFrame.duration100ns = duration100ns;

    if (!frameBytes || frameSize == 0 || frameSize > static_cast<size_t>((std::numeric_limits<uint32_t>::max)() - 16u))
        return E_INVALIDARG;
    if (impl_->headerCopy.empty() || !impl_->processor || !impl_->datastream)
        return E_UNEXPECTED;

    WriteBE32Raw(
        impl_->headerCopy.data() + impl_->cfg.stszSizeOffset,
        static_cast<uint32_t>(frameSize));
    const uint64_t mdatPrefixBytes = (impl_->cfg.mdatSizeOffset + 8u <= impl_->headerCopy.size())
                                         ? static_cast<uint64_t>(impl_->headerCopy.size() - (impl_->cfg.mdatSizeOffset + 8u))
                                         : 0ULL;
    WriteBE64Raw(
        impl_->headerCopy.data() + impl_->cfg.mdatSizeOffset,
        16ULL + mdatPrefixBytes + static_cast<uint64_t>(frameSize));

    auto& rawParams = impl_->processor->imgdata.rawparams;
    rawParams.options |= LIBRAW_RAWOPTIONS_CR3_DYNAMIC_FRAME_LIMIT;
    rawParams.cr3_maxframes = 1;
    rawParams.shot_select = 0;

    impl_->datastream->Reset(impl_->headerCopy, frameBytes, frameSize);

    LARGE_INTEGER freq{}, t0{}, t1{}, t2{}, t3{};
    QueryPerformanceFrequency(&freq);

    QueryPerformanceCounter(&t0);
    const int openRc = impl_->processor->open_datastream(impl_->datastream.get());
    QueryPerformanceCounter(&t1);
    outFrame.openMs = ElapsedMs(t0, t1, freq);
    if (openRc != LIBRAW_SUCCESS)
    {
        impl_->processor->recycle();
        return E_FAIL;
    }

    const int unpackRc = impl_->processor->unpack();
    QueryPerformanceCounter(&t2);
    outFrame.unpackMs = ElapsedMs(t1, t2, freq);
    if (unpackRc != LIBRAW_SUCCESS || !impl_->processor->imgdata.rawdata.raw_image)
    {
        impl_->processor->recycle();
        return E_FAIL;
    }

    uint32_t outW = 0, outH = 0;
    ComputeProxyOutputDimensions(impl_->cfg.srcWidth, impl_->cfg.srcHeight, impl_->cfg.proxyScale, outW, outH);
    const uint32_t div = (impl_->cfg.proxyScale == CrmProxyScale::Half) ? 2u : (impl_->cfg.proxyScale == CrmProxyScale::Quarter ? 4u : 1u);
    uint32_t cropLeft = 0, cropTop = 0;
    ComputeSafeActiveCrop(*impl_->processor, outW * div, outH * div, cropLeft, cropTop);

    if (!impl_->tables.initialized)
        PopulateColorTables(*impl_->processor, cropLeft, cropTop, impl_->cfg, impl_->tables);

    if (impl_->cfg.rawOnly)
    {
        const auto& sizes = impl_->processor->imgdata.sizes;
        const size_t rawCount = static_cast<size_t>(sizes.raw_width) * static_cast<size_t>(sizes.raw_height);
        if (sizes.raw_width == 0 || sizes.raw_height == 0 || rawCount == 0)
        {
            impl_->processor->recycle();
            return E_FAIL;
        }
        outFrame.width = outW;
        outFrame.height = outH;
        outFrame.format = impl_->cfg.outputFormat;
        outFrame.rawBayer.resize(rawCount);
        std::memcpy(
            outFrame.rawBayer.data(),
            impl_->processor->imgdata.rawdata.raw_image,
            rawCount * sizeof(uint16_t));

        CrmColorMetadata& cm = outFrame.colorMeta;
        cm.valid = true;
        cm.isLogOrHdr = impl_->tables.isLogOrHdr;
        cm.applyCubeLut = impl_->tables.policy.applyCubeLut;
        cm.useBt2020Yuv = (impl_->tables.policy.signaling.yuvMatrix == MFVideoTransferMatrix_BT2020_10);
        cm.transferCurve = static_cast<uint32_t>(impl_->tables.policy.encodeCurve);
        cm.exposureBoost = impl_->tables.policy.exposureBoost;
        cm.shoulderFactor = impl_->tables.policy.shoulderFactor;
        cm.customCubeLut = impl_->tables.customCubeLut;
        cm.rawWidth = sizes.raw_width;
        cm.rawHeight = sizes.raw_height;
        cm.cropLeft = cropLeft;
        cm.cropTop = cropTop;
        std::memcpy(cm.bayerQuadColor, impl_->tables.bayerQuadColor, sizeof(cm.bayerQuadColor));
        std::memcpy(cm.black, impl_->tables.black, sizeof(cm.black));
        std::memcpy(cm.scale, impl_->tables.scale, sizeof(cm.scale));
        std::memcpy(cm.matrix, impl_->tables.matrix, sizeof(cm.matrix));

        QueryPerformanceCounter(&t3);
        outFrame.convertMs = ElapsedMs(t2, t3, freq);
        outFrame.hr = S_OK;
        impl_->processor->recycle();
        return S_OK;
    }

    ConvertRawToOutputImage(
        *impl_->processor,
        impl_->cfg,
        impl_->tables,
        cropLeft,
        cropTop,
        allowOpenMpConvert,
        outFrame);
    QueryPerformanceCounter(&t3);
    outFrame.convertMs = ElapsedMs(t2, t3, freq);

    impl_->processor->recycle();
    return outFrame.hr;
}

// ---------------------------------------------------------------------------
// CrmFrameAheadPool
// ---------------------------------------------------------------------------

CrmFrameAheadPool::~CrmFrameAheadPool()
{
    Stop();
}

HRESULT CrmFrameAheadPool::Start(const CrmFrameDecoderConfig& cfg, uint32_t threadCount)
{
    Stop();
    if (cfg.singleFrameTemplate.empty())
        return E_INVALIDARG;

    cfg_ = cfg;
    uint32_t threads = threadCount;
    if (threads == 0)
    {
        const uint32_t hw = std::thread::hardware_concurrency();
        threads = (hw >= 8) ? 4u : ((hw >= 4) ? 3u : 2u);
    }
    workerCount_ = (std::max)(1u, (std::min)(threads, 8u));
    maxInFlight_ = workerCount_ + 2u;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = false;
        draining_ = false;
        running_ = true;
        nextInputSeq_ = 0;
        nextOutputSeq_ = 0;
        inFlightCount_ = 0;
        pendingJobs_.clear();
        completedSlots_.clear();
    }

#ifdef _OPENMP
    if (workerCount_ > 1)
        omp_set_nested(0);
#endif

    workers_.reserve(workerCount_);
    for (uint32_t i = 0; i < workerCount_; ++i)
        workers_.emplace_back(&CrmFrameAheadPool::WorkerLoop, this, i);

    return S_OK;
}

void CrmFrameAheadPool::Stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ && workers_.empty())
            return;
        stopping_ = true;
        ++generation_;
        pendingJobs_.clear();
        completedSlots_.clear();
        inFlightCount_ = 0;
    }
    cvWork_.notify_all();
    cvOutput_.notify_all();
    cvSpace_.notify_all();

    for (auto& th : workers_)
    {
        if (th.joinable())
            th.join();
    }
    workers_.clear();

    std::lock_guard<std::mutex> lock(mutex_);
    running_ = false;
    stopping_ = false;
    draining_ = false;
}

void CrmFrameAheadPool::Flush()
{
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    pendingJobs_.clear();
    completedSlots_.clear();
    nextInputSeq_ = 0;
    nextOutputSeq_ = 0;
    inFlightCount_ = 0;
    draining_ = false;
    cvSpace_.notify_all();
    cvOutput_.notify_all();
}

void CrmFrameAheadPool::Drain()
{
    std::lock_guard<std::mutex> lock(mutex_);
    draining_ = true;
    cvWork_.notify_all();
    cvOutput_.notify_all();
}

bool CrmFrameAheadPool::CanAcceptInput() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return running_ && !stopping_ && !draining_ && (inFlightCount_ < maxInFlight_);
}

bool CrmFrameAheadPool::HasReadyOutput() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& f : completedSlots_)
    {
        if (f.sequence == nextOutputSeq_)
            return true;
    }
    return false;
}

HRESULT CrmFrameAheadPool::EnqueueFrame(
    std::vector<uint8_t>&& frameBytes,
    int64_t pts100ns,
    int64_t duration100ns)
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!running_ || stopping_)
        return E_FAIL;

    cvSpace_.wait(lock, [&]() { return stopping_ || inFlightCount_ < maxInFlight_; });
    if (stopping_)
        return E_ABORT;

    Job job{};
    job.sequence = nextInputSeq_++;
    job.generation = generation_;
    job.pts100ns = pts100ns;
    job.duration100ns = duration100ns;
    job.payload = std::move(frameBytes);

    pendingJobs_.push_back(std::move(job));
    ++inFlightCount_;
    draining_ = false;
    cvWork_.notify_one();
    return S_OK;
}

HRESULT CrmFrameAheadPool::PopCompletedFrame(CrmDecodedFrame& outFrame, DWORD timeoutMs)
{
    std::unique_lock<std::mutex> lock(mutex_);
    auto findNextSlot = [&]() -> int {
        for (size_t i = 0; i < completedSlots_.size(); ++i)
        {
            if (completedSlots_[i].sequence == nextOutputSeq_)
                return static_cast<int>(i);
        }
        return -1;
    };

    auto readyOrDone = [&]() {
        if (stopping_)
            return true;
        if (findNextSlot() >= 0)
            return true;
        if (draining_ && inFlightCount_ == 0 && pendingJobs_.empty())
            return true;
        return false;
    };

    if (timeoutMs == INFINITE)
        cvOutput_.wait(lock, readyOrDone);
    else if (!cvOutput_.wait_for(lock, std::chrono::milliseconds(timeoutMs), readyOrDone))
        return E_PENDING;

    if (stopping_)
        return E_ABORT;

    const int idx = findNextSlot();
    if (idx < 0)
        return S_FALSE;

    outFrame = std::move(completedSlots_[static_cast<size_t>(idx)]);
    completedSlots_.erase(completedSlots_.begin() + idx);
    ++nextOutputSeq_;
    if (inFlightCount_ > 0)
        --inFlightCount_;
    cvSpace_.notify_one();
    return outFrame.hr;
}

void CrmFrameAheadPool::WorkerLoop(uint32_t workerIndex)
{
    (void)workerIndex;
    auto decoder = std::make_unique<CrmWorkerDecoder>();
    const HRESULT cfgHr = decoder->Configure(cfg_);

    for (;;)
    {
        Job job{};
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cvWork_.wait(lock, [&]() { return stopping_ || !pendingJobs_.empty(); });
            if (stopping_)
                break;

            job = std::move(pendingJobs_.front());
            pendingJobs_.pop_front();
        }

        CrmDecodedFrame result{};
        if (SUCCEEDED(cfgHr))
        {
            decoder->DecodeFrame(
                job.payload.data(),
                job.payload.size(),
                job.pts100ns,
                job.duration100ns,
                job.sequence,
                workerCount_ == 1,
                result);
        }
        else
        {
            result.hr = cfgHr;
            result.sequence = job.sequence;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (!stopping_ && job.generation == generation_)
        {
            completedSlots_.push_back(std::move(result));
            cvOutput_.notify_all();
        }
    }
}
