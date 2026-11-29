#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include "../src/ComUtil.h"
#include "../src/CrmProbe.h"

namespace
{
HRESULT SaveBGR24ToPng(const CrmImageBGR24& img, const wchar_t* outPath)
{
    if (!outPath || img.width == 0 || img.height == 0 || img.pixels.empty())
        return E_INVALIDARG;

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
        return hr;

    IWICStream* stream = nullptr;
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
    if (SUCCEEDED(hr))
        hr = frame->SetSize(img.width, img.height);

    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr))
        hr = frame->SetPixelFormat(&fmt);
    if (SUCCEEDED(hr))
        hr = frame->WritePixels(img.height, img.stride, static_cast<UINT>(img.pixels.size()), const_cast<BYTE*>(img.pixels.data()));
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
    factory->Release();
    return hr;
}

const char* CanonQualityLabel(short q)
{
    switch (q)
    {
    case 130: return "CRM LightRaw (130)";
    case 131: return "CRM StandardRaw (131)";
    default: return "Other/Unknown";
    }
}

const char* CustomPictureGammaLabel(const CrmProbeReport& r)
{
    switch (r.customGammaId)
    {
    case 0x00: return (r.customGammaFlags == 0x8002) ? "Canon Log" : "Normal";
    case 0x10: return "BT.709 Standard";
    case 0x19: return "Canon Log 2 (CLog2)";
    case 0x24: return "Canon Log 3 (CLog3)";
    case 0x26: return "HDR PQ";
    case 0x27: return "HDR HLG";
    case 0x2E: return "Canon 709";
    default: return (r.customGammaFlags == 0x8002) ? "Canon Log (Unknown ID)" : "Unknown";
    }
}

struct WorkerArgs
{
    const wchar_t* inputPath = nullptr;
    const wchar_t* outPngPath = nullptr;
    CrmDecodeOptions opts{};
    HRESULT hr = E_FAIL;
    CrmProbeReport report{};
    CrmImageBGR24 image{};
};

