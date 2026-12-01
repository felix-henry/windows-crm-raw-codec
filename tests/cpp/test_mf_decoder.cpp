#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <objbase.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <shlwapi.h>
#include <wincodec.h>

#include "../../src/ComUtil.h"
#include "../../src/CrmColorEngine.h"
#include "../../src/Guid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace
{
using FnDllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
using FnDllCanUnloadNow = HRESULT(STDAPICALLTYPE*)();

void AppendBE32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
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

HRESULT SaveBgraOrNv12ToPng(
    const BYTE* data,
    DWORD dataLen,
    UINT32 w,
    UINT32 h,
    const GUID& subtype,
    const wchar_t* outPath)
{
    std::vector<uint8_t> bgr24(static_cast<size_t>(w) * h * 3u);
    if (subtype == MFVideoFormat_RGB32)
    {
        if (dataLen < static_cast<DWORD>(w * h * 4u))
            return E_FAIL;
        for (UINT32 y = 0; y < h; ++y)
        {
            const BYTE* s = data + static_cast<size_t>(y) * w * 4u;
            uint8_t* d = bgr24.data() + static_cast<size_t>(y) * w * 3u;
            for (UINT32 x = 0; x < w; ++x)
            {
                d[x * 3 + 0] = s[x * 4 + 0];
                d[x * 3 + 1] = s[x * 4 + 1];
                d[x * 3 + 2] = s[x * 4 + 2];
            }
        }
    }
    else if (subtype == MFVideoFormat_NV12)
    {
        if (dataLen < static_cast<DWORD>((w * h * 3u) / 2u))
            return E_FAIL;
        const BYTE* yPlane = data;
        const BYTE* uvPlane = data + static_cast<size_t>(w) * h;
        for (UINT32 y = 0; y < h; ++y)
        {
            for (UINT32 x = 0; x < w; ++x)
            {
                const int Y = static_cast<int>(yPlane[static_cast<size_t>(y) * w + x]) - 16;
                const int U = static_cast<int>(uvPlane[static_cast<size_t>(y / 2u) * w + (x & ~1u) + 0]) - 128;
                const int V = static_cast<int>(uvPlane[static_cast<size_t>(y / 2u) * w + (x & ~1u) + 1]) - 128;
                const int c = (298 * Y + 128);
                const int r = (c + 459 * V) >> 8;
                const int g = (c - 55 * U - 136 * V) >> 8;
                const int b = (c + 541 * U) >> 8;
                uint8_t* d = bgr24.data() + (static_cast<size_t>(y) * w + x) * 3u;
                d[0] = static_cast<uint8_t>((std::min)(255, (std::max)(0, b)));
                d[1] = static_cast<uint8_t>((std::min)(255, (std::max)(0, g)));
                d[2] = static_cast<uint8_t>((std::min)(255, (std::max)(0, r)));
            }
        }
    }
    else
    {
        // P010: extract MSB 8-bit Y + UV preview
        if (dataLen < static_cast<DWORD>(w * h * 3u))
            return E_FAIL;
        const auto* yPlane = reinterpret_cast<const uint16_t*>(data);
        const auto* uvPlane = reinterpret_cast<const uint16_t*>(data + static_cast<size_t>(w) * h * 2u);
        for (UINT32 y = 0; y < h; ++y)
        {
            for (UINT32 x = 0; x < w; ++x)
            {
                const int Y = static_cast<int>(yPlane[static_cast<size_t>(y) * w + x] >> 8) - 16;
                const int U = static_cast<int>(uvPlane[static_cast<size_t>(y / 2u) * w + (x & ~1u) + 0] >> 8) - 128;
                const int V = static_cast<int>(uvPlane[static_cast<size_t>(y / 2u) * w + (x & ~1u) + 1] >> 8) - 128;
                const int c = (298 * Y + 128);
                const int r = (c + 459 * V) >> 8;
                const int g = (c - 55 * U - 136 * V) >> 8;
                const int b = (c + 541 * U) >> 8;
                uint8_t* d = bgr24.data() + (static_cast<size_t>(y) * w + x) * 3u;
                d[0] = static_cast<uint8_t>((std::min)(255, (std::max)(0, b)));
                d[1] = static_cast<uint8_t>((std::min)(255, (std::max)(0, g)));
                d[2] = static_cast<uint8_t>((std::min)(255, (std::max)(0, r)));
            }
        }
    }

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
        return hr;

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr))
        hr = stream->InitializeFromFilename(outPath, GENERIC_WRITE);
    if (SUCCEEDED(hr))
        hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr))
        hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr))
        hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr))
        hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr))
        hr = frame->SetSize(w, h);
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr))
        hr = frame->SetPixelFormat(&pf);
    if (SUCCEEDED(hr))
        hr = frame->WritePixels(h, w * 3u, static_cast<UINT>(bgr24.size()), bgr24.data());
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

struct ContractWorkerArgs
{
    IMFTransform* mft = nullptr;
    int failures = 0;
};

