#include "CrmMediaSource.h"
#include "CrmColorEngine.h"
#include "Guid.h"
#include "MfByteStreamWrapper.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace
{
constexpr uint32_t kAudioPacketFrames = 4096u; // ~85.33 ms @ 48 kHz (keeps seeks minimal)

int64_t SamplesTo100ns(uint64_t sampleCount, uint32_t sampleRate)
{
    if (sampleRate == 0 || sampleCount == 0)
        return 0;
    const uint64_t whole = sampleCount / sampleRate;
    const uint64_t rem = sampleCount % sampleRate;
    return static_cast<int64_t>(whole * 10000000ULL + (rem * 10000000ULL) / sampleRate);
}

HRESULT BuildVideoStreamDescriptor(const CrmContainerInfo& info, IMFStreamDescriptor** ppDesc)
{
    *ppDesc = nullptr;
    const auto& v = info.video;
    if (!v.present || v.width == 0 || v.height == 0)
        return E_FAIL;

    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;

    hr = mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr))
        hr = mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_CCRX);
    if (SUCCEEDED(hr))
        hr = MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, v.width, v.height);
    if (SUCCEEDED(hr) && v.fpsNum > 0 && v.fpsDen > 0)
        hr = MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, v.fpsNum, v.fpsDen);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    if (SUCCEEDED(hr) && v.rawWidth > 0 && v.rawHeight > 0)
        hr = MFSetAttributeSize(mt, CRM_MT_RAW_SIZE, v.rawWidth, v.rawHeight);
    if (SUCCEEDED(hr) && !v.cmp1Box.empty())
        hr = mt->SetBlob(CRM_MT_CMP1_BOX, v.cmp1Box.data(), static_cast<UINT32>(v.cmp1Box.size()));
    if (SUCCEEDED(hr) && !v.iad1Box.empty())
        hr = mt->SetBlob(CRM_MT_IAD1_BOX, v.iad1Box.data(), static_cast<UINT32>(v.iad1Box.size()));
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(CRM_MT_GAMMA_ID, info.gamma.customGammaId);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(CRM_MT_GAMMA_FLAGS, info.gamma.customGammaFlags);
    if (SUCCEEDED(hr))
    {
        const DWORD rawMode = ReadCrmCodecTuningDword(L"LogLutMode", 0u);
        const auto reqMode = (rawMode <= 2u)
                                 ? static_cast<CrmLogLutMode>(rawMode)
                                 : CrmLogLutMode::Authentic;
        bool hasValidCube = false;
        if (reqMode == CrmLogLutMode::CustomCube)
        {
            const std::wstring cubePath = ReadCrmCodecTuningString(L"CustomCubeLutPath");
            if (!cubePath.empty())
            {
                auto cube = std::make_unique<CrmCubeLut>();
                std::wstring cubeErr;
                hasValidCube = LoadCubeLutFromFile(cubePath, *cube, cubeErr);
            }
        }
        const CrmResolvedColorPolicy pol = ResolveColorPolicy(
            info.gamma.customGammaId,
            info.gamma.customGammaFlags,
            reqMode,
            hasValidCube,
            false);
        ApplyColorSignalingToMediaType(mt, pol.signaling, true);
    }
    if (SUCCEEDED(hr) && !v.singleFrameTemplate.empty())
    {
        hr = mt->SetBlob(
            CRM_MT_CRX_TEMPLATE,
            v.singleFrameTemplate.data(),
            static_cast<UINT32>(v.singleFrameTemplate.size()));
        if (SUCCEEDED(hr))
        {
            const UINT64 packedPatch =
                (static_cast<UINT64>(v.templateStszSizeOffset) << 32) |
                static_cast<UINT64>(v.templateMdatSizeOffset);
            hr = mt->SetUINT64(CRM_MT_CRX_PATCH_OFFSETS, packedPatch);
        }
    }

    IMFStreamDescriptor* sd = nullptr;
    if (SUCCEEDED(hr))
        hr = MFCreateStreamDescriptor(0, 1, &mt, &sd);
    if (SUCCEEDED(hr))
    {
        IMFMediaTypeHandler* handler = nullptr;
        if (SUCCEEDED(sd->GetMediaTypeHandler(&handler)))
        {
            hr = handler->SetCurrentMediaType(mt);
            handler->Release();
        }
    }

    mt->Release();
    if (SUCCEEDED(hr))
        *ppDesc = sd;
    else if (sd)
        sd->Release();
    return hr;
}

