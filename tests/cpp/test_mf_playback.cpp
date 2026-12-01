#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <cguid.h>
#include <objbase.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <propsys.h>
#include <propkey.h>
#include <shlwapi.h>

#include "../../src/ComUtil.h"
#include "../../src/Guid.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace
{
using FnDllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
using FnDllCanUnloadNow = HRESULT(STDAPICALLTYPE*)();

template <typename T>
void SafeRelease(T*& p)
{
    if (p)
    {
        p->Release();
        p = nullptr;
    }
}

class MfInitGuard
{
public:
    MfInitGuard() : hr_(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)) {}
    ~MfInitGuard()
    {
        if (SUCCEEDED(hr_))
            MFShutdown();
    }
    MfInitGuard(const MfInitGuard&) = delete;
    MfInitGuard& operator=(const MfInitGuard&) = delete;
    bool ok() const { return SUCCEEDED(hr_); }
    HRESULT hr() const { return hr_; }

private:
    HRESULT hr_ = E_FAIL;
};

struct GrabberStats
{
    std::mutex mutex;
    std::atomic<uint64_t> sampleCount{0};
    std::atomic<uint64_t> totalBytes{0};
    int64_t firstPts100ns = -1;
    int64_t lastPts100ns = -1;
    bool monotonicPts = true;
    bool nonZeroData = false;
    bool acceptSamples = true;

    void ResetWindow()
    {
        std::lock_guard<std::mutex> lock(mutex);
        sampleCount.store(0);
        totalBytes.store(0);
        firstPts100ns = -1;
        lastPts100ns = -1;
        monotonicPts = true;
        nonZeroData = false;
        acceptSamples = true;
    }
};

class SampleGrabberCallback final : public IMFSampleGrabberSinkCallback2
{
public:
    explicit SampleGrabberCallback(std::shared_ptr<GrabberStats> stats) : stats_(std::move(stats)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown ||
            riid == IID_IMFClockStateSink ||
            riid == IID_IMFSampleGrabberSinkCallback ||
            riid == IID_IMFSampleGrabberSinkCallback2)
        {
            *ppv = static_cast<IMFSampleGrabberSinkCallback2*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }

    // IMFClockStateSink
    HRESULT STDMETHODCALLTYPE OnClockStart(MFTIME, LONGLONG) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnClockStop(MFTIME) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnClockPause(MFTIME) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnClockRestart(MFTIME) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnClockSetRate(MFTIME, float) override { return S_OK; }

    // IMFSampleGrabberSinkCallback
    HRESULT STDMETHODCALLTYPE OnSetPresentationClock(IMFPresentationClock*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnShutdown() override { return S_OK; }

    HRESULT STDMETHODCALLTYPE OnProcessSample(
        REFGUID,
        DWORD,
        LONGLONG llSampleTime,
        LONGLONG,
        const BYTE* pSampleBuffer,
        DWORD dwSampleSize) override
    {
        return RecordSample(llSampleTime, pSampleBuffer, dwSampleSize);
    }

    HRESULT STDMETHODCALLTYPE OnProcessSampleEx(
        REFGUID,
        DWORD,
        LONGLONG llSampleTime,
        LONGLONG,
        const BYTE* pSampleBuffer,
        DWORD dwSampleSize,
        IMFAttributes*) override
    {
        return RecordSample(llSampleTime, pSampleBuffer, dwSampleSize);
    }

private:
    HRESULT RecordSample(LONGLONG pts100ns, const BYTE* buf, DWORD bytes)
    {
        if (!stats_)
            return S_OK;
        std::lock_guard<std::mutex> lock(stats_->mutex);
        if (!stats_->acceptSamples)
            return S_OK;
        if (stats_->firstPts100ns < 0)
            stats_->firstPts100ns = pts100ns;
        if (stats_->lastPts100ns > pts100ns)
            stats_->monotonicPts = false;
        stats_->lastPts100ns = pts100ns;
        stats_->sampleCount.fetch_add(1);
        stats_->totalBytes.fetch_add(bytes);
        if (!stats_->nonZeroData && buf && bytes > 0)
        {
            const DWORD probeLen = (std::min<DWORD>)(bytes, 4096u);
            for (DWORD i = 0; i < probeLen; ++i)
            {
                if (buf[i] != 0)
                {
                    stats_->nonZeroData = true;
                    break;
                }
            }
        }
        return S_OK;
    }

    std::atomic<ULONG> refs_{1};
    std::shared_ptr<GrabberStats> stats_;
};

class SyncAsyncCallback final : public IMFAsyncCallback
{
public:
    explicit SyncAsyncCallback(HANDLE ev) : doneEvent_(ev) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IMFAsyncCallback)
        {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD* flags, DWORD* queue) override
    {
        if (flags)
            *flags = 0;
        if (queue)
            *queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* ar) override
    {
        result = ar;
        if (result)
            result->AddRef();
        if (doneEvent_)
            SetEvent(doneEvent_);
        return S_OK;
    }