DWORD WINAPI RunMftContractWorker(LPVOID param)
{
    auto* a = static_cast<ContractWorkerArgs*>(param);
    ComInitGuard comGuard;
    IMFTransform* mft = a->mft;

    DWORD inMin = 0, inMax = 0, outMin = 0, outMax = 0, inCnt = 0, outCnt = 0;
    if (FAILED(mft->GetStreamLimits(&inMin, &inMax, &outMin, &outMax)) ||
        inMin != 1 || inMax != 1 || outMin != 1 || outMax != 1 ||
        FAILED(mft->GetStreamCount(&inCnt, &outCnt)) || inCnt != 1 || outCnt != 1)
    {
        std::fprintf(stderr, "MFT stream limits/counts invalid\n");
        ++a->failures;
    }

    IMFMediaType* availIn = nullptr;
    GUID sub = GUID_NULL;
    if (FAILED(mft->GetInputAvailableType(0, 0, &availIn)) || !availIn ||
        FAILED(availIn->GetGUID(MF_MT_SUBTYPE, &sub)) || sub != MFVideoFormat_CCRX)
    {
        std::fprintf(stderr, "MFT GetInputAvailableType(0) invalid\n");
        ++a->failures;
    }
    if (availIn)
        availIn->Release();

    // Verify D3D11 awareness attributes (GetAttributes & GetOutputStreamAttributes)
    {
        IMFAttributes* mftAttrs = nullptr;
        UINT32 d3dAware = 0;
        if (FAILED(mft->GetAttributes(&mftAttrs)) || !mftAttrs ||
            FAILED(mftAttrs->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware)) || d3dAware != TRUE)
        {
            std::fprintf(stderr, "MFT missing MF_SA_D3D11_AWARE=TRUE on GetAttributes\n");
            ++a->failures;
        }
        if (mftAttrs)
            mftAttrs->Release();

        IMFAttributes* outAttrs = nullptr;
        UINT32 outD3dAware = 0;
        if (FAILED(mft->GetOutputStreamAttributes(0, &outAttrs)) || !outAttrs ||
            FAILED(outAttrs->GetUINT32(MF_SA_D3D11_AWARE, &outD3dAware)) || outD3dAware != TRUE)
        {
            std::fprintf(stderr, "MFT missing MF_SA_D3D11_AWARE=TRUE on GetOutputStreamAttributes\n");
            ++a->failures;
        }
        if (outAttrs)
            outAttrs->Release();
    }

    // Reject SetOutputType before SetInputType
    IMFMediaType* dummyOut = nullptr;
    if (SUCCEEDED(MFCreateMediaType(&dummyOut)))
    {
        dummyOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        dummyOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        if (mft->SetOutputType(0, dummyOut, 0) != MF_E_TRANSFORM_TYPE_NOT_SET)
        {
            std::fprintf(stderr, "Expected MF_E_TRANSFORM_TYPE_NOT_SET on premature SetOutputType\n");
            ++a->failures;
        }
        if (mft->SetInputType(0, dummyOut, 0) != MF_E_INVALIDMEDIATYPE)
        {
            std::fprintf(stderr, "Expected MF_E_INVALIDMEDIATYPE for non-CCRX input\n");
            ++a->failures;
        }
        dummyOut->Release();
    }

    // Build minimal dummy CCRX input type with synthetic 64B template and verify NV12/P010/RGB32 negotiation + corrupt frame handling
    std::vector<uint8_t> tpl(64, 0);
    AppendBE32(tpl, 24);
    IMFMediaType* ccrxIn = nullptr;
    if (SUCCEEDED(MFCreateMediaType(&ccrxIn)))
    {
        ccrxIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        ccrxIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_CCRX);
        MFSetAttributeSize(ccrxIn, MF_MT_FRAME_SIZE, 640, 480);
        MFSetAttributeRatio(ccrxIn, MF_MT_FRAME_RATE, 25, 1);
        ccrxIn->SetBlob(CRM_MT_CRX_TEMPLATE, tpl.data(), static_cast<UINT32>(tpl.size()));
        const UINT64 patch = (static_cast<UINT64>(48) << 32) | 56ULL;
        ccrxIn->SetUINT64(CRM_MT_CRX_PATCH_OFFSETS, patch);

        if (FAILED(mft->SetInputType(0, ccrxIn, 0)))
        {
            std::fprintf(stderr, "SetInputType(CCRX) failed\n");
            ++a->failures;
        }
        else
        {
            const GUID expectedOut[3]{MFVideoFormat_NV12, MFVideoFormat_P010, MFVideoFormat_RGB32};
            for (DWORD i = 0; i < 3; ++i)
            {
                IMFMediaType* mtOut = nullptr;
                GUID outSub = GUID_NULL;
                UINT32 ow = 0, oh = 0;
                if (FAILED(mft->GetOutputAvailableType(0, i, &mtOut)) || !mtOut ||
                    FAILED(mtOut->GetGUID(MF_MT_SUBTYPE, &outSub)) || outSub != expectedOut[i] ||
                    FAILED(MFGetAttributeSize(mtOut, MF_MT_FRAME_SIZE, &ow, &oh)) || ow == 0 || oh == 0)
                {
                    std::fprintf(stderr, "GetOutputAvailableType(%lu) failed\n", i);
                    ++a->failures;
                }
                if (mtOut)
                {
                    if (i == 0 && FAILED(mft->SetOutputType(0, mtOut, 0)))
                    {
                        std::fprintf(stderr, "SetOutputType(NV12) failed\n");
                        ++a->failures;
                    }
                    mtOut->Release();
                }
            }

            // Feed one corrupt CRX frame, drain cleanly, ensure ProcessOutput returns failure (not crash)
            MFT_OUTPUT_STREAM_INFO osi{};
            mft->GetOutputStreamInfo(0, &osi);
            IMFSample* badSample = nullptr;
            IMFMediaBuffer* badBuf = nullptr;
            if (SUCCEEDED(MFCreateMemoryBuffer(32, &badBuf)) && SUCCEEDED(MFCreateSample(&badSample)))
            {
                BYTE* p = nullptr;
                badBuf->Lock(&p, nullptr, nullptr);
                std::memset(p, 0xCC, 32);
                badBuf->Unlock();
                badBuf->SetCurrentLength(32);
                badSample->AddBuffer(badBuf);

                mft->ProcessInput(0, badSample, 0);
                mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);

                IMFSample* outS = nullptr;
                IMFMediaBuffer* outB = nullptr;
                MFCreateMemoryBuffer(osi.cbSize > 0 ? osi.cbSize : 4096, &outB);
                MFCreateSample(&outS);
                outS->AddBuffer(outB);
                MFT_OUTPUT_DATA_BUFFER db{};
                db.pSample = outS;
                DWORD st = 0;
                const HRESULT outHr = mft->ProcessOutput(0, 1, &db, &st);
                if (SUCCEEDED(outHr))
                {
                    std::fprintf(stderr, "Corrupt CRX frame unexpectedly succeeded\n");
                    ++a->failures;
                }
                outB->Release();
                outS->Release();
            }
            if (badBuf)
                badBuf->Release();
            if (badSample)
                badSample->Release();

            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);

            // Verify dynamic BT.2020 / ST.2084 vs BT.709 signaling on P010 output for HDR PQ input
            ccrxIn->SetUINT32(CRM_MT_GAMMA_ID, 0x26u);
            ccrxIn->SetUINT32(CRM_MT_GAMMA_FLAGS, 2u);
            if (SUCCEEDED(mft->SetInputType(0, ccrxIn, 0)))
            {
                IMFMediaType* p010Mt = nullptr;
                if (SUCCEEDED(mft->GetOutputAvailableType(0, 1, &p010Mt)) && p010Mt)
                {
                    UINT32 primaries = 0, transFn = 0, yuvMat = 0;
                    p010Mt->GetUINT32(MF_MT_VIDEO_PRIMARIES, &primaries);
                    p010Mt->GetUINT32(MF_MT_TRANSFER_FUNCTION, &transFn);
                    p010Mt->GetUINT32(MF_MT_YUV_MATRIX, &yuvMat);

                    const DWORD regMode = ReadCrmCodecTuningDword(L"LogLutMode", 0u);
                    if (regMode == 0u)
                    {
                        if (primaries != MFVideoPrimaries_BT2020 ||
                            transFn != MFVideoTransFunc_2084 ||
                            yuvMat != MFVideoTransferMatrix_BT2020_10)
                        {
                            std::fprintf(stderr, "Expected BT.2020/2084 P010 signaling for HDR PQ Authentic mode\n");
                            ++a->failures;
                        }
                    }
                    else if (primaries == 0 || transFn == 0 || yuvMat == 0)
                    {
                        std::fprintf(stderr, "Missing color signaling attributes on P010 output\n");
                        ++a->failures;
                    }
                    p010Mt->Release();
                }
            }
        }
        ccrxIn->Release();
    }

    // Color Engine & .cube 3D-LUT verification on heap (< 4 KB stack)
    {
        wchar_t tmpDir[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmpDir);
        const std::wstring cubePath = std::wstring(tmpDir) + L"crm_contract_swap_" + std::to_wstring(GetCurrentProcessId()) + L".cube";
        {
            std::ofstream out(cubePath.c_str(), std::ios::binary);
            out << "# Synthetic test LUT\nTITLE \"UnitSwap\"\nLUT_3D_SIZE 4\nDOMAIN_MIN 0.0 0.0 0.0\nDOMAIN_MAX 1.0 1.0 1.0\n";
            for (int b = 0; b < 4; ++b)
            {
                for (int g = 0; g < 4; ++g)
                {
                    for (int r = 0; r < 4; ++r)
                        out << (g / 3.0f) << ' ' << (b / 3.0f) << ' ' << (r / 3.0f) << '\n';
                }
            }
        }
        auto cube = std::make_unique<CrmCubeLut>();
        std::wstring err;
        if (!LoadCubeLutFromFile(cubePath, *cube, err) || !cube->IsValid() ||
            cube->size != 4u || cube->title != "UnitSwap")
        {
            std::fprintf(stderr, "Failed loading valid synthetic .cube LUT\n");
            ++a->failures;
        }
        else
        {
            float sr = 0.0f, sg = 0.0f, sb = 0.0f;
            SampleCubeLutTrilinear(*cube, 0.2f, 0.5f, 0.8f, sr, sg, sb);
            if (std::fabs(sr - 0.5f) > 0.01f || std::fabs(sg - 0.8f) > 0.01f || std::fabs(sb - 0.2f) > 0.01f)
            {
                std::fprintf(stderr, "Trilinear .cube sample mismatch: got (%.3f, %.3f, %.3f)\n", sr, sg, sb);
                ++a->failures;
            }
        }
        DeleteFileW(cubePath.c_str());

        const std::wstring badCubePath = std::wstring(tmpDir) + L"crm_contract_bad1d_" + std::to_wstring(GetCurrentProcessId()) + L".cube";
        {
            std::ofstream out(badCubePath.c_str(), std::ios::binary);
            out << "LUT_1D_SIZE 16\n";
        }
        if (LoadCubeLutFromFile(badCubePath, *cube, err))
        {
            std::fprintf(stderr, "Malformed 1D .cube LUT unexpectedly succeeded\n");
            ++a->failures;
        }
        DeleteFileW(badCubePath.c_str());

        const auto pPqAuth = ResolveColorPolicy(0x26u, 2u, CrmLogLutMode::Authentic, false, false);
        const auto pPqCube = ResolveColorPolicy(0x26u, 2u, CrmLogLutMode::CustomCube, true, false);
        const auto pLogRec = ResolveColorPolicy(0x19u, 0x8002u, CrmLogLutMode::AutoRec709, false, false);
        const auto pLogFallback = ResolveColorPolicy(0x19u, 0x8002u, CrmLogLutMode::CustomCube, false, false);
        if (pPqAuth.encodeCurve != CrmTransferCurve::HdrPq ||
            pPqAuth.signaling.primaries != MFVideoPrimaries_BT2020 ||
            pPqAuth.signaling.transferFunction != MFVideoTransFunc_2084 ||
            pPqAuth.signaling.yuvMatrix != MFVideoTransferMatrix_BT2020_10 ||
            !pPqCube.applyCubeLut ||
            pPqCube.encodeCurve != CrmTransferCurve::HdrPq ||
            pPqCube.signaling.primaries != MFVideoPrimaries_BT709 ||
            pLogRec.encodeCurve != CrmTransferCurve::Srgb ||
            pLogFallback.effectiveMode != CrmLogLutMode::AutoRec709)
        {
            std::fprintf(stderr, "ResolveColorPolicy matrix verification failed\n");
            ++a->failures;
        }

        const CrmTransferCurve curves[] = {
            CrmTransferCurve::Srgb,
            CrmTransferCurve::CLog2,
            CrmTransferCurve::CLog3,
            CrmTransferCurve::HdrPq,
            CrmTransferCurve::HdrHlg};
        for (CrmTransferCurve c : curves)
        {
            const float v0 = EncodeLinearComponent(0.0f, c, 2.0f, 0.14f);
            const float v1 = EncodeLinearComponent(0.18f, c, 2.0f, 0.14f);
            const float v2 = EncodeLinearComponent(0.95f, c, 2.0f, 0.14f);
            if (!(v0 >= 0.0f && v0 <= v1 && v1 <= v2 && v2 <= 1.0f))
            {
                std::fprintf(stderr, "EncodeLinearComponent monotonicity/bounds failed for curve %u\n", static_cast<unsigned>(c));
                ++a->failures;
            }
        }
    }

    return (a->failures == 0) ? 0 : 1;
}

