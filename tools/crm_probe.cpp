#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include "../src/ComUtil.h"
#include "../src/CrmColorEngine.h"
#include "../src/CrmDemuxer.h"
#include "../src/CrmFrameDecoder.h"
#include "../src/CrmGpuDebayer.h"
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

struct BenchResult
{
    bool ran = false;
    bool gpuUsed = false;
    uint32_t framesDecoded = 0;
    uint32_t poolThreads = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    std::wstring gpuAdapter;
    double firstOpenMs = 0.0;
    double firstUnpackMs = 0.0;
    double firstConvertMs = 0.0;
    double firstTotalMs = 0.0;
    double totalElapsedMs = 0.0;
    double fps = 0.0;
    double cpuPercent = 0.0;
    double peakWorkingSetMb = 0.0;
};

struct WorkerArgs
{
    const wchar_t* inputPath = nullptr;
    const wchar_t* outPngPath = nullptr;
    const wchar_t* outVideoPngPath = nullptr;
    const wchar_t* outWavPath = nullptr;
    bool showTracks = false;
    bool showAudioInfo = false;
    bool hasSeekMs = false;
    int64_t seekMs = 0;
    bool runBench = false;
    bool benchGpu = false;
    CrmGpuDemosaicQuality benchDemosaic = CrmGpuDemosaicQuality::MalvarHQ;
    uint32_t benchFrames = 24;
    uint32_t benchThreads = 0;
    CrmProxyScale benchProxy = CrmProxyScale::Half;
    CrmOutputPixelFormat benchFmt = CrmOutputPixelFormat::NV12;
    uint16_t audioChannels = 2;
    bool skipLibRawProbe = false;
    bool logLutExplicit = false;
    CrmLogLutMode requestedLogLutMode = CrmLogLutMode::Authentic;
    std::wstring cubePath;
    std::shared_ptr<const CrmCubeLut> loadedCube;
    std::wstring cubeError;
    CrmResolvedColorPolicy colorPolicy{};
    CrmDecodeOptions opts{};
    HRESULT hr = E_FAIL;
    HRESULT demuxHr = S_OK;
    HRESULT wavHr = S_OK;
    HRESULT benchHr = S_OK;
    HRESULT videoOutHr = S_OK;
    CrmProbeReport report{};
    CrmImageBGR24 image{};
    CrmImageBGR24 videoImage{};
    CrmContainerInfo container{};
    CrmAudioOutputSpec audioSpec{};
    CrmSeekResult seekResult{};
    BenchResult benchResult{};
    std::vector<double> audioPeakDbfs;
};

void ResolveWorkerColorSettings(WorkerArgs& args, uint32_t gammaId, uint32_t gammaFlags)
{
    CrmLogLutMode reqMode = args.requestedLogLutMode;
    std::wstring cubeFile = args.cubePath;
    if (!args.logLutExplicit)
    {
        if (!cubeFile.empty())
        {
            reqMode = CrmLogLutMode::CustomCube;
        }
        else
        {
            const DWORD regMode = ReadCrmCodecTuningDword(L"LogLutMode", 0u);
            reqMode = (regMode <= 2u) ? static_cast<CrmLogLutMode>(regMode) : CrmLogLutMode::Authentic;
            if (reqMode == CrmLogLutMode::CustomCube)
                cubeFile = ReadCrmCodecTuningString(L"CustomCubeLutPath");
        }
    }
    args.requestedLogLutMode = reqMode;
    args.cubePath = cubeFile;
    args.loadedCube.reset();
    args.cubeError.clear();
    if (reqMode == CrmLogLutMode::CustomCube && !cubeFile.empty())
    {
        auto cube = std::make_shared<CrmCubeLut>();
        if (LoadCubeLutFromFile(cubeFile, *cube, args.cubeError))
            args.loadedCube = std::move(cube);
    }
    const bool hasValidCube = (args.loadedCube && args.loadedCube->IsValid());
    args.colorPolicy = ResolveColorPolicy(
        gammaId, gammaFlags, reqMode, hasValidCube, args.benchFmt == CrmOutputPixelFormat::RGB32);
}

