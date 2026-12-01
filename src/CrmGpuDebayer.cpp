#include "CrmGpuDebayer.h"

#include "CrmDebayerToRgba.h"
#include "CrmPackRgbaToNv12.h"
#include "CrmPackRgbaToP010.h"

#include <mfapi.h>
#include <mferror.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace
{
struct alignas(16) DebayerConstantData
{
    uint32_t cropLeft = 0;
    uint32_t cropTop = 0;
    uint32_t rawWidth = 0;
    uint32_t rawHeight = 0;

    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t scaleDiv = 2;
    uint32_t qualityMode = 1;

    uint32_t bayerQuadPhase[4]{};
    float blackLevel[4]{};
    float whiteScale[4]{};
    float matRow0[4]{};
    float matRow1[4]{};
    float matRow2[4]{};

    float exposureBoost = 1.15f;
    float shoulderFactor = 0.14f;
    uint32_t transferCurve = 0;
    uint32_t applyCubeLut = 0;

    float cubeDomainMin[4]{};
    float cubeDomainScale[4]{};
};

struct alignas(16) PackConstantData
{
    uint32_t packWidth = 0;
    uint32_t packHeight = 0;
    uint32_t useBt2020 = 0;
    uint32_t packPad = 0;
};

double ElapsedMs(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq)
{
    return (freq.QuadPart > 0)
               ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart))
               : 0.0;
}

template <typename T>
void SafeRelease(T*& ptr)
{
    if (ptr)
    {
        ptr->Release();
        ptr = nullptr;
    }
}

class DxgiDeviceLockGuard
{
public:
    DxgiDeviceLockGuard(IMFDXGIDeviceManager* mgr, HANDLE devHandle)
        : mgr_(mgr), devHandle_(devHandle)
    {
    }

    ~DxgiDeviceLockGuard()
    {
        Unlock();
    }

    HRESULT Lock(ID3D11Device** ppDevice)
    {
        *ppDevice = nullptr;
        if (!mgr_ || !devHandle_)
            return E_UNEXPECTED;
        const HRESULT hr = mgr_->LockDevice(devHandle_, __uuidof(ID3D11Device), reinterpret_cast<void**>(ppDevice), TRUE);
        if (SUCCEEDED(hr))
            locked_ = true;
        return hr;
    }

    void Unlock()
    {
        if (locked_ && mgr_ && devHandle_)
        {
            mgr_->UnlockDevice(devHandle_, FALSE);
            locked_ = false;
        }
    }

private:
    IMFDXGIDeviceManager* mgr_ = nullptr;
    HANDLE devHandle_ = nullptr;
    bool locked_ = false;
};

DXGI_FORMAT OutputFormatToDxgi(CrmOutputPixelFormat fmt)
{
    switch (fmt)
    {
    case CrmOutputPixelFormat::RGB32: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case CrmOutputPixelFormat::P010: return DXGI_FORMAT_P010;
    case CrmOutputPixelFormat::NV12:
    default:
        return DXGI_FORMAT_NV12;
    }
}

uint32_t ComputePlaneByteSize(uint32_t w, uint32_t h, CrmOutputPixelFormat fmt)
{
    if (fmt == CrmOutputPixelFormat::RGB32)
        return w * h * 4u;
    if (fmt == CrmOutputPixelFormat::P010)
        return w * h * 3u;
    return (w * h * 3u) / 2u;
}
} // namespace

struct CrmGpuDebayer::Impl
{
    std::mutex mutex;
    bool initialized = false;
    bool standalone = false;
    std::wstring adapterName;

    IMFDXGIDeviceManager* dxgiManager = nullptr;
    HANDLE devHandle = nullptr;
    ID3D11Device* standaloneDevice = nullptr;
    ID3D11Device* boundDevicePtr = nullptr;

    ID3D11ComputeShader* csDebayer = nullptr;
    ID3D11ComputeShader* csPackNv12 = nullptr;
    ID3D11ComputeShader* csPackP010 = nullptr;
    ID3D11Buffer* cbDebayer = nullptr;
    ID3D11Buffer* cbPack = nullptr;

    // Upload texture (R16_UINT Bayer)
    uint32_t bayerTexW = 0;
    uint32_t bayerTexH = 0;
    ID3D11Texture2D* bayerTex = nullptr;
    ID3D11ShaderResourceView* bayerSrv = nullptr;

    // Optional 3D .cube LUT texture + linear clamp sampler
    uint64_t uploadedCubeHash = 0;
    uint32_t uploadedCubeSize = 0;
    ID3D11Texture3D* cubeTex = nullptr;
    ID3D11ShaderResourceView* cubeSrv = nullptr;
    ID3D11SamplerState* cubeSampler = nullptr;

    // Pass-1 work RGBA texture (B8G8R8A8_UNORM for RGB32/NV12, R10G10B10A2_UNORM for P010)
    uint32_t rgbaTexW = 0;
    uint32_t rgbaTexH = 0;
    DXGI_FORMAT rgbaFmt = DXGI_FORMAT_UNKNOWN;
    ID3D11Texture2D* rgbaTex = nullptr;
    ID3D11UnorderedAccessView* rgbaUav = nullptr;
    ID3D11ShaderResourceView* rgbaSrv = nullptr;

    // Pass-2 YUV output mode: Direct UAV on NV12/P010 -> VideoProcessorBlt -> Split Y/UV Compute UAVs (WARP fallback)
    enum class YuvBackend
    {
        None = 0,
        DirectUav = 1,
        VideoProcessor = 2,
        SplitComputePlanes = 3
    };

    uint32_t yuvTexW = 0;
    uint32_t yuvTexH = 0;
    DXGI_FORMAT yuvFmt = DXGI_FORMAT_UNKNOWN;
    YuvBackend yuvBackend = YuvBackend::None;
    ID3D11Texture2D* yuvTex = nullptr;
    ID3D11UnorderedAccessView* yuvYUav = nullptr;
    ID3D11UnorderedAccessView* yuvUVUav = nullptr;