int RunContractCheck(const wchar_t* decoderDllPath)
{
    ComInitGuard comGuard;
    if (FAILED(MFStartup(MF_VERSION)))
        return 1;

    HMODULE mod = LoadLibraryW(decoderDllPath);
    if (!mod)
    {
        std::fwprintf(stderr, L"LoadLibraryW failed for %s (%lu)\n", decoderDllPath, GetLastError());
        MFShutdown();
        return 1;
    }

    auto fnGetClass = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    auto fnCanUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(mod, "DllCanUnloadNow"));
    IClassFactory* factory = nullptr;
    IMFTransform* mft = nullptr;
    int failures = 0;

    if (!fnGetClass || !fnCanUnload ||
        FAILED(fnGetClass(CLSID_CRMVideoDecoderMFT, IID_IClassFactory, reinterpret_cast<void**>(&factory))) ||
        FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&mft))))
    {
        std::fprintf(stderr, "Failed to instantiate CLSID_CRMVideoDecoderMFT\n");
        ++failures;
    }
    else
    {
        ContractWorkerArgs args{};
        args.mft = mft;
        constexpr DWORD kStackSizeParamIsReservation = 0x00010000;
        HANDLE th = CreateThread(nullptr, 256 * 1024, &RunMftContractWorker, &args, kStackSizeParamIsReservation, nullptr);
        if (!th)
        {
            ++failures;
        }
        else
        {
            WaitForSingleObject(th, INFINITE);
            CloseHandle(th);
            failures += args.failures;
        }
    }

    if (mft)
        mft->Release();
    if (factory)
        factory->Release();
    if (failures == 0 && fnCanUnload && fnCanUnload() != S_OK)
    {
        std::fprintf(stderr, "DllCanUnloadNow != S_OK on CRMVideoDecoder.dll\n");
        ++failures;
    }

    FreeLibrary(mod);
    MFShutdown();
    if (failures == 0)
        std::printf("CRMVideoDecoder MFT contract & 256KB corrupt-frame checks: OK\n");
    return (failures == 0) ? 0 : 1;
}