    IMFAsyncResult* result = nullptr;

private:
    std::atomic<ULONG> refs_{1};
    HANDLE doneEvent_ = nullptr;
};

class SessionEventPump final : public IMFAsyncCallback
{
public:
    SessionEventPump()
    {
        topoReadyEv_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        startedEv_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        stoppedEv_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        endedEv_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        closedEv_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }

    ~SessionEventPump()
    {
        if (topoReadyEv_) CloseHandle(topoReadyEv_);
        if (startedEv_) CloseHandle(startedEv_);
        if (stoppedEv_) CloseHandle(stoppedEv_);
        if (endedEv_) CloseHandle(endedEv_);
        if (closedEv_) CloseHandle(closedEv_);
        SafeRelease(session_);
    }

    HRESULT StartListening(IMFMediaSession* session)
    {
        if (!session)
            return E_INVALIDARG;
        SafeRelease(session_);
        session_ = session;
        session_->AddRef();
        return session_->BeginGetEvent(this, nullptr);
    }

    void ResetRunEvents()
    {
        if (startedEv_) ResetEvent(startedEv_);
        if (stoppedEv_) ResetEvent(stoppedEv_);
        if (endedEv_) ResetEvent(endedEv_);
        lastErrorHr_.store(S_OK);
    }

    bool WaitForTopologyReady(DWORD timeoutMs, HRESULT& outHr)
    {
        if (!topoReadyEv_ || WaitForSingleObject(topoReadyEv_, timeoutMs) != WAIT_OBJECT_0)
        {
            outHr = E_ABORT;
            return false;
        }
        outHr = lastErrorHr_.load();
        return SUCCEEDED(outHr);
    }

    bool WaitForStartedOrEnded(DWORD timeoutMs, HRESULT& outHr)
    {
        HANDLE h[2]{startedEv_, endedEv_};
        const DWORD w = WaitForMultipleObjects(2, h, FALSE, timeoutMs);
        outHr = lastErrorHr_.load();
        return (w == WAIT_OBJECT_0 || w == WAIT_OBJECT_0 + 1) && SUCCEEDED(outHr);
    }

    bool WaitForStopped(DWORD timeoutMs, HRESULT& outHr)
    {
        const DWORD w = stoppedEv_ ? WaitForSingleObject(stoppedEv_, timeoutMs) : WAIT_FAILED;
        outHr = lastErrorHr_.load();
        return w == WAIT_OBJECT_0 && SUCCEEDED(outHr);
    }

    bool WaitForClosed(DWORD timeoutMs)
    {
        return closedEv_ && WaitForSingleObject(closedEv_, timeoutMs) == WAIT_OBJECT_0;
    }

    bool HasEnded() const
    {
        return endedEv_ && WaitForSingleObject(endedEv_, 0) == WAIT_OBJECT_0;
    }

    HRESULT LastError() const { return lastErrorHr_.load(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IMFAsyncCallback)
        {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = --refs_;
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD* flags, DWORD* queue) override
    {
        if (flags)
            *flags = 0;
        if (queue)
            *queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* ar) override
    {
        if (!session_)
            return S_OK;

        IMFMediaEvent* ev = nullptr;
        if (FAILED(session_->EndGetEvent(ar, &ev)) || !ev)
            return S_OK;

        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        HRESULT status = S_OK;
        ev->GetStatus(&status);
        if (FAILED(status))
            lastErrorHr_.store(status);

        switch (met)
        {
        case MESessionTopologyStatus:
        {
            UINT32 topoStatus = 0;
            ev->GetUINT32(MF_EVENT_TOPOLOGY_STATUS, &topoStatus);
            if (FAILED(status) || topoStatus == MF_TOPOSTATUS_READY)
            {
                if (topoReadyEv_)
                    SetEvent(topoReadyEv_);
            }
            break;
        }
        case MESessionStarted:
            if (startedEv_)
                SetEvent(startedEv_);
            break;
        case MESessionStopped:
            if (stoppedEv_)
                SetEvent(stoppedEv_);
            break;
        case MESessionEnded:
            if (endedEv_)
                SetEvent(endedEv_);
            break;
        case MESessionClosed:
            if (closedEv_)
                SetEvent(closedEv_);
            SafeRelease(ev);
            return S_OK;
        default:
            break;
        }

        SafeRelease(ev);
        if (met != MESessionClosed && session_)
            session_->BeginGetEvent(this, nullptr);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    IMFMediaSession* session_ = nullptr;
    HANDLE topoReadyEv_ = nullptr;
    HANDLE startedEv_ = nullptr;
    HANDLE stoppedEv_ = nullptr;
    HANDLE endedEv_ = nullptr;
    HANDLE closedEv_ = nullptr;
    std::atomic<HRESULT> lastErrorHr_{S_OK};
};

HRESULT CreateSourceFromDll(
    HMODULE srcMod,
    const wchar_t* crmPath,
    IMFMediaSource** outSource)
{
    if (!srcMod || !crmPath || !outSource)
        return E_INVALIDARG;
    *outSource = nullptr;

    auto fnGet = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(srcMod, "DllGetClassObject"));
    if (!fnGet)
        return E_FAIL;

    IClassFactory* factory = nullptr;
    HRESULT hr = fnGet(CLSID_CRMMediaByteStreamHandler, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
        return FAILED(hr) ? hr : E_FAIL;

    IMFByteStreamHandler* bsh = nullptr;
    hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&bsh));
    factory->Release();
    if (FAILED(hr) || !bsh)
        return FAILED(hr) ? hr : E_FAIL;