uint64_t FileTimeToU64(const FILETIME& ft)
{
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

HRESULT RunDecodeBenchmark(const CrmDemuxer& demuxer, WorkerArgs& args)
{
    const auto& v = demuxer.Info().video;
    if (!v.present || v.frames.empty() || v.singleFrameTemplate.empty())
        return E_FAIL;

    CrmFrameDecoderConfig cfg{};
    cfg.singleFrameTemplate = v.singleFrameTemplate;
    cfg.stszSizeOffset = v.templateStszSizeOffset;
    cfg.mdatSizeOffset = v.templateMdatSizeOffset;
    cfg.srcWidth = v.width;
    cfg.srcHeight = v.height;
    cfg.gammaId = demuxer.Info().gamma.customGammaId;
    cfg.gammaFlags = demuxer.Info().gamma.customGammaFlags;
    cfg.rawOnly = args.benchGpu;
    cfg.proxyScale = args.benchProxy;
    cfg.outputFormat = args.benchFmt;
    cfg.logLutMode = args.requestedLogLutMode;
    cfg.customCubeLut = args.loadedCube;

    ComputeProxyOutputDimensions(cfg.srcWidth, cfg.srcHeight, cfg.proxyScale, args.benchResult.outWidth, args.benchResult.outHeight);

    std::unique_ptr<CrmGpuDebayer> gpu;
    if (args.benchGpu)
    {
        gpu = std::make_unique<CrmGpuDebayer>();
        HRESULT gpuHr = gpu->InitializeStandalone();
        if (FAILED(gpuHr))
        {
            std::fprintf(stderr, "D3D11 GPU debayer init failed (hr=0x%08X)\n", gpuHr);
            return gpuHr;
        }
        args.benchResult.gpuUsed = true;
        args.benchResult.gpuAdapter = gpu->AdapterName();
    }

    // 1. Measure single-frame Zero-Reopen latency on frame 0
    std::vector<uint8_t> frame0Bytes;
    HRESULT hr = demuxer.ReadVideoFramePayload(0, frame0Bytes);
    if (FAILED(hr))
        return hr;

    auto singleDec = std::make_unique<CrmWorkerDecoder>();
    hr = singleDec->Configure(cfg);
    if (FAILED(hr))
        return hr;

    CrmDecodedFrame f0{};
    hr = singleDec->DecodeFrame(
        frame0Bytes.data(), frame0Bytes.size(), v.frames[0].pts100ns, v.frames[0].duration100ns, 0, !args.benchGpu, f0);
    if (FAILED(hr))
        return hr;

    double gpuMs = 0.0;
    if (args.benchGpu)
    {
        IMFSample* gpuSample = nullptr;
        hr = gpu->ProcessToDxgiSample(
            f0, cfg.proxyScale, cfg.outputFormat, args.benchDemosaic, nullptr, &gpuSample, &gpuMs);
        if (gpuSample)
            gpuSample->Release();
        if (FAILED(hr))
            return hr;
    }

    args.benchResult.firstOpenMs = f0.openMs;
    args.benchResult.firstUnpackMs = f0.unpackMs;
    args.benchResult.firstConvertMs = args.benchGpu ? (f0.convertMs + gpuMs) : f0.convertMs;
    args.benchResult.firstTotalMs = f0.openMs + f0.unpackMs + args.benchResult.firstConvertMs;
    singleDec.reset();
    f0 = {};
    frame0Bytes.clear();

    // 2. Multi-thread frame-ahead ring-buffer throughput test across N frames
    const uint32_t totalToRun = (std::min<uint32_t>)(
        (std::max)(1u, args.benchFrames),
        static_cast<uint32_t>(v.frames.size()));

    auto pool = std::make_unique<CrmFrameAheadPool>();
    hr = pool->Start(cfg, args.benchThreads);
    if (FAILED(hr))
        return hr;
    args.benchResult.poolThreads = pool->ThreadCount();

    FILETIME ftCreate{}, ftExit{}, ftKernel0{}, ftUser0{}, ftKernel1{}, ftUser1{};
    GetProcessTimes(GetCurrentProcess(), &ftCreate, &ftExit, &ftKernel0, &ftUser0);

    LARGE_INTEGER freq{}, tStart{}, tEnd{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tStart);

    std::thread producer([&]() {
        for (uint32_t i = 0; i < totalToRun; ++i)
        {
            std::vector<uint8_t> payload;
            if (FAILED(demuxer.ReadVideoFramePayload(i, payload)))
                break;
            if (FAILED(pool->EnqueueFrame(std::move(payload), v.frames[i].pts100ns, v.frames[i].duration100ns)))
                break;
        }
        pool->Drain();
    });

    uint32_t decoded = 0;
    for (uint32_t i = 0; i < totalToRun; ++i)
    {
        CrmDecodedFrame df{};
        const HRESULT popHr = pool->PopCompletedFrame(df, INFINITE);
        if (FAILED(popHr) || popHr == S_FALSE)
            break;
        if (args.benchGpu)
        {
            IMFSample* gpuSample = nullptr;
            const HRESULT gpuHr = gpu->ProcessToDxgiSample(
                df, cfg.proxyScale, cfg.outputFormat, args.benchDemosaic, nullptr, &gpuSample, nullptr);
            if (gpuSample)
                gpuSample->Release();
            if (FAILED(gpuHr))
                break;
        }
        ++decoded;
    }
    producer.join();
    pool->Stop();

    QueryPerformanceCounter(&tEnd);
    GetProcessTimes(GetCurrentProcess(), &ftCreate, &ftExit, &ftKernel1, &ftUser1);

    const double elapsedMs = (freq.QuadPart > 0)
                                 ? (static_cast<double>(tEnd.QuadPart - tStart.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart))
                                 : 0.0;
    const uint64_t cpu100ns =
        (FileTimeToU64(ftKernel1) - FileTimeToU64(ftKernel0)) +
        (FileTimeToU64(ftUser1) - FileTimeToU64(ftUser0));
    const double cpuMs = static_cast<double>(cpu100ns) / 10000.0;
    const uint32_t hwCores = (std::max)(1u, std::thread::hardware_concurrency());

    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        args.benchResult.peakWorkingSetMb = static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);

    args.benchResult.ran = true;
    args.benchResult.framesDecoded = decoded;
    args.benchResult.totalElapsedMs = elapsedMs;
    args.benchResult.fps = (elapsedMs > 0.0) ? (static_cast<double>(decoded) * 1000.0 / elapsedMs) : 0.0;
    args.benchResult.cpuPercent = (elapsedMs > 0.0) ? (cpuMs / (elapsedMs * hwCores) * 100.0) : 0.0;
    return (decoded == totalToRun) ? S_OK : E_FAIL;
}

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

