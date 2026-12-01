cbuffer DebayerParams : register(b0)
{
    uint cropLeft;
    uint cropTop;
    uint rawWidth;
    uint rawHeight;

    uint outWidth;
    uint outHeight;
    uint scaleDiv;     // 1 = Full, 2 = Half, 4 = Quarter
    uint qualityMode;  // 0 = Bilinear (fast), 1 = Malvar-He-Cutler 5x5 HQ (Full only)

    uint4 bayerQuadPhase; // colors for (0,0),(0,1),(1,0),(1,1) relative to (cropLeft, cropTop): 0=R, 1=G, 2=B
    float4 blackLevel;    // per channel [R, G, B, 0]
    float4 whiteScale;    // wb[ch] / (max - black[ch])

    float4 matRow0;       // Camera RGB -> Linear Rec.709/sRGB row 0
    float4 matRow1;       // row 1
    float4 matRow2;       // row 2

    float exposureBoost;
    float shoulderFactor;
    uint transferCurve;   // 0=sRGB/Rec709, 1=CLog2, 2=CLog3, 3=HDR PQ, 4=HDR HLG
    uint applyCubeLut;    // 0=none, 1=sample CubeLutTex

    float4 cubeDomainMin;   // .xyz = domainMin, .w = 0.5 / N
    float4 cubeDomainScale; // .xyz = 1 / (domainMax - domainMin), .w = (N - 1) / N
};

Texture2D<uint> BayerTex : register(t0);
Texture3D<float4> CubeLutTex : register(t1);
SamplerState CubeSampler : register(s0);
RWTexture2D<unorm float4> OutRgba : register(u0);

uint BayerColorAt(int x, int y)
{
    int rx = x - int(cropLeft);
    int ry = y - int(cropTop);
    uint phase = ((uint(ry) & 1u) << 1u) | (uint(rx) & 1u);
    if (phase == 0u) return bayerQuadPhase.x;
    if (phase == 1u) return bayerQuadPhase.y;
    if (phase == 2u) return bayerQuadPhase.z;
    return bayerQuadPhase.w;
}

float SampleNormalizedWithCh(int x, int y, uint ch)
{
    int cx = clamp(x, 0, int(rawWidth) - 1);
    int cy = clamp(y, 0, int(rawHeight) - 1);
    uint rawVal = BayerTex.Load(int3(cx, cy, 0));
    float b = (ch == 0u) ? blackLevel.x : ((ch == 1u) ? blackLevel.y : blackLevel.z);
    float s = (ch == 0u) ? whiteScale.x : ((ch == 1u) ? whiteScale.y : whiteScale.z);
    return max(0.0f, (float(rawVal) - b) * s);
}

float SampleNormalized(int x, int y)
{
    int cx = clamp(x, 0, int(rawWidth) - 1);
    int cy = clamp(y, 0, int(rawHeight) - 1);
    return SampleNormalizedWithCh(cx, cy, BayerColorAt(cx, cy));
}

void AccumQuadChannel(float val, uint ch, inout float3 sumRgb, inout float3 cntRgb)
{
    if (ch == 0u)      { sumRgb.x += val; cntRgb.x += 1.0f; }
    else if (ch == 1u) { sumRgb.y += val; cntRgb.y += 1.0f; }
    else               { sumRgb.z += val; cntRgb.z += 1.0f; }
}

float3 DebayerHalfQuad(int sx, int sy)
{
    float3 sumRgb = float3(0.0f, 0.0f, 0.0f);
    float3 cntRgb = float3(0.0f, 0.0f, 0.0f);
    AccumQuadChannel(SampleNormalizedWithCh(sx,     sy,     bayerQuadPhase.x), bayerQuadPhase.x, sumRgb, cntRgb);
    AccumQuadChannel(SampleNormalizedWithCh(sx + 1, sy,     bayerQuadPhase.y), bayerQuadPhase.y, sumRgb, cntRgb);
    AccumQuadChannel(SampleNormalizedWithCh(sx,     sy + 1, bayerQuadPhase.z), bayerQuadPhase.z, sumRgb, cntRgb);
    AccumQuadChannel(SampleNormalizedWithCh(sx + 1, sy + 1, bayerQuadPhase.w), bayerQuadPhase.w, sumRgb, cntRgb);
    return float3(
        cntRgb.x > 0.0f ? (sumRgb.x / cntRgb.x) : 0.0f,
        cntRgb.y > 0.0f ? (sumRgb.y / cntRgb.y) : 0.0f,
        cntRgb.z > 0.0f ? (sumRgb.z / cntRgb.z) : 0.0f);
}

