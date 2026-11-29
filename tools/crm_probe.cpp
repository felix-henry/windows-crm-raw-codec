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
#include "../src/CrmDemuxer.h"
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
    const wchar_t* outWavPath = nullptr;
    bool showTracks = false;
    bool showAudioInfo = false;
    bool hasSeekMs = false;
    int64_t seekMs = 0;
    uint16_t audioChannels = 2;
    bool skipLibRawProbe = false;
    CrmDecodeOptions opts{};
    HRESULT hr = E_FAIL;
    HRESULT demuxHr = S_OK;
    HRESULT wavHr = S_OK;
    CrmProbeReport report{};
    CrmImageBGR24 image{};
    CrmContainerInfo container{};
    CrmAudioOutputSpec audioSpec{};
    CrmSeekResult seekResult{};
    std::vector<double> audioPeakDbfs;
};

int32_t DecodePcmScalarToInt32(const uint8_t* p, uint16_t bits)
{
    if (bits == 24)
    {
        int32_t v = static_cast<int32_t>(p[0]) |
                    (static_cast<int32_t>(p[1]) << 8) |
                    (static_cast<int32_t>(p[2]) << 16);
        if (v & 0x800000)
            v |= ~0xFFFFFF;
        return v;
    }
    if (bits == 16)
    {
        return static_cast<int16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
    }
    if (bits == 32)
    {
        return static_cast<int32_t>(
            static_cast<uint32_t>(p[0]) |
            (static_cast<uint32_t>(p[1]) << 8) |
            (static_cast<uint32_t>(p[2]) << 16) |
            (static_cast<uint32_t>(p[3]) << 24));
    }
    return 0;
}

