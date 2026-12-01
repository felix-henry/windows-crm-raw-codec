#include "CrmVideoDecoderMft.h"
#include "Guid.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>

namespace
{
CrmProxyScale MapDwordToProxyScale(DWORD val)
{
    if (val == 0)
        return CrmProxyScale::Full;
    if (val == 2)
        return CrmProxyScale::Quarter;
    return CrmProxyScale::Half;
}

bool TrySubtypeToOutputFormat(const GUID& subType, CrmOutputPixelFormat& outFmt)
{
    if (subType == MFVideoFormat_NV12)
    {
        outFmt = CrmOutputPixelFormat::NV12;
        return true;
    }
    if (subType == MFVideoFormat_P010)
    {
        outFmt = CrmOutputPixelFormat::P010;
        return true;
    }
    if (subType == MFVideoFormat_RGB32)
    {
        outFmt = CrmOutputPixelFormat::RGB32;
        return true;
    }
    return false;
}

GUID OutputFormatToSubtype(CrmOutputPixelFormat fmt)
{
    switch (fmt)
    {
    case CrmOutputPixelFormat::NV12: return MFVideoFormat_NV12;
    case CrmOutputPixelFormat::P010: return MFVideoFormat_P010;
    case CrmOutputPixelFormat::RGB32: return MFVideoFormat_RGB32;
    }
    return MFVideoFormat_NV12;
}

uint32_t ComputeStride(uint32_t width, CrmOutputPixelFormat fmt)
{
    if (fmt == CrmOutputPixelFormat::RGB32)
        return width * 4u;
    if (fmt == CrmOutputPixelFormat::P010)
        return width * 2u;
    return width; // NV12
}

uint32_t ComputeSampleSize(uint32_t width, uint32_t height, CrmOutputPixelFormat fmt)
{
    if (fmt == CrmOutputPixelFormat::RGB32)
        return width * height * 4u;
    if (fmt == CrmOutputPixelFormat::P010)
        return width * height * 3u; // Y(2*W*H) + UV(2*W*(H/2))
    return (width * height * 3u) / 2u; // NV12
}
} // namespace

CrmVideoDecoderMft::CrmVideoDecoderMft()
{
    VideoDecoderModuleAddRef();
    if (SUCCEEDED(MFCreateAttributes(&attrs_, 2)) && attrs_)
    {
        attrs_->SetUINT32(MF_SA_D3D11_AWARE, TRUE);
        attrs_->SetUINT32(MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, TRUE);
    }
    if (SUCCEEDED(MFCreateAttributes(&outStreamAttrs_, 1)) && outStreamAttrs_)
    {
        outStreamAttrs_->SetUINT32(MF_SA_D3D11_AWARE, TRUE);
    }
}