    IMFByteStream* byteStream = nullptr;
    hr = MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, crmPath, &byteStream);
    if (SUCCEEDED(hr) && byteStream)
    {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        auto* cb = new SyncAsyncCallback(ev);
        IUnknown* cancelCookie = nullptr;
        hr = bsh->BeginCreateObject(
            byteStream,
            crmPath,
            MF_RESOLUTION_MEDIASOURCE,
            nullptr,
            &cancelCookie,
            cb,
            nullptr);
        if (SUCCEEDED(hr) && WaitForSingleObject(ev, 15000) == WAIT_OBJECT_0 && cb->result)
        {
            MF_OBJECT_TYPE objType = MF_OBJECT_INVALID;
            IUnknown* unk = nullptr;
            hr = bsh->EndCreateObject(cb->result, &objType, &unk);
            if (SUCCEEDED(hr) && unk)
            {
                hr = unk->QueryInterface(IID_PPV_ARGS(outSource));
                unk->Release();
            }
        }
        else if (SUCCEEDED(hr))
        {
            hr = E_ABORT;
        }
        if (cancelCookie)
            cancelCookie->Release();
        if (cb->result)
            cb->result->Release();
        cb->Release();
        CloseHandle(ev);
        byteStream->Release();
    }
    bsh->Release();
    return hr;
}

HRESULT CreateSourceViaComResolver(const wchar_t* crmPath, IMFMediaSource** outSource)
{
    if (!crmPath || !outSource)
        return E_INVALIDARG;
    *outSource = nullptr;

    IMFSourceResolver* resolver = nullptr;
    HRESULT hr = MFCreateSourceResolver(&resolver);
    if (FAILED(hr) || !resolver)
        return FAILED(hr) ? hr : E_FAIL;

    MF_OBJECT_TYPE objType = MF_OBJECT_INVALID;
    IUnknown* unk = nullptr;
    hr = resolver->CreateObjectFromURL(
        crmPath,
        MF_RESOLUTION_MEDIASOURCE,
        nullptr,
        &objType,
        &unk);
    if (SUCCEEDED(hr) && unk)
    {
        hr = unk->QueryInterface(IID_PPV_ARGS(outSource));
        unk->Release();
    }
    resolver->Release();
    return hr;
}

HRESULT CopyMediaTypeAttributesForVideoGrabber(IMFMediaType* /*srcMt*/, IMFMediaType** outMt)
{
    if (!outMt)
        return E_INVALIDARG;
    *outMt = nullptr;

    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;

    hr = mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr))
        hr = mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);

    if (SUCCEEDED(hr))
        *outMt = mt;
    else
        mt->Release();
    return hr;
}

HRESULT CopyMediaTypeForAudioGrabber(IMFMediaType* srcMt, IMFMediaType** outMt)
{
    if (!srcMt || !outMt)
        return E_INVALIDARG;
    *outMt = nullptr;

    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;

    hr = mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr))
        hr = mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);

    for (const GUID& key : {
             MF_MT_AUDIO_NUM_CHANNELS,
             MF_MT_AUDIO_SAMPLES_PER_SECOND,
             MF_MT_AUDIO_BITS_PER_SAMPLE,
             MF_MT_AUDIO_BLOCK_ALIGNMENT,
             MF_MT_AUDIO_AVG_BYTES_PER_SECOND})
    {
        UINT32 val = 0;
        if (SUCCEEDED(hr) && SUCCEEDED(srcMt->GetUINT32(key, &val)))
            hr = mt->SetUINT32(key, val);
    }

    if (SUCCEEDED(hr))
        *outMt = mt;
    else
        mt->Release();
    return hr;
}

struct PlaybackJobArgs
{
    const wchar_t* crmPath = nullptr;
    const wchar_t* sourceDll = nullptr;
    const wchar_t* decoderDll = nullptr;
    bool useCom = false;
    uint32_t targetFrames = 50;
    int64_t seekMs = 250;
    HRESULT hr = E_FAIL;
};