DWORD WINAPI RunProbeWorker(LPVOID param)
{
    auto* args = static_cast<WorkerArgs*>(param);
    ComInitGuard comGuard;

    IStream* stream = nullptr;
    args->hr = SHCreateStreamOnFileEx(
        args->inputPath, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
    if (FAILED(args->hr) || !stream)
        return 1;

    const bool needDemuxer = args->showTracks || args->showAudioInfo || args->outWavPath != nullptr || args->hasSeekMs;
    if (needDemuxer)
    {
        auto demuxer = std::make_unique<CrmDemuxer>();
        args->demuxHr = demuxer->Open(stream);
        if (SUCCEEDED(args->demuxHr))
        {
            args->container = demuxer->Info();
            args->audioSpec = demuxer->BuildAudioOutputSpec(args->audioChannels);
            if (args->hasSeekMs)
            {
                args->seekResult = demuxer->Seek100ns(args->seekMs * 10000LL, &args->audioSpec);
                if (args->opts.decodeImage && args->opts.frameIndex == 0)
                    args->opts.frameIndex = static_cast<uint32_t>(args->seekResult.videoFrameIndex);
            }
            if (args->showAudioInfo && args->audioSpec.valid)
            {
                std::vector<uint8_t> pcm;
                uint32_t readFrames = 0;
                const uint32_t sampleWindow = (std::min<uint32_t>)(4800u, static_cast<uint32_t>(args->audioSpec.totalFrames));
                if (SUCCEEDED(demuxer->ReadSynchronizedPcmFrames(args->audioSpec, 0, sampleWindow, pcm, readFrames)) &&
                    readFrames > 0)
                {
                    const uint16_t scalarBytes = static_cast<uint16_t>(args->audioSpec.bitsPerSample / 8u);
                    const double fullScale = static_cast<double>(1ULL << (args->audioSpec.bitsPerSample - 1u));
                    args->audioPeakDbfs.assign(args->audioSpec.channels, -144.0);
                    std::vector<double> maxAbs(args->audioSpec.channels, 0.0);
                    for (uint32_t f = 0; f < readFrames; ++f)
                    {
                        for (uint16_t ch = 0; ch < args->audioSpec.channels; ++ch)
                        {
                            const int32_t s = DecodePcmScalarToInt32(
                                pcm.data() + static_cast<size_t>(f) * args->audioSpec.bytesPerFrame + ch * scalarBytes,
                                args->audioSpec.bitsPerSample);
                            const double a = std::abs(static_cast<double>(s));
                            if (a > maxAbs[ch])
                                maxAbs[ch] = a;
                        }
                    }
                    for (uint16_t ch = 0; ch < args->audioSpec.channels; ++ch)
                    {
                        if (maxAbs[ch] > 0.0)
                            args->audioPeakDbfs[ch] = 20.0 * std::log10(maxAbs[ch] / fullScale);
                    }
                }
            }
            if (args->outWavPath)
                args->wavHr = demuxer->ExportWav(args->outWavPath, args->audioChannels);
        }
        else
        {
            args->hr = args->demuxHr;
        }
    }

    if (!args->skipLibRawProbe)
    {
        args->hr = ProbeAndDecodeCrmStream(
            stream, args->opts, args->report, args->opts.decodeImage ? &args->image : nullptr);
    }
    else if (SUCCEEDED(args->demuxHr))
    {
        args->hr = S_OK;
    }

    stream->Release();
    return SUCCEEDED(args->hr) && SUCCEEDED(args->demuxHr) && SUCCEEDED(args->wavHr) ? 0 : 1;
}

void PrintUsage()
{
    std::printf(
        "Usage: crm_probe.exe <input.CRM> [--out <frame.png>] [--frame N] [--maxframes N]\n"
        "                     [--half|--full|--thumb] [--low-stack]\n"
        "                     [--tracks] [--audio-info] [--audio-out <out.wav>] [--audio-channels 2|4]\n"
        "                     [--seek-ms <ms>]\n");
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
        else if (wcscmp(argv[i], L"--tracks") == 0)
        {
            args.showTracks = true;
        }
        else if (wcscmp(argv[i], L"--audio-info") == 0)
        {
            args.showAudioInfo = true;
        }
        else if (wcscmp(argv[i], L"--audio-out") == 0 && i + 1 < argc)
        {
            args.outWavPath = argv[++i];
        }
        else if (wcscmp(argv[i], L"--audio-channels") == 0 && i + 1 < argc)
        {
            args.audioChannels = static_cast<uint16_t>(_wtoi(argv[++i]));
        }
        else if (wcscmp(argv[i], L"--seek-ms") == 0 && i + 1 < argc)
        {
            args.hasSeekMs = true;
            args.seekMs = _wtoi64(argv[++i]);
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

    const bool hasDemuxFlags = args.showTracks || args.showAudioInfo || args.outWavPath != nullptr || args.hasSeekMs;
    args.skipLibRawProbe = hasDemuxFlags && !args.opts.decodeImage && args.opts.frameIndex == 0;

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
    if (!args.skipLibRawProbe)
    {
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
    }

    if ((args.showTracks || args.showAudioInfo || args.outWavPath || args.hasSeekMs) && SUCCEEDED(args.demuxHr))
    {
        const auto& c = args.container;
        const auto& v = c.video;
        const double durSec = static_cast<double>(c.duration100ns) / 10000000.0;
        if (args.skipLibRawProbe)
        {
            std::printf("Size                 : %llu bytes (%.2f GiB)\n",
                        static_cast<unsigned long long>(c.fileSize),
                        static_cast<double>(c.fileSize) / (1024.0 * 1024.0 * 1024.0));
            std::printf("Major Brand          : %s (ftypcrx=%s, hasMoov=%s)\n",
                        c.majorBrand.c_str(), c.isFtypCrx ? "yes" : "no", c.hasMoov ? "yes" : "no");
        }
        std::printf("Container Duration   : %.3f s (%llu ticks @ %u Hz)\n",
                    durSec, static_cast<unsigned long long>(c.movieDuration), c.movieTimescale);
        std::printf("CMT3 Gamma / Orient  : %s (0x4032=0x%X, 0x4041=0x%X, orient=%u)\n",
                    c.gamma.GammaLabel(), c.gamma.customGammaId, c.gamma.customGammaFlags, c.gamma.exifOrientation);

        if (args.showTracks)
        {
            const double fps = (v.fpsDen > 0) ? (static_cast<double>(v.fpsNum) / static_cast<double>(v.fpsDen)) : 0.0;
            std::printf("Video Track #%u       : %s %ux%u (raw %ux%u), %.3f fps (%u/%u), %zu frames, CMP1=%zu B, IAD1=%zu B\n",
                        v.trackId, v.fourcc.c_str(), v.width, v.height, v.rawWidth, v.rawHeight,
                        fps, v.fpsNum, v.fpsDen, v.frames.size(), v.cmp1Box.size(), v.iad1Box.size());
            for (size_t i = 0; i < c.audioTracks.size(); ++i)
            {
                const auto& a = c.audioTracks[i];
                const double aSec = (a.sampleRate > 0) ? (static_cast<double>(a.totalSamples) / a.sampleRate) : 0.0;
                std::printf("Audio Track #%zu (ID=%u): %s %uch %u-bit %u Hz %s (%llu samples, %zu chunks, %.3f s)\n",
                            i, a.trackId, a.fourcc.c_str(), a.channels, a.bitsPerSample, a.sampleRate,
                            a.isBigEndian ? "BE" : "LE",
                            static_cast<unsigned long long>(a.totalSamples), a.chunks.size(), aSec);
            }
            if (c.timecode.present)
            {
                std::printf("Timecode Track #%u    : tmcd start=%s (frame=%u @ %ufps%s)\n",
                            c.timecode.trackId, c.timecode.formattedStart.c_str(),
                            c.timecode.startFrameNumber, c.timecode.numberOfFrames,
                            c.timecode.dropFrame ? " drop" : "");
            }
            if (c.metadata.present)
            {
                std::printf("Metadata Track #%u    : %s (%u B/frame, %zu chunks)\n",
                            c.metadata.trackId, c.metadata.fourcc.c_str(),
                            c.metadata.constantSampleSize, c.metadata.chunks.size());
            }
        }

        if (args.showAudioInfo && args.audioSpec.valid)
        {
            const double aDur = static_cast<double>(args.audioSpec.totalFrames) / args.audioSpec.sampleRate;
            const double deltaMs = (aDur - durSec) * 1000.0;
            std::printf("Audio Sync Output    : %uch %u-bit LE PCM @ %u Hz (%llu frames, %.3f s, A/V delta=%+.2f ms)\n",
                        args.audioSpec.channels, args.audioSpec.bitsPerSample, args.audioSpec.sampleRate,
                        static_cast<unsigned long long>(args.audioSpec.totalFrames), aDur, deltaMs);
            for (size_t ch = 0; ch < args.audioPeakDbfs.size(); ++ch)
                std::printf("  Channel %zu Peak     : %.1f dBFS\n", ch + 1, args.audioPeakDbfs[ch]);
        }

        if (args.hasSeekMs)
        {
            const auto& sr = args.seekResult;
            std::printf("Seek @ %lld ms       : frame=%zu pts=%.3f ms offset=0x%llX size=%u B | audioSample=%llu chunkOff=0x%llX\n",
                        static_cast<long long>(args.seekMs),
                        sr.videoFrameIndex,
                        static_cast<double>(sr.actualVideo100ns) / 10000.0,
                        static_cast<unsigned long long>(sr.videoOffset),
                        sr.videoSize,
                        static_cast<unsigned long long>(sr.audioSampleIndex),
                        static_cast<unsigned long long>(sr.audioChunkOffset));
        }

        if (args.outWavPath && SUCCEEDED(args.wavHr))
        {
            std::wprintf(L"Saved WAV            : %s (%uch %u-bit LE @ %u Hz)\n",
                         args.outWavPath, args.audioSpec.channels, args.audioSpec.bitsPerSample, args.audioSpec.sampleRate);
        }
    }

    if (!SUCCEEDED(args.hr) || FAILED(args.demuxHr) || FAILED(args.wavHr))
    {
        std::fprintf(stderr, "Probe/Demux failed: hr=0x%08X demuxHr=0x%08X wavHr=0x%08X (openRc=%d, unpackRc=%d, processRc=%d)\n",
                     args.hr, args.demuxHr, args.wavHr, r.librawOpenRc, r.librawUnpackRc, r.librawProcessRc);
        return 1;
    }

    return 0;
}
