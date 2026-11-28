#include "CrmProbe.h"
#include "ComUtil.h"
#include "StreamDatastream.h"
#include <libraw/libraw.h>
#include <wincodec.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>

namespace
{
uint32_t ReadBE32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t ReadBE64(const uint8_t* p)
{
    return (static_cast<uint64_t>(ReadBE32(p)) << 32) | ReadBE32(p + 4);
}

bool ReadExact(IStream* stream, void* dst, ULONG bytes)
{
    auto* out = static_cast<uint8_t*>(dst);
    ULONG total = 0;
    while (total < bytes)
    {
        ULONG chunk = 0;
        if (FAILED(stream->Read(out + total, bytes - total, &chunk)) || chunk == 0)
            return false;
        total += chunk;
    }
    return true;
}

double ElapsedMs(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq)
{
    return (freq.QuadPart > 0)
               ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart))
               : 0.0;
}

std::string CopyTrimmed(const char* src, size_t maxLen)
{
    if (!src)
        return {};
    size_t len = 0;
    while (len < maxLen && src[len] != '\0')
        ++len;
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t' || src[len - 1] == '\r' || src[len - 1] == '\n'))
        --len;
    return std::string(src, len);
}

bool ScanTopLevelBoxes(IStream* stream, CrmProbeReport& report)
{
    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)))
        return false;

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)))
        return false;
    report.fileSize = stat.cbSize.QuadPart;

    uint64_t offset = 0;
    for (int i = 0; i < 64 && offset + 8 <= report.fileSize; ++i)
    {
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(offset);
        if (FAILED(stream->Seek(li, STREAM_SEEK_SET, nullptr)))
            break;

        uint8_t hdr[16]{};
        if (!ReadExact(stream, hdr, 8))
            break;

        const uint32_t size32 = ReadBE32(hdr);
        uint64_t boxSize = size32;
        bool is64 = false;
        if (size32 == 1)
        {
            if (offset + 16 > report.fileSize || !ReadExact(stream, hdr + 8, 8))
                break;
            boxSize = ReadBE64(hdr + 8);
            is64 = true;
            if (boxSize < 16)
                break;
        }
        else if (size32 == 0)
        {
            boxSize = report.fileSize - offset;
        }
        else if (boxSize < 8)
        {
            break;
        }

        IsoBoxInfo box{};
        std::memcpy(box.type, hdr + 4, 4);
        box.type[4] = '\0';
        box.offset = offset;
        box.size = boxSize;
        box.is64BitSize = is64;
        report.topBoxes.push_back(box);

        if (i == 0 && std::memcmp(hdr + 4, "ftyp", 4) == 0 && boxSize >= 16 && boxSize <= 4096)
        {
            const uint64_t payloadBytes = boxSize - (is64 ? 16 : 8);
            std::vector<uint8_t> ftypData(static_cast<size_t>(payloadBytes));
            if (ReadExact(stream, ftypData.data(), static_cast<ULONG>(payloadBytes)) && payloadBytes >= 8)
            {
                report.majorBrand.assign(reinterpret_cast<const char*>(ftypData.data()), 4);
                report.isFtypCrx = (report.majorBrand == "crx ");
                for (size_t pos = 8; pos + 4 <= ftypData.size(); pos += 4)
                    report.compatibleBrands.emplace_back(reinterpret_cast<const char*>(ftypData.data() + pos), 4);
            }
        }

        if (std::memcmp(hdr + 4, "moov", 4) == 0)
            report.hasMoov = true;

        if (offset > (std::numeric_limits<uint64_t>::max)() - boxSize)
            break;
        offset += boxSize;
    }

    return report.isFtypCrx;
}

