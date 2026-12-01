#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <propsys.h>
#include <propkey.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include "../../src/ComUtil.h"
#include "../../src/Guid.h"

namespace
{
using FnDllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);

HRESULT SaveHBitmapToPng(HBITMAP hbmp, const wchar_t* outPath)
{
    if (!hbmp || !outPath)
        return E_INVALIDARG;

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
        return hr;

    IWICBitmap* wicBmp = nullptr;
    hr = factory->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapIgnoreAlpha, &wicBmp);

    IWICStream* stream = nullptr;
    if (SUCCEEDED(hr))
        hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr))
        hr = stream->InitializeFromFilename(outPath, GENERIC_WRITE);

    IWICBitmapEncoder* encoder = nullptr;
    if (SUCCEEDED(hr))
        hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr))
        hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);

    IWICBitmapFrameEncode* frame = nullptr;
    if (SUCCEEDED(hr))
        hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr))
        hr = frame->Initialize(nullptr);

    UINT w = 0, h = 0;
    if (SUCCEEDED(hr))
        hr = wicBmp->GetSize(&w, &h);
    if (SUCCEEDED(hr))
        hr = frame->SetSize(w, h);

    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr))
        hr = frame->SetPixelFormat(&fmt);
    if (SUCCEEDED(hr))
        hr = frame->WriteSource(wicBmp, nullptr);
    if (SUCCEEDED(hr))
        hr = frame->Commit();
    if (SUCCEEDED(hr))
        hr = encoder->Commit();

    if (frame)
        frame->Release();
    if (encoder)
        encoder->Release();
    if (stream)
        stream->Release();
    if (wicBmp)
        wicBmp->Release();
    factory->Release();
    return hr;
}

class PreviewStrippedStream final : public IStream
{
public:
    explicit PreviewStrippedStream(IStream* inner) : inner_(inner)
    {
        if (inner_)
        {
            inner_->AddRef();
            STATSTG st{};
            if (SUCCEEDED(inner_->Stat(&st, STATFLAG_NONAME)))
                totalSize_ = st.cbSize.QuadPart;

            constexpr size_t kHeaderWindow = 2u * 1024u * 1024u;
            const ULONG readLen = static_cast<ULONG>((std::min<uint64_t>)(totalSize_, kHeaderWindow));
            if (readLen > 0)
            {
                headerBuf_.resize(readLen);
                LARGE_INTEGER zero{};
                inner_->Seek(zero, STREAM_SEEK_SET, nullptr);
                ULONG got = 0;
                if (SUCCEEDED(inner_->Read(headerBuf_.data(), readLen, &got)))
                    headerBuf_.resize(got);
                else
                    headerBuf_.clear();

                // Scrub PRVW, THMB, and Canon Preview UUID from header window so LibRaw fallback triggers.
                for (size_t i = 0; i + 4 <= headerBuf_.size(); ++i)
                {
                    if (std::memcmp(&headerBuf_[i], "PRVW", 4) == 0 ||
                        std::memcmp(&headerBuf_[i], "THMB", 4) == 0)
                    {
                        std::memcpy(&headerBuf_[i], "XXXX", 4);
                    }
                }
                constexpr BYTE kCanonUuid[16] = {
                    0xEA, 0xF4, 0x2B, 0x5E, 0x1C, 0x98, 0x4B, 0x88,
                    0xB9, 0xFB, 0xB7, 0xDC, 0x40, 0x6E, 0x4D, 0x16};
                for (size_t i = 0; i + 16 <= headerBuf_.size(); ++i)
                {
                    if (std::memcmp(&headerBuf_[i], kCanonUuid, 16) == 0)
                        std::memset(&headerBuf_[i], 0, 16);
                }
            }
        }
    }