    // Split Y/UV plane textures for systems/WARP supporting neither YUV-UAVs nor VideoProcessor
    ID3D11Texture2D* splitYTex = nullptr;
    ID3D11Texture2D* splitUVTex = nullptr;
    ID3D11Texture2D* splitYStg = nullptr;
    ID3D11Texture2D* splitUVStg = nullptr;

    // VideoProcessor fallback for drivers rejecting UAV on NV12/P010
    ID3D11VideoDevice* videoDev = nullptr;
    ID3D11VideoContext* videoCtx = nullptr;
    ID3D11VideoProcessorEnumerator* vpEnum = nullptr;
    ID3D11VideoProcessor* vp = nullptr;
    uint32_t vpW = 0;
    uint32_t vpH = 0;
    ID3D11VideoProcessorOutputView* vpOutView = nullptr;

    // Staging texture for CPU readback
    uint32_t stgW = 0;
    uint32_t stgH = 0;
    DXGI_FORMAT stgFmt = DXGI_FORMAT_UNKNOWN;
    ID3D11Texture2D* stgTex = nullptr;

    void ReleaseYuvResources()
    {
        SafeRelease(vpOutView);
        SafeRelease(yuvUVUav);
        SafeRelease(yuvYUav);
        SafeRelease(yuvTex);
        SafeRelease(splitUVStg);
        SafeRelease(splitYStg);
        SafeRelease(splitUVTex);
        SafeRelease(splitYTex);
        yuvTexW = yuvTexH = 0;
        yuvFmt = DXGI_FORMAT_UNKNOWN;
        yuvBackend = YuvBackend::None;
    }

    void ReleaseDynamicResources()
    {
        SafeRelease(bayerSrv);
        SafeRelease(bayerTex);
        bayerTexW = bayerTexH = 0;

        SafeRelease(cubeSrv);
        SafeRelease(cubeTex);
        SafeRelease(cubeSampler);
        uploadedCubeHash = 0;
        uploadedCubeSize = 0;

        SafeRelease(rgbaSrv);
        SafeRelease(rgbaUav);
        SafeRelease(rgbaTex);
        rgbaTexW = rgbaTexH = 0;
        rgbaFmt = DXGI_FORMAT_UNKNOWN;

        ReleaseYuvResources();

        SafeRelease(vp);
        SafeRelease(vpEnum);
        vpW = vpH = 0;

        SafeRelease(stgTex);
        stgW = stgH = 0;
        stgFmt = DXGI_FORMAT_UNKNOWN;
    }

    void ReleaseDeviceObjects()
    {
        ReleaseDynamicResources();
        SafeRelease(videoCtx);
        SafeRelease(videoDev);
        SafeRelease(cbPack);
        SafeRelease(cbDebayer);
        SafeRelease(csPackP010);
        SafeRelease(csPackNv12);
        SafeRelease(csDebayer);
        boundDevicePtr = nullptr;
    }

    void ShutdownAll()
    {
        ReleaseDeviceObjects();
        SafeRelease(standaloneDevice);
        if (dxgiManager && devHandle)
            dxgiManager->CloseDeviceHandle(devHandle);
        devHandle = nullptr;
        SafeRelease(dxgiManager);
        initialized = false;
        standalone = false;
        adapterName.clear();
    }

    HRESULT CreateBaseShadersAndBuffers(ID3D11Device* dev)
    {
        if (boundDevicePtr == dev && csDebayer && csPackNv12 && csPackP010 && cbDebayer && cbPack)
            return S_OK;

        ReleaseDeviceObjects();

        HRESULT hr = dev->CreateComputeShader(g_csDebayerToRgba, sizeof(g_csDebayerToRgba), nullptr, &csDebayer);
        if (SUCCEEDED(hr))
            hr = dev->CreateComputeShader(g_csPackRgbaToNv12, sizeof(g_csPackRgbaToNv12), nullptr, &csPackNv12);
        if (SUCCEEDED(hr))
            hr = dev->CreateComputeShader(g_csPackRgbaToP010, sizeof(g_csPackRgbaToP010), nullptr, &csPackP010);

        D3D11_BUFFER_DESC cbd{};
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.ByteWidth = sizeof(DebayerConstantData);
        if (SUCCEEDED(hr))
            hr = dev->CreateBuffer(&cbd, nullptr, &cbDebayer);

        cbd.ByteWidth = sizeof(PackConstantData);
        if (SUCCEEDED(hr))
            hr = dev->CreateBuffer(&cbd, nullptr, &cbPack);

        if (SUCCEEDED(hr))
        {
            boundDevicePtr = dev;
            QueryAdapterName(dev);
        }
        else
        {
            ReleaseDeviceObjects();
        }
        return hr;
    }

