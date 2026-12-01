#include "CrmThumbnailProvider.h"
#include "ComUtil.h"
#include "CrmProbe.h"
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace
{
struct ThumbnailTuning
{
    DWORD thumbnailMode = 2;   // 2 = unmodified embedded PRVW/THMB JPEG (default), 0 = PRVW + Log/HDR LUT, 1 = force LibRaw RAW
    int demosaicQuality = 2;
    int highlightMode = 2;
    int noAutoBright = 0;
};

DWORD ReadRegistryDwordPreferHkcu(const wchar_t* valueName, DWORD defaultValue)
{
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
    {
        DWORD value = defaultValue;
        DWORD size = sizeof(value);
        const LSTATUS st = RegGetValueW(
            root, L"SOFTWARE\\CRMCodec", valueName, RRF_RT_REG_DWORD, nullptr, &value, &size);
        if (st == ERROR_SUCCESS)
            return value;
    }
    return defaultValue;
}

ThumbnailTuning LoadThumbnailTuning()
{
    ThumbnailTuning cfg;
    cfg.thumbnailMode = ReadRegistryDwordPreferHkcu(L"ThumbnailMode", 2);
    cfg.demosaicQuality = static_cast<int>(ReadRegistryDwordPreferHkcu(L"DemosaicQuality", 2));
    cfg.highlightMode = static_cast<int>(ReadRegistryDwordPreferHkcu(L"HighlightMode", 2));
    cfg.noAutoBright = ReadRegistryDwordPreferHkcu(L"NoAutoBright", 0) ? 1 : 0;
    return cfg;
}

HRESULT CreateThumbnailBitmapFromBGR24(const CrmImageBGR24& img, UINT maxDim, HBITMAP* phbmp)
{
    if (!phbmp || img.width == 0 || img.height == 0 || img.pixels.empty())
        return E_INVALIDARG;

    *phbmp = nullptr;

    UINT targetW = 0;
    UINT targetH = 0;
    ComputeScaledSizeForMaxDim(img.width, img.height, maxDim, targetW, targetH);
    if (targetW == 0 || targetH == 0)
        return E_FAIL;

    ComInitGuard comGuard;
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
        return FAILED(hr) ? hr : E_FAIL;

    IWICBitmap* wicBmp = nullptr;
    hr = factory->CreateBitmapFromMemory(
        img.width,
        img.height,
        GUID_WICPixelFormat24bppBGR,
        img.stride,
        static_cast<UINT>(img.pixels.size()),
        const_cast<BYTE*>(img.pixels.data()),
        &wicBmp);

    IWICBitmapSource* source = wicBmp;
    IWICBitmapScaler* scaler = nullptr;
    if (SUCCEEDED(hr) && wicBmp && (targetW != img.width || targetH != img.height))
    {
        hr = factory->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr) && scaler)
            hr = scaler->Initialize(source, targetW, targetH, WICBitmapInterpolationModeFant);
        if (SUCCEEDED(hr) && scaler)
            source = scaler;
    }

    IWICFormatConverter* conv = nullptr;
    if (SUCCEEDED(hr) && source)
    {
        hr = factory->CreateFormatConverter(&conv);
        if (SUCCEEDED(hr) && conv)
        {
            hr = conv->Initialize(
                source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
        if (SUCCEEDED(hr) && conv)
            source = conv;
    }

    HBITMAP hbmp = nullptr;
    if (SUCCEEDED(hr) && source)
    {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(targetW);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(targetH); // top-down DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* dibBits = nullptr;
        hbmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
        if (!hbmp || !dibBits)
        {
            hr = E_OUTOFMEMORY;
        }
        else
        {
            const UINT dstStride = targetW * 4u;
            const UINT dstSize = dstStride * targetH;
            hr = source->CopyPixels(nullptr, dstStride, dstSize, static_cast<BYTE*>(dibBits));
            if (FAILED(hr))
            {
                DeleteObject(hbmp);
                hbmp = nullptr;
            }
        }
    }

    if (conv)
        conv->Release();
    if (scaler)
        scaler->Release();
    if (wicBmp)
        wicBmp->Release();
    factory->Release();

    if (SUCCEEDED(hr) && hbmp)
    {
        *phbmp = hbmp;
        return S_OK;
    }
    return FAILED(hr) ? hr : E_FAIL;
}
} // namespace