    ~PreviewStrippedStream()
    {
        if (inner_)
            inner_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IStream || riid == IID_ISequentialStream)
        {
            *ppv = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refCount_)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG r = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override
    {
        if (pcbRead) *pcbRead = 0;
        if (!pv) return STG_E_INVALIDPOINTER;
        if (cb == 0 || pos_ >= totalSize_) return S_FALSE;

        const ULONG availTotal = static_cast<ULONG>((std::min<uint64_t>)(cb, totalSize_ - pos_));
        ULONG done = 0;
        if (pos_ < headerBuf_.size())
        {
            const ULONG fromHdr = static_cast<ULONG>((std::min<uint64_t>)(availTotal, headerBuf_.size() - pos_));
            std::memcpy(pv, headerBuf_.data() + pos_, fromHdr);
            pos_ += fromHdr;
            done += fromHdr;
        }
        if (done < availTotal && inner_)
        {
            LARGE_INTEGER li{};
            li.QuadPart = static_cast<LONGLONG>(pos_);
            HRESULT hr = inner_->Seek(li, STREAM_SEEK_SET, nullptr);
            ULONG got = 0;
            if (SUCCEEDED(hr))
                hr = inner_->Read(static_cast<BYTE*>(pv) + done, availTotal - done, &got);
            if (FAILED(hr))
                return hr;
            pos_ += got;
            done += got;
        }
        if (pcbRead) *pcbRead = done;
        return (done < cb) ? S_FALSE : S_OK;
    }

    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override
    {
        int64_t base = 0;
        if (dwOrigin == STREAM_SEEK_CUR) base = static_cast<int64_t>(pos_);
        else if (dwOrigin == STREAM_SEEK_END) base = static_cast<int64_t>(totalSize_);
        else if (dwOrigin != STREAM_SEEK_SET) return STG_E_INVALIDFUNCTION;

        const int64_t next = base + dlibMove.QuadPart;
        if (next < 0) return STG_E_INVALIDFUNCTION;
        pos_ = static_cast<uint64_t>(next);
        if (plibNewPosition) plibNewPosition->QuadPart = pos_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD grfStatFlag) override
    {
        if (!pstatstg || !inner_) return E_INVALIDARG;
        return inner_->Stat(pstatstg, grfStatFlag);
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    LONG refCount_ = 1;
    IStream* inner_ = nullptr;
    uint64_t totalSize_ = 0;
    uint64_t pos_ = 0;
    std::vector<BYTE> headerBuf_;
};

struct ThumbJobArgs
{
    const wchar_t* crmPath = nullptr;
    const wchar_t* dllPath = nullptr;
    const wchar_t* outPngPath = nullptr;
    UINT cx = 256;
    bool stripPreview = false;
    HRESULT hr = E_FAIL;
    UINT outW = 0;
    UINT outH = 0;
    WTS_ALPHATYPE alphaType = WTSAT_UNKNOWN;
};

HRESULT RunDirectThumbJob(ThumbJobArgs& args)
{
    HMODULE mod = LoadLibraryW(args.dllPath);
    if (!mod)
        return HRESULT_FROM_WIN32(GetLastError());

    auto fnGetClassObject = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    if (!fnGetClassObject)
    {
        FreeLibrary(mod);
        return E_NOINTERFACE;
    }

    IClassFactory* factory = nullptr;
    HRESULT hr = fnGetClassObject(CLSID_CRMThumbnailProvider, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
    {
        FreeLibrary(mod);
        return FAILED(hr) ? hr : E_FAIL;
    }

    IInitializeWithStream* initStream = nullptr;
    hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&initStream));
    factory->Release();
    if (FAILED(hr) || !initStream)
    {
        FreeLibrary(mod);
        return FAILED(hr) ? hr : E_FAIL;
    }

    IStream* fileStream = nullptr;
    hr = SHCreateStreamOnFileEx(
        args.crmPath, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &fileStream);
    if (SUCCEEDED(hr) && fileStream)
    {
        IStream* targetStream = fileStream;
        if (args.stripPreview)
            targetStream = new PreviewStrippedStream(fileStream);

        hr = initStream->Initialize(targetStream, STGM_READ);
        if (args.stripPreview)
            targetStream->Release();
        fileStream->Release();
    }

    IThumbnailProvider* provider = nullptr;
    if (SUCCEEDED(hr))
        hr = initStream->QueryInterface(IID_PPV_ARGS(&provider));
    initStream->Release();

    HBITMAP hbmp = nullptr;
    if (SUCCEEDED(hr) && provider)
    {
        const bool hadLibRawBefore = (GetModuleHandleW(L"libraw.dll") != nullptr);
        hr = provider->GetThumbnail(args.cx, &hbmp, &args.alphaType);
        if (SUCCEEDED(hr) && args.stripPreview)
        {
            if (hadLibRawBefore || GetModuleHandleW(L"libraw.dll") == nullptr)
                hr = E_UNEXPECTED;
        }
    }
    if (provider)
        provider->Release();

    if (SUCCEEDED(hr) && hbmp)
    {
        BITMAP bm{};
        if (GetObjectW(hbmp, sizeof(bm), &bm) == sizeof(bm))
        {
            args.outW = static_cast<UINT>(bm.bmWidth);
            args.outH = static_cast<UINT>(bm.bmHeight > 0 ? bm.bmHeight : -bm.bmHeight);
        }
        if (args.outPngPath)
            hr = SaveHBitmapToPng(hbmp, args.outPngPath);
        DeleteObject(hbmp);
    }

    FreeLibrary(mod);
    return hr;
}

HRESULT RunShellThumbJob(ThumbJobArgs& args)
{
    IShellItemImageFactory* imgFactory = nullptr;
    HRESULT hr = SHCreateItemFromParsingName(args.crmPath, nullptr, IID_PPV_ARGS(&imgFactory));
    if (FAILED(hr) || !imgFactory)
        return hr;

    HBITMAP hbmp = nullptr;
    const SIZE sz{static_cast<LONG>(args.cx), static_cast<LONG>(args.cx)};
    hr = imgFactory->GetImage(sz, SIIGBF_THUMBNAILONLY, &hbmp);
    imgFactory->Release();

    if (SUCCEEDED(hr) && hbmp)
    {
        BITMAP bm{};
        if (GetObjectW(hbmp, sizeof(bm), &bm) == sizeof(bm))
        {
            args.outW = static_cast<UINT>(bm.bmWidth);
            args.outH = static_cast<UINT>(bm.bmHeight > 0 ? bm.bmHeight : -bm.bmHeight);
        }
        if (args.outPngPath)
            hr = SaveHBitmapToPng(hbmp, args.outPngPath);
        DeleteObject(hbmp);
    }
    return hr;
}

HRESULT CreateMemoryStream(const void* data, ULONG size, IStream** outStream)
{
    if (!outStream)
        return E_INVALIDARG;
    *outStream = nullptr;

    IStream* mem = SHCreateMemStream(static_cast<const BYTE*>(data), size);
    if (!mem)
        return E_OUTOFMEMORY;
    *outStream = mem;
    return S_OK;
}