    void QueryAdapterName(ID3D11Device* dev)
    {
        adapterName.clear();
        IDXGIDevice* dxgiDev = nullptr;
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgiDev))) && dxgiDev)
        {
            if (SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter)
            {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc)))
                    adapterName = desc.Description;
                adapter->Release();
            }
            dxgiDev->Release();
        }
    }

    HRESULT EnsureBayerUploadTexture(ID3D11Device* dev, uint32_t rawW, uint32_t rawH)
    {
        if (bayerTex && bayerSrv && bayerTexW == rawW && bayerTexH == rawH)
            return S_OK;

        SafeRelease(bayerSrv);
        SafeRelease(bayerTex);
        bayerTexW = bayerTexH = 0;

        SafeRelease(cubeSrv);
        SafeRelease(cubeTex);
        SafeRelease(cubeSampler);
        uploadedCubeHash = 0;
        uploadedCubeSize = 0;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = rawW;
        td.Height = rawH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        HRESULT hr = dev->CreateTexture2D(&td, nullptr, &bayerTex);
        if (FAILED(hr))
            return hr;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_R16_UINT;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;
        hr = dev->CreateShaderResourceView(bayerTex, &srvd, &bayerSrv);
        if (FAILED(hr))
        {
            SafeRelease(bayerTex);
            return hr;
        }
        bayerTexW = rawW;
        bayerTexH = rawH;
        return S_OK;
    }

    HRESULT EnsureCubeLutResource(ID3D11Device* dev, const CrmCubeLut& lut)
    {
        if (!lut.IsValid())
            return E_INVALIDARG;

        if (!cubeSampler)
        {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxAnisotropy = 1;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            const HRESULT shr = dev->CreateSamplerState(&sd, &cubeSampler);
            if (FAILED(shr))
                return shr;
        }

        if (cubeTex && cubeSrv && uploadedCubeHash == lut.contentHash && uploadedCubeSize == lut.size)
            return S_OK;

        SafeRelease(cubeSrv);
        SafeRelease(cubeTex);
        uploadedCubeHash = 0;
        uploadedCubeSize = 0;

        D3D11_TEXTURE3D_DESC td{};
        td.Width = lut.size;
        td.Height = lut.size;
        td.Depth = lut.size;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = lut.rgbaData.data();
        initData.SysMemPitch = lut.size * 16u;
        initData.SysMemSlicePitch = lut.size * lut.size * 16u;

        HRESULT hr = dev->CreateTexture3D(&td, &initData, &cubeTex);
        if (FAILED(hr))
            return hr;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
        srvd.Texture3D.MipLevels = 1;
        hr = dev->CreateShaderResourceView(cubeTex, &srvd, &cubeSrv);
        if (FAILED(hr))
        {
            SafeRelease(cubeTex);
            return hr;
        }

        uploadedCubeHash = lut.contentHash;
        uploadedCubeSize = lut.size;
        return S_OK;
    }

    HRESULT EnsureRgbaWorkTexture(ID3D11Device* dev, uint32_t w, uint32_t h, CrmOutputPixelFormat fmt)
    {
        const DXGI_FORMAT needFmt =
            (fmt == CrmOutputPixelFormat::P010) ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
        if (rgbaTex && rgbaUav && rgbaSrv && rgbaTexW == w && rgbaTexH == h && rgbaFmt == needFmt)
            return S_OK;

        SafeRelease(rgbaSrv);
        SafeRelease(rgbaUav);
        SafeRelease(rgbaTex);
        rgbaTexW = rgbaTexH = 0;
        rgbaFmt = DXGI_FORMAT_UNKNOWN;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = needFmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        HRESULT hr = dev->CreateTexture2D(&td, nullptr, &rgbaTex);
        if (FAILED(hr))
            return hr;

        D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
        uavd.Format = needFmt;
        uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        hr = dev->CreateUnorderedAccessView(rgbaTex, &uavd, &rgbaUav);
        if (SUCCEEDED(hr))
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
            srvd.Format = needFmt;
            srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvd.Texture2D.MipLevels = 1;
            hr = dev->CreateShaderResourceView(rgbaTex, &srvd, &rgbaSrv);
        }
        if (FAILED(hr))
        {
            SafeRelease(rgbaSrv);
            SafeRelease(rgbaUav);
            SafeRelease(rgbaTex);
            return hr;
        }
        rgbaTexW = w;
        rgbaTexH = h;
        rgbaFmt = needFmt;
        return S_OK;
    }

    HRESULT EnsureYuvWorkTexture(ID3D11Device* dev, uint32_t w, uint32_t h, CrmOutputPixelFormat fmt)
    {
        const DXGI_FORMAT needFmt = OutputFormatToDxgi(fmt);
        if (yuvBackend != YuvBackend::None && yuvTexW == w && yuvTexH == h && yuvFmt == needFmt)
            return S_OK;

        ReleaseYuvResources();

        const DXGI_FORMAT yViewFmt = (fmt == CrmOutputPixelFormat::P010) ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
        const DXGI_FORMAT uvViewFmt = (fmt == CrmOutputPixelFormat::P010) ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;

        // 1. Try direct compute UAV views on NV12 / P010 (1-pass compute packing, zero VideoProcessor overhead)
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = needFmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &yuvTex)) && yuvTex)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
            uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            uavd.Format = yViewFmt;
            const HRESULT hrY = dev->CreateUnorderedAccessView(yuvTex, &uavd, &yuvYUav);
            uavd.Format = uvViewFmt;
            const HRESULT hrUV = SUCCEEDED(hrY) ? dev->CreateUnorderedAccessView(yuvTex, &uavd, &yuvUVUav) : E_FAIL;
            if (SUCCEEDED(hrY) && SUCCEEDED(hrUV))
            {
                yuvTexW = w;
                yuvTexH = h;
                yuvFmt = needFmt;
                yuvBackend = YuvBackend::DirectUav;
                return S_OK;
            }
            SafeRelease(yuvUVUav);
            SafeRelease(yuvYUav);
            SafeRelease(yuvTex);
        }

        // 2. Fallback: D3D11 VideoProcessor Blt (hardware GPUs without YUV UAVs)
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &yuvTex)) && yuvTex)
        {
            HRESULT vpHr = S_OK;
            if (!videoDev)
                vpHr = dev->QueryInterface(IID_PPV_ARGS(&videoDev));
            if (SUCCEEDED(vpHr) && !videoCtx)
            {
                ID3D11DeviceContext* ctx = nullptr;
                dev->GetImmediateContext(&ctx);
                if (ctx)
                {
                    vpHr = ctx->QueryInterface(IID_PPV_ARGS(&videoCtx));
                    ctx->Release();
                }
                else
                {
                    vpHr = E_FAIL;
                }
            }
            if (SUCCEEDED(vpHr) && (!vpEnum || !vp || vpW != w || vpH != h))
            {
                SafeRelease(vp);
                SafeRelease(vpEnum);
                D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
                cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
                cd.InputWidth = w;
                cd.InputHeight = h;
                cd.OutputWidth = w;
                cd.OutputHeight = h;
                cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
                vpHr = videoDev->CreateVideoProcessorEnumerator(&cd, &vpEnum);
                if (SUCCEEDED(vpHr))
                    vpHr = videoDev->CreateVideoProcessor(vpEnum, 0, &vp);
                if (SUCCEEDED(vpHr))
                {
                    vpW = w;
                    vpH = h;
                }
            }
            if (SUCCEEDED(vpHr))
            {
                D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
                ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
                vpHr = videoDev->CreateVideoProcessorOutputView(yuvTex, vpEnum, &ovd, &vpOutView);
            }
            if (SUCCEEDED(vpHr) && vpOutView)
            {
                yuvTexW = w;
                yuvTexH = h;
                yuvFmt = needFmt;
                yuvBackend = YuvBackend::VideoProcessor;
                return S_OK;
            }
            SafeRelease(vpOutView);
            SafeRelease(yuvTex);
        }

        // 3. Universal Compute Fallback (e.g. WARP headless runners): separate Y + UV UAV plane textures
        D3D11_TEXTURE2D_DESC yDesc{};
        yDesc.Width = w;
        yDesc.Height = h;
        yDesc.MipLevels = 1;
        yDesc.ArraySize = 1;
        yDesc.Format = yViewFmt;
        yDesc.SampleDesc.Count = 1;
        yDesc.Usage = D3D11_USAGE_DEFAULT;
        yDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

        D3D11_TEXTURE2D_DESC uvDesc = yDesc;
        uvDesc.Width = w / 2u;
        uvDesc.Height = h / 2u;
        uvDesc.Format = uvViewFmt;

        HRESULT hr = dev->CreateTexture2D(&yDesc, nullptr, &splitYTex);
        if (SUCCEEDED(hr))
            hr = dev->CreateTexture2D(&uvDesc, nullptr, &splitUVTex);
        if (SUCCEEDED(hr))
            hr = dev->CreateUnorderedAccessView(splitYTex, nullptr, &yuvYUav);
        if (SUCCEEDED(hr))
            hr = dev->CreateUnorderedAccessView(splitUVTex, nullptr, &yuvUVUav);
        if (FAILED(hr))
        {
            ReleaseYuvResources();
            return hr;
        }

        yuvTexW = w;
        yuvTexH = h;
        yuvFmt = needFmt;
        yuvBackend = YuvBackend::SplitComputePlanes;
        return S_OK;
    }

    HRESULT EnsureStagingTexture(ID3D11Device* dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt)
    {
        if (stgTex && stgW == w && stgH == h && stgFmt == fmt)
            return S_OK;

        SafeRelease(stgTex);
        stgW = stgH = 0;
        stgFmt = DXGI_FORMAT_UNKNOWN;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        const HRESULT hr = dev->CreateTexture2D(&td, nullptr, &stgTex);
        if (SUCCEEDED(hr))
        {
            stgW = w;
            stgH = h;
            stgFmt = fmt;
        }
        return hr;
    }

    HRESULT DispatchRender(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        const CrmDecodedFrame& rawFrame,
        CrmProxyScale proxyScale,
        CrmOutputPixelFormat outputFormat,
        CrmGpuDemosaicQuality quality,
        uint32_t& outW,
        uint32_t& outH,
        ID3D11Texture2D** outResultTex)
    {
        *outResultTex = nullptr;
        const auto& cm = rawFrame.colorMeta;
        if (!cm.valid || cm.rawWidth == 0 || cm.rawHeight == 0 || rawFrame.rawBayer.empty())
            return E_INVALIDARG;

        outW = rawFrame.width;
        outH = rawFrame.height;
        if (outW < 2 || outH < 2)
            return E_INVALIDARG;

        HRESULT hr = CreateBaseShadersAndBuffers(dev);
        if (FAILED(hr))
            return hr;
        hr = EnsureBayerUploadTexture(dev, cm.rawWidth, cm.rawHeight);
        if (FAILED(hr))
            return hr;
        hr = EnsureRgbaWorkTexture(dev, outW, outH, outputFormat);
        if (FAILED(hr))
            return hr;
        if (outputFormat != CrmOutputPixelFormat::RGB32)
        {
            hr = EnsureYuvWorkTexture(dev, outW, outH, outputFormat);
            if (FAILED(hr))
                return hr;
        }

        const bool useCube = (cm.applyCubeLut && cm.customCubeLut && cm.customCubeLut->IsValid());
        if (useCube)
        {
            hr = EnsureCubeLutResource(dev, *cm.customCubeLut);
            if (FAILED(hr))
                return hr;
        }

        // Upload 16-bit Bayer buffer via WRITE_DISCARD DMA
        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr = ctx->Map(bayerTex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr))
            return hr;

        const uint32_t srcRowBytes = cm.rawWidth * 2u;
        const uint8_t* srcPtr = reinterpret_cast<const uint8_t*>(rawFrame.rawBayer.data());
        auto* dstPtr = static_cast<uint8_t*>(mapped.pData);
        if (mapped.RowPitch == srcRowBytes)
        {
            std::memcpy(dstPtr, srcPtr, static_cast<size_t>(srcRowBytes) * cm.rawHeight);
        }
        else
        {
            for (uint32_t row = 0; row < cm.rawHeight; ++row)
            {
                std::memcpy(
                    dstPtr + static_cast<size_t>(row) * mapped.RowPitch,
                    srcPtr + static_cast<size_t>(row) * srcRowBytes,
                    srcRowBytes);
            }
        }
        ctx->Unmap(bayerTex, 0);

        // Pass 1: Debayer + WB/Black + 3x3 Matrix + Gamma -> Work RGBA texture
        DebayerConstantData dc{};
        dc.cropLeft = cm.cropLeft;
        dc.cropTop = cm.cropTop;
        dc.rawWidth = cm.rawWidth;
        dc.rawHeight = cm.rawHeight;
        dc.outWidth = outW;
        dc.outHeight = outH;
        dc.scaleDiv = (proxyScale == CrmProxyScale::Half) ? 2u : (proxyScale == CrmProxyScale::Quarter ? 4u : 1u);
        dc.qualityMode = static_cast<uint32_t>(quality);
        for (int i = 0; i < 4; ++i)
        {
            dc.bayerQuadPhase[i] = cm.bayerQuadColor[i];
            dc.blackLevel[i] = cm.black[i];
            dc.whiteScale[i] = cm.scale[i];
        }
        for (int c = 0; c < 3; ++c)
        {
            dc.matRow0[c] = cm.matrix[0][c];
            dc.matRow1[c] = cm.matrix[1][c];
            dc.matRow2[c] = cm.matrix[2][c];
        }
        dc.exposureBoost = cm.exposureBoost;
        dc.shoulderFactor = cm.shoulderFactor;
        dc.transferCurve = cm.transferCurve;
        dc.applyCubeLut = useCube ? 1u : 0u;
        if (useCube)
        {
            const float n = static_cast<float>(cm.customCubeLut->size);
            for (int ch = 0; ch < 3; ++ch)
            {
                const float span = (std::max)(1e-6f, cm.customCubeLut->domainMax[ch] - cm.customCubeLut->domainMin[ch]);
                dc.cubeDomainMin[ch] = cm.customCubeLut->domainMin[ch];
                dc.cubeDomainScale[ch] = 1.0f / span;
            }
            dc.cubeDomainMin[3] = 0.5f / n;
            dc.cubeDomainScale[3] = (n - 1.0f) / n;
        }

        ctx->UpdateSubresource(cbDebayer, 0, nullptr, &dc, 0, 0);
        ID3D11ShaderResourceView* srvs[2]{bayerSrv, useCube ? cubeSrv : nullptr};
        ID3D11ShaderResourceView* nullSrvs[2]{};
        ID3D11UnorderedAccessView* nullUavs[2]{};
        ID3D11SamplerState* samplers[1]{useCube ? cubeSampler : nullptr};
        ID3D11SamplerState* nullSamplers[1]{};

        ctx->CSSetShader(csDebayer, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cbDebayer);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetSamplers(0, 1, samplers);
        ctx->CSSetUnorderedAccessViews(0, 1, &rgbaUav, nullptr);
        ctx->Dispatch((outW + 15u) / 16u, (outH + 15u) / 16u, 1u);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
        ctx->CSSetShaderResources(0, 2, nullSrvs);
        ctx->CSSetSamplers(0, 1, nullSamplers);

        if (outputFormat == CrmOutputPixelFormat::RGB32)
        {
            *outResultTex = rgbaTex;
            return S_OK;
        }

        // Pass 2: Pack RGBA -> NV12 / P010
        if (yuvBackend == YuvBackend::DirectUav || yuvBackend == YuvBackend::SplitComputePlanes)
        {
            PackConstantData pc{};
            pc.packWidth = outW;
            pc.packHeight = outH;
            pc.useBt2020 = cm.useBt2020Yuv ? 1u : 0u;
            ctx->UpdateSubresource(cbPack, 0, nullptr, &pc, 0, 0);

            ID3D11ComputeShader* packCs =
                (outputFormat == CrmOutputPixelFormat::P010) ? csPackP010 : csPackNv12;
            ID3D11UnorderedAccessView* uavs[2]{yuvYUav, yuvUVUav};
            ctx->CSSetShader(packCs, nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cbPack);
            ctx->CSSetShaderResources(0, 1, &rgbaSrv);
            ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
            ctx->Dispatch(((outW / 2u) + 15u) / 16u, ((outH / 2u) + 15u) / 16u, 1u);
            ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            ctx->CSSetShaderResources(0, 1, nullSrvs);
            *outResultTex = (yuvBackend == YuvBackend::DirectUav) ? yuvTex : nullptr;
            return S_OK;
        }
        else
        {
            ID3D11VideoProcessorInputView* inView = nullptr;
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
            ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            hr = videoDev->CreateVideoProcessorInputView(rgbaTex, vpEnum, &ivd, &inView);
            if (FAILED(hr))
                return hr;

            D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
            inCs.Usage = 0;
            inCs.RGB_Range = 0;
            inCs.YCbCr_Matrix = 1; // BT.709
            videoCtx->VideoProcessorSetStreamColorSpace(vp, 0, &inCs);

            D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
            outCs.Usage = 0;
            outCs.RGB_Range = 0;
            outCs.YCbCr_Matrix = 1; // BT.709
            outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
            videoCtx->VideoProcessorSetOutputColorSpace(vp, &outCs);

            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = inView;
            hr = videoCtx->VideoProcessorBlt(vp, vpOutView, 0, 1, &stream);
            inView->Release();
            if (FAILED(hr))
                return hr;
        }

        *outResultTex = yuvTex;
        return S_OK;
    }

    HRESULT ReadYuvSplitPlanesToCpu(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        uint32_t w,
        uint32_t h,
        CrmOutputPixelFormat fmt,
        uint8_t* dstBytes,
        size_t dstCapacity,
        size_t& outBytesWritten)
    {
        const uint32_t neededBytes = ComputePlaneByteSize(w, h, fmt);
        if (!dstBytes || dstCapacity < neededBytes || !splitYTex || !splitUVTex)
            return MF_E_BUFFERTOOSMALL;

        const DXGI_FORMAT yViewFmt = (fmt == CrmOutputPixelFormat::P010) ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
        const DXGI_FORMAT uvViewFmt = (fmt == CrmOutputPixelFormat::P010) ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
        if (!splitYStg)
        {
            D3D11_TEXTURE2D_DESC yd{};
            yd.Width = w;
            yd.Height = h;
            yd.MipLevels = 1;
            yd.ArraySize = 1;
            yd.Format = yViewFmt;
            yd.SampleDesc.Count = 1;
            yd.Usage = D3D11_USAGE_STAGING;
            yd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateTexture2D(&yd, nullptr, &splitYStg)))
                return E_FAIL;
        }
        if (!splitUVStg)
        {
            D3D11_TEXTURE2D_DESC uvd{};
            uvd.Width = w / 2u;
            uvd.Height = h / 2u;
            uvd.MipLevels = 1;
            uvd.ArraySize = 1;
            uvd.Format = uvViewFmt;
            uvd.SampleDesc.Count = 1;
            uvd.Usage = D3D11_USAGE_STAGING;
            uvd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateTexture2D(&uvd, nullptr, &splitUVStg)))
                return E_FAIL;
        }

        ctx->CopyResource(splitYStg, splitYTex);
        ctx->CopyResource(splitUVStg, splitUVTex);

        const uint32_t rowBytes = (fmt == CrmOutputPixelFormat::P010) ? (w * 2u) : w;
        D3D11_MAPPED_SUBRESOURCE mapY{};
        HRESULT hr = ctx->Map(splitYStg, 0, D3D11_MAP_READ, 0, &mapY);
        if (FAILED(hr))
            return hr;
        for (uint32_t y = 0; y < h; ++y)
        {
            std::memcpy(
                dstBytes + static_cast<size_t>(y) * rowBytes,
                static_cast<const uint8_t*>(mapY.pData) + static_cast<size_t>(y) * mapY.RowPitch,
                rowBytes);
        }
        ctx->Unmap(splitYStg, 0);

        D3D11_MAPPED_SUBRESOURCE mapUV{};
        hr = ctx->Map(splitUVStg, 0, D3D11_MAP_READ, 0, &mapUV);
        if (FAILED(hr))
            return hr;
        uint8_t* dstUv = dstBytes + static_cast<size_t>(rowBytes) * h;
        const uint32_t uvRows = h / 2u;
        for (uint32_t y = 0; y < uvRows; ++y)
        {
            std::memcpy(
                dstUv + static_cast<size_t>(y) * rowBytes,
                static_cast<const uint8_t*>(mapUV.pData) + static_cast<size_t>(y) * mapUV.RowPitch,
                rowBytes);
        }
        ctx->Unmap(splitUVStg, 0);
        outBytesWritten = neededBytes;
        return S_OK;
    }

    HRESULT ReadTextureToCpu(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* srcTex,
        uint32_t w,
        uint32_t h,
        CrmOutputPixelFormat fmt,
        uint8_t* dstBytes,
        size_t dstCapacity,
        size_t& outBytesWritten)
    {
        const DXGI_FORMAT dxFmt = OutputFormatToDxgi(fmt);
        const uint32_t neededBytes = ComputePlaneByteSize(w, h, fmt);
        if (!dstBytes || dstCapacity < neededBytes)
            return MF_E_BUFFERTOOSMALL;

        HRESULT hr = EnsureStagingTexture(dev, w, h, dxFmt);
        if (FAILED(hr))
            return hr;

        ctx->CopyResource(stgTex, srcTex);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr = ctx->Map(stgTex, 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr))
            return hr;

        const auto* srcBase = static_cast<const uint8_t*>(mapped.pData);
        if (fmt == CrmOutputPixelFormat::RGB32)
        {
            const uint32_t rowBytes = w * 4u;
            for (uint32_t y = 0; y < h; ++y)
            {
                std::memcpy(
                    dstBytes + static_cast<size_t>(y) * rowBytes,
                    srcBase + static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes);
            }
        }
        else
        {
            const uint32_t rowBytes = (fmt == CrmOutputPixelFormat::P010) ? (w * 2u) : w;
            const size_t yPlaneBytes = static_cast<size_t>(rowBytes) * h;
            for (uint32_t y = 0; y < h; ++y)
            {
                std::memcpy(
                    dstBytes + static_cast<size_t>(y) * rowBytes,
                    srcBase + static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes);
            }
            const uint8_t* srcUv = srcBase + static_cast<size_t>(h) * mapped.RowPitch;
            uint8_t* dstUv = dstBytes + yPlaneBytes;
            const uint32_t uvRows = h / 2u;
            for (uint32_t y = 0; y < uvRows; ++y)
            {
                std::memcpy(
                    dstUv + static_cast<size_t>(y) * rowBytes,
                    srcUv + static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes);
            }
        }

        ctx->Unmap(stgTex, 0);
        outBytesWritten = neededBytes;
        return S_OK;
    }

    HRESULT AcquireDeviceAndContext(
        DxgiDeviceLockGuard& lockGuard,
        ID3D11Device** ppDev,
        ID3D11DeviceContext** ppCtx)
    {
        *ppDev = nullptr;
        *ppCtx = nullptr;
        if (!initialized)
            return MF_E_NOT_INITIALIZED;

        ID3D11Device* dev = nullptr;
        if (standalone)
        {
            dev = standaloneDevice;
            if (dev)
                dev->AddRef();
        }
        else
        {
            if (FAILED(lockGuard.Lock(&dev)))
                return E_FAIL;
        }
        if (!dev)
            return E_UNEXPECTED;

        ID3D11DeviceContext* ctx = nullptr;
        dev->GetImmediateContext(&ctx);
        if (!ctx)
        {
            dev->Release();
            return E_FAIL;
        }
        *ppDev = dev;
        *ppCtx = ctx;
        return S_OK;
    }

    HRESULT ReadRenderedResultToCpu(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* renderedTex,
        uint32_t w,
        uint32_t h,
        CrmOutputPixelFormat fmt,
        uint8_t* dstBytes,
        size_t dstCapacity,
        size_t& outBytesWritten)
    {
        if (renderedTex)
            return ReadTextureToCpu(dev, ctx, renderedTex, w, h, fmt, dstBytes, dstCapacity, outBytesWritten);
        if (yuvBackend == YuvBackend::SplitComputePlanes)
            return ReadYuvSplitPlanesToCpu(dev, ctx, w, h, fmt, dstBytes, dstCapacity, outBytesWritten);
        return E_UNEXPECTED;
    }
};