CrmVideoDecoderMft::~CrmVideoDecoderMft()
{
    pool_.Stop();
    gpuDebayer_.Shutdown();
    isDraining_ = false;
    if (outputType_)
        outputType_->Release();
    if (inputType_)
        inputType_->Release();
    if (outStreamAttrs_)
        outStreamAttrs_->Release();
    if (attrs_)
        attrs_->Release();
    VideoDecoderModuleRelease();
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;
    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IMFTransform)
    {
        *ppvObject = static_cast<IMFTransform*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmVideoDecoderMft::AddRef() { return ++refCount_; }

ULONG STDMETHODCALLTYPE CrmVideoDecoderMft::Release()
{
    const ULONG rem = --refCount_;
    if (rem == 0)
        delete this;
    return rem;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetStreamLimits(
    DWORD* pdwInputMinimum,
    DWORD* pdwInputMaximum,
    DWORD* pdwOutputMinimum,
    DWORD* pdwOutputMaximum)
{
    if (!pdwInputMinimum || !pdwInputMaximum || !pdwOutputMinimum || !pdwOutputMaximum)
        return E_POINTER;
    *pdwInputMinimum = 1;
    *pdwInputMaximum = 1;
    *pdwOutputMinimum = 1;
    *pdwOutputMaximum = 1;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetStreamCount(DWORD* pcInputStreams, DWORD* pcOutputStreams)
{
    if (!pcInputStreams || !pcOutputStreams)
        return E_POINTER;
    *pcInputStreams = 1;
    *pcOutputStreams = 1;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetStreamIDs(DWORD, DWORD*, DWORD, DWORD*)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetInputStreamInfo(DWORD dwInputStreamID, MFT_INPUT_STREAM_INFO* pStreamInfo)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!pStreamInfo)
        return E_POINTER;
    *pStreamInfo = {};
    pStreamInfo->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES | MFT_INPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetOutputStreamInfo(DWORD dwOutputStreamID, MFT_OUTPUT_STREAM_INFO* pStreamInfo)
{
    if (dwOutputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!pStreamInfo)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(mutex_);
    *pStreamInfo = {};
    pStreamInfo->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES |
                           MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                           MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE;
    if (IsGpuPathActiveLocked())
        pStreamInfo->dwFlags |= MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
    pStreamInfo->cbSize = ComputeOutputBufferSizeLocked();
    pStreamInfo->cbAlignment = 16;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetAttributes(IMFAttributes** ppAttributes)
{
    if (!ppAttributes)
        return E_POINTER;
    *ppAttributes = nullptr;
    if (!attrs_)
        return E_UNEXPECTED;
    *ppAttributes = attrs_;
    attrs_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetInputStreamAttributes(DWORD dwInputStreamID, IMFAttributes** ppAttributes)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (ppAttributes)
        *ppAttributes = nullptr;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetOutputStreamAttributes(DWORD dwOutputStreamID, IMFAttributes** ppAttributes)
{
    if (dwOutputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!ppAttributes)
        return E_POINTER;
    *ppAttributes = nullptr;
    if (!outStreamAttrs_)
        return E_UNEXPECTED;
    *ppAttributes = outStreamAttrs_;
    outStreamAttrs_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::DeleteInputStream(DWORD) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::AddInputStreams(DWORD, DWORD*) { return E_NOTIMPL; }

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetInputAvailableType(
    DWORD dwInputStreamID,
    DWORD dwTypeIndex,
    IMFMediaType** ppType)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!ppType)
        return E_POINTER;
    *ppType = nullptr;
    if (dwTypeIndex > 0)
        return MF_E_NO_MORE_TYPES;

    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;
    hr = mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr))
        hr = mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_CCRX);
    if (SUCCEEDED(hr))
        *ppType = mt;
    else
        mt->Release();
    return hr;
}

HRESULT CrmVideoDecoderMft::BuildOutputMediaType(UINT32 index, IMFMediaType** ppType) const
{
    static constexpr CrmOutputPixelFormat kFormats[3]{
        CrmOutputPixelFormat::NV12,
        CrmOutputPixelFormat::P010,
        CrmOutputPixelFormat::RGB32};
    if (index >= 3)
        return MF_E_NO_MORE_TYPES;

    const CrmOutputPixelFormat fmt = kFormats[index];
    uint32_t outW = 0, outH = 0;
    ComputeProxyOutputDimensions(poolCfg_.srcWidth, poolCfg_.srcHeight, poolCfg_.proxyScale, outW, outH);

    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;

    hr = mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr))
        hr = mt->SetGUID(MF_MT_SUBTYPE, OutputFormatToSubtype(fmt));
    if (SUCCEEDED(hr))
        hr = MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, outW, outH);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_DEFAULT_STRIDE, ComputeStride(outW, fmt));
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_SAMPLE_SIZE, ComputeSampleSize(outW, outH, fmt));
    if (SUCCEEDED(hr))
        hr = MFSetAttributeRatio(mt, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    UINT32 fpsNum = 0, fpsDen = 0;
    if (SUCCEEDED(hr) && inputType_ && SUCCEEDED(MFGetAttributeRatio(inputType_, MF_MT_FRAME_RATE, &fpsNum, &fpsDen)) &&
        fpsNum > 0 && fpsDen > 0)
    {
        hr = MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, fpsNum, fpsDen);
    }

    if (SUCCEEDED(hr))
    {
        const bool hasValidCube = (poolCfg_.customCubeLut && poolCfg_.customCubeLut->IsValid());
        const CrmResolvedColorPolicy pol = ResolveColorPolicy(
            poolCfg_.gammaId,
            poolCfg_.gammaFlags,
            poolCfg_.logLutMode,
            hasValidCube,
            fmt == CrmOutputPixelFormat::RGB32);
        ApplyColorSignalingToMediaType(mt, pol.signaling, fmt != CrmOutputPixelFormat::RGB32);
    }

    if (SUCCEEDED(hr))
        *ppType = mt;
    else
        mt->Release();
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetOutputAvailableType(
    DWORD dwOutputStreamID,
    DWORD dwTypeIndex,
    IMFMediaType** ppType)
{
    if (dwOutputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!ppType)
        return E_POINTER;
    *ppType = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!inputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    return BuildOutputMediaType(dwTypeIndex, ppType);
}

