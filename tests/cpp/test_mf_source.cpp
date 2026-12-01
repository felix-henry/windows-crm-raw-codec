#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <shlwapi.h>

#include "../../src/ComUtil.h"
#include "../../src/CrmDemuxer.h"
#include "../../src/Guid.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace
{
using FnDllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
using FnDllCanUnloadNow = HRESULT(STDAPICALLTYPE*)();

void AppendBE16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void AppendBE32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void AppendBE64(std::vector<uint8_t>& out, uint64_t v)
{
    AppendBE32(out, static_cast<uint32_t>(v >> 32));
    AppendBE32(out, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

std::vector<uint8_t> MakeBox(const char type[4], const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> b;
    b.reserve(8 + payload.size());
    AppendBE32(b, static_cast<uint32_t>(8 + payload.size()));
    b.insert(b.end(), type, type + 4);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}

void AppendBox(std::vector<uint8_t>& out, const std::vector<uint8_t>& box)
{
    out.insert(out.end(), box.begin(), box.end());
}

std::vector<uint8_t> BuildMvhd(uint32_t timescale, uint32_t duration)
{
    std::vector<uint8_t> p(100, 0);
    // version=0, flags=0 (4B), create/mod (8B), timescale @+12, duration @+16
    p[12] = static_cast<uint8_t>((timescale >> 24) & 0xFF);
    p[13] = static_cast<uint8_t>((timescale >> 16) & 0xFF);
    p[14] = static_cast<uint8_t>((timescale >> 8) & 0xFF);
    p[15] = static_cast<uint8_t>(timescale & 0xFF);
    p[16] = static_cast<uint8_t>((duration >> 24) & 0xFF);
    p[17] = static_cast<uint8_t>((duration >> 16) & 0xFF);
    p[18] = static_cast<uint8_t>((duration >> 8) & 0xFF);
    p[19] = static_cast<uint8_t>(duration & 0xFF);
    return MakeBox("mvhd", p);
}

std::vector<uint8_t> BuildTkhd(uint32_t trackId, uint32_t duration)
{
    std::vector<uint8_t> p(84, 0);
    p[3] = 3; // enabled | in_movie
    p[12] = static_cast<uint8_t>((trackId >> 24) & 0xFF);
    p[13] = static_cast<uint8_t>((trackId >> 16) & 0xFF);
    p[14] = static_cast<uint8_t>((trackId >> 8) & 0xFF);
    p[15] = static_cast<uint8_t>(trackId & 0xFF);
    p[20] = static_cast<uint8_t>((duration >> 24) & 0xFF);
    p[21] = static_cast<uint8_t>((duration >> 16) & 0xFF);
    p[22] = static_cast<uint8_t>((duration >> 8) & 0xFF);
    p[23] = static_cast<uint8_t>(duration & 0xFF);
    return MakeBox("tkhd", p);
}

std::vector<uint8_t> BuildMdhd(uint32_t timescale, uint32_t duration)
{
    std::vector<uint8_t> p(24, 0);
    p[12] = static_cast<uint8_t>((timescale >> 24) & 0xFF);
    p[13] = static_cast<uint8_t>((timescale >> 16) & 0xFF);
    p[14] = static_cast<uint8_t>((timescale >> 8) & 0xFF);
    p[15] = static_cast<uint8_t>(timescale & 0xFF);
    p[16] = static_cast<uint8_t>((duration >> 24) & 0xFF);
    p[17] = static_cast<uint8_t>((duration >> 16) & 0xFF);
    p[18] = static_cast<uint8_t>((duration >> 8) & 0xFF);
    p[19] = static_cast<uint8_t>(duration & 0xFF);
    return MakeBox("mdhd", p);
}

std::vector<uint8_t> BuildHdlr(const char sub[4])
{
    std::vector<uint8_t> p(24, 0);
    std::memcpy(p.data() + 8, sub, 4);
    return MakeBox("hdlr", p);
}

std::vector<uint8_t> BuildStts(const std::vector<std::pair<uint32_t, uint32_t>>& runs)
{
    std::vector<uint8_t> p;
    AppendBE32(p, 0);
    AppendBE32(p, static_cast<uint32_t>(runs.size()));
    for (const auto& r : runs)
    {
        AppendBE32(p, r.first);
        AppendBE32(p, r.second);
    }
    return MakeBox("stts", p);
}

std::vector<uint8_t> BuildStsc(const std::vector<std::pair<uint32_t, uint32_t>>& runs)
{
    std::vector<uint8_t> p;
    AppendBE32(p, 0);
    AppendBE32(p, static_cast<uint32_t>(runs.size()));
    for (const auto& r : runs)
    {
        AppendBE32(p, r.first);
        AppendBE32(p, r.second);
        AppendBE32(p, 1);
    }
    return MakeBox("stsc", p);
}

std::vector<uint8_t> BuildStsz(uint32_t constSz, uint32_t count, const std::vector<uint32_t>& varSizes)
{
    std::vector<uint8_t> p;
    AppendBE32(p, 0);
    AppendBE32(p, constSz);
    AppendBE32(p, count);
    if (constSz == 0)
    {
        for (uint32_t s : varSizes)
            AppendBE32(p, s);
    }
    return MakeBox("stsz", p);
}

std::vector<uint8_t> BuildCo64(const std::vector<uint64_t>& offsets)
{
    std::vector<uint8_t> p;
    AppendBE32(p, 0);
    AppendBE32(p, static_cast<uint32_t>(offsets.size()));
    for (uint64_t off : offsets)
        AppendBE64(p, off);
    return MakeBox("co64", p);
}

std::vector<uint8_t> BuildStsdSingle(const std::vector<uint8_t>& entry)
{
    std::vector<uint8_t> p;
    AppendBE32(p, 0);
    AppendBE32(p, 1);
    AppendBox(p, entry);
    return MakeBox("stsd", p);
}

std::vector<uint8_t> WrapTrack(
    uint32_t id,
    uint32_t ts,
    uint32_t dur,
    const char hdlrSub[4],
    const std::vector<uint8_t>& stblPayload)
{
    std::vector<uint8_t> minf;
    AppendBox(minf, MakeBox("stbl", stblPayload));
    std::vector<uint8_t> mdia;
    AppendBox(mdia, BuildMdhd(ts, dur));
    AppendBox(mdia, BuildHdlr(hdlrSub));
    AppendBox(mdia, MakeBox("minf", minf));
    std::vector<uint8_t> trak;
    AppendBox(trak, BuildTkhd(id, dur));
    AppendBox(trak, MakeBox("mdia", mdia));
    return MakeBox("trak", trak);
}

// Builds a valid multi-track synthetic .CRM (ftyp -> mdat -> moov) exercising:
// - CRAW 16x16 video (2 frames: 16B & 20B @ 25fps) + CMT3 CLog2 (0x19)
// - 2 x in24 mono BE audio tracks split across 2 chunks (2000 + 3000 = 5000 samples > 4096 packet)
// - tmcd timecode + variable-size CTMD metadata (12B & 16B)
std::vector<uint8_t> BuildSyntheticMultiChunkCrm()
{
    std::vector<uint8_t> ftypPayload;
    ftypPayload.insert(ftypPayload.end(), {'c', 'r', 'x', ' '});
    AppendBE32(ftypPayload, 0);
    ftypPayload.insert(ftypPayload.end(), {'c', 'r', 'x', ' ', 'i', 's', 'o', 'm'});
    const std::vector<uint8_t> ftypBox = MakeBox("ftyp", ftypPayload);

    // Prepare mdat payload and remember relative offsets
    std::vector<uint8_t> mdatPayload;
    const size_t relVid0 = mdatPayload.size();
    mdatPayload.insert(mdatPayload.end(), 16, 0xAA);
    mdatPayload.insert(mdatPayload.end(), 20, 0xBB);

    const size_t relAud0Chunk0 = mdatPayload.size();
    for (int i = 0; i < 2000; ++i)
    {
        mdatPayload.push_back(0x11);
        mdatPayload.push_back(0x22);
        mdatPayload.push_back(0x33);
    }
    const size_t relAud0Chunk1 = mdatPayload.size();
    for (int i = 0; i < 3000; ++i)
    {
        mdatPayload.push_back(0x11);
        mdatPayload.push_back(0x22);
        mdatPayload.push_back(0x33);
    }

    const size_t relAud1Chunk0 = mdatPayload.size();
    for (int i = 0; i < 2000; ++i)
    {
        mdatPayload.push_back(0xAA);
        mdatPayload.push_back(0xBB);
        mdatPayload.push_back(0xCC);
    }
    const size_t relAud1Chunk1 = mdatPayload.size();
    for (int i = 0; i < 3000; ++i)
    {
        mdatPayload.push_back(0xAA);
        mdatPayload.push_back(0xBB);
        mdatPayload.push_back(0xCC);
    }

    const size_t relTc = mdatPayload.size();
    AppendBE32(mdatPayload, 92779u); // 01:01:51:04 @ 25fps

    const size_t relMeta0 = mdatPayload.size();
    mdatPayload.insert(mdatPayload.end(), 12, 0x5A);
    const size_t relMeta1 = mdatPayload.size();
    mdatPayload.insert(mdatPayload.end(), 16, 0xA5);

    const std::vector<uint8_t> mdatBox = MakeBox("mdat", mdatPayload);
    const uint64_t mdatPayloadBase = ftypBox.size() + 8ULL;

    // Build CRAW sample entry (86B VisualSampleEntry tail + CMP1)
    std::vector<uint8_t> crawPayload(78, 0);
    crawPayload[7] = 1;
    crawPayload[24] = 0;
    crawPayload[25] = 16; // width = 16
    crawPayload[26] = 0;
    crawPayload[27] = 16; // height = 16
    std::vector<uint8_t> cmp1Payload(16, 0);
    cmp1Payload[11] = 16; // rawWidth = 16
    cmp1Payload[15] = 16; // rawHeight = 16
    AppendBox(crawPayload, MakeBox("CMP1", cmp1Payload));
    const std::vector<uint8_t> crawEntry = MakeBox("CRAW", crawPayload);

    // Video stbl
    std::vector<uint8_t> vidStbl;
    AppendBox(vidStbl, BuildStsdSingle(crawEntry));
    AppendBox(vidStbl, BuildStts({{2, 1000}}));
    AppendBox(vidStbl, BuildStsc({{1, 2}}));
    AppendBox(vidStbl, BuildStsz(0, 2, {16, 20}));
    AppendBox(vidStbl, BuildCo64({mdatPayloadBase + relVid0}));

    // Build in24 sample entry (28B payload = 36B box)
    auto makeIn24Entry = []() {
        std::vector<uint8_t> p(28, 0);
        p[7] = 1;
        p[17] = 1;  // 1 channel
        p[19] = 24; // 24 bits
        p[24] = 0xBB;
        p[25] = 0x80; // 48000 Hz
        return MakeBox("in24", p);
    };

    auto makeAudTrack = [&](uint32_t id, size_t relC0, size_t relC1) {
        std::vector<uint8_t> stbl;
        AppendBox(stbl, BuildStsdSingle(makeIn24Entry()));
        AppendBox(stbl, BuildStts({{5000, 1}}));
        AppendBox(stbl, BuildStsc({{1, 2000}, {2, 3000}}));
        AppendBox(stbl, BuildStsz(3, 5000, {}));
        AppendBox(stbl, BuildCo64({mdatPayloadBase + relC0, mdatPayloadBase + relC1}));
        return WrapTrack(id, 48000, 5000, "soun", stbl);
    };

    // Timecode track
    std::vector<uint8_t> tmcdPayload(26, 0);
    tmcdPayload[23] = 250; // frameDuration
    tmcdPayload[24] = 25;  // numberOfFrames = 25fps
    std::vector<uint8_t> tcStbl;
    AppendBox(tcStbl, BuildStsdSingle(MakeBox("tmcd", tmcdPayload)));
    AppendBox(tcStbl, BuildStts({{2, 1000}}));
    AppendBox(tcStbl, BuildStsc({{1, 1}}));
    AppendBox(tcStbl, BuildStsz(4, 2, {}));
    AppendBox(tcStbl, BuildCo64({mdatPayloadBase + relTc, mdatPayloadBase + relTc}));

    // Variable-size CTMD track (sample 0=12B, sample 1=16B)
    std::vector<uint8_t> ctmdStbl;
    AppendBox(ctmdStbl, BuildStsdSingle(MakeBox("CTMD", std::vector<uint8_t>(16, 0))));
    AppendBox(ctmdStbl, BuildStts({{2, 1000}}));
    AppendBox(ctmdStbl, BuildStsc({{1, 2}}));
    AppendBox(ctmdStbl, BuildStsz(0, 2, {12, 16}));
    AppendBox(ctmdStbl, BuildCo64({mdatPayloadBase + relMeta0}));

    // CMT3 TIFF (II*\0, 1 tag 0x4032 = [0, 0x19] CLog2)
    std::vector<uint8_t> cmt3;
    cmt3.insert(cmt3.end(), {'I', 'I', 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00});
    cmt3.push_back(1);
    cmt3.push_back(0); // 1 IFD entry
    // Tag 0x4032 LE, type LONG (4), count 2, valOff 26
    cmt3.insert(cmt3.end(), {0x32, 0x40, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00, 26, 0x00, 0x00, 0x00});
    cmt3.insert(cmt3.end(), {0, 0, 0, 0}); // next IFD = 0
    cmt3.insert(cmt3.end(), {0, 0, 0, 0, 0x19, 0x00, 0x00, 0x00}); // [0, 0x19]

    std::vector<uint8_t> moovPayload;
    AppendBox(moovPayload, MakeBox("CMT3", cmt3));
    AppendBox(moovPayload, BuildMvhd(25000, 2000));
    AppendBox(moovPayload, WrapTrack(1, 25000, 2000, "vide", vidStbl));
    AppendBox(moovPayload, makeAudTrack(2, relAud0Chunk0, relAud0Chunk1));
    AppendBox(moovPayload, makeAudTrack(3, relAud1Chunk0, relAud1Chunk1));
    AppendBox(moovPayload, WrapTrack(4, 25000, 2000, "tmcd", tcStbl));
    AppendBox(moovPayload, WrapTrack(5, 25000, 2000, "meta", ctmdStbl));

    std::vector<uint8_t> file = ftypBox;
    AppendBox(file, mdatBox);
    AppendBox(file, MakeBox("moov", moovPayload));
    (void)relMeta1;
    return file;
}

struct SyncHandlerCallback final : public IMFAsyncCallback
{
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_INVALIDARG;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IMFAsyncCallback)
        {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG r = --refs;
        if (r == 0)
            delete this;
        return static_cast<ULONG>(r);
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD* pdwFlags, DWORD* pdwQueue) override
    {
        if (pdwFlags)
            *pdwFlags = 0;
        if (pdwQueue)
            *pdwQueue = MFASYNC_CALLBACK_QUEUE_STANDARD;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* pAsyncResult) override
    {
        result = pAsyncResult;
        if (result)
            result->AddRef();
        if (doneEvent)
            SetEvent(doneEvent);
        return S_OK;
    }

    LONG refs = 1;
    HANDLE doneEvent = nullptr;
    IMFAsyncResult* result = nullptr;
};

HRESULT OpenSourceViaHandler(
    IMFByteStreamHandler* handler,
    IMFByteStream* mfStream,
    IMFMediaSource** ppSource)
{
    *ppSource = nullptr;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev)
        return E_OUTOFMEMORY;

    auto* cb = new SyncHandlerCallback();
    cb->doneEvent = ev;

    HRESULT hr = handler->BeginCreateObject(
        mfStream, L"clip.crm", MF_RESOLUTION_MEDIASOURCE, nullptr, nullptr, cb, nullptr);
    if (SUCCEEDED(hr))
    {
        if (WaitForSingleObject(ev, 5000) == WAIT_OBJECT_0 && cb->result)
        {
            MF_OBJECT_TYPE objType = MF_OBJECT_INVALID;
            IUnknown* unk = nullptr;
            hr = handler->EndCreateObject(cb->result, &objType, &unk);
            if (SUCCEEDED(hr) && objType == MF_OBJECT_MEDIASOURCE && unk)
            {
                hr = unk->QueryInterface(IID_PPV_ARGS(ppSource));
                unk->Release();
            }
            cb->result->Release();
            cb->result = nullptr;
        }
        else
        {
            hr = E_FAIL;
        }
    }

    cb->Release();
    CloseHandle(ev);
    return hr;
}

HRESULT CreateByteStreamFromBytes(const uint8_t* data, size_t size, IMFByteStream** ppByteStream)
{
    *ppByteStream = nullptr;
    IStream* mem = SHCreateMemStream(data, static_cast<UINT>(size));
    if (!mem)
        return E_OUTOFMEMORY;
    const HRESULT hr = MFCreateMFByteStreamOnStream(mem, ppByteStream);
    mem->Release();
    return hr;
}

HRESULT CreateByteStreamFromFile(const wchar_t* path, IMFByteStream** ppByteStream)
{
    *ppByteStream = nullptr;
    IStream* st = nullptr;
    HRESULT hr = SHCreateStreamOnFileEx(
        path, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &st);
    if (FAILED(hr) || !st)
        return hr;
    hr = MFCreateMFByteStreamOnStream(st, ppByteStream);
    st->Release();
    return hr;
}

bool DrainSourceEventUntil(IMFMediaSource* source, MediaEventType targetMet)
{
    for (int i = 0; i < 32; ++i)
    {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(source->GetEvent(0, &ev)) || !ev)
            return false;
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        ev->Release();
        if (met == targetMet)
            return true;
    }
    return false;
}