HRESULT BuildAudioStreamDescriptor(const CrmAudioOutputSpec& spec, IMFStreamDescriptor** ppDesc)
{
    *ppDesc = nullptr;
    if (!spec.valid)
        return E_INVALIDARG;

    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;

    const UINT32 avgBytes = spec.sampleRate * static_cast<UINT32>(spec.bytesPerFrame);
    hr = mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr))
        hr = mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, spec.channels);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, spec.sampleRate);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, spec.bitsPerSample);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_AUDIO_VALID_BITS_PER_SAMPLE, spec.bitsPerSample);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, spec.bytesPerFrame);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, avgBytes);
    if (SUCCEEDED(hr))
        hr = mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);

    IMFStreamDescriptor* sd = nullptr;
    if (SUCCEEDED(hr))
        hr = MFCreateStreamDescriptor(1, 1, &mt, &sd);
    if (SUCCEEDED(hr))
    {
        IMFMediaTypeHandler* handler = nullptr;
        if (SUCCEEDED(sd->GetMediaTypeHandler(&handler)))
        {
            hr = handler->SetCurrentMediaType(mt);
            handler->Release();
        }
    }

    mt->Release();
    if (SUCCEEDED(hr))
        *ppDesc = sd;
    else if (sd)
        sd->Release();
    return hr;
}
} // namespace

// ---------------------------------------------------------------------------
// CrmMediaStream
// ---------------------------------------------------------------------------

CrmMediaStream::CrmMediaStream(
    CrmMediaSource* owner,
    IMFStreamDescriptor* streamDesc,
    bool isAudio,
    CrmAudioOutputSpec audioSpec)
    : owner_(owner),
      streamDesc_(streamDesc),
      isAudio_(isAudio),
      audioSpec_(std::move(audioSpec))
{
    if (owner_)
        owner_->AddRef();
    if (streamDesc_)
        streamDesc_->AddRef();
}

CrmMediaStream::~CrmMediaStream()
{
    if (eventQueue_)
        eventQueue_->Release();
    if (streamDesc_)
        streamDesc_->Release();
    if (owner_)
        owner_->Release();
}

