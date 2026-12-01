#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CrmDemuxer.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

void MediaSourceModuleAddRef();
void MediaSourceModuleRelease();

class CrmMediaSource;

class CrmMediaStream final : public IMFMediaStream
{
public:
    CrmMediaStream(
        CrmMediaSource* owner,
        IMFStreamDescriptor* streamDesc,
        bool isAudio,
        CrmAudioOutputSpec audioSpec);
    ~CrmMediaStream();

    CrmMediaStream(const CrmMediaStream&) = delete;
    CrmMediaStream& operator=(const CrmMediaStream&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMFMediaEventGenerator
    HRESULT STDMETHODCALLTYPE GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent) override;
    HRESULT STDMETHODCALLTYPE BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState) override;
    HRESULT STDMETHODCALLTYPE EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent) override;
    HRESULT STDMETHODCALLTYPE QueueEvent(
        MediaEventType met,
        REFGUID guidExtendedType,
        HRESULT hrStatus,
        const PROPVARIANT* pvValue) override;

    // IMFMediaStream
    HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource** ppMediaSource) override;
    HRESULT STDMETHODCALLTYPE GetStreamDescriptor(IMFStreamDescriptor** ppStreamDescriptor) override;
    HRESULT STDMETHODCALLTYPE RequestSample(IUnknown* pToken) override;

    HRESULT Initialize();
    HRESULT NotifyStartOrSeek(bool isSeek, const PROPVARIANT* varStart, uint64_t videoFrameIdx, uint64_t audioSampleIdx);
    HRESULT NotifyPause();
    HRESULT NotifyStop();
    void ShutdownStream();
    bool IsSelected() const { return isSelected_; }
    void SetSelected(bool selected) { isSelected_ = selected; }
    bool IsAudio() const { return isAudio_; }
    bool IsEndOfStream() const { return eosReached_; }

private:
    CrmMediaSource* owner_ = nullptr; // Weak back-pointer cleared on Shutdown
    IMFStreamDescriptor* streamDesc_ = nullptr;
    IMFMediaEventQueue* eventQueue_ = nullptr;
    bool isAudio_ = false;
    CrmAudioOutputSpec audioSpec_{};
    bool isSelected_ = true;
    bool isShutdown_ = false;
    bool eosReached_ = false;
    uint64_t nextVideoFrame_ = 0;
    uint64_t nextAudioSample_ = 0;
    mutable std::mutex mutex_;
    std::atomic<ULONG> refCount_{1};
};

class CrmMediaSource final : public IMFMediaSource, public IMFRateControl
{
public:
    CrmMediaSource(std::shared_ptr<CrmDemuxer> demuxer);
    ~CrmMediaSource();

    CrmMediaSource(const CrmMediaSource&) = delete;
    CrmMediaSource& operator=(const CrmMediaSource&) = delete;

    HRESULT Initialize();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMFMediaEventGenerator
    HRESULT STDMETHODCALLTYPE GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent) override;
    HRESULT STDMETHODCALLTYPE BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState) override;
    HRESULT STDMETHODCALLTYPE EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent) override;
    HRESULT STDMETHODCALLTYPE QueueEvent(
        MediaEventType met,
        REFGUID guidExtendedType,
        HRESULT hrStatus,
        const PROPVARIANT* pvValue) override;

    // IMFMediaSource
    HRESULT STDMETHODCALLTYPE GetCharacteristics(DWORD* pdwCharacteristics) override;
    HRESULT STDMETHODCALLTYPE CreatePresentationDescriptor(IMFPresentationDescriptor** ppPresentationDescriptor) override;
    HRESULT STDMETHODCALLTYPE Start(
        IMFPresentationDescriptor* pPresentationDescriptor,
        const GUID* pguidTimeFormat,
        const PROPVARIANT* pvarStartPosition) override;
    HRESULT STDMETHODCALLTYPE Stop() override;
    HRESULT STDMETHODCALLTYPE Pause() override;
    HRESULT STDMETHODCALLTYPE Shutdown() override;

    // IMFRateControl
    HRESULT STDMETHODCALLTYPE SetRate(BOOL fThin, float flRate) override;
    HRESULT STDMETHODCALLTYPE GetRate(BOOL* pfThin, float* pflRate) override;

    // Internal helpers used by CrmMediaStream
    HRESULT DeliverVideoSample(uint64_t frameIndex, IMFSample** ppSample);
    HRESULT DeliverAudioSample(const CrmAudioOutputSpec& spec, uint64_t startSample, uint32_t maxFrames, IMFSample** ppSample, uint32_t& outFrames);
    void CheckEndOfPresentation();

private:
    enum class State
    {
        Stopped,
        Paused,
        Started
    };

    std::shared_ptr<CrmDemuxer> demuxer_;
    IMFMediaEventQueue* eventQueue_ = nullptr;
    IMFPresentationDescriptor* presDesc_ = nullptr;
    std::vector<CrmMediaStream*> streams_;
    bool streamEverSelected_[2]{};
    bool isShutdown_ = false;
    State state_ = State::Stopped;
    float playbackRate_ = 1.0f;
    uint64_t currentVideoFrame_ = 0;
    uint64_t currentAudioSample_ = 0;
    uint16_t preferredAudioChannels_ = 2;
    mutable std::mutex mutex_;
    std::atomic<ULONG> refCount_{1};
};

class CrmByteStreamHandler final : public IMFByteStreamHandler
{
public:
    CrmByteStreamHandler();
    ~CrmByteStreamHandler();

    CrmByteStreamHandler(const CrmByteStreamHandler&) = delete;
    CrmByteStreamHandler& operator=(const CrmByteStreamHandler&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMFByteStreamHandler
    HRESULT STDMETHODCALLTYPE BeginCreateObject(
        IMFByteStream* pByteStream,
        LPCWSTR pwszURL,
        DWORD dwFlags,
        IPropertyStore* pProps,
        IUnknown** ppIUnknownCancelCookie,
        IMFAsyncCallback* pCallback,
        IUnknown* punkState) override;
    HRESULT STDMETHODCALLTYPE EndCreateObject(
        IMFAsyncResult* pResult,
        MF_OBJECT_TYPE* pObjectType,
        IUnknown** ppObject) override;
    HRESULT STDMETHODCALLTYPE CancelObjectCreation(IUnknown* pIUnknownCancelCookie) override;
    HRESULT STDMETHODCALLTYPE GetMaxNumberOfBytesRequiredForResolution(QWORD* pqwBytes) override;

private:
    std::atomic<ULONG> refCount_{1};
};