CrmGpuDebayer::CrmGpuDebayer()
    : impl_(std::make_unique<Impl>())
{
}

CrmGpuDebayer::~CrmGpuDebayer()
{
    Shutdown();
}

HRESULT CrmGpuDebayer::InitializeStandalone()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->ShutdownAll();

    static constexpr D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0};

    ID3D11Device* dev = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        kLevels,
        _countof(kLevels),
        D3D11_SDK_VERSION,
        &dev,
        &fl,
        nullptr);
    if (FAILED(hr))
    {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            kLevels,
            _countof(kLevels),
            D3D11_SDK_VERSION,
            &dev,
            &fl,
            nullptr);
    }
    if (FAILED(hr) || !dev)
        return FAILED(hr) ? hr : E_FAIL;

    hr = impl_->CreateBaseShadersAndBuffers(dev);
    if (FAILED(hr))
    {
        dev->Release();
        return hr;
    }

    impl_->standaloneDevice = dev;
    impl_->standalone = true;
    impl_->initialized = true;
    return S_OK;
}

HRESULT CrmGpuDebayer::InitializeFromDxgiManager(IMFDXGIDeviceManager* manager)
{
    if (!manager)
        return E_INVALIDARG;

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->ShutdownAll();

    HANDLE devHandle = nullptr;
    HRESULT hr = manager->OpenDeviceHandle(&devHandle);
    if (FAILED(hr) || !devHandle)
        return FAILED(hr) ? hr : E_FAIL;

    impl_->dxgiManager = manager;
    impl_->dxgiManager->AddRef();
    impl_->devHandle = devHandle;

    DxgiDeviceLockGuard devLock(impl_->dxgiManager, impl_->devHandle);
    ID3D11Device* dev = nullptr;
    hr = devLock.Lock(&dev);
    if (SUCCEEDED(hr) && dev)
    {
        hr = impl_->CreateBaseShadersAndBuffers(dev);
        dev->Release();
    }
    devLock.Unlock();

    if (FAILED(hr))
    {
        impl_->ShutdownAll();
        return hr;
    }

    impl_->standalone = false;
    impl_->initialized = true;
    return S_OK;
}