HRESULT CrmMediaStream::Initialize()
{
    return MFCreateEventQueue(&eventQueue_);
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;
    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator || riid == IID_IMFMediaStream)
    {
        *ppvObject = static_cast<IMFMediaStream*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmMediaStream::AddRef() { return ++refCount_; }

ULONG STDMETHODCALLTYPE CrmMediaStream::Release()
{
    const ULONG rem = --refCount_;
    if (rem == 0)
        delete this;
    return rem;
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent)
{
    IMFMediaEventQueue* queue = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_)
            return MF_E_SHUTDOWN;
        queue = eventQueue_;
        if (queue)
            queue->AddRef();
    }
    if (!queue)
        return E_UNEXPECTED;
    const HRESULT hr = queue->GetEvent(dwFlags, ppEvent);
    queue->Release();
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->BeginGetEvent(pCallback, punkState);
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->EndGetEvent(pResult, ppEvent);
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::QueueEvent(
    MediaEventType met,
    REFGUID guidExtendedType,
    HRESULT hrStatus,
    const PROPVARIANT* pvValue)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue);
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::GetMediaSource(IMFMediaSource** ppMediaSource)
{
    if (!ppMediaSource)
        return E_POINTER;
    *ppMediaSource = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_ || !owner_)
        return MF_E_SHUTDOWN;
    *ppMediaSource = owner_;
    owner_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::GetStreamDescriptor(IMFStreamDescriptor** ppStreamDescriptor)
{
    if (!ppStreamDescriptor)
        return E_POINTER;
    *ppStreamDescriptor = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    *ppStreamDescriptor = streamDesc_;
    streamDesc_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmMediaStream::RequestSample(IUnknown* pToken)
{
    CrmMediaSource* ownerRef = nullptr;
    uint64_t frameIdx = 0;
    uint64_t audioSample = 0;
    bool isAudio = false;
    CrmAudioOutputSpec audioSpec{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_)
            return MF_E_SHUTDOWN;
        if (!isSelected_)
            return MF_E_INVALIDREQUEST;
        if (eosReached_)
            return MF_E_END_OF_STREAM;

        ownerRef = owner_;
        if (!ownerRef)
            return MF_E_SHUTDOWN;
        ownerRef->AddRef();
        isAudio = isAudio_;
        frameIdx = nextVideoFrame_;
        audioSample = nextAudioSample_;
        audioSpec = audioSpec_;
    }

    IMFSample* sample = nullptr;
    HRESULT hr = S_OK;
    uint32_t audioFramesDelivered = 0;

    if (!isAudio)
        hr = ownerRef->DeliverVideoSample(frameIdx, &sample);
    else
        hr = ownerRef->DeliverAudioSample(audioSpec, audioSample, kAudioPacketFrames, &sample, audioFramesDelivered);

    bool emitEos = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_)
        {
            if (sample)
                sample->Release();
            ownerRef->Release();
            return MF_E_SHUTDOWN;
        }

        if (hr == MF_E_END_OF_STREAM || (SUCCEEDED(hr) && !sample))
        {
            eosReached_ = true;
            emitEos = true;
        }
        else if (SUCCEEDED(hr) && sample)
        {
            if (pToken)
                sample->SetUnknown(MFSampleExtension_Token, pToken);

            if (!isAudio)
                nextVideoFrame_ = frameIdx + 1;
            else
                nextAudioSample_ = audioSample + audioFramesDelivered;

            PROPVARIANT varSample{};
            varSample.vt = VT_UNKNOWN;
            varSample.punkVal = sample;
            hr = eventQueue_->QueueEventParamVar(MEMediaSample, GUID_NULL, S_OK, &varSample);
        }
    }

    if (sample)
        sample->Release();

    if (emitEos)
    {
        QueueEvent(MEEndOfStream, GUID_NULL, S_OK, nullptr);
        ownerRef->CheckEndOfPresentation();
        hr = S_OK;
    }

    ownerRef->Release();
    return hr;
}

HRESULT CrmMediaStream::NotifyStartOrSeek(
    bool isSeek,
    const PROPVARIANT* varStart,
    uint64_t videoFrameIdx,
    uint64_t audioSampleIdx)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    eosReached_ = false;
    nextVideoFrame_ = videoFrameIdx;
    nextAudioSample_ = audioSampleIdx;
    return eventQueue_->QueueEventParamVar(
        isSeek ? MEStreamSeeked : MEStreamStarted, GUID_NULL, S_OK, varStart);
}

HRESULT CrmMediaStream::NotifyPause()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->QueueEventParamVar(MEStreamPaused, GUID_NULL, S_OK, nullptr);
}

HRESULT CrmMediaStream::NotifyStop()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    eosReached_ = false;
    return eventQueue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