bool DecodeJpegThumbToBGR24(const uint8_t* data, size_t size, CrmImageBGR24& outImage)
{
    if (!data || size == 0 || size > (std::numeric_limits<DWORD>::max)())
        return false;

    ComInitGuard comGuard;
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory)
        return false;

    bool ok = false;
    IWICStream* memStream = nullptr;
    if (SUCCEEDED(factory->CreateStream(&memStream)) && memStream)
    {
        if (SUCCEEDED(memStream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size))))
        {
            IWICBitmapDecoder* dec = nullptr;
            if (SUCCEEDED(factory->CreateDecoderFromStream(memStream, &GUID_VendorMicrosoft, WICDecodeMetadataCacheOnDemand, &dec)) && dec)
            {
                IWICBitmapFrameDecode* frame = nullptr;
                if (SUCCEEDED(dec->GetFrame(0, &frame)) && frame)
                {
                    IWICFormatConverter* conv = nullptr;
                    if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv)
                    {
                        if (SUCCEEDED(conv->Initialize(
                                frame, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                        {
                            UINT w = 0, h = 0;
                            if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0)
                            {
                                outImage.width = w;
                                outImage.height = h;
                                outImage.stride = w * 3u;
                                outImage.fromEmbeddedThumb = true;
                                outImage.pixels.resize(static_cast<size_t>(outImage.stride) * h);
                                ok = SUCCEEDED(conv->CopyPixels(
                                    nullptr, outImage.stride, static_cast<UINT>(outImage.pixels.size()), outImage.pixels.data()));
                            }
                        }
                        conv->Release();
                    }
                    frame->Release();
                }
                dec->Release();
            }
        }
        memStream->Release();
    }
    factory->Release();
    return ok;
}
} // namespace