float3 DebayerQuarterCell(int sx, int sy)
{
    float3 q00 = DebayerHalfQuad(sx,     sy);
    float3 q10 = DebayerHalfQuad(sx + 2, sy);
    float3 q01 = DebayerHalfQuad(sx,     sy + 2);
    float3 q11 = DebayerHalfQuad(sx + 2, sy + 2);
    return 0.25f * (q00 + q10 + q01 + q11);
}

float3 DebayerFullBilinear(int sx, int sy)
{
    uint ch = BayerColorAt(sx, sy);
    float c = SampleNormalizedWithCh(sx, sy, ch);
    float l = SampleNormalized(sx - 1, sy);
    float r = SampleNormalized(sx + 1, sy);
    float u = SampleNormalized(sx, sy - 1);
    float d = SampleNormalized(sx, sy + 1);

    float3 outRgb;
    if (ch == 1u)
    {
        uint chH = BayerColorAt(sx + 1, sy);
        if (chH == 0u)
            outRgb = float3(0.5f * (l + r), c, 0.5f * (u + d));
        else
            outRgb = float3(0.5f * (u + d), c, 0.5f * (l + r));
    }
    else
    {
        float ul = SampleNormalized(sx - 1, sy - 1);
        float ur = SampleNormalized(sx + 1, sy - 1);
        float dl = SampleNormalized(sx - 1, sy + 1);
        float dr = SampleNormalized(sx + 1, sy + 1);
        float diag = 0.25f * (ul + ur + dl + dr);
        float g = 0.25f * (l + r + u + d);
        if (ch == 0u)
            outRgb = float3(c, g, diag);
        else
            outRgb = float3(diag, g, c);
    }
    return outRgb;
}

float3 DebayerFullMalvarHQ(int sx, int sy)
{
    uint ch = BayerColorAt(sx, sy);
    float c = SampleNormalizedWithCh(sx, sy, ch);

    float l  = SampleNormalized(sx - 1, sy);
    float r  = SampleNormalized(sx + 1, sy);
    float u  = SampleNormalized(sx, sy - 1);
    float d  = SampleNormalized(sx, sy + 1);

    float l2 = SampleNormalized(sx - 2, sy);
    float r2 = SampleNormalized(sx + 2, sy);
    float u2 = SampleNormalized(sx, sy - 2);
    float d2 = SampleNormalized(sx, sy + 2);

    float ul = SampleNormalized(sx - 1, sy - 1);
    float ur = SampleNormalized(sx + 1, sy - 1);
    float dl = SampleNormalized(sx - 1, sy + 1);
    float dr = SampleNormalized(sx + 1, sy + 1);

    float3 outRgb;
    if (ch == 1u)
    {
        float crossDiag = ul + ur + dl + dr;
        float horizVal = (5.0f * c + 4.0f * (l + r) - (l2 + r2 + crossDiag) + 0.5f * (u2 + d2)) * 0.125f;
        float vertVal  = (5.0f * c + 4.0f * (u + d) - (u2 + d2 + crossDiag) + 0.5f * (l2 + r2)) * 0.125f;
        uint chH = BayerColorAt(sx + 1, sy);
        if (chH == 0u)
            outRgb = max(0.0f, float3(horizVal, c, vertVal));
        else
            outRgb = max(0.0f, float3(vertVal, c, horizVal));
    }
    else
    {
        float g = (4.0f * c + 2.0f * (l + r + u + d) - (l2 + r2 + u2 + d2)) * 0.125f;
        float opp = (6.0f * c + 2.0f * (ul + ur + dl + dr) - 1.5f * (l2 + r2 + u2 + d2)) * 0.125f;
        if (ch == 0u)
            outRgb = max(0.0f, float3(c, g, opp));
        else
            outRgb = max(0.0f, float3(opp, g, c));
    }
    return outRgb;
}