void CrmMediaStream::ShutdownStream()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return;
    isShutdown_ = true;
    if (eventQueue_)
        eventQueue_->Shutdown();
    if (owner_)
    {
        owner_->Release();
        owner_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// CrmMediaSource
// ---------------------------------------------------------------------------

CrmMediaSource::CrmMediaSource(std::shared_ptr<CrmDemuxer> demuxer)
    : demuxer_(std::move(demuxer))
{
    MediaSourceModuleAddRef();
}

CrmMediaSource::~CrmMediaSource()
{
    for (CrmMediaStream* s : streams_)
    {
        if (s)
            s->Release();
    }
    streams_.clear();
    if (presDesc_)
        presDesc_->Release();
    if (eventQueue_)
        eventQueue_->Release();
    MediaSourceModuleRelease();
}

HRESULT CrmMediaSource::Initialize()
{
    if (!demuxer_ || !demuxer_->IsOpen())
        return E_INVALIDARG;

    HRESULT hr = MFCreateEventQueue(&eventQueue_);
    if (FAILED(hr))
        return hr;

    const auto& info = demuxer_->Info();
    std::vector<IMFStreamDescriptor*> descs;

    IMFStreamDescriptor* videoDesc = nullptr;
    hr = BuildVideoStreamDescriptor(info, &videoDesc);
    if (FAILED(hr))
        return hr;
    descs.push_back(videoDesc);

    auto* videoStream = new (std::nothrow) CrmMediaStream(this, videoDesc, false, {});
    if (!videoStream || FAILED(videoStream->Initialize()))
    {
        if (videoStream)
            videoStream->Release();
        videoDesc->Release();
        return E_OUTOFMEMORY;
    }
    streams_.push_back(videoStream);

    const DWORD chMode = ReadCrmCodecTuningDword(L"AudioChannelMode", 2u);
    preferredAudioChannels_ = (chMode == 4u) ? 4u : 2u;

    const CrmAudioOutputSpec audioSpec = demuxer_->BuildAudioOutputSpec(preferredAudioChannels_);
    if (audioSpec.valid)
    {
        IMFStreamDescriptor* audioDesc = nullptr;
        if (SUCCEEDED(BuildAudioStreamDescriptor(audioSpec, &audioDesc)))
        {
            auto* audioStream = new (std::nothrow) CrmMediaStream(this, audioDesc, true, audioSpec);
            if (audioStream && SUCCEEDED(audioStream->Initialize()))
            {
                descs.push_back(audioDesc);
                streams_.push_back(audioStream);
            }
            else
            {
                if (audioStream)
                    audioStream->Release();
                audioDesc->Release();
            }
        }
    }

    hr = MFCreatePresentationDescriptor(static_cast<DWORD>(descs.size()), descs.data(), &presDesc_);
    if (SUCCEEDED(hr))
    {
        for (DWORD i = 0; i < static_cast<DWORD>(descs.size()); ++i)
            presDesc_->SelectStream(i);
        const UINT64 dur = static_cast<UINT64>((std::max<int64_t>)(0, info.video.duration100ns > 0 ? info.video.duration100ns : info.duration100ns));
        if (dur > 0)
            presDesc_->SetUINT64(MF_PD_DURATION, dur);
    }

    for (IMFStreamDescriptor* sd : descs)
        sd->Release();
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;
    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator || riid == IID_IMFMediaSource)
    {
        *ppvObject = static_cast<IMFMediaSource*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IMFRateControl)
    {
        *ppvObject = static_cast<IMFRateControl*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmMediaSource::AddRef() { return ++refCount_; }

ULONG STDMETHODCALLTYPE CrmMediaSource::Release()
{
    const ULONG rem = --refCount_;
    if (rem == 0)
        delete this;
    return rem;
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent)
{
    IMFMediaEventQueue* queue = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_)
            return MF_E_SHUTDOWN;
        queue = eventQueue_;
        if (queue)
            queue->AddRef();
    }
    if (!queue)
        return E_UNEXPECTED;
    const HRESULT hr = queue->GetEvent(dwFlags, ppEvent);
    queue->Release();
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->BeginGetEvent(pCallback, punkState);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->EndGetEvent(pResult, ppEvent);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::QueueEvent(
    MediaEventType met,
    REFGUID guidExtendedType,
    HRESULT hrStatus,
    const PROPVARIANT* pvValue)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    return eventQueue_->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::GetCharacteristics(DWORD* pdwCharacteristics)
{
    if (!pdwCharacteristics)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    *pdwCharacteristics = MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::CreatePresentationDescriptor(IMFPresentationDescriptor** ppPresentationDescriptor)
{
    if (!ppPresentationDescriptor)
        return E_POINTER;
    *ppPresentationDescriptor = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    if (!presDesc_)
        return E_UNEXPECTED;
    return presDesc_->Clone(ppPresentationDescriptor);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::Start(
    IMFPresentationDescriptor* pPresentationDescriptor,
    const GUID* pguidTimeFormat,
    const PROPVARIANT* pvarStartPosition)
{
    if (!pPresentationDescriptor || !pvarStartPosition)
        return E_INVALIDARG;
    if (pguidTimeFormat && *pguidTimeFormat != GUID_NULL)
        return MF_E_UNSUPPORTED_TIME_FORMAT;
    if (pvarStartPosition->vt != VT_EMPTY && pvarStartPosition->vt != VT_I8)
        return MF_E_UNSUPPORTED_TIME_FORMAT;

    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;

    const bool hasSeekPos = (pvarStartPosition->vt == VT_I8);
    const bool isSeek = hasSeekPos && (state_ == State::Started || state_ == State::Paused);

    if (hasSeekPos)
    {
        const auto audioSpec = demuxer_->BuildAudioOutputSpec(preferredAudioChannels_);
        const CrmSeekResult sr = demuxer_->Seek100ns(pvarStartPosition->hVal.QuadPart, &audioSpec);
        currentVideoFrame_ = sr.videoFrameIndex;
        currentAudioSample_ = sr.audioSampleIndex;
    }
    else if (state_ == State::Stopped)
    {
        currentVideoFrame_ = 0;
        currentAudioSample_ = 0;
    }

    PROPVARIANT actualVar{};
    PropVariantInit(&actualVar);
    actualVar.vt = VT_I8;
    if (!demuxer_->Info().video.frames.empty() && currentVideoFrame_ < demuxer_->Info().video.frames.size())
        actualVar.hVal.QuadPart = demuxer_->Info().video.frames[currentVideoFrame_].pts100ns;
    else
        actualVar.hVal.QuadPart = 0;

    DWORD sdCount = 0;
    pPresentationDescriptor->GetStreamDescriptorCount(&sdCount);
    for (DWORD i = 0; i < sdCount; ++i)
    {
        BOOL selected = FALSE;
        IMFStreamDescriptor* sd = nullptr;
        if (FAILED(pPresentationDescriptor->GetStreamDescriptorByIndex(i, &selected, &sd)))
            continue;
        DWORD id = 0;
        sd->GetStreamIdentifier(&id);
        sd->Release();

        if (id < streams_.size())
        {
            CrmMediaStream* stream = streams_[id];
            stream->SetSelected(selected != FALSE);
            if (selected)
            {
                const bool firstSelect = !streamEverSelected_[id];
                streamEverSelected_[id] = true;
                PROPVARIANT varStream{};
                varStream.vt = VT_UNKNOWN;
                varStream.punkVal = static_cast<IMFMediaStream*>(stream);
                eventQueue_->QueueEventParamVar(
                    firstSelect ? MENewStream : MEUpdatedStream, GUID_NULL, S_OK, &varStream);

                stream->NotifyStartOrSeek(isSeek, &actualVar, currentVideoFrame_, currentAudioSample_);
            }
        }
    }

    state_ = State::Started;
    return eventQueue_->QueueEventParamVar(
        isSeek ? MESourceSeeked : MESourceStarted, GUID_NULL, S_OK, &actualVar);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::Stop()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    state_ = State::Stopped;
    currentVideoFrame_ = 0;
    currentAudioSample_ = 0;
    for (CrmMediaStream* s : streams_)
    {
        if (s && s->IsSelected())
            s->NotifyStop();
    }
    return eventQueue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::Pause()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    if (state_ != State::Started)
        return MF_E_INVALID_STATE_TRANSITION;
    state_ = State::Paused;
    for (CrmMediaStream* s : streams_)
    {
        if (s && s->IsSelected())
            s->NotifyPause();
    }
    return eventQueue_->QueueEventParamVar(MESourcePaused, GUID_NULL, S_OK, nullptr);
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::Shutdown()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return S_OK;
    isShutdown_ = true;
    for (CrmMediaStream* s : streams_)
    {
        if (s)
            s->ShutdownStream();
    }
    if (demuxer_)
        demuxer_->Close();
    if (eventQueue_)
        eventQueue_->Shutdown();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::SetRate(BOOL fThin, float flRate)
{
    if (fThin)
        return MF_E_THINNING_UNSUPPORTED;
    if (flRate != 1.0f && flRate != 0.0f)
        return MF_E_UNSUPPORTED_RATE;
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    playbackRate_ = flRate;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmMediaSource::GetRate(BOOL* pfThin, float* pflRate)
{
    if (!pflRate)
        return E_POINTER;
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return MF_E_SHUTDOWN;
    if (pfThin)
        *pfThin = FALSE;
    *pflRate = playbackRate_;
    return S_OK;
}

HRESULT CrmMediaSource::DeliverVideoSample(uint64_t frameIndex, IMFSample** ppSample)
{
    *ppSample = nullptr;
    std::shared_ptr<CrmDemuxer> demuxer;
    uint32_t frameSize = 0;
    int64_t pts100ns = 0;
    int64_t dur100ns = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_ || !demuxer_)
            return MF_E_SHUTDOWN;
        const auto& frames = demuxer_->Info().video.frames;
        if (frameIndex >= frames.size())
            return MF_E_END_OF_STREAM;
        frameSize = frames[frameIndex].size;
        pts100ns = frames[frameIndex].pts100ns;
        dur100ns = frames[frameIndex].duration100ns;
        demuxer = demuxer_;
    }

    if (frameSize == 0)
        return E_FAIL;

    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = MFCreateMemoryBuffer(static_cast<DWORD>(frameSize), &buf);
    if (FAILED(hr))
        return hr;

    BYTE* dst = nullptr;
    hr = buf->Lock(&dst, nullptr, nullptr);
    if (SUCCEEDED(hr))
    {
        // Zero-copy read directly into locked IMFMediaBuffer without holding CrmMediaSource::mutex_
        hr = demuxer->ReadVideoFrameIntoBuffer(static_cast<size_t>(frameIndex), dst, frameSize);
        buf->Unlock();
        if (SUCCEEDED(hr))
            buf->SetCurrentLength(static_cast<DWORD>(frameSize));
        else if (hr == E_ABORT)
            hr = MF_E_SHUTDOWN;
    }

    IMFSample* sample = nullptr;
    if (SUCCEEDED(hr))
        hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr))
    {
        hr = sample->AddBuffer(buf);
        if (SUCCEEDED(hr))
        {
            sample->SetSampleTime(pts100ns);
            sample->SetSampleDuration(dur100ns);
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            std::lock_guard<std::mutex> lock(mutex_);
            if (!isShutdown_)
                currentVideoFrame_ = frameIndex + 1;
            *ppSample = sample;
            sample = nullptr;
        }
    }

    if (sample)
        sample->Release();
    buf->Release();
    return hr;
}

HRESULT CrmMediaSource::DeliverAudioSample(
    const CrmAudioOutputSpec& spec,
    uint64_t startSample,
    uint32_t maxFrames,
    IMFSample** ppSample,
    uint32_t& outFrames)
{
    *ppSample = nullptr;
    outFrames = 0;
    std::shared_ptr<CrmDemuxer> demuxer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_ || !demuxer_)
            return MF_E_SHUTDOWN;
        if (!spec.valid || startSample >= spec.totalFrames)
            return MF_E_END_OF_STREAM;
        demuxer = demuxer_;
    }

    std::vector<uint8_t> pcm;
    HRESULT hr = demuxer->ReadSynchronizedPcmFrames(spec, startSample, maxFrames, pcm, outFrames);
    if (hr == E_ABORT)
        return MF_E_SHUTDOWN;
    if (FAILED(hr) || outFrames == 0 || pcm.empty())
        return (SUCCEEDED(hr) && outFrames == 0) ? MF_E_END_OF_STREAM : E_FAIL;

    IMFMediaBuffer* buf = nullptr;
    hr = MFCreateMemoryBuffer(static_cast<DWORD>(pcm.size()), &buf);
    if (FAILED(hr))
        return hr;

    BYTE* dst = nullptr;
    hr = buf->Lock(&dst, nullptr, nullptr);
    if (SUCCEEDED(hr))
    {
        std::memcpy(dst, pcm.data(), pcm.size());
        buf->Unlock();
        buf->SetCurrentLength(static_cast<DWORD>(pcm.size()));
    }

    IMFSample* sample = nullptr;
    if (SUCCEEDED(hr))
        hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr))
    {
        hr = sample->AddBuffer(buf);
        if (SUCCEEDED(hr))
        {
            sample->SetSampleTime(SamplesTo100ns(startSample, spec.sampleRate));
            sample->SetSampleDuration(SamplesTo100ns(outFrames, spec.sampleRate));
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            std::lock_guard<std::mutex> lock(mutex_);
            if (!isShutdown_)
                currentAudioSample_ = startSample + outFrames;
            *ppSample = sample;
            sample = nullptr;
        }
    }

    if (sample)
        sample->Release();
    buf->Release();
    return hr;
}