HRESULT RunSessionPlaybackPipeline(const PlaybackJobArgs& args)
{
    MfInitGuard mf;
    if (!mf.ok())
    {
        std::fprintf(stderr, "MFStartup failed: hr=0x%08X\n", mf.hr());
        return mf.hr();
    }

    HMODULE srcMod = nullptr;
    HMODULE decMod = nullptr;
    IMFMediaSource* source = nullptr;
    IMFPresentationDescriptor* pd = nullptr;
    IMFTopology* partialTopo = nullptr;
    IMFMediaSession* session = nullptr;
    SessionEventPump* pump = nullptr;

    auto videoStats = std::make_shared<GrabberStats>();
    auto audioStats = std::make_shared<GrabberStats>();
    auto* videoCb = new SampleGrabberCallback(videoStats);
    auto* audioCb = new SampleGrabberCallback(audioStats);

    HRESULT hr = S_OK;
    HRESULT topoHr = S_OK;
    DWORD streamCount = 0;
    UINT32 videoBranches = 0;
    UINT32 audioBranches = 0;
    UINT64 pdDuration = 0;

    if (args.useCom)
    {
        hr = CreateSourceViaComResolver(args.crmPath, &source);
    }
    else
    {
        srcMod = LoadLibraryW(args.sourceDll);
        decMod = LoadLibraryW(args.decoderDll);
        if (!srcMod || !decMod)
        {
            std::fprintf(stderr, "Failed loading source/decoder DLLs.\n");
            hr = E_FAIL;
        }
        else
        {
            hr = CreateSourceFromDll(srcMod, args.crmPath, &source);
        }
    }

    if (FAILED(hr) || !source)
    {
        std::fprintf(stderr, "Failed to open IMFMediaSource: hr=0x%08X\n", hr);
        goto cleanup;
    }

    hr = source->CreatePresentationDescriptor(&pd);
    if (FAILED(hr) || !pd)
    {
        std::fprintf(stderr, "CreatePresentationDescriptor failed: hr=0x%08X\n", hr);
        goto cleanup;
    }

    pd->GetUINT64(MF_PD_DURATION, &pdDuration);

    hr = MFCreateTopology(&partialTopo);
    if (FAILED(hr) || !partialTopo)
        goto cleanup;

    pd->GetStreamDescriptorCount(&streamCount);
    for (DWORD i = 0; i < streamCount && SUCCEEDED(hr); ++i)
    {
        BOOL selected = FALSE;
        IMFStreamDescriptor* sd = nullptr;
        hr = pd->GetStreamDescriptorByIndex(i, &selected, &sd);
        if (FAILED(hr) || !sd)
            break;
        if (!selected)
        {
            sd->Release();
            continue;
        }

        IMFMediaTypeHandler* handler = nullptr;
        IMFMediaType* curMt = nullptr;
        GUID majorType = GUID_NULL;
        if (SUCCEEDED(sd->GetMediaTypeHandler(&handler)) &&
            SUCCEEDED(handler->GetCurrentMediaType(&curMt)) &&
            SUCCEEDED(curMt->GetMajorType(&majorType)))
        {
            IMFTopologyNode* srcNode = nullptr;
            hr = MFCreateTopologyNode(MF_TOPOLOGY_SOURCESTREAM_NODE, &srcNode);
            if (SUCCEEDED(hr))
            {
                srcNode->SetUnknown(MF_TOPONODE_SOURCE, source);
                srcNode->SetUnknown(MF_TOPONODE_PRESENTATION_DESCRIPTOR, pd);
                srcNode->SetUnknown(MF_TOPONODE_STREAM_DESCRIPTOR, sd);
                partialTopo->AddNode(srcNode);
            }

            if (SUCCEEDED(hr) && majorType == MFMediaType_Video && videoBranches == 0)
            {
                IMFMediaType* grabMt = nullptr;
                IMFActivate* grabActivate = nullptr;
                IMFTopologyNode* sinkNode = nullptr;
                hr = CopyMediaTypeAttributesForVideoGrabber(curMt, &grabMt);
                if (SUCCEEDED(hr))
                    hr = MFCreateSampleGrabberSinkActivate(grabMt, videoCb, &grabActivate);
                if (SUCCEEDED(hr) && grabActivate)
                    hr = grabActivate->SetUINT32(MF_SAMPLEGRABBERSINK_IGNORE_CLOCK, TRUE);
                if (SUCCEEDED(hr))
                    hr = MFCreateTopologyNode(MF_TOPOLOGY_OUTPUT_NODE, &sinkNode);
                if (SUCCEEDED(hr))
                {
                    hr = sinkNode->SetObject(grabActivate);
                    if (SUCCEEDED(hr))
                        hr = partialTopo->AddNode(sinkNode);
                }

                if (SUCCEEDED(hr) && !args.useCom)
                {
                    auto fnDecGet = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(decMod, "DllGetClassObject"));
                    IClassFactory* decFactory = nullptr;
                    IMFTransform* mft = nullptr;
                    IMFTopologyNode* decNode = nullptr;
                    if (!fnDecGet)
                        hr = E_FAIL;
                    if (SUCCEEDED(hr))
                        hr = fnDecGet(CLSID_CRMVideoDecoderMFT, IID_PPV_ARGS(&decFactory));
                    if (SUCCEEDED(hr) && decFactory)
                    {
                        hr = decFactory->CreateInstance(nullptr, IID_PPV_ARGS(&mft));
                        decFactory->Release();
                    }
                    if (SUCCEEDED(hr))
                        hr = MFCreateTopologyNode(MF_TOPOLOGY_TRANSFORM_NODE, &decNode);
                    if (SUCCEEDED(hr) && decNode)
                    {
                        decNode->SetObject(mft);
                        decNode->SetGUID(MF_TOPONODE_TRANSFORM_OBJECTID, CLSID_CRMVideoDecoderMFT);
                        partialTopo->AddNode(decNode);
                        hr = srcNode->ConnectOutput(0, decNode, 0);
                        if (SUCCEEDED(hr))
                            hr = decNode->ConnectOutput(0, sinkNode, 0);
                        decNode->Release();
                    }
                    SafeRelease(mft);
                }
                else if (SUCCEEDED(hr))
                {
                    hr = srcNode->ConnectOutput(0, sinkNode, 0);
                }

                if (SUCCEEDED(hr))
                    ++videoBranches;
                SafeRelease(sinkNode);
                SafeRelease(grabActivate);
                SafeRelease(grabMt);
            }
            else if (SUCCEEDED(hr) && majorType == MFMediaType_Audio && audioBranches == 0)
            {
                IMFMediaType* grabMt = nullptr;
                IMFActivate* grabActivate = nullptr;
                IMFTopologyNode* sinkNode = nullptr;
                hr = CopyMediaTypeForAudioGrabber(curMt, &grabMt);
                if (SUCCEEDED(hr))
                    hr = MFCreateSampleGrabberSinkActivate(grabMt, audioCb, &grabActivate);
                if (SUCCEEDED(hr) && grabActivate)
                    hr = grabActivate->SetUINT32(MF_SAMPLEGRABBERSINK_IGNORE_CLOCK, TRUE);
                if (SUCCEEDED(hr))
                    hr = MFCreateTopologyNode(MF_TOPOLOGY_OUTPUT_NODE, &sinkNode);
                if (SUCCEEDED(hr))
                {
                    hr = sinkNode->SetObject(grabActivate);
                    if (SUCCEEDED(hr))
                        hr = partialTopo->AddNode(sinkNode);
                    if (SUCCEEDED(hr))
                        hr = srcNode->ConnectOutput(0, sinkNode, 0);
                }
                if (SUCCEEDED(hr))
                    ++audioBranches;
                SafeRelease(sinkNode);
                SafeRelease(grabActivate);
                SafeRelease(grabMt);
            }
            SafeRelease(srcNode);
        }
        SafeRelease(curMt);
        SafeRelease(handler);
        sd->Release();
    }

    if (FAILED(hr) || videoBranches == 0)
    {
        std::fprintf(stderr, "Failed constructing playback topology (videoBranches=%u, hr=0x%08X).\n", videoBranches, hr);
        goto cleanup;
    }

    hr = MFCreateMediaSession(nullptr, &session);
    if (FAILED(hr) || !session)
        goto cleanup;

    pump = new SessionEventPump();
    hr = pump->StartListening(session);
    if (FAILED(hr))
        goto cleanup;

    hr = session->SetTopology(MFSESSION_SETTOPOLOGY_IMMEDIATE, partialTopo);
    if (FAILED(hr))
        goto cleanup;

    if (!pump->WaitForTopologyReady(15000, topoHr))
    {
        std::fprintf(stderr, "MESessionTopologyStatus failed: hr=0x%08X\n", topoHr);
        hr = FAILED(topoHr) ? topoHr : E_FAIL;
        goto cleanup;
    }

    {
        PROPVARIANT varStart;
        PropVariantInit(&varStart);
        varStart.vt = VT_EMPTY;
        pump->ResetRunEvents();
        hr = session->Start(&GUID_NULL, &varStart);
        PropVariantClear(&varStart);
        if (FAILED(hr))
            goto cleanup;

        HRESULT startHr = S_OK;
        if (!pump->WaitForStartedOrEnded(10000, startHr))
        {
            std::fprintf(stderr, "MESessionStarted failed: hr=0x%08X\n", startHr);
            hr = FAILED(startHr) ? startHr : E_FAIL;
            goto cleanup;
        }

        const ULONGLONG t0 = GetTickCount64();
        while (videoStats->sampleCount.load() < args.targetFrames &&
               !pump->HasEnded() &&
               (GetTickCount64() - t0) < 30000ULL)
        {
            if (FAILED(pump->LastError()))
            {
                hr = pump->LastError();
                goto cleanup;
            }
            Sleep(15);
        }

        const uint64_t initialFrames = videoStats->sampleCount.load();
        const uint64_t initialVideoBytes = videoStats->totalBytes.load();
        const uint64_t initialAudioSamples = audioStats->sampleCount.load();
        const uint64_t initialAudioBytes = audioStats->totalBytes.load();

        if (initialFrames < 10 || initialVideoBytes == 0 || !videoStats->nonZeroData || !videoStats->monotonicPts)
        {
            std::fprintf(
                stderr,
                "Initial playback check failed: videoFrames=%llu bytes=%llu nonZero=%d mono=%d\n",
                static_cast<unsigned long long>(initialFrames),
                static_cast<unsigned long long>(initialVideoBytes),
                videoStats->nonZeroData ? 1 : 0,
                videoStats->monotonicPts ? 1 : 0);
            hr = E_FAIL;
            goto cleanup;
        }
        if (audioBranches > 0 && (initialAudioSamples == 0 || initialAudioBytes == 0 || !audioStats->monotonicPts))
        {
            std::fprintf(
                stderr,
                "Initial audio check failed: audioSamples=%llu bytes=%llu mono=%d\n",
                static_cast<unsigned long long>(initialAudioSamples),
                static_cast<unsigned long long>(initialAudioBytes),
                audioStats->monotonicPts ? 1 : 0);
            hr = E_FAIL;
            goto cleanup;
        }

        // Stop -> Seek -> Resume check
        pump->ResetRunEvents();
        hr = session->Stop();
        if (SUCCEEDED(hr))
        {
            HRESULT stopHr = S_OK;
            pump->WaitForStopped(10000, stopHr);
        }

        videoStats->ResetWindow();
        audioStats->ResetWindow();

        int64_t seek100ns = args.seekMs * 10000LL;
        if (pdDuration > 2000000ULL)
            seek100ns = (std::min<int64_t>)(seek100ns, static_cast<int64_t>(pdDuration / 2));
        else
            seek100ns = 0;

        PROPVARIANT varSeek;
        PropVariantInit(&varSeek);
        varSeek.vt = VT_I8;
        varSeek.hVal.QuadPart = seek100ns;
        pump->ResetRunEvents();
        hr = session->Start(&GUID_NULL, &varSeek);
        PropVariantClear(&varSeek);
        if (FAILED(hr))
            goto cleanup;

        HRESULT seekStartHr = S_OK;
        if (!pump->WaitForStartedOrEnded(10000, seekStartHr))
        {
            std::fprintf(stderr, "Post-seek MESessionStarted failed: hr=0x%08X\n", seekStartHr);
            hr = FAILED(seekStartHr) ? seekStartHr : E_FAIL;
            goto cleanup;
        }

        const ULONGLONG t1 = GetTickCount64();
        while (videoStats->sampleCount.load() < 4 &&
               !pump->HasEnded() &&
               (GetTickCount64() - t1) < 15000ULL)
        {
            if (FAILED(pump->LastError()))
            {
                hr = pump->LastError();
                goto cleanup;
            }
            Sleep(15);
        }

        const uint64_t postFrames = videoStats->sampleCount.load();
        int64_t postFirstVideoPts = -1;
        {
            std::lock_guard<std::mutex> lock(videoStats->mutex);
            postFirstVideoPts = videoStats->firstPts100ns;
        }
        int64_t postFirstAudioPts = -1;
        {
            std::lock_guard<std::mutex> lock(audioStats->mutex);
            postFirstAudioPts = audioStats->firstPts100ns;
        }

        const uint64_t postAudioSamples = audioStats->sampleCount.load();
        if (postFrames < 2 || postFirstVideoPts < (seek100ns - 1000000LL))
        {
            std::fprintf(
                stderr,
                "Post-seek video check failed: postFrames=%llu firstPts=%.1fms seek=%.1fms\n",
                static_cast<unsigned long long>(postFrames),
                static_cast<double>(postFirstVideoPts) / 10000.0,
                static_cast<double>(seek100ns) / 10000.0);
            hr = E_FAIL;
            goto cleanup;
        }
        if (audioBranches > 0 && (postAudioSamples == 0 || postFirstAudioPts < (seek100ns - 2000000LL)))
        {
            std::fprintf(
                stderr,
                "Post-seek audio check failed: postAudioSamples=%llu firstPts=%.1fms seek=%.1fms\n",
                static_cast<unsigned long long>(postAudioSamples),
                static_cast<double>(postFirstAudioPts) / 10000.0,
                static_cast<double>(seek100ns) / 10000.0);
            hr = E_FAIL;
            goto cleanup;
        }

        std::printf(
            "Playback E2E OK      : mode=%s, video=%llu frames (%llu KB), audio=%llu buffers (%llu KB), seek=%.0fms -> V@%.1fms A@%.1fms\n",
            args.useCom ? "COM/MFTopoLoader" : "Direct DLLs",
            static_cast<unsigned long long>(initialFrames),
            static_cast<unsigned long long>(initialVideoBytes / 1024ULL),
            static_cast<unsigned long long>(initialAudioSamples),
            static_cast<unsigned long long>(initialAudioBytes / 1024ULL),
            static_cast<double>(seek100ns) / 10000.0,
            static_cast<double>(postFirstVideoPts) / 10000.0,
            static_cast<double>(postFirstAudioPts) / 10000.0);
    }