DWORD WINAPI RunProbeWorker(LPVOID param)
{
    auto* args = static_cast<WorkerArgs*>(param);
    ComInitGuard comGuard;

    IStream* stream = nullptr;
    args->hr = SHCreateStreamOnFileEx(
        args->inputPath, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
    if (FAILED(args->hr) || !stream)
        return 1;

    args->hr = ProbeAndDecodeCrmStream(
        stream, args->opts, args->report, args->opts.decodeImage ? &args->image : nullptr);
    stream->Release();
    return SUCCEEDED(args->hr) ? 0 : 1;
}

void PrintUsage()
{
    std::printf("Usage: crm_probe.exe <input.CRM> [--out <frame.png>] [--frame N] [--maxframes N] [--half|--full|--thumb] [--low-stack]\n");
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
    {
        PrintUsage();
        return 2;
    }

    WorkerArgs args{};
    args.inputPath = argv[1];
    args.opts.halfSize = true;

    for (int i = 2; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--out") == 0 && i + 1 < argc)
        {
            args.outPngPath = argv[++i];
            args.opts.decodeImage = true;
        }
        else if (wcscmp(argv[i], L"--frame") == 0 && i + 1 < argc)
        {
            args.opts.frameIndex = static_cast<uint32_t>(_wtoi(argv[++i]));
        }
        else if (wcscmp(argv[i], L"--maxframes") == 0 && i + 1 < argc)
        {
            args.opts.maxFrames = static_cast<uint32_t>(_wtoi(argv[++i]));
        }
        else if (wcscmp(argv[i], L"--full") == 0)
        {
            args.opts.halfSize = false;
            args.opts.decodeImage = true;
        }
        else if (wcscmp(argv[i], L"--half") == 0)
        {
            args.opts.halfSize = true;
            args.opts.decodeImage = true;
        }
        else if (wcscmp(argv[i], L"--thumb") == 0)
        {
            args.opts.tryEmbeddedThumb = true;
            args.opts.decodeImage = true;
        }
        else if (wcscmp(argv[i], L"--low-stack") == 0)
        {
            // Handled below by spawning a 512 KB stack thread matching Explorer RTWorkQ threads.
        }
        else
        {
            PrintUsage();
            return 2;
        }
    }

    bool lowStack = false;
    for (int i = 2; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--low-stack") == 0)
            lowStack = true;
    }

    if (lowStack)
    {
        // Reserve a 512 KB stack explicitly to verify no STATUS_STACK_OVERFLOW in Explorer threads.
        constexpr DWORD kStackSizeParamIsReservation = 0x00010000;
        HANDLE thread = CreateThread(
            nullptr, 512 * 1024, &RunProbeWorker, &args, kStackSizeParamIsReservation, nullptr);
        if (!thread)
        {
            std::fprintf(stderr, "CreateThread failed: %lu\n", GetLastError());
            return 1;
        }
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    else
    {
        RunProbeWorker(&args);
    }

    const auto& r = args.report;
    std::wprintf(L"File                 : %s\n", args.inputPath);
    std::printf("Size                 : %llu bytes (%.2f GiB)\n",
                static_cast<unsigned long long>(r.fileSize),
                static_cast<double>(r.fileSize) / (1024.0 * 1024.0 * 1024.0));
    std::printf("Major Brand          : %s (ftypcrx=%s, hasMoov=%s)\n",
                r.majorBrand.c_str(), r.isFtypCrx ? "yes" : "no", r.hasMoov ? "yes" : "no");
    std::printf("Top-Level Boxes      : %zu\n", r.topBoxes.size());
    for (const auto& b : r.topBoxes)
    {
        std::printf("  - %-4s offset=0x%012llX size=%llu%s\n",
                    b.type,
                    static_cast<unsigned long long>(b.offset),
                    static_cast<unsigned long long>(b.size),
                    b.is64BitSize ? " (64-bit)" : "");
    }

    std::printf("LibRaw open rc       : %d (%.1f ms)\n", r.librawOpenRc, r.openMs);
    if (r.librawOpenRc == 0)
    {
        std::printf("Camera               : %s %s\n", r.make.c_str(), r.model.c_str());
        if (!r.lens.empty())
            std::printf("Lens                 : %s\n", r.lens.c_str());
        std::printf("Decoder              : %s\n", r.decoderName.c_str());
        std::printf("Frames (raw_count)   : %u (selected=%u)\n", r.rawCount, r.selectedFrame);
        std::printf("Raw / Image Size     : %u x %u (raw %u x %u, out %u x %u, colors=%d, flip=%d)\n",
                    r.width, r.height, r.rawWidth, r.rawHeight, r.outWidth, r.outHeight, r.colors, r.flip);
        std::printf("Canon Quality        : %s\n", CanonQualityLabel(r.canonQuality));
        std::printf("Canon Log / Gamma    : %s (CanonLog=%d, 0x4032=0x%X, 0x4041=0x%X%s)\n",
                    CustomPictureGammaLabel(r),
                    r.canonLog,
                    r.customGammaId,
                    r.customGammaFlags,
                    r.hasFlatEmbeddedPreview ? ", flat PRVW" : "");
        std::printf("Exposure             : ISO %.0f, 1/%.1f s, f/%.1f, %.1f mm\n",
                    r.isoSpeed,
                    (r.shutter > 0.0f) ? (1.0f / r.shutter) : 0.0f,
                    r.aperture,
                    r.focalLen);
        std::printf("Cam Mul              : [%.3f, %.3f, %.3f, %.3f]\n",
                    r.camMul[0], r.camMul[1], r.camMul[2], r.camMul[3]);
        std::printf("Embedded Thumbs      : %zu\n", r.embeddedThumbs.size());
        for (size_t i = 0; i < r.embeddedThumbs.size(); ++i)
        {
            const auto& t = r.embeddedThumbs[i];
            std::printf("  [%zu] fmt=%d size=%ux%u offset=0x%llX len=%u bytes\n",
                        i, t.format, t.width, t.height, static_cast<unsigned long long>(t.offset), t.length);
        }

        if (args.opts.decodeImage)
        {
            std::printf("Unpack / Process     : unpackRc=%d (%.1f ms), processRc=%d (%.1f ms)\n",
                        r.librawUnpackRc, r.unpackMs, r.librawProcessRc, r.processMs);
            if (SUCCEEDED(args.hr))
            {
                std::printf("Decoded Image        : %u x %u (%s)\n",
                            args.image.width,
                            args.image.height,
                            args.image.fromEmbeddedThumb ? "embedded JPEG" : (args.opts.halfSize ? "half-size RAW" : "full RAW"));
                if (args.outPngPath)
                {
                    ComInitGuard comGuard;
                    const HRESULT saveHr = SaveBGR24ToPng(args.image, args.outPngPath);
                    if (FAILED(saveHr))
                    {
                        std::fwprintf(stderr, L"Failed to save PNG '%s': 0x%08X\n", args.outPngPath, saveHr);
                        return 1;
                    }
                    std::wprintf(L"Saved PNG            : %s\n", args.outPngPath);
                }
            }
        }
    }
    if (!SUCCEEDED(args.hr))
    {
        std::fprintf(stderr, "Probe/Decode failed: hr=0x%08X (openRc=%d, unpackRc=%d, processRc=%d)\n",
                     args.hr, r.librawOpenRc, r.librawUnpackRc, r.librawProcessRc);
        return 1;
    }

    return 0;
}
