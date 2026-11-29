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
constexpr uint32_t kMaxDecodedDim = 32768u;

bool AllocateBGR24(uint32_t width, uint32_t height, bool fromEmbeddedThumb, CrmImageBGR24& outImage)
{
    if (width == 0 || height == 0 || width > kMaxDecodedDim || height > kMaxDecodedDim)
        return false;

    const uint64_t stride64 = static_cast<uint64_t>(width) * 3ULL;
    const uint64_t totalBytes = stride64 * static_cast<uint64_t>(height);
    if (stride64 > (std::numeric_limits<uint32_t>::max)() ||
        totalBytes > (std::numeric_limits<size_t>::max)())
    {
        return false;
    }

    outImage.width = width;
    outImage.height = height;
    outImage.stride = static_cast<uint32_t>(stride64);
    outImage.fromEmbeddedThumb = fromEmbeddedThumb;
    outImage.pixels.resize(static_cast<size_t>(totalBytes));
    return true;
}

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

uint16_t ReadOrderedU16(const uint8_t* p, unsigned int ord)
{
    if (ord == 0x4d4d)
        return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadOrderedU32(const uint8_t* p, unsigned int ord)
{
    if (ord == 0x4d4d)
    {
        return (static_cast<uint32_t>(p[0]) << 24) |
               (static_cast<uint32_t>(p[1]) << 16) |
               (static_cast<uint32_t>(p[2]) << 8) |
               static_cast<uint32_t>(p[3]);
    }
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void ParseCmt3GammaFromBuffer(const uint8_t* buf, size_t len, CrmProbeReport& report)
{
    if (!buf || len <= 16)
        return;

    const unsigned int tiffOrd =
        (buf[0] == 'M' && buf[1] == 'M') ? 0x4d4d :
        (buf[0] == 'I' && buf[1] == 'I') ? 0x4949 : 0u;
    if (tiffOrd == 0u)
        return;

    const uint32_t ifdOffset = ReadOrderedU32(buf + 4, tiffOrd);
    if (static_cast<uint64_t>(ifdOffset) + 2 > len)
        return;

    const uint16_t entryCount = ReadOrderedU16(buf + ifdOffset, tiffOrd);
    const size_t entriesStart = static_cast<size_t>(ifdOffset) + 2;
    if (entriesStart + static_cast<size_t>(entryCount) * 12 > len)
        return;

    for (uint16_t i = 0; i < entryCount; ++i)
    {
        const uint8_t* e = buf + entriesStart + static_cast<size_t>(i) * 12;
        const uint16_t entryTag = ReadOrderedU16(e, tiffOrd);
        const uint16_t entryType = ReadOrderedU16(e + 2, tiffOrd);
        const uint32_t count = ReadOrderedU32(e + 4, tiffOrd);
        const uint32_t valOff = ReadOrderedU32(e + 8, tiffOrd);

        if (entryTag == 0x4041 && entryType == 3 && count == 1)
        {
            report.customGammaFlags = ReadOrderedU16(e + 8, tiffOrd);
        }
        else if (entryTag == 0x4032 && entryType == 4 && count >= 2 &&
                 static_cast<uint64_t>(valOff) + 8 <= len)
        {
            report.customGammaId = ReadOrderedU32(buf + valOff + 4, tiffOrd);
        }
    }
}

void ReadCmt3GammaFromMoovStream(IStream* stream, CrmProbeReport& report)
{
    if (!stream)
        return;

    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)))
        return;

    uint64_t offset = 0;
    for (int i = 0; i < 16; ++i)
    {
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(offset);
        if (FAILED(stream->Seek(li, STREAM_SEEK_SET, nullptr)))
            return;

        uint8_t hdr[16]{};
        if (!ReadExact(stream, hdr, 8))
            return;

        const uint32_t size32 = ReadBE32(hdr);
        uint64_t boxSize = size32;
        uint64_t hdrBytes = 8;
        if (size32 == 1)
        {
            if (!ReadExact(stream, hdr + 8, 8))
                return;
            boxSize = ReadBE64(hdr + 8);
            hdrBytes = 16;
            if (boxSize < 16)
                return;
        }
        else if (boxSize < 8)
        {
            return;
        }

        if (std::memcmp(hdr + 4, "moov", 4) == 0)
        {
            if (boxSize > hdrBytes && boxSize <= 4 * 1024 * 1024)
            {
                std::vector<uint8_t> moov(static_cast<size_t>(boxSize - hdrBytes));
                if (ReadExact(stream, moov.data(), static_cast<ULONG>(moov.size())))
                {
                    for (size_t pos = 0; pos + 8 <= moov.size(); ++pos)
                    {
                        if (std::memcmp(moov.data() + pos + 4, "CMT3", 4) == 0)
                        {
                            const uint32_t cmtSz = ReadBE32(moov.data() + pos);
                            if (cmtSz >= 24 && pos + cmtSz <= moov.size())
                            {
                                const uint8_t* payload = moov.data() + pos + 8;
                                const bool isTiff =
                                    (payload[0] == 'I' && payload[1] == 'I' && payload[2] == 0x2A && payload[3] == 0x00) ||
                                    (payload[0] == 'M' && payload[1] == 'M' && payload[2] == 0x00 && payload[3] == 0x2A);
                                if (isTiff)
                                {
                                    ParseCmt3GammaFromBuffer(payload, cmtSz - 8, report);
                                    return;
                                }
                            }
                        }
                    }
                }
            }
            return;
        }

        if (offset > (std::numeric_limits<uint64_t>::max)() - boxSize)
            return;
        offset += boxSize;
    }
}