cleanup:
    if (session)
    {
        session->Stop();
        session->Close();
        if (pump)
            pump->WaitForClosed(5000);
        session->Shutdown();
    }
    if (source)
        source->Shutdown();
    SafeRelease(pump);
    SafeRelease(session);
    SafeRelease(partialTopo);
    SafeRelease(pd);
    SafeRelease(source);
    videoCb->Release();
    audioCb->Release();

    if (SUCCEEDED(hr) && !args.useCom)
    {
        for (HMODULE m : {srcMod, decMod})
        {
            if (m)
            {
                auto fnCanUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(m, "DllCanUnloadNow"));
                if (!fnCanUnload || fnCanUnload() != S_OK)
                {
                    std::fprintf(stderr, "DllCanUnloadNow check failed after session teardown.\n");
                    hr = E_FAIL;
                }
            }
        }
    }
    if (decMod) FreeLibrary(decMod);
    if (srcMod) FreeLibrary(srcMod);
    return hr;
}

int RunContractChecks(const wchar_t* thumbDllPath)
{
    MfInitGuard mf;
    if (!mf.ok())
    {
        std::fprintf(stderr, "Contract check failed: MFStartup hr=0x%08X\n", mf.hr());
        return 1;
    }

    int failures = 0;
    if (thumbDllPath && thumbDllPath[0] != L'\0')
    {
        HMODULE mod = LoadLibraryW(thumbDllPath);
        if (!mod)
        {
            std::fprintf(stderr, "Failed loading %ls: %lu\n", thumbDllPath, GetLastError());
            return 1;
        }
        auto fnGet = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
        auto fnUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(mod, "DllCanUnloadNow"));
        IClassFactory* factory = nullptr;
        if (!fnGet || FAILED(fnGet(CLSID_CRMPropertyHandler, IID_PPV_ARGS(&factory))) || !factory)
        {
            std::fprintf(stderr, "DllGetClassObject(CLSID_CRMPropertyHandler) failed.\n");
            FreeLibrary(mod);
            return 1;
        }

        IInitializeWithStream* init = nullptr;
        IPropertyStore* store = nullptr;
        IPropertyStoreCapabilities* caps = nullptr;
        if (FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&init))) ||
            FAILED(init->QueryInterface(IID_PPV_ARGS(&store))) ||
            FAILED(init->QueryInterface(IID_PPV_ARGS(&caps))))
        {
            std::fprintf(stderr, "PropertyHandler QI failed.\n");
            ++failures;
        }
        else
        {
            DWORD cnt = 99;
            if (SUCCEEDED(store->GetCount(&cnt)))
            {
                std::fprintf(stderr, "Uninitialized GetCount unexpectedly succeeded.\n");
                ++failures;
            }
            if (SUCCEEDED(init->Initialize(nullptr, STGM_READ)))
            {
                std::fprintf(stderr, "Initialize(nullptr) unexpectedly succeeded.\n");
                ++failures;
            }
            PROPVARIANT empty{};
            PropVariantInit(&empty);
            if (store->SetValue(PKEY_Comment, empty) != STG_E_ACCESSDENIED ||
                store->Commit() != STG_E_ACCESSDENIED)
            {
                std::fprintf(stderr, "Expected STG_E_ACCESSDENIED from read-only PropertyStore.\n");
                ++failures;
            }
            if (caps->IsPropertyWritable(PKEY_Comment) != S_FALSE)
            {
                std::fprintf(stderr, "Expected S_FALSE from IsPropertyWritable.\n");
                ++failures;
            }
        }
        SafeRelease(caps);
        SafeRelease(store);
        SafeRelease(init);
        SafeRelease(factory);
        if (!fnUnload || fnUnload() != S_OK)
        {
            std::fprintf(stderr, "CRMThumbnailProvider DllCanUnloadNow != S_OK after PropertyHandler release.\n");
            ++failures;
        }
        FreeLibrary(mod);
    }

    IMFMediaSession* session = nullptr;
    IMFTopology* topo = nullptr;
    if (FAILED(MFCreateMediaSession(nullptr, &session)) || FAILED(MFCreateTopology(&topo)))
    {
        std::fprintf(stderr, "MFCreateMediaSession / MFCreateTopology failed.\n");
        ++failures;
    }
    if (session)
    {
        session->Close();
        session->Shutdown();
    }
    SafeRelease(topo);
    SafeRelease(session);

    if (failures == 0)
        std::printf("Playback session & PropertyHandler contract checks: OK\n");
    return failures == 0 ? 0 : 1;
}

