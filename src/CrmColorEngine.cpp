#include "CrmColorEngine.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstring>
#include <fstream>
#include <string>

namespace
{
constexpr wchar_t kCrmCodecTuningSubKey[] = L"SOFTWARE\\CRMCodec";

bool ReadDwordFromRoot(HKEY root, const wchar_t* valueName, DWORD& outVal)
{
    DWORD val = 0;
    DWORD size = sizeof(val);
    if (RegGetValueW(
            root,
            kCrmCodecTuningSubKey,
            valueName,
            RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY,
            nullptr,
            &val,
            &size) == ERROR_SUCCESS)
    {
        outVal = val;
        return true;
    }
    return false;
}

bool ReadStringFromRoot(HKEY root, const wchar_t* valueName, std::wstring& outVal)
{
    DWORD bytes = 0;
    const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_SUBKEY_WOW6464KEY;
    if (RegGetValueW(root, kCrmCodecTuningSubKey, valueName, flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t))
    {
        return false;
    }

    std::wstring buf(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, kCrmCodecTuningSubKey, valueName, flags, nullptr, buf.data(), &bytes) != ERROR_SUCCESS)
        return false;

    while (!buf.empty() && buf.back() == L'\0')
        buf.pop_back();
    outVal = std::move(buf);
    return !outVal.empty();
}

std::string TrimAscii(const std::string& s)
{
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
        ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
        --end;
    return s.substr(start, end - start);
}

bool ParseFloatToken(const char*& p, const char* end, float& outVal)
{
    while (p < end && std::isspace(static_cast<unsigned char>(*p)))
        ++p;
    if (p >= end)
        return false;

    const auto res = std::from_chars(p, end, outVal);
    if (res.ec != std::errc{})
        return false;
    p = res.ptr;
    return std::isfinite(outVal);
}

bool ParseUintToken(const char*& p, const char* end, uint32_t& outVal)
{
    while (p < end && std::isspace(static_cast<unsigned char>(*p)))
        ++p;
    if (p >= end)
        return false;

    const auto res = std::from_chars(p, end, outVal);
    if (res.ec != std::errc{})
        return false;
    p = res.ptr;
    return true;
}

uint64_t Fnv1aMix(uint64_t h, const void* data, size_t bytes)
{
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < bytes; ++i)
    {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}
} // namespace

DWORD ReadCrmCodecTuningDword(const wchar_t* valueName, DWORD defaultValue)
{
    DWORD val = defaultValue;
    if (ReadDwordFromRoot(HKEY_CURRENT_USER, valueName, val))
        return val;
    if (ReadDwordFromRoot(HKEY_LOCAL_MACHINE, valueName, val))
        return val;
    return defaultValue;
}

std::wstring ReadCrmCodecTuningString(const wchar_t* valueName, const std::wstring& defaultValue)
{
    std::wstring val;
    if (ReadStringFromRoot(HKEY_CURRENT_USER, valueName, val))
        return val;
    if (ReadStringFromRoot(HKEY_LOCAL_MACHINE, valueName, val))
        return val;
    return defaultValue;
}

CrmTransferCurve DetectClipTransferCurve(uint32_t gammaId, uint32_t gammaFlags)
{
    switch (gammaId)
    {
    case 0x19u:
        return CrmTransferCurve::CLog2;
    case 0x24u:
        return CrmTransferCurve::CLog3;
    case 0x26u:
        return CrmTransferCurve::HdrPq;
    case 0x27u:
        return CrmTransferCurve::HdrHlg;
    case 0x10u:
    case 0x2Eu:
        return CrmTransferCurve::Srgb;
    default:
        return (gammaFlags == 0x8002u) ? CrmTransferCurve::CLog3 : CrmTransferCurve::Srgb;
    }
}

const wchar_t* TransferCurveLabel(CrmTransferCurve curve)
{
    switch (curve)
    {
    case CrmTransferCurve::CLog2:
        return L"CLog2";
    case CrmTransferCurve::CLog3:
        return L"CLog3";
    case CrmTransferCurve::HdrPq:
        return L"HDR PQ";
    case CrmTransferCurve::HdrHlg:
        return L"HDR HLG";
    case CrmTransferCurve::Srgb:
    default:
        return L"Rec.709 / sRGB";
    }
}