HRESULT RenderSingleVideoFramePng(const CrmDemuxer& demuxer, WorkerArgs& args)
{
    const auto& v = demuxer.Info().video;
    if (!v.present || v.frames.empty() || v.singleFrameTemplate.empty())
        return E_FAIL;

    const uint32_t frameIdx = (std::min<uint32_t>)(
        args.opts.frameIndex, static_cast<uint32_t>(v.frames.size() - 1u));
    std::vector<uint8_t> payload;
    HRESULT hr = demuxer.ReadVideoFramePayload(frameIdx, payload);
    if (FAILED(hr))
        return hr;

    CrmFrameDecoderConfig cfg{};
    cfg.singleFrameTemplate = v.singleFrameTemplate;
    cfg.stszSizeOffset = v.templateStszSizeOffset;
    cfg.mdatSizeOffset = v.templateMdatSizeOffset;
    cfg.srcWidth = v.width;
    cfg.srcHeight = v.height;
    cfg.gammaId = demuxer.Info().gamma.customGammaId;
    cfg.gammaFlags = demuxer.Info().gamma.customGammaFlags;
    cfg.rawOnly = args.benchGpu;
    cfg.proxyScale = args.benchProxy;
    cfg.outputFormat = CrmOutputPixelFormat::RGB32;
    cfg.logLutMode = args.requestedLogLutMode;
    cfg.customCubeLut = args.loadedCube;

    auto dec = std::make_unique<CrmWorkerDecoder>();
    hr = dec->Configure(cfg);
    if (FAILED(hr))
        return hr;

    CrmDecodedFrame df{};
    hr = dec->DecodeFrame(
        payload.data(),
        payload.size(),
        v.frames[frameIdx].pts100ns,
        v.frames[frameIdx].duration100ns,
        frameIdx,
        true,
        df);
    if (FAILED(hr))
        return hr;

    std::vector<uint8_t> rgb32Data;
    uint32_t w = df.width;
    uint32_t h = df.height;
    uint32_t stride = df.stride;
    if (args.benchGpu)
    {
        auto gpu = std::make_unique<CrmGpuDebayer>();
        hr = gpu->InitializeStandalone();
        if (FAILED(hr))
            return hr;
        const uint32_t byteSize = w * h * 4u;
        rgb32Data.resize(byteSize);
        size_t written = 0;
        hr = gpu->ProcessToCpuBuffer(
            df,
            cfg.proxyScale,
            CrmOutputPixelFormat::RGB32,
            args.benchDemosaic,
            rgb32Data.data(),
            rgb32Data.size(),
            w,
            h,
            stride,
            written);
        if (FAILED(hr))
            return hr;
    }
    else
    {
        rgb32Data = std::move(df.data);
    }

    if (rgb32Data.size() < static_cast<size_t>(stride) * h)
        return E_FAIL;

    args.videoImage.width = w;
    args.videoImage.height = h;
    args.videoImage.stride = w * 3u;
    args.videoImage.pixels.resize(static_cast<size_t>(args.videoImage.stride) * h);
    for (uint32_t y = 0; y < h; ++y)
    {
        const uint8_t* src = rgb32Data.data() + static_cast<size_t>(y) * stride;
        uint8_t* dst = args.videoImage.pixels.data() + static_cast<size_t>(y) * args.videoImage.stride;
        for (uint32_t x = 0; x < w; ++x)
        {
            dst[x * 3u + 0] = src[x * 4u + 0];
            dst[x * 3u + 1] = src[x * 4u + 1];
            dst[x * 3u + 2] = src[x * 4u + 2];
        }
    }
    return S_OK;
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

    const bool needDemuxer = args->showTracks || args->showAudioInfo || args->outWavPath != nullptr ||
                             args->hasSeekMs || args->runBench || args->outVideoPngPath != nullptr;
    if (needDemuxer)
    {
        auto demuxer = std::make_unique<CrmDemuxer>();
        args->demuxHr = demuxer->Open(stream);
        if (SUCCEEDED(args->demuxHr))
        {
            args->container = demuxer->Info();
            ResolveWorkerColorSettings(*args, args->container.gamma.customGammaId, args->container.gamma.customGammaFlags);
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
            if (args->outVideoPngPath)
                args->videoOutHr = RenderSingleVideoFramePng(*demuxer, *args);
            if (args->runBench)
                args->benchHr = RunDecodeBenchmark(*demuxer, *args);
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
    return SUCCEEDED(args->hr) && SUCCEEDED(args->demuxHr) && SUCCEEDED(args->wavHr) &&
           SUCCEEDED(args->benchHr) && SUCCEEDED(args->videoOutHr) ? 0 : 1;
}

void PrintUsage()
{
    std::printf(
        "Usage: crm_probe.exe <input.CRM> [--out <frame.png>] [--video-out <frame.png>] [--frame N] [--maxframes N]\n"
        "                     [--half|--full|--thumb] [--low-stack]\n"
        "                     [--tracks] [--audio-info] [--audio-out <out.wav>] [--audio-channels 2|4]\n"
        "                     [--seek-ms <ms>]\n"
        "                     [--log-lut auto|off|rec709|cube] [--cube <lut.cube>]\n"
        "                     [--bench] [--bench-frames N] [--proxy full|half|quarter]\n"
        "                     [--fmt nv12|p010|rgb32] [--threads N] [--gpu] [--demosaic hq|bilinear]\n");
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
        else if (wcscmp(argv[i], L"--video-out") == 0 && i + 1 < argc)
        {
            args.outVideoPngPath = argv[++i];
        }
        else if (wcscmp(argv[i], L"--log-lut") == 0 && i + 1 < argc)
        {
            const wchar_t* m = argv[++i];
            if (_wcsicmp(m, L"auto") == 0)
            {
                args.logLutExplicit = false;
            }
            else if (_wcsicmp(m, L"off") == 0 || _wcsicmp(m, L"authentic") == 0)
            {
                args.logLutExplicit = true;
                args.requestedLogLutMode = CrmLogLutMode::Authentic;
            }
            else if (_wcsicmp(m, L"rec709") == 0 || _wcsicmp(m, L"709") == 0)
            {
                args.logLutExplicit = true;
                args.requestedLogLutMode = CrmLogLutMode::AutoRec709;
            }
            else if (_wcsicmp(m, L"cube") == 0)
            {
                args.logLutExplicit = true;
                args.requestedLogLutMode = CrmLogLutMode::CustomCube;
            }
            else
            {
                PrintUsage();
                return 2;
            }
        }
        else if (wcscmp(argv[i], L"--cube") == 0 && i + 1 < argc)
        {
            args.cubePath = argv[++i];
            if (!args.logLutExplicit)
            {
                args.logLutExplicit = true;
                args.requestedLogLutMode = CrmLogLutMode::CustomCube;
            }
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
        else if (wcscmp(argv[i], L"--bench") == 0)
        {
            args.runBench = true;
        }
        else if (wcscmp(argv[i], L"--bench-frames") == 0 && i + 1 < argc)
        {
            args.runBench = true;
            args.benchFrames = static_cast<uint32_t>((std::max)(1, _wtoi(argv[++i])));
        }
        else if (wcscmp(argv[i], L"--proxy") == 0 && i + 1 < argc)
        {
            const wchar_t* p = argv[++i];
            if (_wcsicmp(p, L"full") == 0)
                args.benchProxy = CrmProxyScale::Full;
            else if (_wcsicmp(p, L"quarter") == 0)
                args.benchProxy = CrmProxyScale::Quarter;
            else
                args.benchProxy = CrmProxyScale::Half;
        }
        else if (wcscmp(argv[i], L"--fmt") == 0 && i + 1 < argc)
        {
            const wchar_t* f = argv[++i];
            if (_wcsicmp(f, L"p010") == 0)
                args.benchFmt = CrmOutputPixelFormat::P010;
            else if (_wcsicmp(f, L"rgb32") == 0)
                args.benchFmt = CrmOutputPixelFormat::RGB32;
            else
                args.benchFmt = CrmOutputPixelFormat::NV12;
        }
        else if (wcscmp(argv[i], L"--threads") == 0 && i + 1 < argc)
        {
            args.benchThreads = static_cast<uint32_t>((std::max)(0, _wtoi(argv[++i])));
        }
        else if (wcscmp(argv[i], L"--gpu") == 0)
        {
            args.benchGpu = true;
        }
        else if (wcscmp(argv[i], L"--demosaic") == 0 && i + 1 < argc)
        {
            const wchar_t* dm = argv[++i];
            if (_wcsicmp(dm, L"bilinear") == 0)
                args.benchDemosaic = CrmGpuDemosaicQuality::Bilinear;
            else
                args.benchDemosaic = CrmGpuDemosaicQuality::MalvarHQ;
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

    const bool hasDemuxFlags = args.showTracks || args.showAudioInfo || args.outWavPath != nullptr ||
                             args.hasSeekMs || args.runBench || args.outVideoPngPath != nullptr;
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

    if ((args.showTracks || args.showAudioInfo || args.outWavPath || args.hasSeekMs || args.runBench || args.outVideoPngPath) && SUCCEEDED(args.demuxHr))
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
        std::wprintf(L"Color Pipeline       : %s (encode=%s, BT.2020=%s)\n",
                     LogLutModeLabel(args.colorPolicy.effectiveMode),
                     TransferCurveLabel(args.colorPolicy.encodeCurve),
                     args.colorPolicy.signaling.useBt2020Gamut ? L"yes" : L"no");
        if (!args.cubeError.empty())
            std::wprintf(L"Custom .cube Warning : %s (%s)\n", args.cubeError.c_str(), args.cubePath.c_str());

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

        if (args.outVideoPngPath && SUCCEEDED(args.videoOutHr))
        {
            ComInitGuard comGuard;
            const HRESULT saveHr = SaveBGR24ToPng(args.videoImage, args.outVideoPngPath);
            if (FAILED(saveHr))
            {
                std::fwprintf(stderr, L"Failed to save video PNG '%s': 0x%08X\n", args.outVideoPngPath, saveHr);
                return 1;
            }
            std::wprintf(L"Saved Video PNG      : %s (%ux%u)\n",
                         args.outVideoPngPath, args.videoImage.width, args.videoImage.height);
        }

        if (args.outWavPath && SUCCEEDED(args.wavHr))
        {
            std::wprintf(L"Saved WAV            : %s (%uch %u-bit LE @ %u Hz)\n",
                         args.outWavPath, args.audioSpec.channels, args.audioSpec.bitsPerSample, args.audioSpec.sampleRate);
        }

        if (args.benchResult.ran)
        {
            const auto& br = args.benchResult;
            const char* proxyStr = (args.benchProxy == CrmProxyScale::Full)
                                       ? "Full (1/1)"
                                       : (args.benchProxy == CrmProxyScale::Quarter ? "Quarter (1/4)" : "Half (1/2)");
            const char* fmtStr = (args.benchFmt == CrmOutputPixelFormat::P010)
                                     ? "P010"
                                     : (args.benchFmt == CrmOutputPixelFormat::RGB32 ? "RGB32" : "NV12");
            if (br.gpuUsed)
            {
                const char* dmStr = (args.benchDemosaic == CrmGpuDemosaicQuality::Bilinear) ? "Bilinear" : "MalvarHQ";
                std::wprintf(
                    L"Decode Benchmark     : %S %ux%u %S (%u pool threads, GPU D3D11 [%s], %S)\n"
                    L"  First Frame (Seek) : %.1f ms total (open=%.2f ms, unpack=%.1f ms, raw+gpu=%.1f ms)\n",
                    proxyStr, br.outWidth, br.outHeight, fmtStr, br.poolThreads,
                    br.gpuAdapter.empty() ? L"Adapter" : br.gpuAdapter.c_str(), dmStr,
                    br.firstTotalMs, br.firstOpenMs, br.firstUnpackMs, br.firstConvertMs);
            }
            else
            {
                std::printf(
                    "Decode Benchmark     : %s %ux%u %s (%u pool threads, CPU)\n"
                    "  First Frame (Seek) : %.1f ms total (open=%.2f ms, unpack=%.1f ms, color/fmt=%.1f ms)\n",
                    proxyStr, br.outWidth, br.outHeight, fmtStr, br.poolThreads,
                    br.firstTotalMs, br.firstOpenMs, br.firstUnpackMs, br.firstConvertMs);
            }
            std::printf(
                "  Ring-Buffer Run    : %u frames in %.1f ms -> %.2f fps (%.1f ms/frame avg)\n"
                "  CPU / Peak Memory  : %.1f%% CPU, %.1f MB Peak Working Set\n",
                br.framesDecoded, br.totalElapsedMs, br.fps,
                (br.framesDecoded > 0) ? (br.totalElapsedMs / br.framesDecoded) : 0.0,
                br.cpuPercent, br.peakWorkingSetMb);
        }
    }

    if (!SUCCEEDED(args.hr) || FAILED(args.demuxHr) || FAILED(args.wavHr) ||
        FAILED(args.benchHr) || FAILED(args.videoOutHr))
    {
        std::fprintf(stderr, "Probe/Demux/Bench failed: hr=0x%08X demuxHr=0x%08X wavHr=0x%08X benchHr=0x%08X videoOutHr=0x%08X (openRc=%d, unpackRc=%d, processRc=%d)\n",
                     args.hr, args.demuxHr, args.wavHr, args.benchHr, args.videoOutHr, r.librawOpenRc, r.librawUnpackRc, r.librawProcessRc);
        return 1;
    }

    return 0;
}