int RunRegisteredComCheck()
{
    MfInitGuard mf;
    if (!mf.ok())
    {
        std::fprintf(stderr, "MFStartup failed: hr=0x%08X\n", mf.hr());
        return 1;
    }

    IInitializeWithStream* propInit = nullptr;
    IPropertyStore* propStore = nullptr;
    if (FAILED(CoCreateInstance(CLSID_CRMPropertyHandler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&propInit))) ||
        FAILED(propInit->QueryInterface(IID_PPV_ARGS(&propStore))))
    {
        SafeRelease(propInit);
        std::fprintf(stderr, "CoCreateInstance(CLSID_CRMPropertyHandler) failed.\n");
        return 1;
    }
    SafeRelease(propStore);
    SafeRelease(propInit);

    IMFByteStreamHandler* bsh = nullptr;
    if (FAILED(CoCreateInstance(CLSID_CRMMediaByteStreamHandler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&bsh))))
    {
        std::fprintf(stderr, "CoCreateInstance(CLSID_CRMMediaByteStreamHandler) failed.\n");
        return 1;
    }
    SafeRelease(bsh);

    IMFTransform* mft = nullptr;
    if (FAILED(CoCreateInstance(CLSID_CRMVideoDecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft))))
    {
        std::fprintf(stderr, "CoCreateInstance(CLSID_CRMVideoDecoderMFT) failed.\n");
        return 1;
    }
    SafeRelease(mft);

    MFT_REGISTER_TYPE_INFO inType{MFMediaType_Video, MFVideoFormat_CCRX};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const HRESULT enumHr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_DECODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inType,
        nullptr,
        &activates,
        &count);
    bool foundMft = false;
    if (SUCCEEDED(enumHr) && activates)
    {
        for (UINT32 i = 0; i < count; ++i)
        {
            GUID clsid = GUID_NULL;
            if (SUCCEEDED(activates[i]->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &clsid)) &&
                clsid == CLSID_CRMVideoDecoderMFT)
            {
                foundMft = true;
            }
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
    }
    if (!foundMft)
    {
        std::fprintf(stderr, "MFTEnumEx did not discover registered CLSID_CRMVideoDecoderMFT (count=%u, hr=0x%08X).\n", count, enumHr);
        return 1;
    }

    std::printf("Registered HKCR COM & MFTEnumEx check OK (PropertyHandler + MediaSource + VideoDecoder MFT)\n");
    return 0;
}

