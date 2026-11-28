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

DWORD WINAPI ThumbWorkerThread(LPVOID param)
{
    auto* args = static_cast<ThumbJobArgs*>(param);
    ComInitGuard comGuard;
    args->hr = args->dllPath ? RunDirectThumbJob(*args) : RunShellThumbJob(*args);
    return SUCCEEDED(args->hr) ? 0 : 1;
}

void PrintUsage()
{
    std::printf("Usage: test_thumb.exe <input.CRM> <out.png> [--cx 256] [--dll <CRMThumbnailProvider.dll>] [--low-stack] [--threads N]\n");
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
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
                lowStack ? 512 * 1024 : 0,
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