bool CollectStartedStreams(IMFMediaSource* source, std::vector<IMFMediaStream*>& outStreams)
{
    outStreams.clear();
    bool gotStarted = false;
    for (int i = 0; i < 16; ++i)
    {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(source->GetEvent(0, &ev)) || !ev)
            return false;
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        if (met == MENewStream || met == MEUpdatedStream)
        {
            PROPVARIANT pv{};
            PropVariantInit(&pv);
            if (SUCCEEDED(ev->GetValue(&pv)) && pv.vt == VT_UNKNOWN && pv.punkVal)
            {
                IMFMediaStream* ms = nullptr;
                if (SUCCEEDED(pv.punkVal->QueryInterface(IID_PPV_ARGS(&ms))) && ms)
                    outStreams.push_back(ms);
            }
            PropVariantClear(&pv);
        }
        else if (met == MESourceStarted || met == MESourceSeeked)
        {
            gotStarted = true;
            ev->Release();
            break;
        }
        ev->Release();
    }
    return gotStarted;
}

bool DrainStreamSampleOrEos(
    IMFMediaStream* stream,
    bool& outIsEos,
    LONGLONG& outPts,
    DWORD& outBytes,
    std::vector<uint8_t>* outCopyBytes = nullptr)
{
    outIsEos = false;
    outPts = -1;
    outBytes = 0;
    if (outCopyBytes)
        outCopyBytes->clear();

    for (int i = 0; i < 16; ++i)
    {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(stream->GetEvent(0, &ev)) || !ev)
            return false;
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        if (met == MEEndOfStream)
        {
            outIsEos = true;
            ev->Release();
            return true;
        }
        if (met == MEMediaSample)
        {
            PROPVARIANT pv{};
            PropVariantInit(&pv);
            bool ok = false;
            if (SUCCEEDED(ev->GetValue(&pv)) && pv.vt == VT_UNKNOWN && pv.punkVal)
            {
                IMFSample* samp = nullptr;
                if (SUCCEEDED(pv.punkVal->QueryInterface(IID_PPV_ARGS(&samp))) && samp)
                {
                    samp->GetSampleTime(&outPts);
                    samp->GetTotalLength(&outBytes);
                    ok = (outBytes > 0);
                    if (ok && outCopyBytes)
                    {
                        IMFMediaBuffer* buf = nullptr;
                        if (SUCCEEDED(samp->ConvertToContiguousBuffer(&buf)) && buf)
                        {
                            BYTE* ptr = nullptr;
                            DWORD len = 0;
                            if (SUCCEEDED(buf->Lock(&ptr, nullptr, &len)) && ptr && len == outBytes)
                            {
                                outCopyBytes->assign(ptr, ptr + len);
                                buf->Unlock();
                            }
                            buf->Release();
                        }
                    }
                    samp->Release();
                }
            }
            PropVariantClear(&pv);
            ev->Release();
            return ok;
        }
        ev->Release();
    }
    return false;
}