DWORD WINAPI PlaybackWorkerProc(LPVOID param)
{
    auto* args = static_cast<PlaybackJobArgs*>(param);
    ComInitGuard com;
    args->hr = RunSessionPlaybackPipeline(*args);
    return SUCCEEDED(args->hr) ? 0 : 1;
}

void PrintUsage()
{
    std::printf(
        "Usage:\n"
        "  test_mf_playback.exe --contract [<CRMThumbnailProvider.dll>]\n"
        "  test_mf_playback.exe --com-check\n"
        "  test_mf_playback.exe <clip.CRM> --source-dll <CRMMediaSource.dll> --decoder-dll <CRMVideoDecoder.dll> [--frames N] [--seek-ms MS] [--low-stack]\n"
        "  test_mf_playback.exe <clip.CRM> --com [--frames N] [--seek-ms MS] [--low-stack]\n");
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 2 && wcscmp(argv[1], L"--contract") == 0)
    {
        ComInitGuard com;
        return RunContractChecks(argc >= 3 ? argv[2] : nullptr);
    }
    if (argc == 2 && wcscmp(argv[1], L"--com-check") == 0)
    {
        ComInitGuard com;
        return RunRegisteredComCheck();
    }
    if (argc < 3)
    {
        PrintUsage();
        return 2;
    }

    std::wstring absCrmPath;
    try
    {
        absCrmPath = std::filesystem::weakly_canonical(std::filesystem::absolute(argv[1])).wstring();
    }
    catch (...)
    {
        absCrmPath = argv[1];
    }

    PlaybackJobArgs job{};
    job.crmPath = absCrmPath.c_str();
    bool lowStack = false;

    for (int i = 2; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--com") == 0)
        {
            job.useCom = true;
        }
        else if (wcscmp(argv[i], L"--source-dll") == 0 && i + 1 < argc)
        {
            job.sourceDll = argv[++i];
        }
        else if (wcscmp(argv[i], L"--decoder-dll") == 0 && i + 1 < argc)
        {
            job.decoderDll = argv[++i];
        }
        else if (wcscmp(argv[i], L"--frames") == 0 && i + 1 < argc)
        {
            const int n = _wtoi(argv[++i]);
            if (n > 0)
                job.targetFrames = static_cast<uint32_t>(n);
        }
        else if (wcscmp(argv[i], L"--seek-ms") == 0 && i + 1 < argc)
        {
            job.seekMs = _wtoi64(argv[++i]);
        }
        else if (wcscmp(argv[i], L"--low-stack") == 0)
        {
            lowStack = true;
        }
        else
        {
            PrintUsage();
            return 2;
        }
    }

    if (!job.useCom && (!job.sourceDll || !job.decoderDll))
    {
        PrintUsage();
        return 2;
    }

    if (!lowStack)
    {
        PlaybackWorkerProc(&job);
    }
    else
    {
        constexpr DWORD kStackReserveFlag = 0x00010000;
        HANDLE hThread = CreateThread(
            nullptr,
            256u * 1024u,
            &PlaybackWorkerProc,
            &job,
            kStackReserveFlag,
            nullptr);
        if (!hThread)
        {
            std::fprintf(stderr, "CreateThread failed: %lu\n", GetLastError());
            return 1;
        }
        WaitForSingleObject(hThread, INFINITE);
        CloseHandle(hThread);
    }

    return SUCCEEDED(job.hr) ? 0 : 1;
}