void CrmGpuDebayer::Shutdown()
{
    if (impl_)
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->ShutdownAll();
    }
}

bool CrmGpuDebayer::IsInitialized() const
{
    return impl_ && impl_->initialized;
}

bool CrmGpuDebayer::HasDxgiManager() const
{
    return impl_ && impl_->initialized && impl_->dxgiManager != nullptr;
}

std::wstring CrmGpuDebayer::AdapterName() const
{
    if (!impl_)
        return {};
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->adapterName;
}

HRESULT CrmGpuDebayer::ProcessToDxgiSample(
    const CrmDecodedFrame& rawFrame,
    CrmProxyScale proxyScale,
    CrmOutputPixelFormat outputFormat,
    CrmGpuDemosaicQuality quality,
    IMFSample* callerSample,
    IMFSample** ppOutSample,
    double* outGpuMs)
{
    if (!ppOutSample)
        return E_POINTER;
    *ppOutSample = nullptr;

    std::lock_guard<std::mutex> lock(impl_->mutex);
    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    DxgiDeviceLockGuard devLock(impl_->dxgiManager, impl_->devHandle);
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = impl_->AcquireDeviceAndContext(devLock, &dev, &ctx);
    if (FAILED(hr))
        return hr;

    uint32_t outW = 0, outH = 0;
    ID3D11Texture2D* renderedTex = nullptr;
    hr = impl_->DispatchRender(dev, ctx, rawFrame, proxyScale, outputFormat, quality, outW, outH, &renderedTex);

    if (SUCCEEDED(hr) && callerSample)
    {
        IMFMediaBuffer* dstBuf = nullptr;
        hr = callerSample->GetBufferByIndex(0, &dstBuf);
        if (SUCCEEDED(hr) && dstBuf)
        {
            IMFDXGIBuffer* callerDxgi = nullptr;
            if (renderedTex && SUCCEEDED(dstBuf->QueryInterface(IID_PPV_ARGS(&callerDxgi))) && callerDxgi)
            {
                ID3D11Texture2D* callerTex = nullptr;
                UINT subRes = 0;
                if (SUCCEEDED(callerDxgi->GetResource(IID_PPV_ARGS(&callerTex))) && callerTex)
                {
                    callerDxgi->GetSubresourceIndex(&subRes);
                    ctx->CopySubresourceRegion(callerTex, subRes, 0, 0, 0, renderedTex, 0, nullptr);
                    callerTex->Release();
                }
                else
                {
                    hr = E_FAIL;
                }
                callerDxgi->Release();
            }
            else
            {
                BYTE* dstPtr = nullptr;
                DWORD maxLen = 0;
                hr = dstBuf->Lock(&dstPtr, &maxLen, nullptr);
                if (SUCCEEDED(hr))
                {
                    size_t written = 0;
                    hr = impl_->ReadRenderedResultToCpu(dev, ctx, renderedTex, outW, outH, outputFormat, dstPtr, maxLen, written);
                    dstBuf->Unlock();
                    if (SUCCEEDED(hr))
                        dstBuf->SetCurrentLength(static_cast<DWORD>(written));
                }
            }
            dstBuf->Release();
        }
        if (SUCCEEDED(hr))
        {
            callerSample->SetSampleTime(rawFrame.pts100ns);
            callerSample->SetSampleDuration(rawFrame.duration100ns);
            callerSample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            callerSample->AddRef();
            *ppOutSample = callerSample;
        }
        ctx->Release();
        dev->Release();
        devLock.Unlock();
        QueryPerformanceCounter(&t1);
        if (outGpuMs)
            *outGpuMs = ElapsedMs(t0, t1, freq);
        return hr;
    }

    if (SUCCEEDED(hr) && !renderedTex)
    {
        // Split-plane compute fallback (e.g. WARP without VideoProcessor): deliver packed MF memory buffer
        const uint32_t neededBytes = ComputePlaneByteSize(outW, outH, outputFormat);
        IMFMediaBuffer* memBuf = nullptr;
        hr = MFCreateMemoryBuffer(neededBytes, &memBuf);
        if (SUCCEEDED(hr) && memBuf)
        {
            BYTE* dstPtr = nullptr;
            DWORD maxLen = 0;
            hr = memBuf->Lock(&dstPtr, &maxLen, nullptr);
            if (SUCCEEDED(hr))
            {
                size_t written = 0;
                hr = impl_->ReadRenderedResultToCpu(dev, ctx, nullptr, outW, outH, outputFormat, dstPtr, maxLen, written);
                memBuf->Unlock();
                if (SUCCEEDED(hr))
                    memBuf->SetCurrentLength(static_cast<DWORD>(written));
            }
        }
        ctx->Release();
        dev->Release();
        devLock.Unlock();

        IMFSample* sample = nullptr;
        if (SUCCEEDED(hr))
            hr = MFCreateSample(&sample);
        if (SUCCEEDED(hr) && sample)
        {
            hr = sample->AddBuffer(memBuf);
            if (SUCCEEDED(hr))
            {
                sample->SetSampleTime(rawFrame.pts100ns);
                sample->SetSampleDuration(rawFrame.duration100ns);
                sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
                *ppOutSample = sample;
            }
            else
            {
                sample->Release();
            }
        }
        if (memBuf)
            memBuf->Release();

        QueryPerformanceCounter(&t1);
        if (outGpuMs)
            *outGpuMs = ElapsedMs(t0, t1, freq);
        return hr;
    }

    ID3D11Texture2D* outSampleTex = nullptr;
    if (SUCCEEDED(hr) && renderedTex)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = outW;
        td.Height = outH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = OutputFormatToDxgi(outputFormat);
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        hr = dev->CreateTexture2D(&td, nullptr, &outSampleTex);
        if (SUCCEEDED(hr) && outSampleTex)
            ctx->CopyResource(outSampleTex, renderedTex);
    }

    ctx->Release();
    dev->Release();
    devLock.Unlock();

    if (FAILED(hr) || !outSampleTex)
    {
        SafeRelease(outSampleTex);
        return FAILED(hr) ? hr : E_FAIL;
    }

    IMFMediaBuffer* dxgiBuf = nullptr;
    hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), outSampleTex, 0, FALSE, &dxgiBuf);
    outSampleTex->Release();
    if (FAILED(hr) || !dxgiBuf)
        return FAILED(hr) ? hr : E_FAIL;

    IMF2DBuffer* buf2d = nullptr;
    if (SUCCEEDED(dxgiBuf->QueryInterface(IID_PPV_ARGS(&buf2d))) && buf2d)
    {
        DWORD contLen = 0;
        if (SUCCEEDED(buf2d->GetContiguousLength(&contLen)))
            dxgiBuf->SetCurrentLength(contLen);
        buf2d->Release();
    }

    IMFSample* sample = nullptr;
    hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr) && sample)
    {
        hr = sample->AddBuffer(dxgiBuf);
        if (SUCCEEDED(hr))
        {
            sample->SetSampleTime(rawFrame.pts100ns);
            sample->SetSampleDuration(rawFrame.duration100ns);
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            *ppOutSample = sample;
        }
        else
        {
            sample->Release();
        }
    }
    dxgiBuf->Release();

    QueryPerformanceCounter(&t1);
    if (outGpuMs)
        *outGpuMs = ElapsedMs(t0, t1, freq);
    return hr;
}