HRESULT ProbeAndDecodeCrmStream(
    IStream* stream,
    const CrmDecodeOptions& opts,
    CrmProbeReport& outReport,
    CrmImageBGR24* outImage)
{
    outReport = {};
    if (outImage)
        *outImage = {};
    if (!stream)
        return E_INVALIDARG;

    ScanTopLevelBoxes(stream, outReport);

    // Heap-allocate LibRaw (~750 KB) so worker threads with 512 KB stacks never overflow.
    auto processor = std::make_unique<LibRaw>(LIBRAW_OPTIONS_NO_DATAERR_CALLBACK);
    auto datastream = std::make_unique<StreamDatastream>(stream);
    if (!datastream->valid())
        return E_FAIL;

    auto& rp = processor->imgdata.rawparams;
    rp.options |= LIBRAW_RAWOPTIONS_CR3_DYNAMIC_FRAME_LIMIT;
    rp.cr3_maxframes = opts.maxFrames;
    rp.shot_select = opts.frameIndex;

    auto& params = processor->imgdata.params;
    params.use_camera_wb = 1;
    params.use_auto_wb = 0;
    params.use_camera_matrix = 1;
    params.output_color = 1; // sRGB
    params.output_bps = 8;
    params.gamm[0] = 1.0 / 2.4;
    params.gamm[1] = 12.92;
    params.highlight = opts.highlightMode;
    params.no_auto_bright = 0;
    params.auto_bright_thr = 0.001f;
    params.half_size = opts.halfSize ? 1 : 0;
    params.user_qual = opts.halfSize ? 0 : opts.demosaicQuality;
    params.user_flip = -1;

    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);

    QueryPerformanceCounter(&t0);
    outReport.librawOpenRc = processor->open_datastream(datastream.get());
    QueryPerformanceCounter(&t1);
    outReport.openMs = ElapsedMs(t0, t1, freq);
    if (outReport.librawOpenRc != LIBRAW_SUCCESS)
        return E_FAIL;

    if (!opts.decodeImage)
        processor->adjust_sizes_info_only();

    const auto& idata = processor->imgdata.idata;
    const auto& sizes = processor->imgdata.sizes;
    const auto& canon = processor->imgdata.makernotes.canon;
    const auto& other = processor->imgdata.other;
    const auto& color = processor->imgdata.color;

    outReport.make = CopyTrimmed(idata.make, sizeof(idata.make));
    outReport.model = CopyTrimmed(idata.model, sizeof(idata.model));
    outReport.lens = CopyTrimmed(processor->imgdata.lens.Lens, sizeof(processor->imgdata.lens.Lens));
    outReport.rawCount = idata.raw_count;
    outReport.selectedFrame = opts.frameIndex;
    outReport.rawWidth = sizes.raw_width;
    outReport.rawHeight = sizes.raw_height;
    outReport.width = sizes.width;
    outReport.height = sizes.height;
    outReport.colors = idata.colors;
    outReport.flip = sizes.flip;
    outReport.canonQuality = canon.Quality;
    outReport.canonLog = canon.CanonLog;
    outReport.isoSpeed = other.iso_speed;
    outReport.shutter = other.shutter;
    outReport.aperture = other.aperture;
    outReport.focalLen = other.focal_len;
    for (int i = 0; i < 4; ++i)
        outReport.camMul[i] = color.cam_mul[i];

    libraw_decoder_info_t decInfo{};
    if (processor->get_decoder_info(&decInfo) == LIBRAW_SUCCESS && decInfo.decoder_name)
        outReport.decoderName = decInfo.decoder_name;

    const auto& thumbs = processor->imgdata.thumbs_list;
    const int thumbCount = (std::min)(thumbs.thumbcount, LIBRAW_THUMBNAIL_MAXCOUNT);
    for (int i = 0; i < thumbCount; ++i)
    {
        const auto& item = thumbs.thumblist[i];
        CrmThumbEntry entry{};
        entry.format = static_cast<int>(item.tformat);
        entry.width = item.twidth;
        entry.height = item.theight;
        entry.offset = static_cast<uint64_t>(item.toffset);
        entry.length = item.tlength;
        outReport.embeddedThumbs.push_back(entry);
    }

    int outW = 0, outH = 0, outColors = 0, outBps = 0;
    processor->get_mem_image_format(&outW, &outH, &outColors, &outBps);
    outReport.outWidth = static_cast<uint16_t>(std::max(0, outW));
    outReport.outHeight = static_cast<uint16_t>(std::max(0, outH));

    if (!opts.decodeImage || !outImage)
        return S_OK;

    if (opts.tryEmbeddedThumb && processor->unpack_thumb() == LIBRAW_SUCCESS)
    {
        int err = 0;
        libraw_processed_image_t* thumb = processor->dcraw_make_mem_thumb(&err);
        if (thumb)
        {
            const bool decoded = (thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 0) &&
                                 DecodeJpegThumbToBGR24(thumb->data, thumb->data_size, *outImage);
            LibRaw::dcraw_clear_mem(thumb);
            if (decoded)
                return S_OK;
        }
    }

    QueryPerformanceCounter(&t0);
    outReport.librawUnpackRc = processor->unpack();
    QueryPerformanceCounter(&t1);
    outReport.unpackMs = ElapsedMs(t0, t1, freq);
    if (outReport.librawUnpackRc != LIBRAW_SUCCESS)
        return E_FAIL;

    QueryPerformanceCounter(&t0);
    outReport.librawProcessRc = processor->dcraw_process();
    QueryPerformanceCounter(&t1);
    outReport.processMs = ElapsedMs(t0, t1, freq);
    if (outReport.librawProcessRc != LIBRAW_SUCCESS)
        return E_FAIL;

    processor->get_mem_image_format(&outW, &outH, &outColors, &outBps);
    if (outW <= 0 || outH <= 0 || outColors != 3 || outBps != 8)
        return E_FAIL;

    outReport.outWidth = static_cast<uint16_t>(outW);
    outReport.outHeight = static_cast<uint16_t>(outH);

    outImage->width = static_cast<uint32_t>(outW);
    outImage->height = static_cast<uint32_t>(outH);
    outImage->stride = outImage->width * 3u;
    outImage->fromEmbeddedThumb = false;
    outImage->pixels.resize(static_cast<size_t>(outImage->stride) * outImage->height);

    const int copyRc = processor->copy_mem_image(outImage->pixels.data(), static_cast<int>(outImage->stride), 1 /* BGR */);
    processor->recycle();
    return (copyRc == LIBRAW_SUCCESS) ? S_OK : E_FAIL;
}
