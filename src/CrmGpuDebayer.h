#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CrmFrameDecoder.h"

#include <d3d11.h>
#include <dxgi.h>
#include <mfobjects.h>
#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

enum class CrmGpuDemosaicQuality : uint32_t
{
    Bilinear = 0, // Fast 3x3 preview debayer
    MalvarHQ = 1  // Malvar-He-Cutler 5x5 HQ-linear 1-pass compute debayer (default)
};

/**
 * Direct3D 11 HLSL compute shader pipeline for CRX Bayer debayering, WB/black-level calibration,
 * 3x3 camera-RGB -> Rec.709 color transform, sRGB curve, and NV12/P010 packing.
 *
 * Works either on a shared IMFDXGIDeviceManager (for zero-readback IMFDXGIBuffer MFT output)
 * or on a standalone D3D11 device (for benchmarks and CPU readback).
 */
class CrmGpuDebayer
{
public:
    CrmGpuDebayer();
    ~CrmGpuDebayer();

    CrmGpuDebayer(const CrmGpuDebayer&) = delete;
    CrmGpuDebayer& operator=(const CrmGpuDebayer&) = delete;

    HRESULT InitializeStandalone();
    HRESULT InitializeFromDxgiManager(IMFDXGIDeviceManager* manager);
    void Shutdown();

    bool IsInitialized() const;
    bool HasDxgiManager() const;
    std::wstring AdapterName() const;

    HRESULT ProcessToDxgiSample(
        const CrmDecodedFrame& rawFrame,
        CrmProxyScale proxyScale,
        CrmOutputPixelFormat outputFormat,
        CrmGpuDemosaicQuality quality,
        IMFSample* callerSample,
        IMFSample** ppOutSample,
        double* outGpuMs = nullptr);

    HRESULT ProcessToCpuBuffer(
        const CrmDecodedFrame& rawFrame,
        CrmProxyScale proxyScale,
        CrmOutputPixelFormat outputFormat,
        CrmGpuDemosaicQuality quality,
        uint8_t* dstBytes,
        size_t dstCapacity,
        uint32_t& outWidth,
        uint32_t& outHeight,
        uint32_t& outStride,
        size_t& outBytesWritten,
        double* outGpuMs = nullptr);

    HRESULT CopyDxgiSampleToCpuBuffer(
        IMFSample* sample,
        CrmOutputPixelFormat outputFormat,
        uint8_t* dstBytes,
        size_t dstCapacity,
        size_t& outBytesWritten);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
