#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CrmFrameDecoder.h"
#include "CrmGpuDebayer.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <windows.h>

#include <atomic>
#include <mutex>

void VideoDecoderModuleAddRef();
void VideoDecoderModuleRelease();
bool EnsureVideoDecoderLibRawLoaded();

class CrmVideoDecoderMft final : public IMFTransform
{
public:
    CrmVideoDecoderMft();
    ~CrmVideoDecoderMft();

    CrmVideoDecoderMft(const CrmVideoDecoderMft&) = delete;
    CrmVideoDecoderMft& operator=(const CrmVideoDecoderMft&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMFTransform
    HRESULT STDMETHODCALLTYPE GetStreamLimits(
        DWORD* pdwInputMinimum,
        DWORD* pdwInputMaximum,
        DWORD* pdwOutputMinimum,
        DWORD* pdwOutputMaximum) override;
    HRESULT STDMETHODCALLTYPE GetStreamCount(DWORD* pcInputStreams, DWORD* pcOutputStreams) override;
    HRESULT STDMETHODCALLTYPE GetStreamIDs(
        DWORD dwInputIDArraySize,
        DWORD* pdwInputIDs,
        DWORD dwOutputIDArraySize,
        DWORD* pdwOutputIDs) override;
    HRESULT STDMETHODCALLTYPE GetInputStreamInfo(DWORD dwInputStreamID, MFT_INPUT_STREAM_INFO* pStreamInfo) override;
    HRESULT STDMETHODCALLTYPE GetOutputStreamInfo(DWORD dwOutputStreamID, MFT_OUTPUT_STREAM_INFO* pStreamInfo) override;
    HRESULT STDMETHODCALLTYPE GetAttributes(IMFAttributes** ppAttributes) override;
    HRESULT STDMETHODCALLTYPE GetInputStreamAttributes(DWORD dwInputStreamID, IMFAttributes** ppAttributes) override;
    HRESULT STDMETHODCALLTYPE GetOutputStreamAttributes(DWORD dwOutputStreamID, IMFAttributes** ppAttributes) override;
    HRESULT STDMETHODCALLTYPE DeleteInputStream(DWORD dwStreamID) override;
    HRESULT STDMETHODCALLTYPE AddInputStreams(DWORD cStreams, DWORD* adwStreamIDs) override;
    HRESULT STDMETHODCALLTYPE GetInputAvailableType(
        DWORD dwInputStreamID,
        DWORD dwTypeIndex,
        IMFMediaType** ppType) override;
    HRESULT STDMETHODCALLTYPE GetOutputAvailableType(
        DWORD dwOutputStreamID,
        DWORD dwTypeIndex,
        IMFMediaType** ppType) override;
    HRESULT STDMETHODCALLTYPE SetInputType(
        DWORD dwInputStreamID,
        IMFMediaType* pType,
        DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE SetOutputType(
        DWORD dwOutputStreamID,
        IMFMediaType* pType,
        DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetInputCurrentType(DWORD dwInputStreamID, IMFMediaType** ppType) override;
    HRESULT STDMETHODCALLTYPE GetOutputCurrentType(DWORD dwOutputStreamID, IMFMediaType** ppType) override;
    HRESULT STDMETHODCALLTYPE GetInputStatus(DWORD dwInputStreamID, DWORD* pdwFlags) override;
    HRESULT STDMETHODCALLTYPE GetOutputStatus(DWORD* pdwFlags) override;
    HRESULT STDMETHODCALLTYPE SetOutputBounds(LONGLONG hnsLowerBound, LONGLONG hnsUpperBound) override;
    HRESULT STDMETHODCALLTYPE ProcessEvent(DWORD dwInputStreamID, IMFMediaEvent* pEvent) override;
    HRESULT STDMETHODCALLTYPE ProcessMessage(MFT_MESSAGE_TYPE eMessage, ULONG_PTR ulParam) override;
    HRESULT STDMETHODCALLTYPE ProcessInput(DWORD dwInputStreamID, IMFSample* pSample, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE ProcessOutput(
        DWORD dwFlags,
        DWORD cOutputBufferCount,
        MFT_OUTPUT_DATA_BUFFER* pOutputSamples,
        DWORD* pdwStatus) override;

private:
    HRESULT BuildOutputMediaType(UINT32 index, IMFMediaType** ppType) const;
    HRESULT EnsurePoolStartedLocked();
    DWORD ComputeOutputBufferSizeLocked() const;
    void LoadTuningLocked();
    bool IsGpuPathActiveLocked() const;

    mutable std::mutex mutex_;
    IMFAttributes* attrs_ = nullptr;
    IMFAttributes* outStreamAttrs_ = nullptr;
    IMFMediaType* inputType_ = nullptr;
    IMFMediaType* outputType_ = nullptr;
    CrmFrameDecoderConfig poolCfg_{};
    CrmFrameAheadPool pool_;
    CrmGpuDebayer gpuDebayer_;
    bool enableGpuDebayer_ = true;
    CrmGpuDemosaicQuality gpuQuality_ = CrmGpuDemosaicQuality::MalvarHQ;
    uint32_t workerThreads_ = 0;
    bool isDraining_ = false;
    std::atomic<ULONG> refCount_{1};
};