HRESULT CrmGpuDebayer::ProcessToCpuBuffer(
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
    double* outGpuMs)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    DxgiDeviceLockGuard devLock(impl_->dxgiManager, impl_->devHandle);
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = impl_->AcquireDeviceAndContext(devLock, &dev, &ctx);
    if (FAILED(hr))
        return hr;

    uint32_t outW = 0, outH = 0;
    ID3D11Texture2D* renderedTex = nullptr;
    hr = impl_->DispatchRender(dev, ctx, rawFrame, proxyScale, outputFormat, quality, outW, outH, &renderedTex);
    if (SUCCEEDED(hr))
    {
        outWidth = outW;
        outHeight = outH;
        outStride = (outputFormat == CrmOutputPixelFormat::RGB32)
                        ? (outW * 4u)
                        : ((outputFormat == CrmOutputPixelFormat::P010) ? (outW * 2u) : outW);
        hr = impl_->ReadRenderedResultToCpu(dev, ctx, renderedTex, outW, outH, outputFormat, dstBytes, dstCapacity, outBytesWritten);
    }

    ctx->Release();
    dev->Release();
    devLock.Unlock();

    QueryPerformanceCounter(&t1);
    if (outGpuMs)
        *outGpuMs = ElapsedMs(t0, t1, freq);
    return hr;
}