HRESULT OpenCrmSource(
    HMODULE srcMod,
    const wchar_t* crmPath,
    IMFMediaSource** ppSource,
    IMFPresentationDescriptor** ppPd)
{
    *ppSource = nullptr;
    *ppPd = nullptr;
    auto fnGetClass = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(srcMod, "DllGetClassObject"));
    if (!fnGetClass)
        return E_FAIL;

    IClassFactory* factory = nullptr;
    IMFByteStreamHandler* handler = nullptr;
    IStream* st = nullptr;
    IMFByteStream* bs = nullptr;
    HRESULT hr = fnGetClass(CLSID_CRMMediaByteStreamHandler, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    if (SUCCEEDED(hr))
        hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&handler));
    if (SUCCEEDED(hr))
        hr = SHCreateStreamOnFileEx(crmPath, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &st);
    if (SUCCEEDED(hr))
        hr = MFCreateMFByteStreamOnStream(st, &bs);

    if (SUCCEEDED(hr))
    {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        auto* cb = new SyncHandlerCallback();
        cb->doneEvent = ev;
        hr = handler->BeginCreateObject(bs, crmPath, MF_RESOLUTION_MEDIASOURCE, nullptr, nullptr, cb, nullptr);
        if (SUCCEEDED(hr))
        {
            WaitForSingleObject(ev, 10000);
            MF_OBJECT_TYPE objType = MF_OBJECT_INVALID;
            IUnknown* unk = nullptr;
            if (cb->result && SUCCEEDED(handler->EndCreateObject(cb->result, &objType, &unk)) && unk)
            {
                hr = unk->QueryInterface(IID_PPV_ARGS(ppSource));
                unk->Release();
            }
            else
            {
                hr = E_FAIL;
            }
            if (cb->result)
                cb->result->Release();
        }
        cb->Release();
        CloseHandle(ev);
    }

    if (SUCCEEDED(hr))
        hr = (*ppSource)->CreatePresentationDescriptor(ppPd);

    if (bs)
        bs->Release();
    if (st)
        st->Release();
    if (handler)
        handler->Release();
    if (factory)
        factory->Release();
    return hr;
}