void FlushStreamControlEvents(IMFMediaStream* stream)
{
    IMFMediaEvent* ev = nullptr;
    while (SUCCEEDED(stream->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) && ev)
        ev->Release();
}

struct RejectWorkerArgs
{
    IMFByteStreamHandler* handler = nullptr;
    const uint8_t* payload = nullptr;
    size_t len = 0;
    HRESULT hr = S_OK;
};

DWORD WINAPI RunRejectWorker(LPVOID param)
{
    auto* a = static_cast<RejectWorkerArgs*>(param);
    ComInitGuard comGuard;
    IMFByteStream* bs = nullptr;
    if (FAILED(CreateByteStreamFromBytes(a->payload, a->len, &bs)) || !bs)
    {
        a->hr = E_FAIL;
        return 1;
    }
    IMFMediaSource* src = nullptr;
    a->hr = OpenSourceViaHandler(a->handler, bs, &src);
    if (src)
    {
        src->Shutdown();
        src->Release();
    }
    bs->Release();
    return 0;
}

struct SyntheticPositiveWorkerArgs
{
    IMFByteStreamHandler* handler = nullptr;
    const uint8_t* crmBytes = nullptr;
    size_t crmLen = 0;
    int failures = 0;
};

DWORD WINAPI RunSyntheticPositiveWorker(LPVOID param)
{
    auto* a = static_cast<SyntheticPositiveWorkerArgs*>(param);
    ComInitGuard comGuard;

    // 1. Direct CrmDemuxer check (variable CTMD + tmcd + multi-chunk in24)
    IStream* memStream = SHCreateMemStream(a->crmBytes, static_cast<UINT>(a->crmLen));
    auto demuxer = std::make_unique<CrmDemuxer>();
    if (!memStream || FAILED(demuxer->Open(memStream)))
    {
        std::fprintf(stderr, "Synthetic CrmDemuxer::Open failed\n");
        ++a->failures;
    }
    else
    {
        const auto& ci = demuxer->Info();
        std::vector<uint8_t> m0, m1;
        if (!ci.timecode.present || ci.timecode.formattedStart != "01:01:51:04" ||
            FAILED(demuxer->ReadMetadataFramePayload(0, m0)) || m0.size() != 12 || m0[0] != 0x5A ||
            FAILED(demuxer->ReadMetadataFramePayload(1, m1)) || m1.size() != 16 || m1[0] != 0xA5)
        {
            std::fprintf(stderr, "Synthetic tmcd/variable-CTMD check failed\n");
            ++a->failures;
        }
        const auto audSpec2 = demuxer->BuildAudioOutputSpec(2);
        const auto audSpec4 = demuxer->BuildAudioOutputSpec(4);
        if (!audSpec2.valid || audSpec2.channels != 2 || audSpec2.bytesPerFrame != 6 ||
            !audSpec4.valid || audSpec4.channels != 2 || audSpec4.bytesPerFrame != 6)
        {
            std::fprintf(stderr, "Synthetic AudioOutputSpec check failed\n");
            ++a->failures;
        }
        demuxer->Close();
    }
    if (memStream)
        memStream->Release();

    // 2. Full COM CRMMediaSource.dll lifecycle on 256 KB stack:
    //    Start -> Video frames -> Audio multi-chunk BE->LE -> MEEndOfStream -> MEEndOfPresentation -> Seek
    IMFByteStream* bs = nullptr;
    IMFMediaSource* source = nullptr;
    IMFPresentationDescriptor* pd = nullptr;
    std::vector<IMFMediaStream*> streams;
    if (FAILED(CreateByteStreamFromBytes(a->crmBytes, a->crmLen, &bs)) ||
        FAILED(OpenSourceViaHandler(a->handler, bs, &source)) ||
        FAILED(source->CreatePresentationDescriptor(&pd)))
    {
        std::fprintf(stderr, "Synthetic CRMMediaSource open failed\n");
        ++a->failures;
    }
    else
    {
        PROPVARIANT startVar{};
        PropVariantInit(&startVar);
        if (FAILED(source->Start(pd, &GUID_NULL, &startVar)) ||
            !CollectStartedStreams(source, streams) || streams.size() != 2)
        {
            std::fprintf(stderr, "Synthetic Start/CollectStartedStreams failed\n");
            ++a->failures;
        }
        PropVariantClear(&startVar);

        if (a->failures == 0)
        {
            // Verify MF color signaling & CMT3 gamma attributes on synthetic CLog2 video stream
            IMFStreamDescriptor* sd0 = nullptr;
            IMFMediaTypeHandler* mth0 = nullptr;
            IMFMediaType* mt0 = nullptr;
            UINT32 gId = 0, primaries = 0, transFn = 0, yuvMat = 0, nomRange = 0;
            if (FAILED(streams[0]->GetStreamDescriptor(&sd0)) || !sd0 ||
                FAILED(sd0->GetMediaTypeHandler(&mth0)) || !mth0 ||
                FAILED(mth0->GetCurrentMediaType(&mt0)) || !mt0 ||
                FAILED(mt0->GetUINT32(CRM_MT_GAMMA_ID, &gId)) || gId != 0x19u ||
                FAILED(mt0->GetUINT32(MF_MT_VIDEO_PRIMARIES, &primaries)) || primaries != MFVideoPrimaries_BT709 ||
                FAILED(mt0->GetUINT32(MF_MT_TRANSFER_FUNCTION, &transFn)) || transFn != MFVideoTransFunc_709 ||
                FAILED(mt0->GetUINT32(MF_MT_YUV_MATRIX, &yuvMat)) || yuvMat != MFVideoTransferMatrix_BT709 ||
                FAILED(mt0->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &nomRange)) || nomRange != MFNominalRange_16_235)
            {
                std::fprintf(stderr, "Synthetic MF video color signaling check failed\n");
                ++a->failures;
            }
            if (mt0)
                mt0->Release();
            if (mth0)
                mth0->Release();
            if (sd0)
                sd0->Release();

            // Drain video frames 0 (16x0xAA), 1 (20x0xBB), then EOS
            bool eos = false;
            LONGLONG pts = -1;
            DWORD bytes = 0;
            std::vector<uint8_t> data;
            if (FAILED(streams[0]->RequestSample(nullptr)) ||
                !DrainStreamSampleOrEos(streams[0], eos, pts, bytes, &data) || eos || bytes != 16 || data[0] != 0xAA ||
                FAILED(streams[0]->RequestSample(nullptr)) ||
                !DrainStreamSampleOrEos(streams[0], eos, pts, bytes, &data) || eos || bytes != 20 || data[19] != 0xBB ||
                FAILED(streams[0]->RequestSample(nullptr)) ||
                !DrainStreamSampleOrEos(streams[0], eos, pts, bytes) || !eos)
            {
                std::fprintf(stderr, "Synthetic video playback/EOS check failed\n");
                ++a->failures;
            }

            // Drain audio across chunk boundary (5000 frames: 4096 + 904), verify BE->LE bytes, then EOS
            uint64_t totalAudioBytes = 0;
            bool audioEos = false;
            for (int iter = 0; iter < 8 && !audioEos; ++iter)
            {
                if (FAILED(streams[1]->RequestSample(nullptr)) ||
                    !DrainStreamSampleOrEos(streams[1], audioEos, pts, bytes, &data))
                {
                    std::fprintf(stderr, "Synthetic audio RequestSample failed\n");
                    ++a->failures;
                    break;
                }
                if (!audioEos)
                {
                    totalAudioBytes += bytes;
                    // Verify BE (11 22 33 | AA BB CC) converted cleanly to LE (33 22 11 | CC BB AA)
                    if (data.size() < 6 ||
                        data[0] != 0x33 || data[1] != 0x22 || data[2] != 0x11 ||
                        data[3] != 0xCC || data[4] != 0xBB || data[5] != 0xAA)
                    {
                        std::fprintf(stderr, "Synthetic audio BE->LE check failed\n");
                        ++a->failures;
                        break;
                    }
                }
            }
            if (!audioEos || totalAudioBytes != 5000ULL * 6ULL)
            {
                std::fprintf(stderr, "Synthetic audio total bytes=%llu eos=%d failed\n",
                             static_cast<unsigned long long>(totalAudioBytes), audioEos ? 1 : 0);
                ++a->failures;
            }
            if (!DrainSourceEventUntil(source, MEEndOfPresentation))
            {
                std::fprintf(stderr, "Synthetic MEEndOfPresentation not emitted\n");
                ++a->failures;
            }

            // Seek to 40 ms -> Frame 1 (20B @ 40.0 ms) + Audio remaining (5000 - 1920 = 3080 frames)
            PROPVARIANT seekVar{};
            PropVariantInit(&seekVar);
            seekVar.vt = VT_I8;
            seekVar.hVal.QuadPart = 400000LL;
            if (FAILED(source->Start(pd, &GUID_NULL, &seekVar)) ||
                !DrainSourceEventUntil(source, MESourceSeeked))
            {
                std::fprintf(stderr, "Synthetic seek failed\n");
                ++a->failures;
            }
            else
            {
                FlushStreamControlEvents(streams[0]);
                FlushStreamControlEvents(streams[1]);
                if (FAILED(streams[0]->RequestSample(nullptr)) ||
                    !DrainStreamSampleOrEos(streams[0], eos, pts, bytes) || eos || bytes != 20 || pts != 400000LL)
                {
                    std::fprintf(stderr, "Synthetic seek video frame verification failed\n");
                    ++a->failures;
                }
            }
            PropVariantClear(&seekVar);
        }
    }

    for (IMFMediaStream* s : streams)
        s->Release();
    if (pd)
        pd->Release();
    if (source)
    {
        source->Stop();
        source->Shutdown();
        source->Release();
    }
    if (bs)
        bs->Release();
    return (a->failures == 0) ? 0 : 1;
}