const wchar_t* LogLutModeLabel(CrmLogLutMode mode)
{
    switch (mode)
    {
    case CrmLogLutMode::AutoRec709:
        return L"Auto Rec.709 Viewing-LUT";
    case CrmLogLutMode::CustomCube:
        return L"Custom .cube 3D-LUT";
    case CrmLogLutMode::Authentic:
    default:
        return L"Authentic (Original Log/HDR)";
    }
}

CrmResolvedColorPolicy ResolveColorPolicy(
    uint32_t gammaId,
    uint32_t gammaFlags,
    CrmLogLutMode requestedMode,
    bool hasValidCubeLut,
    bool isRgb32Output)
{
    CrmResolvedColorPolicy pol{};
    pol.clipCurve = DetectClipTransferCurve(gammaId, gammaFlags);
    pol.isLogOrHdr = (pol.clipCurve != CrmTransferCurve::Srgb);

    if (requestedMode == CrmLogLutMode::CustomCube)
    {
        if (hasValidCubeLut)
            pol.effectiveMode = CrmLogLutMode::CustomCube;
        else
            pol.effectiveMode = pol.isLogOrHdr ? CrmLogLutMode::AutoRec709 : CrmLogLutMode::Authentic;
    }
    else
    {
        pol.effectiveMode = requestedMode;
    }

    pol.applyCubeLut = (pol.effectiveMode == CrmLogLutMode::CustomCube && hasValidCubeLut);

    if (pol.effectiveMode == CrmLogLutMode::AutoRec709)
    {
        pol.encodeCurve = CrmTransferCurve::Srgb;
        pol.exposureBoost = pol.isLogOrHdr ? 5.20f : 1.90f;
        pol.shoulderFactor = pol.isLogOrHdr ? 0.55f : 0.32f;
        pol.signaling.primaries = MFVideoPrimaries_BT709;
        pol.signaling.transferFunction = MFVideoTransFunc_709;
        pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT709;
        pol.signaling.nominalRange = isRgb32Output ? MFNominalRange_0_255 : MFNominalRange_16_235;
        pol.signaling.useBt2020Gamut = false;
        return pol;
    }

    // Authentic mode OR Custom .cube input encoding (encode linear sensor data into the clip's native curve)
    pol.encodeCurve = pol.clipCurve;
    switch (pol.clipCurve)
    {
    case CrmTransferCurve::CLog2:
        pol.exposureBoost = 24.0f;
        pol.shoulderFactor = 0.0f;
        pol.signaling.primaries = MFVideoPrimaries_BT709;
        pol.signaling.transferFunction = MFVideoTransFunc_709;
        pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT709;
        pol.signaling.useBt2020Gamut = false;
        break;
    case CrmTransferCurve::CLog3:
        pol.exposureBoost = 22.0f;
        pol.shoulderFactor = 0.0f;
        pol.signaling.primaries = MFVideoPrimaries_BT709;
        pol.signaling.transferFunction = MFVideoTransFunc_709;
        pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT709;
        pol.signaling.useBt2020Gamut = false;
        break;
    case CrmTransferCurve::HdrPq:
        pol.exposureBoost = 26.0f;
        pol.shoulderFactor = 0.0f;
        if (pol.applyCubeLut)
        {
            // .cube LUT transforms Rec.2020 PQ input -> Rec.709 graded output
            pol.signaling.primaries = MFVideoPrimaries_BT709;
            pol.signaling.transferFunction = MFVideoTransFunc_709;
            pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT709;
            pol.signaling.useBt2020Gamut = true;
        }
        else
        {
            pol.signaling.primaries = MFVideoPrimaries_BT2020;
            pol.signaling.transferFunction = MFVideoTransFunc_2084;
            pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT2020_10;
            pol.signaling.useBt2020Gamut = true;
        }
        break;
    case CrmTransferCurve::HdrHlg:
        pol.exposureBoost = 6.50f;
        pol.shoulderFactor = 0.0f;
        if (pol.applyCubeLut)
        {
            pol.signaling.primaries = MFVideoPrimaries_BT709;
            pol.signaling.transferFunction = MFVideoTransFunc_709;
            pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT709;
            pol.signaling.useBt2020Gamut = true;
        }
        else
        {
            pol.signaling.primaries = MFVideoPrimaries_BT2020;
            pol.signaling.transferFunction = MFVideoTransFunc_HLG;
            pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT2020_10;
            pol.signaling.useBt2020Gamut = true;
        }
        break;
    case CrmTransferCurve::Srgb:
    default:
        pol.exposureBoost = 1.90f;
        pol.shoulderFactor = 0.32f;
        pol.signaling.primaries = MFVideoPrimaries_BT709;
        pol.signaling.transferFunction = MFVideoTransFunc_709;
        pol.signaling.yuvMatrix = MFVideoTransferMatrix_BT709;
        pol.signaling.useBt2020Gamut = false;
        break;
    }

    pol.signaling.nominalRange = isRgb32Output ? MFNominalRange_0_255 : MFNominalRange_16_235;
    return pol;
}