CrmThumbnailProvider::CrmThumbnailProvider()
{
    ModuleAddRef();
}

CrmThumbnailProvider::~CrmThumbnailProvider()
{
    if (stream_)
    {
        stream_->Release();
        stream_ = nullptr;
    }
    ModuleRelease();
}

HRESULT STDMETHODCALLTYPE CrmThumbnailProvider::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;

    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IThumbnailProvider)
    {
        *ppvObject = static_cast<IThumbnailProvider*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IInitializeWithStream)
    {
        *ppvObject = static_cast<IInitializeWithStream*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmThumbnailProvider::AddRef()
{
    return ++refCount_;
}

ULONG STDMETHODCALLTYPE CrmThumbnailProvider::Release()
{
    const ULONG remaining = --refCount_;
    if (remaining == 0)
        delete this;
    return remaining;
}

HRESULT STDMETHODCALLTYPE CrmThumbnailProvider::Initialize(IStream* pstream, DWORD /*grfMode*/)
{
    if (!pstream)
        return E_INVALIDARG;

    std::lock_guard<std::mutex> lock(mutex_);
    if (stream_)
    {
        stream_->Release();
        stream_ = nullptr;
    }

    if (!QuickProbeFtypCrx(pstream))
        return HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);

    pstream->AddRef();
    stream_ = pstream;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmThumbnailProvider::GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha)
{
    if (!phbmp || cx == 0)
        return E_INVALIDARG;

    *phbmp = nullptr;
    if (pdwAlpha)
        *pdwAlpha = WTSAT_RGB;

    IStream* localStream = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stream_)
            return E_UNEXPECTED;
        localStream = stream_;
        localStream->AddRef();
    }

    HRESULT hr = E_FAIL;
    try
    {
        const ThumbnailTuning tuning = LoadThumbnailTuning();
        const UINT boundedCx = (std::min)(cx, 4096u);

        // Zero-LibRaw fast path: ThumbnailMode 0 (PRVW JPEG + Log/HDR LUT) or 2 (unmodified PRVW JPEG).
        // Avoids loading libraw.dll / vcomp140.dll unless forced (ThumbnailMode=1) or no preview is found.
        if (tuning.thumbnailMode == 0 || tuning.thumbnailMode == 2)
        {
            CrmFastPreviewInfo fastInfo{};
            if (ScanCrmFastPreview(localStream, fastInfo) && fastInfo.thumbLength > 0)
            {
                hr = DecodeEmbeddedPreviewToHBitmap(
                    localStream,
                    fastInfo,
                    boundedCx,
                    tuning.thumbnailMode == 0 /* applyFlatViewingLut */,
                    phbmp);
                if (SUCCEEDED(hr) && *phbmp)
                {
                    localStream->Release();
                    return S_OK;
                }
            }
        }

        if (!EnsureLibRawLoaded())
        {
            localStream->Release();
            return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
        }

        CrmDecodeOptions opts{};
        opts.frameIndex = 0;
        opts.maxFrames = 1;
        opts.halfSize = true;
        opts.decodeImage = true;
        opts.tryEmbeddedThumb = (tuning.thumbnailMode == 0 || tuning.thumbnailMode == 2);
        opts.skipFlatEmbeddedThumb = (tuning.thumbnailMode == 0);
        opts.demosaicQuality = tuning.demosaicQuality;
        opts.highlightMode = tuning.highlightMode;
        opts.noAutoBright = tuning.noAutoBright;
        opts.scanTopBoxes = false;

        CrmProbeReport report{};
        CrmImageBGR24 image{};
        hr = ProbeAndDecodeCrmStream(localStream, opts, report, &image);
        if (SUCCEEDED(hr))
            hr = CreateThumbnailBitmapFromBGR24(image, boundedCx, phbmp);
    }
    catch (...)
    {
        hr = E_FAIL;
    }

    localStream->Release();
    return hr;
}