bool CollectStartedVideoStream(IMFMediaSource* src, IMFMediaStream** ppVideoStream)
{
    *ppVideoStream = nullptr;
    for (int i = 0; i < 16; ++i)
    {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(src->GetEvent(0, &ev)) || !ev)
            return false;
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        if (met == MENewStream || met == MEUpdatedStream)
        {
            PROPVARIANT pv{};
            PropVariantInit(&pv);
            if (!*ppVideoStream && SUCCEEDED(ev->GetValue(&pv)) && pv.vt == VT_UNKNOWN && pv.punkVal)
            {
                IMFMediaStream* ms = nullptr;
                if (SUCCEEDED(pv.punkVal->QueryInterface(IID_PPV_ARGS(&ms))) && ms)
                {
                    IMFStreamDescriptor* sd = nullptr;
                    DWORD id = 99;
                    if (SUCCEEDED(ms->GetStreamDescriptor(&sd)) && SUCCEEDED(sd->GetStreamIdentifier(&id)) && id == 0)
                        *ppVideoStream = ms;
                    else
                        ms->Release();
                    if (sd)
                        sd->Release();
                }
            }
            PropVariantClear(&pv);
        }
        else if (met == MESourceStarted || met == MESourceSeeked)
        {
            ev->Release();
            return (*ppVideoStream != nullptr);
        }
        ev->Release();
    }
    return false;
}

bool PullNextVideoSample(IMFMediaStream* videoStream, IMFSample** ppSample)
{
    *ppSample = nullptr;
    if (FAILED(videoStream->RequestSample(nullptr)))
        return false;
    for (int i = 0; i < 8; ++i)
    {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(videoStream->GetEvent(0, &ev)) || !ev)
            return false;
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        if (met == MEMediaSample)
        {
            PROPVARIANT pv{};
            PropVariantInit(&pv);
            bool ok = false;
            if (SUCCEEDED(ev->GetValue(&pv)) && pv.vt == VT_UNKNOWN && pv.punkVal)
                ok = SUCCEEDED(pv.punkVal->QueryInterface(IID_PPV_ARGS(ppSample)));
            PropVariantClear(&pv);
            ev->Release();
            return ok;
        }
        ev->Release();
    }
    return false;
}

struct LivePipelineArgs
{
    const wchar_t* crmPath = nullptr;
    const wchar_t* srcDll = nullptr;
    const wchar_t* decDll = nullptr;
    const wchar_t* outPng = nullptr;
    GUID targetFmt = GUID_NULL; // GUID_NULL -> test NV12, P010 & RGB32
    int frameCount = 4;
    bool useGpu = false;
    int exitCode = 1;
};

HRESULT CreateTestD3D11AndManager(
    ID3D11Device** ppDevice,
    IMFDXGIDeviceManager** ppMgr,
    UINT* pResetToken)
{
    *ppDevice = nullptr;
    *ppMgr = nullptr;
    *pResetToken = 0;

    static constexpr D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0};

    ID3D11Device* dev = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        kLevels, _countof(kLevels), D3D11_SDK_VERSION, &dev, &fl, nullptr);
    if (FAILED(hr))
    {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            kLevels, _countof(kLevels), D3D11_SDK_VERSION, &dev, &fl, nullptr);
    }
    if (FAILED(hr) || !dev)
        return FAILED(hr) ? hr : E_FAIL;

    ID3D10Multithread* mt = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&mt))) && mt)
    {
        mt->SetMultithreadProtected(TRUE);
        mt->Release();
    }

    UINT token = 0;
    IMFDXGIDeviceManager* mgr = nullptr;
    hr = MFCreateDXGIDeviceManager(&token, &mgr);
    if (SUCCEEDED(hr) && mgr)
        hr = mgr->ResetDevice(dev, token);

    if (SUCCEEDED(hr))
    {
        *ppDevice = dev;
        *ppMgr = mgr;
        *pResetToken = token;
    }
    else
    {
        if (mgr)
            mgr->Release();
        dev->Release();
    }
    return hr;
}