void WriteBE32(std::vector<BYTE>& dst, size_t pos, uint32_t v)
{
    dst[pos + 0] = static_cast<BYTE>((v >> 24) & 0xFF);
    dst[pos + 1] = static_cast<BYTE>((v >> 16) & 0xFF);
    dst[pos + 2] = static_cast<BYTE>((v >> 8) & 0xFF);
    dst[pos + 3] = static_cast<BYTE>(v & 0xFF);
}

void WriteLE16(std::vector<BYTE>& dst, size_t pos, uint16_t v)
{
    dst[pos + 0] = static_cast<BYTE>(v & 0xFF);
    dst[pos + 1] = static_cast<BYTE>((v >> 8) & 0xFF);
}

void WriteLE32(std::vector<BYTE>& dst, size_t pos, uint32_t v)
{
    dst[pos + 0] = static_cast<BYTE>(v & 0xFF);
    dst[pos + 1] = static_cast<BYTE>((v >> 8) & 0xFF);
    dst[pos + 2] = static_cast<BYTE>((v >> 16) & 0xFF);
    dst[pos + 3] = static_cast<BYTE>((v >> 24) & 0xFF);
}

bool EncodeSolidLandscapeJpeg(UINT width, UINT height, BYTE fillRgb, std::vector<BYTE>& outJpeg)
{
    outJpeg.clear();
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory)
        return false;

    std::vector<BYTE> rgb(static_cast<size_t>(width) * static_cast<size_t>(height) * 3, fillRgb);
    IStream* mem = nullptr;
    IWICBitmap* bmp = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;

    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &mem);
    if (SUCCEEDED(hr))
        hr = factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat24bppBGR, width * 3, static_cast<UINT>(rgb.size()), rgb.data(), &bmp);
    if (SUCCEEDED(hr))
        hr = factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc);
    if (SUCCEEDED(hr))
        hr = enc->Initialize(mem, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr))
        hr = enc->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr))
        hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr))
        hr = frame->SetSize(width, height);
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr))
        hr = frame->SetPixelFormat(&pf);
    if (SUCCEEDED(hr))
        hr = frame->WriteSource(bmp, nullptr);
    if (SUCCEEDED(hr))
        hr = frame->Commit();
    if (SUCCEEDED(hr))
        hr = enc->Commit();

    if (SUCCEEDED(hr) && mem)
    {
        STATSTG st{};
        if (SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0 && st.cbSize.QuadPart <= 4 * 1024 * 1024)
        {
            LARGE_INTEGER zero{};
            mem->Seek(zero, STREAM_SEEK_SET, nullptr);
            outJpeg.resize(static_cast<size_t>(st.cbSize.QuadPart));
            ULONG readBytes = 0;
            if (FAILED(mem->Read(outJpeg.data(), static_cast<ULONG>(outJpeg.size()), &readBytes)) || readBytes != outJpeg.size())
                outJpeg.clear();
        }
    }

    if (frame) frame->Release();
    if (enc) enc->Release();
    if (bmp) bmp->Release();
    if (mem) mem->Release();
    factory->Release();
    return !outJpeg.empty();
}

std::vector<BYTE> BuildSyntheticRotatedCLog2Crm(const std::vector<BYTE>& jpegBytes, uint16_t orientation, uint32_t gammaId)
{
    // Build CMT1 TIFF (orientation tag 0x0112)
    std::vector<BYTE> cmt1(8 + 2 + 12 + 4, 0);
    cmt1[0] = 'I'; cmt1[1] = 'I'; cmt1[2] = 0x2A; cmt1[3] = 0x00;
    WriteLE32(cmt1, 4, 8);
    WriteLE16(cmt1, 8, 1);
    WriteLE16(cmt1, 10, 0x0112); // Orientation
    WriteLE16(cmt1, 12, 3);      // SHORT
    WriteLE32(cmt1, 14, 1);
    WriteLE16(cmt1, 18, orientation);

    // Build CMT3 TIFF (0x4041 flags + 0x4032 customGammaId[1])
    std::vector<BYTE> cmt3(8 + 2 + 2 * 12 + 4 + 8, 0);
    cmt3[0] = 'I'; cmt3[1] = 'I'; cmt3[2] = 0x2A; cmt3[3] = 0x00;
    WriteLE32(cmt3, 4, 8);
    WriteLE16(cmt3, 8, 2);
    // Entry 0: 0x4041 SHORT(1) = 0x8002
    WriteLE16(cmt3, 10, 0x4041);
    WriteLE16(cmt3, 12, 3);
    WriteLE32(cmt3, 14, 1);
    WriteLE16(cmt3, 18, 0x8002);
    // Entry 1: 0x4032 LONG(2) -> offset 38
    const uint32_t cmt3DataOff = 8 + 2 + 2 * 12 + 4;
    WriteLE16(cmt3, 22, 0x4032);
    WriteLE16(cmt3, 24, 4);
    WriteLE32(cmt3, 26, 2);
    WriteLE32(cmt3, 30, cmt3DataOff);
    WriteLE32(cmt3, cmt3DataOff + 4, gammaId);

    const size_t cmt1BoxSz = 8 + cmt1.size();
    const size_t cmt3BoxSz = 8 + cmt3.size();
    const size_t moovBoxSz = 8 + cmt1BoxSz + cmt3BoxSz;

    const size_t prvwBoxSz = 8 + 12 + jpegBytes.size();
    const size_t uuidBoxSz = 8 + 16 + 8 + prvwBoxSz;

    std::vector<BYTE> crm(24 + moovBoxSz + uuidBoxSz, 0);
    // 1. ftypcrx
    WriteBE32(crm, 0, 24);
    std::memcpy(&crm[4], "ftypcrx ", 8);
    std::memcpy(&crm[16], "crx ", 4);
    // 2. moov -> CMT1 + CMT3
    size_t p = 24;
    WriteBE32(crm, p, static_cast<uint32_t>(moovBoxSz));
    std::memcpy(&crm[p + 4], "moov", 4);
    p += 8;
    WriteBE32(crm, p, static_cast<uint32_t>(cmt1BoxSz));
    std::memcpy(&crm[p + 4], "CMT1", 4);
    std::memcpy(&crm[p + 8], cmt1.data(), cmt1.size());
    p += cmt1BoxSz;
    WriteBE32(crm, p, static_cast<uint32_t>(cmt3BoxSz));
    std::memcpy(&crm[p + 4], "CMT3", 4);
    std::memcpy(&crm[p + 8], cmt3.data(), cmt3.size());
    p += cmt3BoxSz;
    // 3. Canon Preview uuid -> PRVW -> JPEG
    WriteBE32(crm, p, static_cast<uint32_t>(uuidBoxSz));
    std::memcpy(&crm[p + 4], "uuid", 4);
    constexpr BYTE kCanonUuid[16] = {
        0xEA, 0xF4, 0x2B, 0x5E, 0x1C, 0x98, 0x4B, 0x88,
        0xB9, 0xFB, 0xB7, 0xDC, 0x40, 0x6E, 0x4D, 0x16};
    std::memcpy(&crm[p + 8], kCanonUuid, 16);
    crm[p + 8 + 16 + 7] = 1;
    const size_t prvwOff = p + 8 + 16 + 8;
    WriteBE32(crm, prvwOff, static_cast<uint32_t>(prvwBoxSz));
    std::memcpy(&crm[prvwOff + 4], "PRVW", 4);
    std::memcpy(&crm[prvwOff + 20], jpegBytes.data(), jpegBytes.size());
    return crm;
}