void CrmMediaSource::CheckEndOfPresentation()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (isShutdown_)
        return;

    for (const CrmMediaStream* s : streams_)
    {
        if (s && s->IsSelected() && !s->IsEndOfStream())
            return;
    }
    eventQueue_->QueueEventParamVar(MEEndOfPresentation, GUID_NULL, S_OK, nullptr);
}

// ---------------------------------------------------------------------------
// CrmByteStreamHandler
// ---------------------------------------------------------------------------

CrmByteStreamHandler::CrmByteStreamHandler()
{
    MediaSourceModuleAddRef();
}

CrmByteStreamHandler::~CrmByteStreamHandler()
{
    MediaSourceModuleRelease();
}

HRESULT STDMETHODCALLTYPE CrmByteStreamHandler::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;
    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IMFByteStreamHandler)
    {
        *ppvObject = static_cast<IMFByteStreamHandler*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmByteStreamHandler::AddRef() { return ++refCount_; }

ULONG STDMETHODCALLTYPE CrmByteStreamHandler::Release()
{
    const ULONG rem = --refCount_;
    if (rem == 0)
        delete this;
    return rem;
}

HRESULT STDMETHODCALLTYPE CrmByteStreamHandler::BeginCreateObject(
    IMFByteStream* pByteStream,
    LPCWSTR,
    DWORD dwFlags,
    IPropertyStore*,
    IUnknown** ppIUnknownCancelCookie,
    IMFAsyncCallback* pCallback,
    IUnknown* punkState)
{
    if (ppIUnknownCancelCookie)
        *ppIUnknownCancelCookie = nullptr;
    if (!pByteStream || !pCallback)
        return E_POINTER;
    if ((dwFlags & MF_RESOLUTION_MEDIASOURCE) == 0 && dwFlags != 0)
        return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;

    DWORD caps = 0;
    if (FAILED(pByteStream->GetCapabilities(&caps)) ||
        (caps & MFBYTESTREAM_IS_READABLE) == 0 ||
        (caps & MFBYTESTREAM_IS_SEEKABLE) == 0)
    {
        return MF_E_BYTESTREAM_NOT_SEEKABLE;
    }

    auto* streamAdapter = new (std::nothrow) MfByteStreamAsIStream(pByteStream);
    if (!streamAdapter)
        return E_OUTOFMEMORY;

    // Strict .CRM ftypcrx probe first so non-CRM containers are rejected immediately.
    uint8_t header[16]{};
    LARGE_INTEGER zero{};
    if (FAILED(streamAdapter->Seek(zero, STREAM_SEEK_SET, nullptr)) ||
        !crm::isobmff::ReadExactStream(streamAdapter, header, 16) ||
        crm::isobmff::ReadBE32(header) < 16 ||
        std::memcmp(header + 4, "ftypcrx ", 8) != 0)
    {
        streamAdapter->Release();
        return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
    }

    auto demuxer = std::make_shared<CrmDemuxer>();
    HRESULT hr = demuxer->Open(streamAdapter);
    streamAdapter->Release();
    if (FAILED(hr))
        return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;

    auto* source = new (std::nothrow) CrmMediaSource(std::move(demuxer));
    if (!source)
        return E_OUTOFMEMORY;

    hr = source->Initialize();
    if (FAILED(hr))
    {
        source->Release();
        return hr;
    }

    IMFAsyncResult* result = nullptr;
    hr = MFCreateAsyncResult(static_cast<IMFMediaSource*>(source), pCallback, punkState, &result);
    source->Release();
    if (FAILED(hr))
        return hr;

    hr = MFInvokeCallback(result);
    result->Release();
    return hr;
}

HRESULT STDMETHODCALLTYPE CrmByteStreamHandler::EndCreateObject(
    IMFAsyncResult* pResult,
    MF_OBJECT_TYPE* pObjectType,
    IUnknown** ppObject)
{
    if (!pResult || !pObjectType || !ppObject)
        return E_POINTER;
    *pObjectType = MF_OBJECT_INVALID;
    *ppObject = nullptr;

    IUnknown* obj = nullptr;
    const HRESULT hr = pResult->GetObject(&obj);
    if (FAILED(hr))
        return hr;

    *pObjectType = MF_OBJECT_MEDIASOURCE;
    *ppObject = obj;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmByteStreamHandler::CancelObjectCreation(IUnknown*)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmByteStreamHandler::GetMaxNumberOfBytesRequiredForResolution(QWORD* pqwBytes)
{
    if (!pqwBytes)
        return E_POINTER;
    *pqwBytes = 64;
    return S_OK;
}