float EncodeTransfer(float x)
{
    float v = max(0.0f, x) * exposureBoost;
    if (transferCurve == 1u)
    {
        // Canon Log 2 OETF
        return saturate(0.092864125f + 0.24136077f * log10(87.099375f * v + 1.0f));
    }
    if (transferCurve == 2u)
    {
        // Canon Log 3 OETF
        float outLog = (v >= 0.014f)
            ? (0.12783901f + 0.36726844f * log10(14.98325f * v + 1.0f))
            : (0.12512219f + 1.9754798f * v);
        return saturate(outLog);
    }
    if (transferCurve == 3u)
    {
        // SMPTE ST.2084 PQ OETF (1.0 == 100 nits)
        const float m1 = 2610.0f / 16384.0f;
        const float m2 = (2523.0f / 4096.0f) * 128.0f;
        const float c1 = 3424.0f / 4096.0f;
        const float c2 = (2413.0f / 4096.0f) * 32.0f;
        const float c3 = (2392.0f / 4096.0f) * 32.0f;
        float y = min(1.0f, v * 0.01f);
        float ym1 = pow(max(0.0f, y), m1);
        float n = max(0.0f, (c1 + c2 * ym1) / (1.0f + c3 * ym1));
        return saturate(pow(n, m2));
    }
    if (transferCurve == 4u)
    {
        // ITU-R BT.2100 HLG OETF
        const float a = 0.17883277f;
        const float b = 0.28466892f;
        const float c = 0.55991073f;
        float e = min(1.0f, v);
        float outHlg = (e <= (1.0f / 12.0f))
            ? sqrt(3.0f * e)
            : (a * log(max(1e-6f, 12.0f * e - b)) + c);
        return saturate(outHlg);
    }
    if (shoulderFactor > 0.0f)
        v = v / (1.0f + shoulderFactor * v);
    v = saturate(v);
    return (v <= 0.0031308f) ? (12.92f * v) : (1.055f * pow(max(0.0f, v), 1.0f / 2.4f) - 0.055f);
}

[numthreads(16, 16, 1)]
void CSDebayerToRgba(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= outWidth || tid.y >= outHeight)
        return;

    int sx = int(cropLeft + tid.x * scaleDiv);
    int sy = int(cropTop + tid.y * scaleDiv);

    float3 camRgb;
    if (scaleDiv == 2u)
        camRgb = DebayerHalfQuad(sx, sy);
    else if (scaleDiv == 4u)
        camRgb = DebayerQuarterCell(sx, sy);
    else if (qualityMode != 0u)
        camRgb = DebayerFullMalvarHQ(sx, sy);
    else
        camRgb = DebayerFullBilinear(sx, sy);

    float3 linRgb = float3(
        dot(matRow0.xyz, camRgb),
        dot(matRow1.xyz, camRgb),
        dot(matRow2.xyz, camRgb));

    float3 encoded = float3(
        EncodeTransfer(linRgb.x),
        EncodeTransfer(linRgb.y),
        EncodeTransfer(linRgb.z));

    if (applyCubeLut != 0u)
    {
        float3 norm = saturate((encoded - cubeDomainMin.xyz) * cubeDomainScale.xyz);
        float3 uvw = cubeDomainMin.www + norm * cubeDomainScale.www;
        encoded = saturate(CubeLutTex.SampleLevel(CubeSampler, uvw, 0.0f).rgb);
    }

    OutRgba[tid.xy] = float4(encoded, 1.0f);
}

// ---------------------------------------------------------------------------
// Pass 2: Pack RGBA/BGRA encoded RGB texture to BT.709 or BT.2020 NV12 / P010
// ---------------------------------------------------------------------------
cbuffer PackParams : register(b0)
{
    uint packWidth;
    uint packHeight;
    uint useBt2020;
    uint packPad;
};

Texture2D<float4> SrcRgba : register(t0);
RWTexture2D<unorm float> OutY : register(u0);
RWTexture2D<unorm float2> OutUV : register(u1);

float3 ReadPixelClamped(uint x, uint y)
{
    uint cx = min(x, packWidth - 1u);
    uint cy = min(y, packHeight - 1u);
    return saturate(SrcRgba.Load(int3(cx, cy, 0)).rgb);
}

float RgbToY8(float3 rgb)
{
    float y = (useBt2020 != 0u)
        ? (16.0f + (57.5313f * rgb.r + 148.4820f * rgb.g + 12.9867f * rgb.b))
        : (16.0f + (46.7421f * rgb.r + 157.2430f * rgb.g + 15.8738f * rgb.b));
    return clamp(y / 255.0f, 16.0f / 255.0f, 235.0f / 255.0f);
}