int RunContractCheck(const wchar_t* dllPath)
{
    ComInitGuard comGuard;
    if (FAILED(MFStartup(MF_VERSION)))
    {
        std::fprintf(stderr, "MFStartup failed\n");
        return 1;
    }

    HMODULE mod = LoadLibraryW(dllPath);
    if (!mod)
    {
        std::fwprintf(stderr, L"LoadLibraryW failed for %s (%lu)\n", dllPath, GetLastError());
        MFShutdown();
        return 1;
    }

    auto fnGetClass = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    auto fnCanUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(mod, "DllCanUnloadNow"));
    if (!fnGetClass || !fnCanUnload)
    {
        std::fprintf(stderr, "Missing COM exports on CRMMediaSource.dll\n");
        FreeLibrary(mod);
        MFShutdown();
        return 1;
    }

    IClassFactory* factory = nullptr;
    if (FAILED(fnGetClass(CLSID_CRMMediaByteStreamHandler, IID_IClassFactory, reinterpret_cast<void**>(&factory))) || !factory)
    {
        std::fprintf(stderr, "DllGetClassObject(CLSID_CRMMediaByteStreamHandler) failed\n");
        FreeLibrary(mod);
        MFShutdown();
        return 1;
    }

    IMFByteStreamHandler* handler = nullptr;
    if (FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&handler))) || !handler)
    {
        std::fprintf(stderr, "CreateInstance(IMFByteStreamHandler) failed\n");
        factory->Release();
        FreeLibrary(mod);
        MFShutdown();
        return 1;
    }

    QWORD minBytes = 0;
    int failures = 0;
    if (FAILED(handler->GetMaxNumberOfBytesRequiredForResolution(&minBytes)) || minBytes == 0)
    {
        std::fprintf(stderr, "GetMaxNumberOfBytesRequiredForResolution failed\n");
        ++failures;
    }

    // 1. 4 x 256 KB low-stack threads reject MP4 / truncated / corrupt CRX streams cleanly
    static const uint8_t kMp4Payload[] = {
        0x00, 0x00, 0x00, 0x18, 'f', 't', 'y', 'p', 'm', 'p', '4', '2',
        0x00, 0x00, 0x00, 0x00, 'm', 'p', '4', '2', 'i', 's', 'o', 'm'};
    static const uint8_t kCr3OnlyPayload[] = {
        0x00, 0x00, 0x00, 0x18, 'f', 't', 'y', 'p', 'c', 'r', 'x', ' ',
        0x00, 0x00, 0x00, 0x00, 'c', 'r', 'x', ' ', 'i', 's', 'o', 'm'};
    static const uint8_t kTruncatedPayload[] = {0x00, 0x00, 0x00, 0x04, 'f', 't', 'y', 'p'};
    static const uint8_t kGarbagePayload[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F'};

    const uint8_t* payloads[4] = {kMp4Payload, kCr3OnlyPayload, kTruncatedPayload, kGarbagePayload};
    const size_t lengths[4] = {sizeof(kMp4Payload), sizeof(kCr3OnlyPayload), sizeof(kTruncatedPayload), sizeof(kGarbagePayload)};

    RejectWorkerArgs workers[4]{};
    HANDLE threads[4]{};
    constexpr DWORD kStackSizeParamIsReservation = 0x00010000;
    for (int i = 0; i < 4; ++i)
    {
        workers[i].handler = handler;
        workers[i].payload = payloads[i];
        workers[i].len = lengths[i];
        threads[i] = CreateThread(nullptr, 256 * 1024, &RunRejectWorker, &workers[i], kStackSizeParamIsReservation, nullptr);
    }
    WaitForMultipleObjects(4, threads, TRUE, INFINITE);
    for (int i = 0; i < 4; ++i)
    {
        CloseHandle(threads[i]);
        if (workers[i].hr != MF_E_UNSUPPORTED_BYTESTREAM_TYPE)
        {
            std::fprintf(stderr, "Reject check %d returned unexpected hr=0x%08X\n", i, workers[i].hr);
            ++failures;
        }
    }

    // 2. Synthetic positive end-to-end CRM test (works in CI without private .CRM clips) on 256 KB stack
    const std::vector<uint8_t> synthCrm = BuildSyntheticMultiChunkCrm();
    SyntheticPositiveWorkerArgs posArgs{};
    posArgs.handler = handler;
    posArgs.crmBytes = synthCrm.data();
    posArgs.crmLen = synthCrm.size();
    HANDLE posThread = CreateThread(
        nullptr, 256 * 1024, &RunSyntheticPositiveWorker, &posArgs, kStackSizeParamIsReservation, nullptr);
    if (!posThread)
    {
        ++failures;
    }
    else
    {
        WaitForSingleObject(posThread, INFINITE);
        CloseHandle(posThread);
        failures += posArgs.failures;
    }

    handler->Release();
    factory->Release();
    if (fnCanUnload() != S_OK)
    {
        std::fprintf(stderr, "DllCanUnloadNow != S_OK after cleanup\n");
        ++failures;
    }

    FreeLibrary(mod);
    MFShutdown();
    if (failures == 0)
        std::printf("MF ByteStreamHandler contract, synthetic EOS/seek & 4x256KB reject checks: OK\n");
    return (failures == 0) ? 0 : 1;
}