bool ExtractMftSampleBytes(
    IMFSample* sample,
    ID3D11Device* d3dDev,
    UINT32 w,
    UINT32 h,
    const GUID& subtype,
    DWORD expectedBytes,
    std::vector<BYTE>& outBytes,
    bool& outWasDxgiTex)
{
    outWasDxgiTex = false;
    outBytes.clear();
    if (!sample)
        return false;

    IMFMediaBuffer* buf = nullptr;
    if (FAILED(sample->GetBufferByIndex(0, &buf)) || !buf)
        return false;

    IMFDXGIBuffer* dxgiBuf = nullptr;
    if (d3dDev && SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&dxgiBuf))) && dxgiBuf)
    {
        ID3D11Texture2D* tex = nullptr;
        HRESULT hr = dxgiBuf->GetResource(IID_PPV_ARGS(&tex));
        dxgiBuf->Release();
        buf->Release();
        if (FAILED(hr) || !tex)
            return false;

        outWasDxgiTex = true;
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        if (td.Width != w || td.Height != h)
        {
            tex->Release();
            return false;
        }

        D3D11_TEXTURE2D_DESC stgDesc = td;
        stgDesc.MipLevels = 1;
        stgDesc.ArraySize = 1;
        stgDesc.Usage = D3D11_USAGE_STAGING;
        stgDesc.BindFlags = 0;
        stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stgDesc.MiscFlags = 0;

        ID3D11Texture2D* stg = nullptr;
        if (FAILED(d3dDev->CreateTexture2D(&stgDesc, nullptr, &stg)) || !stg)
        {
            tex->Release();
            return false;
        }
        ID3D11DeviceContext* ctx = nullptr;
        d3dDev->GetImmediateContext(&ctx);
        if (!ctx)
        {
            stg->Release();
            tex->Release();
            return false;
        }
        ctx->CopyResource(stg, tex);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT mapHr = ctx->Map(stg, 0, D3D11_MAP_READ, 0, &mapped);
        bool copyOk = false;
        if (SUCCEEDED(mapHr))
        {
            outBytes.resize(expectedBytes);
            const auto* srcBase = static_cast<const BYTE*>(mapped.pData);
            if (subtype == MFVideoFormat_RGB32)
            {
                const UINT32 rowBytes = w * 4u;
                for (UINT32 y = 0; y < h; ++y)
                    std::memcpy(outBytes.data() + static_cast<size_t>(y) * rowBytes, srcBase + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
                copyOk = true;
            }
            else
            {
                const UINT32 rowBytes = (subtype == MFVideoFormat_P010) ? (w * 2u) : w;
                const size_t yBytes = static_cast<size_t>(rowBytes) * h;
                for (UINT32 y = 0; y < h; ++y)
                    std::memcpy(outBytes.data() + static_cast<size_t>(y) * rowBytes, srcBase + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
                const BYTE* srcUv = srcBase + static_cast<size_t>(h) * mapped.RowPitch;
                BYTE* dstUv = outBytes.data() + yBytes;
                for (UINT32 y = 0; y < h / 2u; ++y)
                    std::memcpy(dstUv + static_cast<size_t>(y) * rowBytes, srcUv + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
                copyOk = true;
            }
            ctx->Unmap(stg, 0);
        }
        ctx->Release();
        stg->Release();
        tex->Release();
        return copyOk;
    }

    BYTE* ptr = nullptr;
    DWORD curLen = 0;
    bool ok = false;
    if (SUCCEEDED(buf->Lock(&ptr, nullptr, &curLen)) && ptr && curLen >= expectedBytes)
    {
        outBytes.assign(ptr, ptr + expectedBytes);
        buf->Unlock();
        ok = true;
    }
    buf->Release();
    return ok;
}

DWORD WINAPI RunLivePipelineWorker(LPVOID param)
{
    auto* a = static_cast<LivePipelineArgs*>(param);
    ComInitGuard comGuard;
    if (FAILED(MFStartup(MF_VERSION)))
        return 1;

    HMODULE srcMod = LoadLibraryW(a->srcDll);
    HMODULE decMod = LoadLibraryW(a->decDll);
    if (!srcMod || !decMod)
    {
        if (srcMod)
            FreeLibrary(srcMod);
        if (decMod)
            FreeLibrary(decMod);
        MFShutdown();
        return 1;
    }

    auto fnDecClass = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(decMod, "DllGetClassObject"));
    auto fnSrcUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(srcMod, "DllCanUnloadNow"));
    auto fnDecUnload = reinterpret_cast<FnDllCanUnloadNow>(GetProcAddress(decMod, "DllCanUnloadNow"));

    IMFMediaSource* source = nullptr;
    IMFPresentationDescriptor* pd = nullptr;
    IMFStreamDescriptor* sd0 = nullptr;
    IMFMediaTypeHandler* mth0 = nullptr;
    IMFMediaType* inType = nullptr;
    IMFMediaStream* vidStream = nullptr;
    IClassFactory* decFactory = nullptr;
    IMFTransform* mft = nullptr;

    BOOL sel0 = FALSE;
    ID3D11Device* d3dDev = nullptr;
    IMFDXGIDeviceManager* dxgiMgr = nullptr;
    UINT resetToken = 0;
    bool ok = fnDecClass && fnSrcUnload && fnDecUnload &&
              SUCCEEDED(OpenCrmSource(srcMod, a->crmPath, &source, &pd)) &&
              SUCCEEDED(pd->GetStreamDescriptorByIndex(0, &sel0, &sd0)) &&
              SUCCEEDED(sd0->GetMediaTypeHandler(&mth0)) &&
              SUCCEEDED(mth0->GetCurrentMediaType(&inType)) &&
              SUCCEEDED(fnDecClass(CLSID_CRMVideoDecoderMFT, IID_IClassFactory, reinterpret_cast<void**>(&decFactory))) &&
              SUCCEEDED(decFactory->CreateInstance(nullptr, IID_PPV_ARGS(&mft))) &&
              SUCCEEDED(mft->SetInputType(0, inType, 0));
    if (ok && a->useGpu)
    {
        ok = SUCCEEDED(CreateTestD3D11AndManager(&d3dDev, &dxgiMgr, &resetToken)) &&
             SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgiMgr)));
        if (!ok)
            std::fprintf(stderr, "Failed to initialize D3D11 manager on MFT\n");
    }
    if (!ok)
        std::fprintf(stderr, "LivePipeline init failed (OpenCrmSource / SetInputType)\n");

    std::vector<GUID> formatsToTest;
    if (a->targetFmt == GUID_NULL)
        formatsToTest = {MFVideoFormat_NV12, MFVideoFormat_P010, MFVideoFormat_RGB32};
    else
        formatsToTest = {a->targetFmt};

    bool firstPngSaved = false;
    for (size_t fi = 0; ok && fi < formatsToTest.size(); ++fi)
    {
        const GUID wantSub = formatsToTest[fi];
        IMFMediaType* outType = nullptr;
        for (DWORD idx = 0; idx < 4; ++idx)
        {
            IMFMediaType* cand = nullptr;
            if (FAILED(mft->GetOutputAvailableType(0, idx, &cand)))
                break;
            GUID sub = GUID_NULL;
            cand->GetGUID(MF_MT_SUBTYPE, &sub);
            if (sub == wantSub)
            {
                outType = cand;
                break;
            }
            cand->Release();
        }
        if (!outType || FAILED(mft->SetOutputType(0, outType, 0)))
        {
            if (outType)
                outType->Release();
            ok = false;
            break;
        }

        UINT32 outW = 0, outH = 0;
        MFGetAttributeSize(outType, MF_MT_FRAME_SIZE, &outW, &outH);
        MFT_OUTPUT_STREAM_INFO osi{};
        mft->GetOutputStreamInfo(0, &osi);
        outType->Release();

        if (!vidStream)
        {
            PROPVARIANT sv{};
            PropVariantInit(&sv);
            ok = SUCCEEDED(source->Start(pd, &GUID_NULL, &sv)) &&
                 CollectStartedVideoStream(source, &vidStream);
            PropVariantClear(&sv);
        }
        else
        {
            PROPVARIANT sv{};
            PropVariantInit(&sv);
            sv.vt = VT_I8;
            sv.hVal.QuadPart = 0;
            ok = SUCCEEDED(source->Start(pd, &GUID_NULL, &sv));
            PropVariantClear(&sv);
            if (ok)
            {
                for (int e = 0; e < 8; ++e)
                {
                    IMFMediaEvent* ev = nullptr;
                    if (FAILED(source->GetEvent(0, &ev)))
                        break;
                    MediaEventType met = MEUnknown;
                    ev->GetType(&met);
                    ev->Release();
                    if (met == MESourceStarted || met == MESourceSeeked)
                        break;
                }
                IMFMediaEvent* ev = nullptr;
                while (SUCCEEDED(vidStream->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) && ev)
                    ev->Release();
            }
        }

        const int nFrames = (fi == 0) ? a->frameCount : 1;
        const bool mftProvidesSamples = (osi.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
        if (a->useGpu && !mftProvidesSamples)
        {
            std::fprintf(stderr, "Expected MFT_OUTPUT_STREAM_PROVIDES_SAMPLES in GPU mode\n");
            ok = false;
        }
        bool sawDxgiTexture = false;
        int produced = 0;
        int fed = 0;
        while (ok && produced < nFrames)
        {
            IMFSample* outS = nullptr;
            IMFMediaBuffer* outB = nullptr;
            if (!mftProvidesSamples)
            {
                MFCreateMemoryBuffer(osi.cbSize, &outB);
                MFCreateSample(&outS);
                outS->AddBuffer(outB);
            }

            MFT_OUTPUT_DATA_BUFFER db{};
            db.pSample = outS;
            DWORD st = 0;
            HRESULT outHr = mft->ProcessOutput(0, 1, &db, &st);
            if (outHr == MF_E_TRANSFORM_NEED_MORE_INPUT)
            {
                if (outB)
                    outB->Release();
                if (outS)
                    outS->Release();
                if (fed < nFrames)
                {
                    IMFSample* inS = nullptr;
                    if (!PullNextVideoSample(vidStream, &inS) || FAILED(mft->ProcessInput(0, inS, 0)))
                        ok = false;
                    if (inS)
                        inS->Release();
                    ++fed;
                    if (fed == nFrames)
                        mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                }
                else
                {
                    mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                }
                continue;
            }
            if (FAILED(outHr))
            {
                std::fprintf(stderr, "MFT ProcessOutput failed on fmt=%zu frame=%d hr=0x%08X\n", fi, produced, outHr);
                if (outB)
                    outB->Release();
                if (outS)
                    outS->Release();
                if (db.pSample && db.pSample != outS)
                    db.pSample->Release();
                ok = false;
                break;
            }

            IMFSample* resSample = db.pSample ? db.pSample : outS;
            std::vector<BYTE> frameBytes;
            bool wasDxgi = false;
            const bool gotBytes = resSample && ExtractMftSampleBytes(
                                                   resSample, d3dDev, outW, outH, wantSub, osi.cbSize, frameBytes, wasDxgi);
            if (wasDxgi)
                sawDxgiTexture = true;
            bool hasNonZero = false;
            if (gotBytes && frameBytes.size() == osi.cbSize)
            {
                const size_t step = (std::max<size_t>)(1u, frameBytes.size() / 256u);
                for (size_t bi = 0; bi < frameBytes.size(); bi += step)
                {
                    if (frameBytes[bi] != 0)
                    {
                        hasNonZero = true;
                        break;
                    }
                }
                if (!hasNonZero && frameBytes.size() >= 2 && frameBytes[1] != 0)
                    hasNonZero = true;
            }
            const bool nonZero = gotBytes && frameBytes.size() == osi.cbSize && hasNonZero;
            if (!nonZero)
            {
                std::fprintf(stderr, "MFT output buffer check failed (got=%d len=%zu exp=%lu)\n",
                             gotBytes ? 1 : 0, frameBytes.size(), osi.cbSize);
                ok = false;
            }

            if (ok && a->outPng && !firstPngSaved)
            {
                if (SUCCEEDED(SaveBgraOrNv12ToPng(frameBytes.data(), static_cast<DWORD>(frameBytes.size()), outW, outH, wantSub, a->outPng)))
                {
                    firstPngSaved = true;
                    std::wprintf(L"Saved MFT PNG        : %s (%ux%u)\n", a->outPng, outW, outH);
                }
            }
            if (outB)
                outB->Release();
            if (outS)
                outS->Release();
            if (db.pSample && db.pSample != outS)
                db.pSample->Release();
            ++produced;
        }

        // Flush & seek to 1.0 s on primary format test
        if (ok && fi == 0)
        {
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            PROPVARIANT seekVar{};
            PropVariantInit(&seekVar);
            seekVar.vt = VT_I8;
            seekVar.hVal.QuadPart = 10000000LL;
            ok = SUCCEEDED(source->Start(pd, &GUID_NULL, &seekVar));
            PropVariantClear(&seekVar);
            if (ok)
            {
                for (int e = 0; e < 8; ++e)
                {
                    IMFMediaEvent* ev = nullptr;
                    if (FAILED(source->GetEvent(0, &ev)))
                        break;
                    MediaEventType met = MEUnknown;
                    ev->GetType(&met);
                    ev->Release();
                    if (met == MESourceSeeked)
                        break;
                }
                IMFMediaEvent* ev = nullptr;
                while (SUCCEEDED(vidStream->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) && ev)
                    ev->Release();

                IMFSample* seekIn = nullptr;
                ok = PullNextVideoSample(vidStream, &seekIn) &&
                     SUCCEEDED(mft->ProcessInput(0, seekIn, 0));
                if (seekIn)
                    seekIn->Release();

                mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                IMFSample* outS = nullptr;
                IMFMediaBuffer* outB = nullptr;
                if (!mftProvidesSamples)
                {
                    MFCreateMemoryBuffer(osi.cbSize, &outB);
                    MFCreateSample(&outS);
                    outS->AddBuffer(outB);
                }
                MFT_OUTPUT_DATA_BUFFER db{};
                db.pSample = outS;
                DWORD st = 0;
                LONGLONG seekPts = -1;
                if (ok && SUCCEEDED(mft->ProcessOutput(0, 1, &db, &st)))
                {
                    IMFSample* resSample = db.pSample ? db.pSample : outS;
                    if (resSample)
                        resSample->GetSampleTime(&seekPts);
                }
                else if (ok)
                    std::fprintf(stderr, "Seek ProcessOutput failed\n");
                if (ok && seekPts < 9000000LL)
                    std::fprintf(stderr, "Seek PTS mismatch: got %lld\n", seekPts);
                ok = ok && (seekPts >= 9000000LL);
                if (outB)
                    outB->Release();
                if (outS)
                    outS->Release();
                if (db.pSample && db.pSample != outS)
                    db.pSample->Release();
                mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            }
        }

        if (ok)
        {
            const char* fname = (wantSub == MFVideoFormat_NV12) ? "NV12"
                                : (wantSub == MFVideoFormat_P010 ? "P010" : "RGB32");
            std::printf("MF Decoder OK        : %sfmt=%s, %ux%u, frames=%d (%lu bytes/frame%s), seek+flush OK\n",
                        a->useGpu ? "GPU(D3D11) " : "",
                        fname, outW, outH, nFrames, osi.cbSize,
                        sawDxgiTexture ? ", IMFDXGIBuffer" : "");
            std::fflush(stdout);
        }
    }

    if (mft)
    {
        if (a->useGpu)
            mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
        mft->Release();
    }
    if (dxgiMgr)
        dxgiMgr->Release();
    if (d3dDev)
        d3dDev->Release();
    if (decFactory)
        decFactory->Release();
    if (inType)
        inType->Release();
    if (mth0)
        mth0->Release();
    if (sd0)
        sd0->Release();
    if (vidStream)
        vidStream->Release();
    if (pd)
        pd->Release();
    if (source)
    {
        source->Stop();
        source->Shutdown();
        source->Release();
    }

    if (ok && (fnSrcUnload() != S_OK || fnDecUnload() != S_OK))
    {
        std::fprintf(stderr, "DllCanUnloadNow != S_OK after pipeline test\n");
        ok = false;
    }

    FreeLibrary(decMod);
    FreeLibrary(srcMod);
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
        std::printf(
            "Usage:\n"
            "  test_mf_decoder.exe --contract <CRMVideoDecoder.dll>\n"
            "  test_mf_decoder.exe <input.CRM> [--source-dll CRMMediaSource.dll] [--decoder-dll CRMVideoDecoder.dll]\n"
            "                                  [--fmt nv12|p010|rgb32] [--frames N] [--out frame.png] [--gpu] [--low-stack]\n");
        return 2;
    }

    LivePipelineArgs args{};
    args.crmPath = argv[1];
    std::wstring srcDll = L"CRMMediaSource.dll";
    std::wstring decDll = L"CRMVideoDecoder.dll";
    bool lowStack = false;

    for (int i = 2; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--source-dll") == 0 && i + 1 < argc)
            srcDll = argv[++i];
        else if (wcscmp(argv[i], L"--decoder-dll") == 0 && i + 1 < argc)
            decDll = argv[++i];
        else if (wcscmp(argv[i], L"--out") == 0 && i + 1 < argc)
            args.outPng = argv[++i];
        else if (wcscmp(argv[i], L"--frames") == 0 && i + 1 < argc)
            args.frameCount = (std::max)(1, _wtoi(argv[++i]));
        else if (wcscmp(argv[i], L"--fmt") == 0 && i + 1 < argc)
        {
            const wchar_t* f = argv[++i];
            if (_wcsicmp(f, L"nv12") == 0)
                args.targetFmt = MFVideoFormat_NV12;
            else if (_wcsicmp(f, L"p010") == 0)
                args.targetFmt = MFVideoFormat_P010;
            else if (_wcsicmp(f, L"rgb32") == 0)
                args.targetFmt = MFVideoFormat_RGB32;
        }
        else if (wcscmp(argv[i], L"--gpu") == 0)
        {
            args.useGpu = true;
        }
        else if (wcscmp(argv[i], L"--low-stack") == 0)
        {
            lowStack = true;
        }
    }

    args.srcDll = srcDll.c_str();
    args.decDll = decDll.c_str();
    if (lowStack)
    {
        constexpr DWORD kStackSizeParamIsReservation = 0x00010000;
        HANDLE th = CreateThread(nullptr, 256 * 1024, &RunLivePipelineWorker, &args, kStackSizeParamIsReservation, nullptr);
        if (!th)
            return 1;
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
        return args.exitCode;
    }
    return static_cast<int>(RunLivePipelineWorker(&args));
}
