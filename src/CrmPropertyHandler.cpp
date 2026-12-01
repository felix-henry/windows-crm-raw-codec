#include "CrmPropertyHandler.h"
#include "CrmDemuxer.h"

#include <propkey.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <string>

namespace
{
std::wstring AsciiToWide(const std::string& s)
{
    if (s.empty())
        return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0)
    {
        std::wstring fallback;
        fallback.reserve(s.size());
        for (unsigned char ch : s)
            fallback.push_back(static_cast<wchar_t>(ch));
        return fallback;
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

PROPVARIANT MakeUInt32Prop(uint32_t value)
{
    PROPVARIANT pv{};
    PropVariantInit(&pv);
    pv.vt = VT_UI4;
    pv.ulVal = value;
    return pv;
}

PROPVARIANT MakeUInt64Prop(uint64_t value)
{
    PROPVARIANT pv{};
    PropVariantInit(&pv);
    pv.vt = VT_UI8;
    pv.uhVal.QuadPart = value;
    return pv;
}

bool MakeStringProp(const std::wstring& value, PROPVARIANT& outPv)
{
    PropVariantInit(&outPv);
    const size_t bytes = (value.size() + 1) * sizeof(wchar_t);
    auto* buf = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
    if (!buf)
        return false;
    std::memcpy(buf, value.c_str(), bytes);
    outPv.vt = VT_LPWSTR;
    outPv.pwszVal = buf;
    return true;
}

std::wstring BuildVideoCompressionString(const crm::isobmff::Cmt3GammaInfo& gamma)
{
    const std::wstring qual = AsciiToWide(gamma.QualityLabel());
    const std::wstring profile = AsciiToWide(gamma.GammaLabel());

    std::wstring detail;
    if (!qual.empty())
        detail += qual;
    if (!profile.empty() && profile != L"Unknown")
    {
        if (!detail.empty())
            detail += L" · ";
        detail += profile;
    }
    if (detail.empty())
        return L"Canon Cinema RAW Light";
    return L"Canon Cinema RAW Light (" + detail + L")";
}

std::wstring BuildSummaryComment(
    const crm::isobmff::Cmt3GammaInfo& gamma,
    uint32_t audioChannels,
    uint32_t sampleRate,
    uint32_t bitsPerSample)
{
    std::vector<std::wstring> parts;
    const std::wstring qual = AsciiToWide(gamma.QualityLabel());
    if (!qual.empty())
        parts.push_back(qual);

    const std::wstring profile = AsciiToWide(gamma.GammaLabel());
    if (!profile.empty() && profile != L"Unknown")
        parts.push_back(profile);

    if (audioChannels > 0 && sampleRate > 0)
    {
        const double khz = static_cast<double>(sampleRate) / 1000.0;
        wchar_t audioBuf[96]{};
        if (bitsPerSample > 0)
        {
            std::swprintf(
                audioBuf,
                std::size(audioBuf),
                L"%u-ch %.0f kHz %u-bit PCM",
                audioChannels,
                khz,
                bitsPerSample);
        }
        else
        {
            std::swprintf(audioBuf, std::size(audioBuf), L"%u-ch %.0f kHz PCM", audioChannels, khz);
        }
        parts.emplace_back(audioBuf);
    }

    std::wstring out;
    for (size_t i = 0; i < parts.size(); ++i)
    {
        if (i > 0)
            out += L" | ";
        out += parts[i];
    }
    return out;
}
} // namespace

CrmPropertyHandler::CrmPropertyHandler()
{
    ModuleAddRef();
}

CrmPropertyHandler::~CrmPropertyHandler()
{
    std::lock_guard<std::mutex> lock(mutex_);
    ClearPropertiesLocked();
    ModuleRelease();
}

void CrmPropertyHandler::ClearPropertiesLocked()
{
    for (auto& entry : properties_)
        PropVariantClear(&entry.value);
    properties_.clear();
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;

    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IInitializeWithStream)
    {
        *ppvObject = static_cast<IInitializeWithStream*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IPropertyStore)
    {
        *ppvObject = static_cast<IPropertyStore*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IPropertyStoreCapabilities)
    {
        *ppvObject = static_cast<IPropertyStoreCapabilities*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmPropertyHandler::AddRef()
{
    return ++refCount_;
}

ULONG STDMETHODCALLTYPE CrmPropertyHandler::Release()
{
    const ULONG remaining = --refCount_;
    if (remaining == 0)
        delete this;
    return remaining;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::Initialize(IStream* pstream, DWORD /*grfMode*/)
{
    if (!pstream)
        return E_INVALIDARG;

    auto demuxer = std::make_unique<CrmDemuxer>();
    const HRESULT openHr = demuxer->Open(pstream);
    if (FAILED(openHr))
        return openHr;

    const CrmContainerInfo& info = demuxer->Info();
    std::vector<PropertyEntry> parsed;
    parsed.reserve(16);

    auto addProp = [&](REFPROPERTYKEY key, PROPVARIANT&& pv) {
        PropertyEntry entry;
        entry.key = key;
        entry.value = pv;
        parsed.push_back(entry);
    };
    auto addStr = [&](REFPROPERTYKEY key, const std::wstring& txt) {
        if (txt.empty())
            return;
        PROPVARIANT pv{};
        if (MakeStringProp(txt, pv))
            addProp(key, std::move(pv));
    };

    const int64_t dur100ns = (info.duration100ns > 0) ? info.duration100ns : info.video.duration100ns;
    if (dur100ns > 0)
        addProp(PKEY_Media_Duration, MakeUInt64Prop(static_cast<uint64_t>(dur100ns)));

    const uint32_t width = (info.video.width > 0) ? info.video.width : info.video.rawWidth;
    const uint32_t height = (info.video.height > 0) ? info.video.height : info.video.rawHeight;
    if (width > 0)
        addProp(PKEY_Video_FrameWidth, MakeUInt32Prop(width));
    if (height > 0)
        addProp(PKEY_Video_FrameHeight, MakeUInt32Prop(height));

    if (info.video.fpsNum > 0 && info.video.fpsDen > 0)
    {
        const double millifps = (static_cast<double>(info.video.fpsNum) * 1000.0) /
                                static_cast<double>(info.video.fpsDen);
        if (millifps > 0.5 && millifps <= static_cast<double>(UINT32_MAX))
            addProp(PKEY_Video_FrameRate, MakeUInt32Prop(static_cast<uint32_t>(std::llround(millifps))));
    }

    addStr(PKEY_Video_Compression, BuildVideoCompressionString(info.gamma));

    uint64_t videoBitrate = 0;
    if (info.video.totalBytes > 0 && dur100ns > 0)
    {
        const double bps = (static_cast<double>(info.video.totalBytes) * 8.0 * 10000000.0) /
                           static_cast<double>(dur100ns);
        if (bps > 1.0)
        {
            videoBitrate = static_cast<uint64_t>(std::llround(bps));
            addProp(
                PKEY_Video_EncodingBitrate,
                MakeUInt32Prop(static_cast<uint32_t>((std::min<uint64_t>)(videoBitrate, UINT32_MAX))));
        }
    }

    uint32_t totalAudioChannels = 0;
    uint32_t audioSampleRate = 0;
    uint32_t audioBitsPerSample = 0;
    for (const auto& trk : info.audioTracks)
    {
        if (trk.totalSamples == 0 || trk.sampleRate == 0)
            continue;
        totalAudioChannels += (trk.channels > 0) ? trk.channels : 1u;
        if (audioSampleRate == 0)
            audioSampleRate = trk.sampleRate;
        if (audioBitsPerSample == 0)
            audioBitsPerSample = trk.bitsPerSample;
    }

    uint64_t audioBitrate = 0;
    if (totalAudioChannels > 0)
    {
        addProp(PKEY_Audio_ChannelCount, MakeUInt32Prop(totalAudioChannels));
        if (audioSampleRate > 0)
            addProp(PKEY_Audio_SampleRate, MakeUInt32Prop(audioSampleRate));
        if (audioBitsPerSample > 0)
            addProp(PKEY_Audio_SampleSize, MakeUInt32Prop(audioBitsPerSample));
        if (audioSampleRate > 0 && audioBitsPerSample > 0)
        {
            audioBitrate = static_cast<uint64_t>(totalAudioChannels) * audioSampleRate * audioBitsPerSample;
            addProp(
                PKEY_Audio_EncodingBitrate,
                MakeUInt32Prop(static_cast<uint32_t>((std::min<uint64_t>)(audioBitrate, UINT32_MAX))));
        }
    }

    if (videoBitrate > 0 || audioBitrate > 0)
    {
        const uint64_t totalBitrate = videoBitrate + audioBitrate;
        addProp(
            PKEY_Video_TotalBitrate,
            MakeUInt32Prop(static_cast<uint32_t>((std::min<uint64_t>)(totalBitrate, UINT32_MAX))));
    }
    else if (info.fileSize > 0 && dur100ns > 0)
    {
        const double totalBps = (static_cast<double>(info.fileSize) * 8.0 * 10000000.0) /
                                static_cast<double>(dur100ns);
        if (totalBps > 1.0)
        {
            const uint64_t clamped = (std::min<uint64_t>)(static_cast<uint64_t>(std::llround(totalBps)), UINT32_MAX);
            addProp(PKEY_Video_TotalBitrate, MakeUInt32Prop(static_cast<uint32_t>(clamped)));
        }
    }

    std::wstring make = AsciiToWide(info.gamma.cameraMake);
    if (make.empty() && info.isFtypCrx)
        make = L"Canon";
    addStr(PKEY_Photo_CameraManufacturer, make);

    const std::wstring model = AsciiToWide(info.gamma.cameraModel);
    addStr(PKEY_Photo_CameraModel, model);

    const std::wstring comment = BuildSummaryComment(
        info.gamma, totalAudioChannels, audioSampleRate, audioBitsPerSample);
    addStr(PKEY_Comment, comment);

    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_)
    {
        for (auto& e : parsed)
            PropVariantClear(&e.value);
        return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
    }

    properties_ = std::move(parsed);
    initialized_ = true;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::GetCount(DWORD* cProps)
{
    if (!cProps)
        return E_POINTER;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_)
    {
        *cProps = 0;
        return E_UNEXPECTED;
    }

    *cProps = static_cast<DWORD>(properties_.size());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::GetAt(DWORD iProp, PROPERTYKEY* pkey)
{
    if (!pkey)
        return E_POINTER;

    *pkey = {};
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_)
        return E_UNEXPECTED;
    if (iProp >= properties_.size())
        return E_INVALIDARG;

    *pkey = properties_[iProp].key;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::GetValue(REFPROPERTYKEY key, PROPVARIANT* pv)
{
    if (!pv)
        return E_POINTER;

    PropVariantInit(pv);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_)
        return E_UNEXPECTED;

    for (const auto& entry : properties_)
    {
        if (IsEqualPropertyKey(entry.key, key))
            return PropVariantCopy(pv, &entry.value);
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::SetValue(REFPROPERTYKEY /*key*/, REFPROPVARIANT /*propvar*/)
{
    return STG_E_ACCESSDENIED;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::Commit()
{
    return STG_E_ACCESSDENIED;
}

HRESULT STDMETHODCALLTYPE CrmPropertyHandler::IsPropertyWritable(REFPROPERTYKEY /*key*/)
{
    return S_FALSE;
}