struct MediaTestWorkerArgs
{
    const wchar_t* crmPath = nullptr;
    const wchar_t* dllPath = nullptr;
    int exitCode = 1;
};

DWORD WINAPI RunLiveMediaTestWorker(LPVOID param)
{
    auto* a = static_cast<MediaTestWorkerArgs*>(param);
    ComInitGuard comGuard;
    if (FAILED(MFStartup(MF_VERSION)))
        return 1;

    HMODULE mod = LoadLibraryW(a->dllPath);
    if (!mod)
    {
        MFShutdown();
        return 1;
    }

    auto fnGetClass = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    auto fnCanUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(mod, "DllCanUnloadNow"));
    IClassFactory* factory = nullptr;
    IMFByteStreamHandler* handler = nullptr;
    IMFByteStream* bs = nullptr;
    IMFMediaSource* source = nullptr;
    IMFPresentationDescriptor* pd = nullptr;
    std::vector<IMFMediaStream*> streams;

    bool ok = fnGetClass && fnCanUnload &&
              SUCCEEDED(fnGetClass(CLSID_CRMMediaByteStreamHandler, IID_IClassFactory, reinterpret_cast<void**>(&factory))) &&
              SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&handler))) &&
              SUCCEEDED(CreateByteStreamFromFile(a->crmPath, &bs)) &&
              SUCCEEDED(OpenSourceViaHandler(handler, bs, &source)) &&
              SUCCEEDED(source->CreatePresentationDescriptor(&pd));

    DWORD sdCount = 0;
    UINT64 pdDuration = 0;
    if (ok)
    {
        pd->GetStreamDescriptorCount(&sdCount);
        pd->GetUINT64(MF_PD_DURATION, &pdDuration);
        ok = (sdCount == 2 && pdDuration > 0);
    }

    if (ok)
    {
        PROPVARIANT startVar{};
        PropVariantInit(&startVar);
        ok = SUCCEEDED(source->Start(pd, &GUID_NULL, &startVar)) &&
             CollectStartedStreams(source, streams) &&
             streams.size() == 2;
        PropVariantClear(&startVar);
    }

    LONGLONG vPts0 = -1, aPts0 = -1;
    DWORD vBytes0 = 0, aBytes0 = 0;
    bool vEos0 = false, aEos0 = false;
    if (ok)
    {
        ok = SUCCEEDED(streams[0]->RequestSample(nullptr)) &&
             DrainStreamSampleOrEos(streams[0], vEos0, vPts0, vBytes0) && !vEos0 &&
             SUCCEEDED(streams[1]->RequestSample(nullptr)) &&
             DrainStreamSampleOrEos(streams[1], aEos0, aPts0, aBytes0) && !aEos0;
    }

    // Pause then seek to 1.0 s (10,000,000 * 100ns)
    if (ok)
    {
        PROPVARIANT seekVar{};
        PropVariantInit(&seekVar);
        seekVar.vt = VT_I8;
        seekVar.hVal.QuadPart = 10000000LL;
        ok = SUCCEEDED(source->Pause()) &&
             DrainSourceEventUntil(source, MESourcePaused) &&
             SUCCEEDED(source->Start(pd, &GUID_NULL, &seekVar)) &&
             DrainSourceEventUntil(source, MESourceSeeked);
        PropVariantClear(&seekVar);
    }

    LONGLONG vPtsSeek = -1, aPtsSeek = -1;
    DWORD vBytesSeek = 0, aBytesSeek = 0;
    if (ok)
    {
        FlushStreamControlEvents(streams[0]);
        FlushStreamControlEvents(streams[1]);
        ok = SUCCEEDED(streams[0]->RequestSample(nullptr)) &&
             DrainStreamSampleOrEos(streams[0], vEos0, vPtsSeek, vBytesSeek) && !vEos0 && vPtsSeek >= 9000000LL &&
             SUCCEEDED(streams[1]->RequestSample(nullptr)) &&
             DrainStreamSampleOrEos(streams[1], aEos0, aPtsSeek, aBytesSeek) && !aEos0 && aPtsSeek >= 9000000LL;
    }

    // Seek near end of clip (duration - 120 ms) and drain both streams to MEEndOfStream + MEEndOfPresentation
    if (ok)
    {
        PROPVARIANT tailVar{};
        PropVariantInit(&tailVar);
        tailVar.vt = VT_I8;
        tailVar.hVal.QuadPart = (pdDuration > 1200000ULL) ? static_cast<LONGLONG>(pdDuration - 1200000ULL) : 0LL;
        ok = SUCCEEDED(source->Start(pd, &GUID_NULL, &tailVar)) &&
             DrainSourceEventUntil(source, MESourceSeeked);
        PropVariantClear(&tailVar);

        if (ok)
        {
            FlushStreamControlEvents(streams[0]);
            FlushStreamControlEvents(streams[1]);
            bool vEnd = false, aEnd = false;
            for (int n = 0; n < 32 && !vEnd; ++n)
            {
                LONGLONG p = 0;
                DWORD b = 0;
                if (FAILED(streams[0]->RequestSample(nullptr)) ||
                    !DrainStreamSampleOrEos(streams[0], vEnd, p, b))
                {
                    ok = false;
                    break;
                }
            }
            for (int n = 0; n < 32 && ok && !aEnd; ++n)
            {
                LONGLONG p = 0;
                DWORD b = 0;
                if (FAILED(streams[1]->RequestSample(nullptr)) ||
                    !DrainStreamSampleOrEos(streams[1], aEnd, p, b))
                {
                    ok = false;
                    break;
                }
            }
            ok = ok && vEnd && aEnd && DrainSourceEventUntil(source, MEEndOfPresentation);
        }
    }

    if (ok)
    {
        IMFRateControl* rc = nullptr;
        float rate = 0.0f;
        BOOL thin = TRUE;
        ok = SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&rc))) &&
             SUCCEEDED(rc->SetRate(FALSE, 1.0f)) &&
             SUCCEEDED(rc->GetRate(&thin, &rate)) &&
             rate == 1.0f;
        if (rc)
            rc->Release();
    }

    if (ok)
    {
        std::printf(
            "MF Source OK         : streams=%lu, v0=%luB@%.1fms, a0=%luB@%.1fms | seek@1s -> v=%luB@%.1fms, a=%luB@%.1fms | EOS OK\n",
            sdCount,
            vBytes0, static_cast<double>(vPts0) / 10000.0,
            aBytes0, static_cast<double>(aPts0) / 10000.0,
            vBytesSeek, static_cast<double>(vPtsSeek) / 10000.0,
            aBytesSeek, static_cast<double>(aPtsSeek) / 10000.0);
    }

    for (IMFMediaStream* s : streams)
        s->Release();
    streams.clear();
    if (pd)
        pd->Release();
    if (source)
    {
        source->Stop();
        source->Shutdown();
        source->Release();
    }
    if (bs)
        bs->Release();
    if (handler)
        handler->Release();
    if (factory)
        factory->Release();

    if (ok && fnCanUnload() != S_OK)
    {
        std::fprintf(stderr, "DllCanUnloadNow != S_OK after live test cleanup\n");
        ok = false;
    }

    FreeLibrary(mod);
    MFShutdown();
    a->exitCode = ok ? 0 : 1;
    return a->exitCode;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 3 && wcscmp(argv[1], L"--contract") == 0)
        return RunContractCheck(argv[2]);

    if (argc < 2)
    {
        std::printf("Usage:\n  test_mf_source.exe --contract <CRMMediaSource.dll>\n  test_mf_source.exe <input.CRM> [--dll <CRMMediaSource.dll>] [--low-stack]\n");
        return 2;
    }

    std::wstring dllPath = L"CRMMediaSource.dll";
    bool lowStack = false;
    for (int i = 2; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--dll") == 0 && i + 1 < argc)
            dllPath = argv[++i];
        else if (wcscmp(argv[i], L"--low-stack") == 0)
            lowStack = true;
    }

    MediaTestWorkerArgs args{};
    args.crmPath = argv[1];
    args.dllPath = dllPath.c_str();
    if (lowStack)
    {
        constexpr DWORD kStackSizeParamIsReservation = 0x00010000;
        HANDLE th = CreateThread(nullptr, 256 * 1024, &RunLiveMediaTestWorker, &args, kStackSizeParamIsReservation, nullptr);
        if (!th)
            return 1;
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
        return args.exitCode;
    }
    return static_cast<int>(RunLiveMediaTestWorker(&args));
}