bool CrmVideoDecoderMft::IsGpuPathActiveLocked() const
{
    return enableGpuDebayer_ && gpuDebayer_.IsInitialized() && gpuDebayer_.HasDxgiManager();
}

void CrmVideoDecoderMft::LoadTuningLocked()
{
    // PlaybackQuality: 0=Full, 1=Half (default real-time CPU proxy), 2=Quarter
    const DWORD q = ReadCrmCodecTuningDword(L"PlaybackQuality", 1u);
    poolCfg_.proxyScale = MapDwordToProxyScale(q);
    workerThreads_ = ReadCrmCodecTuningDword(L"DecoderThreads", 0u);
    enableGpuDebayer_ = (ReadCrmCodecTuningDword(L"EnableGpuDebayer", 1u) != 0);
    gpuQuality_ = (ReadCrmCodecTuningDword(L"GpuDemosaicQuality", 1u) != 0)
                      ? CrmGpuDemosaicQuality::MalvarHQ
                      : CrmGpuDemosaicQuality::Bilinear;

    const DWORD rawLutMode = ReadCrmCodecTuningDword(L"LogLutMode", 0u);
    poolCfg_.logLutMode = (rawLutMode <= 2u)
                              ? static_cast<CrmLogLutMode>(rawLutMode)
                              : CrmLogLutMode::Authentic;
    poolCfg_.customCubeLut.reset();
    if (poolCfg_.logLutMode == CrmLogLutMode::CustomCube)
    {
        const std::wstring cubePath = ReadCrmCodecTuningString(L"CustomCubeLutPath");
        if (!cubePath.empty())
        {
            auto cube = std::make_shared<CrmCubeLut>();
            std::wstring cubeErr;
            if (LoadCubeLutFromFile(cubePath, *cube, cubeErr))
                poolCfg_.customCubeLut = std::move(cube);
        }
    }

    poolCfg_.rawOnly = IsGpuPathActiveLocked();
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::SetInputType(
    DWORD dwInputStreamID,
    IMFMediaType* pType,
    DWORD dwFlags)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (dwFlags & ~MFT_SET_TYPE_TEST_ONLY)
        return E_INVALIDARG;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!pType)
    {
        if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
            return S_OK;
        pool_.Stop();
        isDraining_ = false;
        if (inputType_)
        {
            inputType_->Release();
            inputType_ = nullptr;
        }
        if (outputType_)
        {
            outputType_->Release();
            outputType_ = nullptr;
        }
        poolCfg_ = {};
        return S_OK;
    }

    GUID major = GUID_NULL, sub = GUID_NULL;
    UINT32 w = 0, h = 0;
    UINT32 tplLen = 0;
    UINT64 packedPatch = 0;
    if (FAILED(pType->GetGUID(MF_MT_MAJOR_TYPE, &major)) || major != MFMediaType_Video ||
        FAILED(pType->GetGUID(MF_MT_SUBTYPE, &sub)) || sub != MFVideoFormat_CCRX ||
        FAILED(MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0 ||
        FAILED(pType->GetBlobSize(CRM_MT_CRX_TEMPLATE, &tplLen)) || tplLen < 48 ||
        FAILED(pType->GetUINT64(CRM_MT_CRX_PATCH_OFFSETS, &packedPatch)))
    {
        return MF_E_INVALIDMEDIATYPE;
    }

    const uint32_t stszOff = static_cast<uint32_t>(packedPatch >> 32);
    const uint32_t mdatOff = static_cast<uint32_t>(packedPatch & 0xFFFFFFFFULL);
    if (stszOff + 4 > tplLen || mdatOff + 8 > tplLen)
        return MF_E_INVALIDMEDIATYPE;

    if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
        return S_OK;

    IMFMediaType* cloned = nullptr;
    HRESULT hr = MFCreateMediaType(&cloned);
    if (FAILED(hr))
        return hr;
    hr = pType->CopyAllItems(cloned);
    if (FAILED(hr))
    {
        cloned->Release();
        return hr;
    }

    pool_.Stop();
    isDraining_ = false;
    if (inputType_)
        inputType_->Release();
    inputType_ = cloned;

    if (outputType_)
    {
        outputType_->Release();
        outputType_ = nullptr;
    }

    poolCfg_ = {};
    poolCfg_.singleFrameTemplate.resize(tplLen);
    UINT32 readBytes = 0;
    pType->GetBlob(CRM_MT_CRX_TEMPLATE, poolCfg_.singleFrameTemplate.data(), tplLen, &readBytes);
    poolCfg_.stszSizeOffset = stszOff;
    poolCfg_.mdatSizeOffset = mdatOff;
    poolCfg_.srcWidth = w;
    poolCfg_.srcHeight = h;
    pType->GetUINT32(CRM_MT_GAMMA_ID, &poolCfg_.gammaId);
    pType->GetUINT32(CRM_MT_GAMMA_FLAGS, &poolCfg_.gammaFlags);
    LoadTuningLocked();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::SetOutputType(
    DWORD dwOutputStreamID,
    IMFMediaType* pType,
    DWORD dwFlags)
{
    if (dwOutputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (dwFlags & ~MFT_SET_TYPE_TEST_ONLY)
        return E_INVALIDARG;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!inputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;

    if (!pType)
    {
        if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
            return S_OK;
        pool_.Stop();
        isDraining_ = false;
        if (outputType_)
        {
            outputType_->Release();
            outputType_ = nullptr;
        }
        return S_OK;
    }

    GUID major = GUID_NULL, sub = GUID_NULL;
    CrmOutputPixelFormat fmt = CrmOutputPixelFormat::NV12;
    UINT32 w = 0, h = 0;
    if (FAILED(pType->GetGUID(MF_MT_MAJOR_TYPE, &major)) || major != MFMediaType_Video ||
        FAILED(pType->GetGUID(MF_MT_SUBTYPE, &sub)) || !TrySubtypeToOutputFormat(sub, fmt) ||
        FAILED(MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h)))
    {
        return MF_E_INVALIDMEDIATYPE;
    }

    uint32_t expW = 0, expH = 0;
    ComputeProxyOutputDimensions(poolCfg_.srcWidth, poolCfg_.srcHeight, poolCfg_.proxyScale, expW, expH);
    if (w != expW || h != expH)
        return MF_E_INVALIDMEDIATYPE;

    if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
        return S_OK;

    IMFMediaType* cloned = nullptr;
    HRESULT hr = MFCreateMediaType(&cloned);
    if (FAILED(hr))
        return hr;
    hr = pType->CopyAllItems(cloned);
    if (FAILED(hr))
    {
        cloned->Release();
        return hr;
    }

    pool_.Stop();
    isDraining_ = false;
    if (outputType_)
        outputType_->Release();
    outputType_ = cloned;
    poolCfg_.outputFormat = fmt;
    return EnsurePoolStartedLocked();
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetInputCurrentType(DWORD dwInputStreamID, IMFMediaType** ppType)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!ppType)
        return E_POINTER;
    *ppType = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!inputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    HRESULT hr = MFCreateMediaType(ppType);
    if (SUCCEEDED(hr))
        hr = inputType_->CopyAllItems(*ppType);
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetOutputCurrentType(DWORD dwOutputStreamID, IMFMediaType** ppType)
{
    if (dwOutputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!ppType)
        return E_POINTER;
    *ppType = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!outputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    HRESULT hr = MFCreateMediaType(ppType);
    if (SUCCEEDED(hr))
        hr = outputType_->CopyAllItems(*ppType);
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetInputStatus(DWORD dwInputStreamID, DWORD* pdwFlags)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!pdwFlags)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!inputType_ || !outputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    *pdwFlags = pool_.CanAcceptInput() ? MFT_INPUT_STATUS_ACCEPT_DATA : 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::GetOutputStatus(DWORD* pdwFlags)
{
    if (!pdwFlags)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!inputType_ || !outputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    *pdwFlags = pool_.HasReadyOutput() ? MFT_OUTPUT_STATUS_SAMPLE_READY : 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::SetOutputBounds(LONGLONG, LONGLONG) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::ProcessEvent(DWORD, IMFMediaEvent*) { return E_NOTIMPL; }

HRESULT CrmVideoDecoderMft::EnsurePoolStartedLocked()
{
    if (!inputType_ || !outputType_)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (!EnsureVideoDecoderLibRawLoaded())
        return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    if (!pool_.IsRunning())
        return pool_.Start(poolCfg_, workerThreads_);
    return S_OK;
}

DWORD CrmVideoDecoderMft::ComputeOutputBufferSizeLocked() const
{
    if (!inputType_ || !outputType_)
        return 0;
    uint32_t outW = 0, outH = 0;
    ComputeProxyOutputDimensions(poolCfg_.srcWidth, poolCfg_.srcHeight, poolCfg_.proxyScale, outW, outH);
    return ComputeSampleSize(outW, outH, poolCfg_.outputFormat);
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::ProcessMessage(MFT_MESSAGE_TYPE eMessage, ULONG_PTR ulParam)
{
    std::lock_guard<std::mutex> lock(mutex_);
    switch (eMessage)
    {
    case MFT_MESSAGE_COMMAND_FLUSH:
        isDraining_ = false;
        pool_.Flush();
        return S_OK;
    case MFT_MESSAGE_COMMAND_DRAIN:
    case MFT_MESSAGE_NOTIFY_END_OF_STREAM:
        isDraining_ = true;
        pool_.Drain();
        return S_OK;
    case MFT_MESSAGE_NOTIFY_BEGIN_STREAMING:
    case MFT_MESSAGE_NOTIFY_START_OF_STREAM:
        isDraining_ = false;
        return (inputType_ && outputType_) ? EnsurePoolStartedLocked() : S_OK;
    case MFT_MESSAGE_NOTIFY_END_STREAMING:
        pool_.Stop();
        isDraining_ = false;
        return S_OK;
    case MFT_MESSAGE_SET_D3D_MANAGER:
    {
        const bool wasRunning = pool_.IsRunning();
        pool_.Stop();
        isDraining_ = false;
        gpuDebayer_.Shutdown();

        HRESULT hr = S_OK;
        if (ulParam != 0)
        {
            LoadTuningLocked();
            if (enableGpuDebayer_)
            {
                auto* unk = reinterpret_cast<IUnknown*>(ulParam);
                IMFDXGIDeviceManager* mgr = nullptr;
                if (SUCCEEDED(unk->QueryInterface(IID_PPV_ARGS(&mgr))) && mgr)
                {
                    hr = gpuDebayer_.InitializeFromDxgiManager(mgr);
                    mgr->Release();
                    if (FAILED(hr))
                    {
                        // Non-fatal: fall back cleanly to CPU debayer path if D3D11 init fails
                        gpuDebayer_.Shutdown();
                        hr = S_OK;
                    }
                }
                else
                {
                    hr = E_NOINTERFACE;
                }
            }
        }
        poolCfg_.rawOnly = IsGpuPathActiveLocked();
        if (SUCCEEDED(hr) && wasRunning && inputType_ && outputType_)
            hr = EnsurePoolStartedLocked();
        return hr;
    }
    default:
        return S_OK;
    }
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::ProcessInput(
    DWORD dwInputStreamID,
    IMFSample* pSample,
    DWORD dwFlags)
{
    if (dwInputStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!pSample || dwFlags != 0)
        return E_INVALIDARG;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!inputType_ || !outputType_)
            return MF_E_TRANSFORM_TYPE_NOT_SET;
        HRESULT hr = EnsurePoolStartedLocked();
        if (FAILED(hr))
            return hr;
        if (!pool_.CanAcceptInput())
            return MF_E_NOTACCEPTING;
        isDraining_ = false;
    }

    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = pSample->ConvertToContiguousBuffer(&buf);
    if (FAILED(hr) || !buf)
        return FAILED(hr) ? hr : E_FAIL;

    BYTE* srcPtr = nullptr;
    DWORD srcLen = 0;
    hr = buf->Lock(&srcPtr, nullptr, &srcLen);
    std::vector<uint8_t> payload;
    if (SUCCEEDED(hr) && srcPtr && srcLen > 0)
    {
        payload.assign(srcPtr, srcPtr + srcLen);
        buf->Unlock();
    }
    else
    {
        if (SUCCEEDED(hr))
            buf->Unlock();
        buf->Release();
        return E_FAIL;
    }
    buf->Release();

    LONGLONG pts = 0, dur = 0;
    pSample->GetSampleTime(&pts);
    pSample->GetSampleDuration(&dur);

    return pool_.EnqueueFrame(std::move(payload), pts, dur);
}

HRESULT STDMETHODCALLTYPE CrmVideoDecoderMft::ProcessOutput(
    DWORD dwFlags,
    DWORD cOutputBufferCount,
    MFT_OUTPUT_DATA_BUFFER* pOutputSamples,
    DWORD* pdwStatus)
{
    if (pdwStatus)
        *pdwStatus = 0;
    if (dwFlags != 0 || cOutputBufferCount != 1 || !pOutputSamples)
        return E_INVALIDARG;
    if (pOutputSamples[0].dwStreamID != 0)
        return E_INVALIDARG;

    bool shouldWaitForFrame = false;
    bool useGpu = false;
    CrmProxyScale proxyScale = CrmProxyScale::Half;
    CrmOutputPixelFormat outFmt = CrmOutputPixelFormat::NV12;
    CrmGpuDemosaicQuality gpuQual = CrmGpuDemosaicQuality::MalvarHQ;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!inputType_ || !outputType_)
            return MF_E_TRANSFORM_TYPE_NOT_SET;
        useGpu = IsGpuPathActiveLocked();
        if (!useGpu && !pOutputSamples[0].pSample)
            return E_INVALIDARG;
        if (!pool_.IsRunning())
            return MF_E_TRANSFORM_NEED_MORE_INPUT;

        // If ring buffer still has space and no frame is ready yet (not draining), ask MF for more input
        // so multiple CPU workers run ahead concurrently.
        shouldWaitForFrame = pool_.HasReadyOutput() || !pool_.CanAcceptInput() || isDraining_;
        if (!shouldWaitForFrame)
            return MF_E_TRANSFORM_NEED_MORE_INPUT;
        proxyScale = poolCfg_.proxyScale;
        outFmt = poolCfg_.outputFormat;
        gpuQual = gpuQuality_;
    }

    CrmDecodedFrame decoded{};
    const HRESULT popHr = pool_.PopCompletedFrame(decoded, INFINITE);
    if (popHr == S_FALSE)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        isDraining_ = false;
        return MF_E_TRANSFORM_NEED_MORE_INPUT;
    }
    if (FAILED(popHr))
        return popHr;

    if (useGpu && !decoded.rawBayer.empty())
    {
        IMFSample* callerSample = pOutputSamples[0].pSample;
        IMFSample* gpuOutSample = nullptr;
        const HRESULT gpuHr = gpuDebayer_.ProcessToDxgiSample(
            decoded, proxyScale, outFmt, gpuQual, callerSample, &gpuOutSample);
        if (FAILED(gpuHr))
        {
            if (gpuOutSample)
                gpuOutSample->Release();
            return gpuHr;
        }
        if (callerSample)
        {
            if (gpuOutSample)
                gpuOutSample->Release();
        }
        else
        {
            pOutputSamples[0].pSample = gpuOutSample;
        }
        pOutputSamples[0].dwStatus = 0;
        return S_OK;
    }

    IMFSample* outSample = pOutputSamples[0].pSample;
    if (!outSample)
        return E_INVALIDARG;

    IMFMediaBuffer* outBuf = nullptr;
    HRESULT hr = outSample->GetBufferByIndex(0, &outBuf);
    if (FAILED(hr) || !outBuf)
        return FAILED(hr) ? hr : E_FAIL;

    BYTE* dst = nullptr;
    DWORD maxLen = 0;
    hr = outBuf->Lock(&dst, &maxLen, nullptr);
    if (SUCCEEDED(hr))
    {
        if (maxLen < decoded.data.size())
        {
            outBuf->Unlock();
            outBuf->Release();
            return MF_E_BUFFERTOOSMALL;
        }
        std::memcpy(dst, decoded.data.data(), decoded.data.size());
        outBuf->Unlock();
        outBuf->SetCurrentLength(static_cast<DWORD>(decoded.data.size()));
    }
    outBuf->Release();

    if (SUCCEEDED(hr))
    {
        outSample->SetSampleTime(decoded.pts100ns);
        outSample->SetSampleDuration(decoded.duration100ns);
        outSample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
        pOutputSamples[0].dwStatus = 0;
    }
    return hr;
}