float2 RgbToUv8(float3 rgb)
{
    float u = (useBt2020 != 0u)
        ? (128.0f + (-31.3204f * rgb.r - 80.6796f * rgb.g + 112.0000f * rgb.b))
        : (128.0f + (-25.6642f * rgb.r - 86.3358f * rgb.g + 112.0000f * rgb.b));
    float v = (useBt2020 != 0u)
        ? (128.0f + (112.0000f * rgb.r - 102.9879f * rgb.g - 9.0121f * rgb.b))
        : (128.0f + (112.0000f * rgb.r - 101.7303f * rgb.g - 10.2697f * rgb.b));
    return clamp(float2(u, v) / 255.0f, 16.0f / 255.0f, 240.0f / 255.0f);
}

float RgbToY10(float3 rgb)
{
    // 10-bit Studio Range [64..940], stored in high 10 bits of 16-bit UNORM (val10 << 6) / 65535.0
    float y10 = (useBt2020 != 0u)
        ? (64.0f + (230.125f * rgb.r + 593.928f * rgb.g + 51.947f * rgb.b))
        : (64.0f + (186.238f * rgb.r + 626.520f * rgb.g + 63.242f * rgb.b));
    float y10c = clamp(round(y10), 64.0f, 940.0f);
    return (y10c * 64.0f) / 65535.0f;
}

float2 RgbToUv10(float3 rgb)
{
    float u10 = (useBt2020 != 0u)
        ? (512.0f + (-124.790f * rgb.r - 321.460f * rgb.g + 446.250f * rgb.b))
        : (512.0f + (-102.257f * rgb.r - 343.993f * rgb.g + 446.250f * rgb.b));
    float v10 = (useBt2020 != 0u)
        ? (512.0f + (446.250f * rgb.r - 410.345f * rgb.g - 35.905f * rgb.b))
        : (512.0f + (446.250f * rgb.r - 405.335f * rgb.g - 40.915f * rgb.b));
    float u10c = clamp(round(u10), 64.0f, 960.0f);
    float v10c = clamp(round(v10), 64.0f, 960.0f);
    return float2(u10c * 64.0f, v10c * 64.0f) / 65535.0f;
}

[numthreads(16, 16, 1)]
void CSPackRgbaToNv12(uint3 tid : SV_DispatchThreadID)
{
    uint x0 = tid.x * 2u;
    uint y0 = tid.y * 2u;
    if (x0 >= packWidth || y0 >= packHeight)
        return;

    uint x1 = min(x0 + 1u, packWidth - 1u);
    uint y1 = min(y0 + 1u, packHeight - 1u);

    float3 c00 = ReadPixelClamped(x0, y0);
    float3 c10 = ReadPixelClamped(x1, y0);
    float3 c01 = ReadPixelClamped(x0, y1);
    float3 c11 = ReadPixelClamped(x1, y1);

    OutY[uint2(x0, y0)] = RgbToY8(c00);
    OutY[uint2(x1, y0)] = RgbToY8(c10);
    OutY[uint2(x0, y1)] = RgbToY8(c01);
    OutY[uint2(x1, y1)] = RgbToY8(c11);

    float3 avgRgb = 0.25f * (c00 + c10 + c01 + c11);
    OutUV[tid.xy] = RgbToUv8(avgRgb);
}

[numthreads(16, 16, 1)]
void CSPackRgbaToP010(uint3 tid : SV_DispatchThreadID)
{
    uint x0 = tid.x * 2u;
    uint y0 = tid.y * 2u;
    if (x0 >= packWidth || y0 >= packHeight)
        return;

    uint x1 = min(x0 + 1u, packWidth - 1u);
    uint y1 = min(y0 + 1u, packHeight - 1u);

    float3 c00 = ReadPixelClamped(x0, y0);
    float3 c10 = ReadPixelClamped(x1, y0);
    float3 c01 = ReadPixelClamped(x0, y1);
    float3 c11 = ReadPixelClamped(x1, y1);

    OutY[uint2(x0, y0)] = RgbToY10(c00);
    OutY[uint2(x1, y0)] = RgbToY10(c10);
    OutY[uint2(x0, y1)] = RgbToY10(c01);
    OutY[uint2(x1, y1)] = RgbToY10(c11);

    float3 avgRgb = 0.25f * (c00 + c10 + c01 + c11);
    OutUV[tid.xy] = RgbToUv10(avgRgb);
}