int RunContractAndCorruptStreamChecks(const wchar_t* dllPath, bool expectViewingLut = false)
{
    if (!dllPath || !*dllPath)
        return 1;

    HMODULE mod = LoadLibraryW(dllPath);
    if (!mod)
    {
        std::fprintf(stderr, "Contract check: LoadLibraryW failed (%lu)\n", GetLastError());
        return 1;
    }

    auto fnGetClassObject = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    IClassFactory* factory = nullptr;
    if (!fnGetClassObject || FAILED(fnGetClassObject(CLSID_CRMThumbnailProvider, IID_PPV_ARGS(&factory))) || !factory)
    {
        std::fprintf(stderr, "Contract check: DllGetClassObject failed\n");
        FreeLibrary(mod);
        return 1;
    }

    int failures = 0;

    // 1. Uninitialized state & invalid-argument checks (Explorer defensive contracts)
    {
        IInitializeWithStream* init = nullptr;
        IThumbnailProvider* thumb = nullptr;
        IUnknown* unk = nullptr;
        if (FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&init))) || !init ||
            FAILED(init->QueryInterface(IID_PPV_ARGS(&thumb))) || !thumb ||
            FAILED(init->QueryInterface(IID_PPV_ARGS(&unk))) || !unk)
        {
            std::fprintf(stderr, "Contract check failed: CreateInstance/QI failed\n");
            ++failures;
        }
        else
        {
            IDispatch* disp = nullptr;
            if (init->QueryInterface(IID_IDispatch, reinterpret_cast<void**>(&disp)) != E_NOINTERFACE)
            {
                std::fprintf(stderr, "Contract check failed: unexpected IDispatch support\n");
                if (disp) disp->Release();
                ++failures;
            }

            HBITMAP hb = nullptr;
            WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
            if (SUCCEEDED(thumb->GetThumbnail(256, &hb, &alpha)))
            {
                std::fprintf(stderr, "Contract check failed: uninitialized GetThumbnail unexpectedly succeeded\n");
                if (hb) DeleteObject(hb);
                ++failures;
            }
            if (init->Initialize(nullptr, STGM_READ) != E_INVALIDARG ||
                thumb->GetThumbnail(256, nullptr, &alpha) != E_INVALIDARG ||
                thumb->GetThumbnail(0, &hb, &alpha) != E_INVALIDARG)
            {
                std::fprintf(stderr, "Contract check failed: invalid argument checks failed\n");
                ++failures;
            }
        }
        if (unk) unk->Release();
        if (thumb) thumb->Release();
        if (init) init->Release();
    }

    // 2. Non-.CRM / empty / truncated / corrupt moov+CMT3 streams must fail cleanly without crashing
    {
        const BYTE mp4Bytes[24] = {0, 0, 0, 24, 'f', 't', 'y', 'p', 'm', 'p', '4', '2', 0, 0, 0, 0, 'm', 'p', '4', '2'};
        const BYTE truncCrx[32] = {0, 0, 0, 24, 'f', 't', 'y', 'p', 'c', 'r', 'x', ' ', 0, 0, 0, 1, 'c', 'r', 'x', ' ', 0, 0, 0, 0};

        // Crafted ftypcrx + malformed moov containing corrupt CMT3 TIFF IFD offsets
        BYTE corruptMoovCrx[128]{};
        corruptMoovCrx[3] = 24; memcpy(corruptMoovCrx + 4, "ftypcrx ", 8);
        corruptMoovCrx[27] = 64; memcpy(corruptMoovCrx + 28, "moov", 4);
        corruptMoovCrx[35] = 48; memcpy(corruptMoovCrx + 36, "CMT3", 4);
        corruptMoovCrx[40] = 'I'; corruptMoovCrx[41] = 'I'; corruptMoovCrx[42] = 0x2A; corruptMoovCrx[43] = 0x00;
        corruptMoovCrx[44] = 0xFF; corruptMoovCrx[45] = 0xFF; // out-of-bounds IFD offset

        struct BadCase
        {
            const char* name;
            const void* data;
            ULONG len;
            bool initExpectedToFail;
        } cases[] = {
            {"empty", "", 0, true},
            {"mp42", mp4Bytes, sizeof(mp4Bytes), true},
            {"truncated_crx", truncCrx, sizeof(truncCrx), false},
            {"corrupt_moov_cmt3", corruptMoovCrx, sizeof(corruptMoovCrx), false},
        };

        for (const auto& c : cases)
        {
            IStream* s = nullptr;
            if (SUCCEEDED(CreateMemoryStream(c.data, c.len, &s)) && s)
            {
                IInitializeWithStream* init = nullptr;
                IThumbnailProvider* thumb = nullptr;
                if (SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&init))) &&
                    SUCCEEDED(init->QueryInterface(IID_PPV_ARGS(&thumb))))
                {
                    const HRESULT ihr = init->Initialize(s, STGM_READ);
                    if (c.initExpectedToFail)
                    {
                        if (SUCCEEDED(ihr))
                        {
                            std::fprintf(stderr, "Contract check failed (%s): Initialize unexpectedly succeeded\n", c.name);
                            ++failures;
                        }
                    }
                    else if (SUCCEEDED(ihr))
                    {
                        // Re-initialize on same provider + verify GetThumbnail fails cleanly
                        LARGE_INTEGER zero{};
                        s->Seek(zero, STREAM_SEEK_SET, nullptr);
                        if (FAILED(init->Initialize(s, STGM_READ)))
                        {
                            std::fprintf(stderr, "Contract check failed (%s): re-Initialize failed\n", c.name);
                            ++failures;
                        }
                        HBITMAP hb = nullptr;
                        WTS_ALPHATYPE a = WTSAT_UNKNOWN;
                        if (SUCCEEDED(thumb->GetThumbnail(256, &hb, &a)))
                        {
                            std::fprintf(stderr, "Contract check failed (%s): GetThumbnail unexpectedly succeeded\n", c.name);
                            if (hb) DeleteObject(hb);
                            ++failures;
                        }
                    }
                }
                if (thumb) thumb->Release();
                if (init) init->Release();
                s->Release();
            }
        }
    }

    // 3. Concurrent 4x256KB low-stack corrupt-stream stress check (no stack overflow, no data race)
    if (failures == 0)
    {
        struct StressArgs
        {
            IClassFactory* factory;
            int status;
        };
        auto stressProc = [](LPVOID raw) -> DWORD {
            auto* a = static_cast<StressArgs*>(raw);
            a->status = 1;
            ComInitGuard comGuard;
            BYTE buf[128]{};
            buf[3] = 24; std::memcpy(buf + 4, "ftypcrx ", 8);
            buf[27] = 32; std::memcpy(buf + 28, "moov", 4);
            for (int iter = 0; iter < 5; ++iter)
            {
                IStream* s = nullptr;
                IInitializeWithStream* init = nullptr;
                IThumbnailProvider* thumb = nullptr;
                if (FAILED(CreateMemoryStream(buf, sizeof(buf), &s)) ||
                    FAILED(a->factory->CreateInstance(nullptr, IID_PPV_ARGS(&init))) ||
                    FAILED(init->QueryInterface(IID_PPV_ARGS(&thumb))))
                {
                    if (thumb) thumb->Release();
                    if (init) init->Release();
                    if (s) s->Release();
                    return 1;
                }
                if (SUCCEEDED(init->Initialize(s, STGM_READ)))
                {
                    HBITMAP hb = nullptr;
                    WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
                    if (SUCCEEDED(thumb->GetThumbnail(256, &hb, &alpha)) && hb)
                        DeleteObject(hb);
                }
                thumb->Release();
                init->Release();
                s->Release();
            }
            a->status = 0;
            return 0;
        };

        StressArgs sargs[4]{{factory, 1}, {factory, 1}, {factory, 1}, {factory, 1}};
        HANDLE threads[4]{};
        for (int i = 0; i < 4; ++i)
        {
            threads[i] = CreateThread(nullptr, 256u * 1024u, stressProc, &sargs[i], STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        }
        WaitForMultipleObjects(4, threads, TRUE, INFINITE);
        for (int i = 0; i < 4; ++i)
        {
            DWORD ec = 1;
            if (threads[i])
            {
                GetExitCodeThread(threads[i], &ec);
                CloseHandle(threads[i]);
            }
            if (ec != 0 || sargs[i].status != 0)
                ++failures;
        }
    }

    // 4. Synthetic rotated CMT1 (orientation=6 -> 90deg CW axis swap) + CLog2 & HLG Viewing-LUT checks
    if (failures == 0)
    {
        std::vector<BYTE> landscapeJpeg;
        if (!EncodeSolidLandscapeJpeg(192, 96, 110, landscapeJpeg))
        {
            std::fprintf(stderr, "Synthetic check failed: could not encode test JPEG\n");
            ++failures;
        }
        else
        {
            struct SyntheticCase { uint32_t gammaId; uint16_t orient; LONG expW; LONG expH; const char* name; };
            const SyntheticCase kCases[] = {
                {0x19, 6, 64, 128, "CLog2"},
                {0x27, 1, 128, 64, "HLG"},
            };
            for (const auto& sc : kCases)
            {
                const std::vector<BYTE> synthCrm = BuildSyntheticRotatedCLog2Crm(landscapeJpeg, sc.orient, sc.gammaId);
                IStream* s = nullptr;
                IInitializeWithStream* init = nullptr;
                IThumbnailProvider* thumb = nullptr;
                if (FAILED(CreateMemoryStream(synthCrm.data(), static_cast<ULONG>(synthCrm.size()), &s)) ||
                    FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&init))) ||
                    FAILED(init->QueryInterface(IID_PPV_ARGS(&thumb))) ||
                    FAILED(init->Initialize(s, STGM_READ)))
                {
                    std::fprintf(stderr, "Synthetic %s check failed: stream/provider init failed\n", sc.name);
                    ++failures;
                }
                else
                {
                    HBITMAP hb = nullptr;
                    WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
                    if (FAILED(thumb->GetThumbnail(128, &hb, &alpha)) || !hb)
                    {
                        std::fprintf(stderr, "Synthetic %s check failed: GetThumbnail failed\n", sc.name);
                        ++failures;
                    }
                    else
                    {
                        BITMAP bm{};
                        if (GetObjectW(hb, sizeof(bm), &bm) != sizeof(bm) ||
                            bm.bmWidth != sc.expW ||
                            (bm.bmHeight > 0 ? bm.bmHeight : -bm.bmHeight) != sc.expH)
                        {
                            std::fprintf(stderr,
                                         "Synthetic %s check failed: expected %ldx%ld, got %ldx%ld\n",
                                         sc.name, sc.expW, sc.expH, bm.bmWidth, bm.bmHeight);
                            ++failures;
                        }
                        else if (bm.bmBits)
                        {
                            const BYTE* px = static_cast<const BYTE*>(bm.bmBits);
                            const bool lutOk = expectViewingLut
                                ? (px[2] > 115 && px[1] > 115 && px[0] > 115)
                                : (px[2] <= 120 && px[1] <= 120 && px[0] <= 120);
                            if (!lutOk)
                            {
                                std::fprintf(stderr,
                                             "Synthetic %s %s check failed: unexpected output BGR=(%u,%u,%u)\n",
                                             sc.name,
                                             expectViewingLut ? "LUT" : "original-preview",
                                             px[0], px[1], px[2]);
                                ++failures;
                            }
                        }
                        DeleteObject(hb);
                    }
                }
                if (thumb) thumb->Release();
                if (init) init->Release();
                if (s) s->Release();
            }
        }
    }

    factory->Release();
    FreeLibrary(mod);
    if (failures == 0)
        std::printf("Contract, rotated CMT1/CLog2/HLG (%s) & 4x256KB corrupt-stream checks: OK\n",
                    expectViewingLut ? "Viewing-LUT" : "original camera preview");
    return (failures == 0) ? 0 : 1;
}

