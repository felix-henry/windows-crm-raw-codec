#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mfapi.h>
#include <mfobjects.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

enum class CrmLogLutMode : uint32_t
{
    Authentic = 0,  // Default: preserve authentic camera curve (CLog2/CLog3/PQ/HLG flat/native)
    AutoRec709 = 1, // Built-in calibrated Rec.709 Viewing-LUT for Log/HDR clips
    CustomCube = 2  // User-supplied .cube 3D-LUT (falls back cleanly if invalid)
};

enum class CrmTransferCurve : uint32_t
{
    Srgb = 0,   // Standard / Canon 709 / BT.709 / Auto Rec.709 Viewing-LUT
    CLog2 = 1,  // Canon Log 2 OETF
    CLog3 = 2,  // Canon Log 3 OETF
    HdrPq = 3,  // SMPTE ST.2084 PQ OETF (Rec.2020)
    HdrHlg = 4  // ITU-R BT.2100 HLG OETF (Rec.2020)
};

struct CrmColorSignaling
{
    uint32_t primaries = MFVideoPrimaries_BT709;
    uint32_t transferFunction = MFVideoTransFunc_709;
    uint32_t yuvMatrix = MFVideoTransferMatrix_BT709;
    uint32_t nominalRange = MFNominalRange_16_235;
    bool useBt2020Gamut = false;
};

struct CrmResolvedColorPolicy
{
    CrmTransferCurve clipCurve = CrmTransferCurve::Srgb;
    CrmTransferCurve encodeCurve = CrmTransferCurve::Srgb;
    CrmLogLutMode effectiveMode = CrmLogLutMode::Authentic;
    bool isLogOrHdr = false;
    bool applyCubeLut = false;
    float exposureBoost = 1.15f;
    float shoulderFactor = 0.14f;
    CrmColorSignaling signaling{};
};

struct CrmCubeLut
{
    std::string title;
    std::wstring sourcePath;
    uint32_t size = 0; // Grid edge size N (N x N x N)
    float domainMin[3]{0.0f, 0.0f, 0.0f};
    float domainMax[3]{1.0f, 1.0f, 1.0f};
    std::vector<float> rgbaData; // 4 * N^3 floats (R varies fastest, then G, then B), A = 1.0f
    uint64_t contentHash = 0;

    bool IsValid() const
    {
        if (size < 2u || size > 129u)
            return false;
        const size_t expected = static_cast<size_t>(size) * size * size * 4u;
        return rgbaData.size() == expected;
    }
};

// Reads tuning DWORD/string from HKCU\SOFTWARE\CRMCodec first, then HKLM\SOFTWARE\CRMCodec.
DWORD ReadCrmCodecTuningDword(const wchar_t* valueName, DWORD defaultValue);
std::wstring ReadCrmCodecTuningString(const wchar_t* valueName, const std::wstring& defaultValue = {});

CrmTransferCurve DetectClipTransferCurve(uint32_t gammaId, uint32_t gammaFlags);
const wchar_t* TransferCurveLabel(CrmTransferCurve curve);
const wchar_t* LogLutModeLabel(CrmLogLutMode mode);

CrmResolvedColorPolicy ResolveColorPolicy(
    uint32_t gammaId,
    uint32_t gammaFlags,
    CrmLogLutMode requestedMode,
    bool hasValidCubeLut,
    bool isRgb32Output);

void ApplyColorSignalingToMediaType(IMFMediaType* mt, const CrmColorSignaling& sig, bool isYuvFormat);

// Returns a 3x3 row-major matrix transforming linear Rec.709 RGB -> linear Rec.2020 RGB.
void MultiplyMatrix3x3Rec709ToRec2020(const float inMat[3][3], float outMat[3][3]);

// Forward encoding of a single linear component [0..inf) according to curve + exposure/shoulder.
float EncodeLinearComponent(float linVal, CrmTransferCurve curve, float exposureBoost, float shoulderFactor);

// Loads an Adobe/Resolve .cube 3D-LUT file using locale-independent ASCII float parsing.
bool LoadCubeLutFromFile(const std::wstring& path, CrmCubeLut& outLut, std::wstring& outError);

// Evaluates a 3D .cube LUT with trilinear interpolation (clamping normalized inputs to [0, 1]).
void SampleCubeLutTrilinear(const CrmCubeLut& lut, float r, float g, float b, float& outR, float& outG, float& outB);
