#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <propsys.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include "../src/ComUtil.h"
#include "../src/Guid.h"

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

struct ThumbJobArgs
{
    const wchar_t* crmPath = nullptr;
    const wchar_t* dllPath = nullptr;
    const wchar_t* outPngPath = nullptr;
    UINT cx = 256;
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
        hr = initStream->Initialize(fileStream, STGM_READ);
        fileStream->Release();
    }

    IThumbnailProvider* provider = nullptr;
    if (SUCCEEDED(hr))
        hr = initStream->QueryInterface(IID_PPV_ARGS(&provider));
    initStream->Release();

    HBITMAP hbmp = nullptr;
    if (SUCCEEDED(hr) && provider)
        hr = provider->GetThumbnail(args.cx, &hbmp, &args.alphaType);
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

int RunContractAndCorruptStreamChecks(const wchar_t* dllPath)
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

    factory->Release();
    FreeLibrary(mod);
    if (failures == 0)
        std::printf("Contract & 4x256KB corrupt-stream checks: OK\n");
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
    std::printf("Registered HKCR COM activation OK (CLSID_CRMThumbnailProvider)\n");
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
                "  test_thumb.exe <input.CRM> <out.png> [--cx 256] [--dll <CRMThumbnailProvider.dll>] [--low-stack] [--threads N]\n"
                "  test_thumb.exe --contract <CRMThumbnailProvider.dll>\n"
                "  test_thumb.exe --com-check\n");
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && wcscmp(argv[1], L"--com-check") == 0)
    {
        ComInitGuard comGuard;
        return RunRegisteredComActivationCheck();
    }
    if (argc == 3 && wcscmp(argv[1], L"--contract") == 0)
    {
        ComInitGuard comGuard;
        return RunContractAndCorruptStreamChecks(argv[2]);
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