int RunRegisteredComActivationCheck()
{
    IInitializeWithStream* init = nullptr;
    HRESULT hr = CoCreateInstance(
        CLSID_CRMThumbnailProvider, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&init));
    if (FAILED(hr) || !init)
    {
        std::fprintf(stderr, "CoCreateInstance(CLSID_CRMThumbnailProvider) failed: hr=0x%08X\n", hr);
        return 1;
    }

    IThumbnailProvider* provider = nullptr;
    hr = init->QueryInterface(IID_PPV_ARGS(&provider));
    init->Release();
    if (FAILED(hr) || !provider)
    {
        std::fprintf(stderr, "QueryInterface(IThumbnailProvider) failed: hr=0x%08X\n", hr);
        return 1;
    }

    HBITMAP hb = nullptr;
    WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
    if (SUCCEEDED(provider->GetThumbnail(256, &hb, &alpha)))
    {
        if (hb) DeleteObject(hb);
        provider->Release();
        std::fprintf(stderr, "Registered COM check failed: uninitialized GetThumbnail succeeded\n");
        return 1;
    }

    provider->Release();

    IInitializeWithStream* propInit = nullptr;
    hr = CoCreateInstance(
        CLSID_CRMPropertyHandler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&propInit));
    if (FAILED(hr) || !propInit)
    {
        std::fprintf(stderr, "CoCreateInstance(CLSID_CRMPropertyHandler) failed: hr=0x%08X\n", hr);
        return 1;
    }
    IPropertyStore* propStore = nullptr;
    hr = propInit->QueryInterface(IID_PPV_ARGS(&propStore));
    propInit->Release();
    if (FAILED(hr) || !propStore)
    {
        std::fprintf(stderr, "QueryInterface(IPropertyStore) failed: hr=0x%08X\n", hr);
        return 1;
    }
    DWORD propCnt = 0;
    if (SUCCEEDED(propStore->GetCount(&propCnt)))
    {
        propStore->Release();
        std::fprintf(stderr, "Registered COM check failed: uninitialized GetCount succeeded\n");
        return 1;
    }
    propStore->Release();
    std::printf("Registered HKCR COM activation OK (CLSID_CRMThumbnailProvider + CLSID_CRMPropertyHandler)\n");
    return 0;
}