void ApplyColorSignalingToMediaType(IMFMediaType* mt, const CrmColorSignaling& sig, bool isYuvFormat)
{
    if (!mt)
        return;

    mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, sig.primaries);
    mt->SetUINT32(MF_MT_TRANSFER_FUNCTION, sig.transferFunction);
    mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, sig.nominalRange);
    if (isYuvFormat)
        mt->SetUINT32(MF_MT_YUV_MATRIX, sig.yuvMatrix);
}

void MultiplyMatrix3x3Rec709ToRec2020(const float inMat[3][3], float outMat[3][3])
{
    // ITU-R BT.709 -> BT.2020 linear RGB matrix (D65)
    static constexpr float k709To2020[3][3] = {
        {0.6274039f, 0.3292830f, 0.0433131f},
        {0.0690973f, 0.9195404f, 0.0113623f},
        {0.0163914f, 0.0880133f, 0.8955953f},
    };
    float tmp[3][3]{};
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            tmp[r][c] = k709To2020[r][0] * inMat[0][c] +
                        k709To2020[r][1] * inMat[1][c] +
                        k709To2020[r][2] * inMat[2][c];
        }
    }
    std::memcpy(outMat, tmp, sizeof(tmp));
}

float EncodeLinearComponent(float linVal, CrmTransferCurve curve, float exposureBoost, float shoulderFactor)
{
    const float lin = (std::max)(0.0f, linVal * exposureBoost);

    switch (curve)
    {
    case CrmTransferCurve::CLog2:
    {
        // Canon Log 2 OETF (whitepaper specification)
        const float v = 0.092864125f + 0.24136077f * std::log10(87.099375f * lin + 1.0f);
        return (std::min)(1.0f, (std::max)(0.0f, v));
    }
    case CrmTransferCurve::CLog3:
    {
        // Canon Log 3 OETF (whitepaper specification, >= 0 linear branch)
        const float v = (lin >= 0.014f)
                            ? (0.12783901f + 0.36726844f * std::log10(14.98325f * lin + 1.0f))
                            : (0.12512219f + 1.9754798f * lin);
        return (std::min)(1.0f, (std::max)(0.0f, v));
    }
    case CrmTransferCurve::HdrPq:
    {
        // SMPTE ST.2084 PQ OETF normalized so lin == 1.0 maps to ~100 nits (0.01 of 10,000 nits peak)
        constexpr float m1 = 2610.0f / 16384.0f;
        constexpr float m2 = (2523.0f / 4096.0f) * 128.0f;
        constexpr float c1 = 3424.0f / 4096.0f;
        constexpr float c2 = (2413.0f / 4096.0f) * 32.0f;
        constexpr float c3 = (2392.0f / 4096.0f) * 32.0f;
        const float y = (std::min)(1.0f, lin * 0.01f);
        const float ym1 = std::pow(y, m1);
        const float n = (c1 + c2 * ym1) / (1.0f + c3 * ym1);
        return (std::min)(1.0f, (std::max)(0.0f, std::pow((std::max)(0.0f, n), m2)));
    }
    case CrmTransferCurve::HdrHlg:
    {
        // ITU-R BT.2100 / ARIB STD-B67 HLG OETF
        constexpr float a = 0.17883277f;
        constexpr float b = 0.28466892f;
        constexpr float c = 0.55991073f;
        const float e = (std::min)(1.0f, lin);
        const float v = (e <= (1.0f / 12.0f))
                            ? std::sqrt(3.0f * e)
                            : (a * std::log(12.0f * e - b) + c);
        return (std::min)(1.0f, (std::max)(0.0f, v));
    }
    case CrmTransferCurve::Srgb:
    default:
    {
        const float rolled = (shoulderFactor > 0.0f) ? (lin / (1.0f + shoulderFactor * lin)) : lin;
        const float cl = (std::min)(1.0f, (std::max)(0.0f, rolled));
        return (cl <= 0.0031308f) ? (12.92f * cl) : (1.055f * std::pow(cl, 1.0f / 2.4f) - 0.055f);
    }
    }
}