WICBitmapTransformOptions MapExifOrientationToWicTransform(uint16_t exifOrient)
{
    switch (exifOrient)
    {
    case 2: return WICBitmapTransformFlipHorizontal;
    case 3: return WICBitmapTransformRotate180;
    case 4: return WICBitmapTransformFlipVertical;
    case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
    case 6: return WICBitmapTransformRotate90;
    case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
    case 8: return WICBitmapTransformRotate270;
    default: return WICBitmapTransformRotate0;
    }
}

WICBitmapTransformOptions MapLibRawFlipToWicTransform(int flip)
{
    switch (flip)
    {
    case 3: return WICBitmapTransformRotate180;
    case 5: return WICBitmapTransformRotate270;
    case 6: return WICBitmapTransformRotate90;
    default: return WICBitmapTransformRotate0;
    }
}

uint16_t ReadJpegFrameExifOrientation(IWICBitmapFrameDecode* frame)
{
    if (!frame)
        return 0;

    IWICMetadataQueryReader* qr = nullptr;
    if (FAILED(frame->GetMetadataQueryReader(&qr)) || !qr)
        return 0;

    PROPVARIANT pv;
    PropVariantInit(&pv);
    uint16_t orient = 0;
    if (SUCCEEDED(qr->GetMetadataByName(L"/app1/ifd/{ushort=274}", &pv)))
    {
        if (pv.vt == VT_UI2)
            orient = pv.uiVal;
        else if (pv.vt == VT_UI4)
            orient = static_cast<uint16_t>(pv.ulVal);
    }
    PropVariantClear(&pv);
    qr->Release();
    return orient;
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

bool DecodeJpegThumbToBGR24(const uint8_t* data, size_t size, int fallbackFlip, CrmImageBGR24& outImage)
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
                    const uint16_t jpegOrient = ReadJpegFrameExifOrientation(frame);
                    IWICFormatConverter* conv = nullptr;
                    if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv)
                    {
                        if (SUCCEEDED(conv->Initialize(
                                frame, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                        {
                            IWICBitmapSource* source = conv;
                            IWICBitmapFlipRotator* rotator = nullptr;

                            const WICBitmapTransformOptions xform = (jpegOrient > 1)
                                ? MapExifOrientationToWicTransform(jpegOrient)
                                : (jpegOrient == 1 ? WICBitmapTransformRotate0
                                                   : MapLibRawFlipToWicTransform(fallbackFlip));
                            if (xform != WICBitmapTransformRotate0 &&
                                SUCCEEDED(factory->CreateBitmapFlipRotator(&rotator)) && rotator &&
                                SUCCEEDED(rotator->Initialize(conv, xform)))
                            {
                                source = rotator;
                            }

                            UINT w = 0, h = 0;
                            if (SUCCEEDED(source->GetSize(&w, &h)) && AllocateBGR24(w, h, true, outImage))
                            {
                                ok = SUCCEEDED(source->CopyPixels(
                                    nullptr, outImage.stride, static_cast<UINT>(outImage.pixels.size()), outImage.pixels.data()));
                            }
                            if (rotator)
                                rotator->Release();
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

bool TryDecodeLargestEmbeddedThumb(IStream* stream, const CrmProbeReport& report, CrmImageBGR24& outImage)
{
    if (!stream || report.embeddedThumbs.empty())
        return false;

    const CrmThumbEntry* best = nullptr;
    uint64_t bestArea = 0;
    for (const auto& entry : report.embeddedThumbs)
    {
        if (entry.format != LIBRAW_INTERNAL_THUMBNAIL_JPEG ||
            entry.offset == 0 || entry.length == 0 || entry.length > 64u * 1024u * 1024u)
        {
            continue;
        }
        const uint64_t area = static_cast<uint64_t>(entry.width) * static_cast<uint64_t>(entry.height);
        if (!best || area >= bestArea)
        {
            best = &entry;
            bestArea = area;
        }
    }

    if (!best)
        return false;

    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(best->offset);
    if (FAILED(stream->Seek(li, STREAM_SEEK_SET, nullptr)))
        return false;

    std::vector<uint8_t> jpegBytes(best->length);
    if (!ReadExact(stream, jpegBytes.data(), static_cast<ULONG>(best->length)))
        return false;

    const int flip = (best->flip != 0 && best->flip != 0xFFFF) ? best->flip : report.flip;
    return DecodeJpegThumbToBGR24(jpegBytes.data(), jpegBytes.size(), flip, outImage);
}

bool TryDecodeAnyEmbeddedThumb(
    IStream* stream,
    LibRaw& processor,
    const CrmProbeReport& report,
    CrmImageBGR24& outImage)
{
    if (TryDecodeLargestEmbeddedThumb(stream, report, outImage))
        return true;

    if (processor.unpack_thumb() == LIBRAW_SUCCESS)
    {
        int err = 0;
        libraw_processed_image_t* thumb = processor.dcraw_make_mem_thumb(&err);
        if (thumb)
        {
            const bool decoded = (thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 0) &&
                                 DecodeJpegThumbToBGR24(thumb->data, thumb->data_size, report.flip, outImage);
            LibRaw::dcraw_clear_mem(thumb);
            if (decoded)
                return true;
        }
    }
    return false;
}

bool CopyMemImageToBGR24(const libraw_processed_image_t& img, CrmImageBGR24& outImage)
{
    if (img.type != LIBRAW_IMAGE_BITMAP || img.bits != 8 || img.width == 0 || img.height == 0)
        return false;

    const uint32_t w = img.width;
    const uint32_t h = img.height;
    if (!AllocateBGR24(w, h, false, outImage))
        return false;

    if (img.colors == 1)
    {
        for (uint32_t y = 0; y < h; ++y)
        {
            const uint8_t* srcRow = img.data + static_cast<size_t>(y) * w;
            uint8_t* dstRow = outImage.pixels.data() + static_cast<size_t>(y) * outImage.stride;
            for (uint32_t x = 0; x < w; ++x)
            {
                const uint8_t v = srcRow[x];
                dstRow[x * 3 + 0] = v;
                dstRow[x * 3 + 1] = v;
                dstRow[x * 3 + 2] = v;
            }
        }
        return true;
    }

    if (img.colors >= 3)
    {
        const uint32_t c = img.colors;
        for (uint32_t y = 0; y < h; ++y)
        {
            const uint8_t* srcRow = img.data + static_cast<size_t>(y) * w * c;
            uint8_t* dstRow = outImage.pixels.data() + static_cast<size_t>(y) * outImage.stride;
            for (uint32_t x = 0; x < w; ++x)
            {
                dstRow[x * 3 + 0] = srcRow[x * c + 2];
                dstRow[x * 3 + 1] = srcRow[x * c + 1];
                dstRow[x * 3 + 2] = srcRow[x * c + 0];
            }
        }
        return true;
    }

    return false;
}
} // namespace

bool QuickProbeFtypCrx(IStream* stream)
{
    if (!stream)
        return false;

    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)))
        return false;

    uint8_t header[16]{};
    if (!ReadExact(stream, header, 16))
        return false;

    const uint32_t ftypSize = ReadBE32(header);
    if (ftypSize < 16 || ftypSize > 65536)
        return false;

    return std::memcmp(header + 4, "ftypcrx ", 8) == 0;
}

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

    if (opts.scanTopBoxes)
    {
        ScanTopLevelBoxes(stream, outReport);
    }
    else
    {
        if (!QuickProbeFtypCrx(stream))
            return E_FAIL;
        outReport.isFtypCrx = true;
        outReport.majorBrand = "crx ";
    }

    ReadCmt3GammaFromMoovStream(stream, outReport);

    // Heap-allocate LibRaw (~750 KB) so worker threads with 512 KB stacks never overflow.
    auto processor = std::make_unique<LibRaw>(LIBRAW_OPTIONS_NO_DATAERR_CALLBACK);
    auto datastream = std::make_unique<StreamDatastream>(stream);
    if (!datastream->valid())
        return E_FAIL;

    auto& rp = processor->imgdata.rawparams;
    rp.options |= LIBRAW_RAWOPTIONS_CR3_DYNAMIC_FRAME_LIMIT;
    const uint32_t minFrameCap = (opts.frameIndex < (std::numeric_limits<uint32_t>::max)())
                                     ? (opts.frameIndex + 1u)
                                     : opts.frameIndex;
    rp.cr3_maxframes = (opts.maxFrames > 0) ? (std::max)(opts.maxFrames, minFrameCap) : 0;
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
    params.no_auto_bright = opts.noAutoBright ? 1 : 0;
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
    outReport.hasFlatEmbeddedPreview =
        (outReport.canonLog > 0) ||
        (outReport.customGammaFlags == 0x8002) ||
        (outReport.customGammaId == 0x19 || outReport.customGammaId == 0x24 || outReport.customGammaId == 0x26);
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
        entry.flip = static_cast<int>(item.tflip);
        entry.offset = static_cast<uint64_t>(item.toffset);
        entry.length = item.tlength;
        outReport.embeddedThumbs.push_back(entry);
    }

    int outW = 0, outH = 0, outColors = 0, outBps = 0;
    processor->get_mem_image_format(&outW, &outH, &outColors, &outBps);
    outReport.outWidth = static_cast<uint16_t>((std::max)(0, outW));
    outReport.outHeight = static_cast<uint16_t>((std::max)(0, outH));

    if (!opts.decodeImage || !outImage)
        return S_OK;

    if (opts.tryEmbeddedThumb && !(opts.skipFlatEmbeddedThumb && outReport.hasFlatEmbeddedPreview))
    {
        if (TryDecodeAnyEmbeddedThumb(stream, *processor, outReport, *outImage))
        {
            processor->recycle();
            return S_OK;
        }
    }

    QueryPerformanceCounter(&t0);
    outReport.librawUnpackRc = processor->unpack();
    QueryPerformanceCounter(&t1);
    outReport.unpackMs = ElapsedMs(t0, t1, freq);
    if (outReport.librawUnpackRc != LIBRAW_SUCCESS)
    {
        if (opts.tryEmbeddedThumb && TryDecodeAnyEmbeddedThumb(stream, *processor, outReport, *outImage))
        {
            processor->recycle();
            return S_OK;
        }
        return E_FAIL;
    }

    // Canon CRM LightRaw (Quality == 130) bakes in-camera white balance into CRX YCbCr data;
    // re-applying cam_mul in dcraw_process() would double-apply WB and cause a magenta cast.
    if (canon.Quality == 130 &&
        (processor->imgdata.color.as_shot_wb_applied & LIBRAW_ASWB_APPLIED) == 0)
    {
        params.use_camera_wb = 0;
        params.use_auto_wb = 0;
        for (float& m : params.user_mul)
            m = 1.0f;
    }

    QueryPerformanceCounter(&t0);
    outReport.librawProcessRc = processor->dcraw_process();
    QueryPerformanceCounter(&t1);
    outReport.processMs = ElapsedMs(t0, t1, freq);
    if (outReport.librawProcessRc != LIBRAW_SUCCESS)
    {
        if (opts.tryEmbeddedThumb && TryDecodeAnyEmbeddedThumb(stream, *processor, outReport, *outImage))
        {
            processor->recycle();
            return S_OK;
        }
        return E_FAIL;
    }

    processor->get_mem_image_format(&outW, &outH, &outColors, &outBps);
    if (outW <= 0 || outH <= 0 || outBps != 8)
        return E_FAIL;

    outReport.outWidth = static_cast<uint16_t>(outW);
    outReport.outHeight = static_cast<uint16_t>(outH);

    if (outColors == 3)
    {
        if (!AllocateBGR24(static_cast<uint32_t>(outW), static_cast<uint32_t>(outH), false, *outImage))
        {
            processor->recycle();
            return E_FAIL;
        }

        const int copyRc = processor->copy_mem_image(outImage->pixels.data(), static_cast<int>(outImage->stride), 1 /* BGR */);
        processor->recycle();
        return (copyRc == LIBRAW_SUCCESS) ? S_OK : E_FAIL;
    }

    int memErr = 0;
    libraw_processed_image_t* memImg = processor->dcraw_make_mem_image(&memErr);
    if (!memImg)
    {
        processor->recycle();
        return E_FAIL;
    }
    const bool ok = CopyMemImageToBGR24(*memImg, *outImage);
    LibRaw::dcraw_clear_mem(memImg);
    processor->recycle();
    return ok ? S_OK : E_FAIL;
}