int RunPropertyHandlerCheck(const wchar_t* crmPath, const wchar_t* dllPath)
{
    std::wstring absCrmPath;
    try
    {
        absCrmPath = std::filesystem::weakly_canonical(std::filesystem::absolute(crmPath)).wstring();
    }
    catch (...)
    {
        absCrmPath = crmPath;
    }

    HMODULE mod = nullptr;
    IInitializeWithStream* init = nullptr;
    HRESULT hr = E_FAIL;
    if (dllPath)
    {
        mod = LoadLibraryW(dllPath);
        if (!mod)
        {
            std::fprintf(stderr, "LoadLibraryW(%ls) failed: %lu\n", dllPath, GetLastError());
            return 1;
        }
        auto fnGet = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
        IClassFactory* factory = nullptr;
        if (!fnGet || FAILED(fnGet(CLSID_CRMPropertyHandler, IID_PPV_ARGS(&factory))) || !factory)
        {
            std::fprintf(stderr, "DllGetClassObject(CLSID_CRMPropertyHandler) failed.\n");
            FreeLibrary(mod);
            return 1;
        }
        hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&init));
        factory->Release();
    }
    else
    {
        hr = CoCreateInstance(CLSID_CRMPropertyHandler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&init));
    }

    if (FAILED(hr) || !init)
    {
        std::fprintf(stderr, "Create PropertyHandler failed: hr=0x%08X\n", hr);
        if (mod) FreeLibrary(mod);
        return 1;
    }

    IStream* stream = nullptr;
    hr = SHCreateStreamOnFileEx(absCrmPath.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
    if (FAILED(hr) || !stream)
    {
        std::fprintf(stderr, "SHCreateStreamOnFileEx failed: hr=0x%08X\n", hr);
        init->Release();
        if (mod) FreeLibrary(mod);
        return 1;
    }

    hr = init->Initialize(stream, STGM_READ);
    stream->Release();
    if (FAILED(hr))
    {
        std::fprintf(stderr, "IPropertyStore Initialize failed: hr=0x%08X\n", hr);
        init->Release();
        if (mod) FreeLibrary(mod);
        return 1;
    }

    IPropertyStore* store = nullptr;
    hr = init->QueryInterface(IID_PPV_ARGS(&store));
    init->Release();
    if (FAILED(hr) || !store)
    {
        if (mod) FreeLibrary(mod);
        return 1;
    }

    auto readU32 = [&](REFPROPERTYKEY key, uint32_t& out) -> bool {
        PROPVARIANT pv{};
        PropVariantInit(&pv);
        const bool ok = SUCCEEDED(store->GetValue(key, &pv)) && pv.vt == VT_UI4;
        if (ok) out = pv.ulVal;
        PropVariantClear(&pv);
        return ok;
    };
    auto readU64 = [&](REFPROPERTYKEY key, uint64_t& out) -> bool {
        PROPVARIANT pv{};
        PropVariantInit(&pv);
        const bool ok = SUCCEEDED(store->GetValue(key, &pv)) && pv.vt == VT_UI8;
        if (ok) out = pv.uhVal.QuadPart;
        PropVariantClear(&pv);
        return ok;
    };
    auto readWStr = [&](REFPROPERTYKEY key, std::wstring& out) -> bool {
        PROPVARIANT pv{};
        PropVariantInit(&pv);
        const bool ok = SUCCEEDED(store->GetValue(key, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal;
        if (ok) out = pv.pwszVal;
        PropVariantClear(&pv);
        return ok;
    };

    DWORD propCount = 0;
    store->GetCount(&propCount);
    uint64_t dur = 0;
    uint32_t w = 0, h = 0, fps = 0, ach = 0, arate = 0;
    std::wstring comp, make, model, comment;
    const bool okDur = readU64(PKEY_Media_Duration, dur) && dur > 0;
    const bool okW = readU32(PKEY_Video_FrameWidth, w) && w > 0;
    const bool okH = readU32(PKEY_Video_FrameHeight, h) && h > 0;
    const bool okFps = readU32(PKEY_Video_FrameRate, fps) && fps > 0;
    const bool okComp = readWStr(PKEY_Video_Compression, comp);
    const bool okMake = readWStr(PKEY_Photo_CameraManufacturer, make);
    readU32(PKEY_Audio_ChannelCount, ach);
    readU32(PKEY_Audio_SampleRate, arate);
    readWStr(PKEY_Photo_CameraModel, model);
    readWStr(PKEY_Comment, comment);

    store->Release();
    if (mod) FreeLibrary(mod);

    if (!okDur || !okW || !okH || !okFps || !okComp || !okMake || propCount < 7)
    {
        std::fprintf(stderr, "PropertyStore incomplete: count=%lu dur=%llu w=%u h=%u fps=%u\n",
                     propCount, static_cast<unsigned long long>(dur), w, h, fps);
        return 1;
    }

    std::printf(
        "Properties OK        : count=%lu, %ux%u @ %.3f fps, dur=%.2fs, make=%ls, model=%ls, comp=%ls, audio=%uch %uHz\n",
        propCount,
        w,
        h,
        static_cast<double>(fps) / 1000.0,
        static_cast<double>(dur) / 10000000.0,
        make.c_str(),
        model.empty() ? L"-" : model.c_str(),
        comp.c_str(),
        ach,
        arate);
    return 0;
}

DWORD WINAPI ThumbWorkerThread(LPVOID param)
{
    auto* args = static_cast<ThumbJobArgs*>(param);
    ComInitGuard comGuard;
    args->hr = args->dllPath ? RunDirectThumbJob(*args) : RunShellThumbJob(*args);
    return SUCCEEDED(args->hr) ? 0 : 1;
}

void PrintUsage()
{
    std::printf("Usage:\n"
                "  test_thumb.exe <input.CRM> <out.png> [--cx 256] [--dll <CRMThumbnailProvider.dll>] [--low-stack] [--threads N] [--strip-preview]\n"
                "  test_thumb.exe --props <input.CRM> [--dll <CRMThumbnailProvider.dll>]\n"
                "  test_thumb.exe --contract <CRMThumbnailProvider.dll>\n"
                "  test_thumb.exe --contract-lut <CRMThumbnailProvider.dll>\n"
                "  test_thumb.exe --com-check\n");
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 3 && wcscmp(argv[1], L"--props") == 0)
    {
        ComInitGuard comGuard;
        const wchar_t* dll = (argc >= 5 && wcscmp(argv[3], L"--dll") == 0) ? argv[4] : nullptr;
        return RunPropertyHandlerCheck(argv[2], dll);
    }
    if (argc == 2 && wcscmp(argv[1], L"--com-check") == 0)
    {
        ComInitGuard comGuard;
        return RunRegisteredComActivationCheck();
    }
    if (argc == 3 && wcscmp(argv[1], L"--contract") == 0)
    {
        ComInitGuard comGuard;
        return RunContractAndCorruptStreamChecks(argv[2], false);
    }
    if (argc == 3 && wcscmp(argv[1], L"--contract-lut") == 0)
    {
        ComInitGuard comGuard;
        return RunContractAndCorruptStreamChecks(argv[2], true);
    }
    if (argc < 3)
    {
        PrintUsage();
        return 2;
    }

    std::wstring absCrmPath;
    std::wstring absOutPath;
    try
    {
        absCrmPath = std::filesystem::weakly_canonical(std::filesystem::absolute(argv[1])).wstring();
        absOutPath = std::filesystem::absolute(argv[2]).wstring();
    }
    catch (...)
    {
        absCrmPath = argv[1];
        absOutPath = argv[2];
    }

    ThumbJobArgs baseArgs{};
    baseArgs.crmPath = absCrmPath.c_str();
    baseArgs.outPngPath = absOutPath.c_str();
    bool lowStack = false;
    int threads = 1;

    for (int i = 3; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--cx") == 0 && i + 1 < argc)
        {
            baseArgs.cx = static_cast<UINT>(_wtoi(argv[++i]));
        }
        else if (wcscmp(argv[i], L"--dll") == 0 && i + 1 < argc)
        {
            baseArgs.dllPath = argv[++i];
        }
        else if (wcscmp(argv[i], L"--low-stack") == 0)
        {
            lowStack = true;
        }
        else if (wcscmp(argv[i], L"--strip-preview") == 0)
        {
            baseArgs.stripPreview = true;
        }
        else if (wcscmp(argv[i], L"--threads") == 0 && i + 1 < argc)
        {
            threads = _wtoi(argv[++i]);
            if (threads < 1)
                threads = 1;
        }
        else
        {
            PrintUsage();
            return 2;
        }
    }

    if (threads == 1 && !lowStack)
    {
        ThumbWorkerThread(&baseArgs);
    }
    else
    {
        constexpr DWORD kStackReserveFlag = 0x00010000;
        std::vector<ThumbJobArgs> jobs(static_cast<size_t>(threads), baseArgs);
        std::vector<HANDLE> handles(static_cast<size_t>(threads), nullptr);
        for (int i = 0; i < threads; ++i)
        {
            if (i > 0)
                jobs[static_cast<size_t>(i)].outPngPath = nullptr;
            handles[static_cast<size_t>(i)] = CreateThread(
                nullptr,
                lowStack ? 256u * 1024u : 0,
                &ThumbWorkerThread,
                &jobs[static_cast<size_t>(i)],
                lowStack ? kStackReserveFlag : 0,
                nullptr);
            if (!handles[static_cast<size_t>(i)])
            {
                std::fprintf(stderr, "CreateThread failed: %lu\n", GetLastError());
                return 1;
            }
        }
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), TRUE, INFINITE);
        for (HANDLE h : handles)
            CloseHandle(h);
        baseArgs = jobs[0];
        for (const auto& j : jobs)
        {
            if (FAILED(j.hr))
            {
                std::fprintf(stderr, "Worker thread failed: hr=0x%08X\n", j.hr);
                return 1;
            }
        }
    }

    if (FAILED(baseArgs.hr))
    {
        std::fprintf(stderr, "Thumbnail extraction failed: hr=0x%08X\n", baseArgs.hr);
        return 1;
    }

    std::printf("Thumbnail OK         : %u x %u (cx=%u, alpha=%d, mode=%s)\n",
                baseArgs.outW,
                baseArgs.outH,
                baseArgs.cx,
                static_cast<int>(baseArgs.alphaType),
                baseArgs.dllPath ? "Direct DLL" : "Windows Shell");
    return 0;
}