bool LoadCubeLutFromFile(const std::wstring& path, CrmCubeLut& outLut, std::wstring& outError)
{
    outLut = CrmCubeLut{};
    outError.clear();
    if (path.empty())
    {
        outError = L"Empty .cube file path.";
        return false;
    }

    std::ifstream file(path.c_str(), std::ios::binary);
    if (!file.is_open())
    {
        outError = L"Could not open .cube file.";
        return false;
    }

    std::string line;
    uint32_t lutSize = 0;
    float domMin[3]{0.0f, 0.0f, 0.0f};
    float domMax[3]{1.0f, 1.0f, 1.0f};
    std::vector<float> rgbaData;
    size_t entryCount = 0;
    uint64_t hash = 14695981039346656037ULL;

    while (std::getline(file, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        // Strip inline comments starting with '#'
        const size_t hashPos = line.find('#');
        if (hashPos != std::string::npos)
            line.resize(hashPos);

        const std::string trimmed = TrimAscii(line);
        if (trimmed.empty())
            continue;

        if (trimmed.rfind("TITLE", 0) == 0 && (trimmed.size() == 5 || std::isspace(static_cast<unsigned char>(trimmed[5]))))
        {
            std::string t = TrimAscii(trimmed.substr(5));
            if (t.size() >= 2 && t.front() == '"' && t.back() == '"')
                t = t.substr(1, t.size() - 2);
            outLut.title = std::move(t);
            continue;
        }
        if (trimmed.rfind("LUT_1D_SIZE", 0) == 0)
        {
            outError = L"1D .cube LUTs (LUT_1D_SIZE) are not supported; expected LUT_3D_SIZE.";
            return false;
        }
        if (trimmed.rfind("LUT_3D_SIZE", 0) == 0 && (trimmed.size() > 11 && std::isspace(static_cast<unsigned char>(trimmed[11]))))
        {
            const char* p = trimmed.data() + 11;
            const char* end = trimmed.data() + trimmed.size();
            uint32_t n = 0;
            if (!ParseUintToken(p, end, n) || n < 2u || n > 129u)
            {
                outError = L"Invalid LUT_3D_SIZE (supported range: 2..129).";
                return false;
            }
            lutSize = n;
            const size_t expected = static_cast<size_t>(n) * n * n;
            rgbaData.reserve(expected * 4u);
            continue;
        }
        if (trimmed.rfind("DOMAIN_MIN", 0) == 0 && (trimmed.size() > 10 && std::isspace(static_cast<unsigned char>(trimmed[10]))))
        {
            const char* p = trimmed.data() + 10;
            const char* end = trimmed.data() + trimmed.size();
            if (!ParseFloatToken(p, end, domMin[0]) ||
                !ParseFloatToken(p, end, domMin[1]) ||
                !ParseFloatToken(p, end, domMin[2]))
            {
                outError = L"Malformed DOMAIN_MIN line in .cube LUT.";
                return false;
            }
            continue;
        }
        if (trimmed.rfind("DOMAIN_MAX", 0) == 0 && (trimmed.size() > 10 && std::isspace(static_cast<unsigned char>(trimmed[10]))))
        {
            const char* p = trimmed.data() + 10;
            const char* end = trimmed.data() + trimmed.size();
            if (!ParseFloatToken(p, end, domMax[0]) ||
                !ParseFloatToken(p, end, domMax[1]) ||
                !ParseFloatToken(p, end, domMax[2]))
            {
                outError = L"Malformed DOMAIN_MAX line in .cube LUT.";
                return false;
            }
            continue;
        }
        if (trimmed.rfind("LUT_3D_INPUT_RANGE", 0) == 0)
            continue;

        // Ignore unknown header keywords if uppercase alpha prefix, otherwise expect 3 float RGB entries
        if (std::isalpha(static_cast<unsigned char>(trimmed[0])))
            continue;

        if (lutSize == 0)
        {
            outError = L"Missing LUT_3D_SIZE before LUT table entries.";
            return false;
        }

        const char* p = trimmed.data();
        const char* end = trimmed.data() + trimmed.size();
        float r = 0.0f, g = 0.0f, b = 0.0f;
        if (!ParseFloatToken(p, end, r) ||
            !ParseFloatToken(p, end, g) ||
            !ParseFloatToken(p, end, b))
        {
            outError = L"Malformed RGB triplet in .cube LUT.";
            return false;
        }

        const size_t maxEntries = static_cast<size_t>(lutSize) * lutSize * lutSize;
        if (entryCount >= maxEntries)
        {
            outError = L"Too many RGB entries for declared LUT_3D_SIZE.";
            return false;
        }

        rgbaData.push_back(r);
        rgbaData.push_back(g);
        rgbaData.push_back(b);
        rgbaData.push_back(1.0f);
        ++entryCount;
    }

    if (lutSize < 2u)
    {
        outError = L"No valid LUT_3D_SIZE found in .cube file.";
        return false;
    }

    const size_t expectedEntries = static_cast<size_t>(lutSize) * lutSize * lutSize;
    if (entryCount != expectedEntries)
    {
        outError = L".cube LUT entry count does not match LUT_3D_SIZE^3.";
        return false;
    }

    for (int i = 0; i < 3; ++i)
    {
        if (domMax[i] <= domMin[i])
        {
            outError = L"Invalid DOMAIN_MIN / DOMAIN_MAX in .cube LUT.";
            return false;
        }
    }

    hash = Fnv1aMix(hash, &lutSize, sizeof(lutSize));
    hash = Fnv1aMix(hash, domMin, sizeof(domMin));
    hash = Fnv1aMix(hash, domMax, sizeof(domMax));
    hash = Fnv1aMix(hash, rgbaData.data(), rgbaData.size() * sizeof(float));

    outLut.sourcePath = path;
    outLut.size = lutSize;
    std::memcpy(outLut.domainMin, domMin, sizeof(domMin));
    std::memcpy(outLut.domainMax, domMax, sizeof(domMax));
    outLut.rgbaData = std::move(rgbaData);
    outLut.contentHash = hash;
    return true;
}

void SampleCubeLutTrilinear(const CrmCubeLut& lut, float r, float g, float b, float& outR, float& outG, float& outB)
{
    if (!lut.IsValid())
    {
        outR = r;
        outG = g;
        outB = b;
        return;
    }

    const uint32_t n = lut.size;
    const float maxIdx = static_cast<float>(n - 1u);

    auto mapCoord = [&](float v, int ch, uint32_t& i0, uint32_t& i1, float& f) {
        const float span = (std::max)(1e-6f, lut.domainMax[ch] - lut.domainMin[ch]);
        const float norm = (std::min)(1.0f, (std::max)(0.0f, (v - lut.domainMin[ch]) / span));
        const float pos = norm * maxIdx;
        i0 = static_cast<uint32_t>(pos);
        if (i0 >= n - 1u)
        {
            i0 = n - 1u;
            i1 = n - 1u;
            f = 0.0f;
        }
        else
        {
            i1 = i0 + 1u;
            f = pos - static_cast<float>(i0);
        }
    };

    uint32_t r0 = 0, r1 = 0, g0 = 0, g1 = 0, b0 = 0, b1 = 0;
    float fr = 0.0f, fg = 0.0f, fb = 0.0f;
    mapCoord(r, 0, r0, r1, fr);
    mapCoord(g, 1, g0, g1, fg);
    mapCoord(b, 2, b0, b1, fb);

    auto fetch = [&](uint32_t ri, uint32_t gi, uint32_t bi, int ch) -> float {
        const size_t idx = ((static_cast<size_t>(bi) * n + gi) * n + ri) * 4u;
        return lut.rgbaData[idx + static_cast<size_t>(ch)];
    };

    float res[3]{};
    for (int ch = 0; ch < 3; ++ch)
    {
        const float c000 = fetch(r0, g0, b0, ch);
        const float c100 = fetch(r1, g0, b0, ch);
        const float c010 = fetch(r0, g1, b0, ch);
        const float c110 = fetch(r1, g1, b0, ch);
        const float c001 = fetch(r0, g0, b1, ch);
        const float c101 = fetch(r1, g0, b1, ch);
        const float c011 = fetch(r0, g1, b1, ch);
        const float c111 = fetch(r1, g1, b1, ch);

        const float c00 = c000 + (c100 - c000) * fr;
        const float c10 = c010 + (c110 - c010) * fr;
        const float c01 = c001 + (c101 - c001) * fr;
        const float c11 = c011 + (c111 - c011) * fr;

        const float c0 = c00 + (c10 - c00) * fg;
        const float c1 = c01 + (c11 - c01) * fg;
        res[ch] = (std::min)(1.0f, (std::max)(0.0f, c0 + (c1 - c0) * fb));
    }

    outR = res[0];
    outG = res[1];
    outB = res[2];
}