HRESULT CrmGpuDebayer::CopyDxgiSampleToCpuBuffer(
    IMFSample* sample,
    CrmOutputPixelFormat outputFormat,
    uint8_t* dstBytes,
    size_t dstCapacity,
    size_t& outBytesWritten)
{
    if (!sample || !dstBytes)
        return E_INVALIDARG;

    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = sample->GetBufferByIndex(0, &buf);
    if (FAILED(hr) || !buf)
        return FAILED(hr) ? hr : E_FAIL;

    IMFDXGIBuffer* dxgiBuf = nullptr;
    hr = buf->QueryInterface(IID_PPV_ARGS(&dxgiBuf));
    buf->Release();
    if (FAILED(hr) || !dxgiBuf)
        return FAILED(hr) ? hr : E_NOINTERFACE;

    ID3D11Texture2D* tex = nullptr;
    hr = dxgiBuf->GetResource(IID_PPV_ARGS(&tex));
    dxgiBuf->Release();
    if (FAILED(hr) || !tex)
        return FAILED(hr) ? hr : E_FAIL;

    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);

    std::lock_guard<std::mutex> lock(impl_->mutex);
    DxgiDeviceLockGuard devLock(impl_->dxgiManager, impl_->devHandle);
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    hr = impl_->AcquireDeviceAndContext(devLock, &dev, &ctx);
    if (FAILED(hr))
    {
        tex->Release();
        return hr;
    }

    hr = impl_->ReadTextureToCpu(dev, ctx, tex, td.Width, td.Height, outputFormat, dstBytes, dstCapacity, outBytesWritten);
    ctx->Release();
    dev->Release();
    devLock.Unlock();
    tex->Release();
    return hr;
}
