#include "CrmProbe.h"
#include "ComUtil.h"
#include "StreamDatastream.h"
#include <libraw/libraw.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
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

bool HasValidTiffHeader(const uint8_t* buf, size_t len, unsigned int& outOrder)
{
    if (!buf || len <= 16)
        return false;

    if (buf[0] == 'I' && buf[1] == 'I' && buf[2] == 0x2A && buf[3] == 0x00)
    {
        outOrder = 0x4949;
        return true;
    }
    if (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0x00 && buf[3] == 0x2A)
    {
        outOrder = 0x4d4d;
        return true;
    }
    return false;
}

void ParseCanonTiffTags(const uint8_t* buf, size_t len, bool isCmt1, CrmFastPreviewInfo& info)
{
    unsigned int tiffOrd = 0;
    if (!HasValidTiffHeader(buf, len, tiffOrd))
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

        if (isCmt1)
        {
            if (entryTag == 0x0112 && entryType == 3 && count == 1)
                info.exifOrientation = ReadOrderedU16(e + 8, tiffOrd);
            continue;
        }

        if (entryTag == 0x4041 && entryType == 3 && count == 1)
        {
            info.customGammaFlags = ReadOrderedU16(e + 8, tiffOrd);
        }
        else if (entryTag == 0x4032 && entryType == 4 && count >= 2 &&
                 static_cast<uint64_t>(valOff) + 8 <= len)
        {
            info.customGammaId = ReadOrderedU32(buf + valOff + 4, tiffOrd);
        }
        else if (entryTag == 0x4026 && static_cast<uint64_t>(valOff) + 48 <= len)
        {
            info.canonLog = static_cast<int>(ReadOrderedU32(buf + valOff + 44, tiffOrd));
        }
    }
}

bool FindJpegSoiOffset(const uint8_t* buf, size_t len, size_t maxSearch, size_t& outRelPos)
{
    const size_t limit = (std::min)(len, maxSearch);
    for (size_t i = 0; i + 3 <= limit; ++i)
    {
        if (buf[i] == 0xFF && buf[i + 1] == 0xD8 && buf[i + 2] == 0xFF)
        {
            outRelPos = i;
            return true;
        }
    }
    return false;
}

void ParseMoovFastMetadata(const uint8_t* moov, size_t moovLen, uint64_t moovPayloadOffset, CrmFastPreviewInfo& info)
{
    uint64_t thmbFallbackOffset = 0;
    uint32_t thmbFallbackLength = 0;

    for (size_t pos = 0; pos + 8 <= moovLen; ++pos)
    {
        const uint32_t tag = ReadBE32(moov + pos + 4);
        if (tag == 0x434D5431u || tag == 0x434D5433u) // "CMT1" or "CMT3"
        {
            const uint32_t cmtSz = ReadBE32(moov + pos);
            if (cmtSz >= 24 && pos + cmtSz <= moovLen)
            {
                unsigned int ignoredOrd = 0;
                if (HasValidTiffHeader(moov + pos + 8, cmtSz - 8, ignoredOrd))
                    ParseCanonTiffTags(moov + pos + 8, cmtSz - 8, tag == 0x434D5431u, info);
            }
        }
        else if (tag == 0x54484D42u && thmbFallbackLength == 0) // "THMB"
        {
            const uint32_t thmbSz = ReadBE32(moov + pos);
            if (thmbSz >= 32 && pos + thmbSz <= moovLen)
            {
                size_t soiRel = 0;
                if (FindJpegSoiOffset(moov + pos + 8, thmbSz - 8, 64, soiRel))
                {
                    thmbFallbackOffset = moovPayloadOffset + pos + 8 + soiRel;
                    thmbFallbackLength = static_cast<uint32_t>((pos + thmbSz) - (pos + 8 + soiRel));
                }
            }
        }
    }

    if (info.thumbLength == 0 && thmbFallbackLength > 0)
    {
        info.thumbOffset = thmbFallbackOffset;
        info.thumbLength = thmbFallbackLength;
    }
}

void TryExtractUuidPreview(IStream* stream, uint64_t payloadOffset, uint64_t payloadSize, CrmFastPreviewInfo& info)
{
    constexpr uint8_t kCanonPreviewUuid[16] = {
        0xEA, 0xF4, 0x2B, 0x5E, 0x1C, 0x98, 0x4B, 0x88,
        0xB9, 0xFB, 0xB7, 0xDC, 0x40, 0x6E, 0x4D, 0x16};

    if (payloadSize < 48 || payloadSize > 64ULL * 1024ULL * 1024ULL)
        return;

    const size_t peekSize = static_cast<size_t>((std::min<uint64_t>)(payloadSize, 512ULL));
    std::vector<uint8_t> head(peekSize);

    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(payloadOffset);
    if (FAILED(stream->Seek(li, STREAM_SEEK_SET, nullptr)) ||
        !ReadExact(stream, head.data(), static_cast<ULONG>(peekSize)))
    {
        return;
    }

    const bool isCanonUuid = (std::memcmp(head.data(), kCanonPreviewUuid, 16) == 0);

    // Search for a child "PRVW" box starting after the 16-byte UUID (Canon uses +8 fullbox header -> offset 24).
    for (size_t pos = 16; pos + 24 <= peekSize; ++pos)
    {
        if (std::memcmp(head.data() + pos + 4, "PRVW", 4) != 0)
            continue;

        const uint32_t prvwSz = ReadBE32(head.data() + pos);
        if (prvwSz < 32 || pos + prvwSz > payloadSize)
            continue;

        size_t soiRel = 0;
        if (FindJpegSoiOffset(head.data() + pos + 8, peekSize - (pos + 8), 48, soiRel))
        {
            const uint64_t jpegOff = payloadOffset + pos + 8 + soiRel;
            const uint64_t jpegLen = static_cast<uint64_t>(prvwSz) - (8ULL + soiRel);
            if (jpegLen > 64 && jpegLen <= 64ULL * 1024ULL * 1024ULL &&
                jpegLen > info.thumbLength)
            {
                info.thumbOffset = jpegOff;
                info.thumbLength = static_cast<uint32_t>(jpegLen);
            }
            return;
        }
    }

    // Generic JPEG SOI fallback inside the Canon preview UUID even if box structure varies across bodies.
    if (isCanonUuid)
    {
        size_t soiRel = 0;
        if (FindJpegSoiOffset(head.data() + 16, peekSize - 16, 128, soiRel))
        {
            const uint64_t jpegOff = payloadOffset + 16 + soiRel;
            const uint64_t jpegLen = payloadSize - (16ULL + soiRel);
            if (jpegLen > 64 && jpegLen <= 64ULL * 1024ULL * 1024ULL && jpegLen > info.thumbLength)
            {
                info.thumbOffset = jpegOff;
                info.thumbLength = static_cast<uint32_t>(jpegLen);
            }
        }
    }
}

void FinalizeFlatPreviewFlag(CrmFastPreviewInfo& info)
{
    info.hasFlatEmbeddedPreview =
        (info.canonLog > 0) ||
        (info.customGammaFlags == 0x8002) ||
        (info.customGammaId == 0x19 || info.customGammaId == 0x24 ||
         info.customGammaId == 0x26 || info.customGammaId == 0x27);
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

double InverseCLog2Normalized(double v)
{
    if (v <= 0.092864125)
        return 0.0;
    return (std::pow(10.0, (v - 0.092864125) / 0.24136077) - 1.0) / 87.099375;
}

double InverseCLog3Normalized(double v)
{
    if (v >= 0.15277891)
        return (std::pow(10.0, (v - 0.12783901) / 0.36726844) - 1.0) / 14.98325;
    if (v >= 0.09746547)
        return (std::max)(0.0, (v - 0.12512219) / 1.9754798);
    return 0.0;
}

double InversePqNormalized(double v)
{
    constexpr double m1 = 2610.0 / 16384.0;
    constexpr double m2 = 2523.0 / 4096.0 * 128.0;
    constexpr double c1 = 3424.0 / 4096.0;
    constexpr double c2 = 2413.0 / 4096.0 * 32.0;
    constexpr double c3 = 2392.0 / 4096.0 * 32.0;
    const double n = std::pow((std::max)(v, 0.0), 1.0 / m2);
    const double num = (std::max)(n - c1, 0.0);
    const double den = (std::max)(c2 - c3 * n, 1e-6);
    return 100.0 * std::pow(num / den, 1.0 / m1); // Normalized so 1.0 == 100 nits
}

double InverseHlgNormalized(double v)
{
    // ITU-R BT.2100 / ARIB STD-B67 HLG inverse OETF + mild display OOTF (~1.15)
    constexpr double a = 0.17883277;
    constexpr double b = 0.28466892;
    constexpr double c = 0.55991073;
    const double vc = (std::max)(0.0, (std::min)(1.0, v));
    const double e = (vc <= 0.5)
        ? ((vc * vc) / 3.0)
        : ((std::exp((vc - c) / a) + b) / 12.0);
    return (e > 0.0) ? std::pow(e, 1.15) : 0.0;
}

uint8_t LinearToDisplaySrgb8(double x)
{
    x = (std::max)(0.0, x);
    // Smooth highlight shoulder above ~50% reflectance to preserve SDR viewing headroom
    x = x / (1.0 + 0.18 * x);
    const double clamped = (std::min)(x, 1.0);
    const double srgb = (clamped <= 0.0031308)
        ? (12.92 * clamped)
        : (1.055 * std::pow(clamped, 1.0 / 2.4) - 0.055);
    const long q = std::lround(srgb * 255.0);
    return static_cast<uint8_t>((std::max)(0L, (std::min)(255L, q)));
}

// Keep LUT/gamma arrays off the Explorer worker thread stack (< 4096-byte frame limit).
__declspec(noinline) void ApplyViewingLutToBgraDib(
    uint8_t* dibBits,
    UINT width,
    UINT height,
    const CrmFastPreviewInfo& info)
{
    if (!dibBits || width == 0 || height == 0)
        return;

    const bool isCLog2 = (info.customGammaId == 0x19);
    const bool isPq = (info.customGammaId == 0x26);
    const bool isHlg = (info.customGammaId == 0x27);
    const bool usesRec2020 = isPq || isHlg;
    const double gain = isCLog2 ? 1.15 : (isPq ? 0.65 : (isHlg ? 4.8 : 1.20));
    const double blackOffset = isCLog2 ? 0.015 : (isPq || isHlg ? 0.0 : 0.012);
    const double matStrength = isPq ? 0.15 : (isHlg ? 0.30 : 0.60);

    std::vector<double> invLut(256);
    for (int i = 0; i < 256; ++i)
    {
        const double v = static_cast<double>(i) / 255.0;
        const double rawLin = isCLog2
            ? InverseCLog2Normalized(v)
            : (isPq ? InversePqNormalized(v) : (isHlg ? InverseHlgNormalized(v) : InverseCLog3Normalized(v)));
        invLut[static_cast<size_t>(i)] = gain * (std::max)(0.0, rawLin - blackOffset);
    }

    static const double kCinemaGamutTo709[3][3] = {
        { 1.8065736, -0.6956981, -0.1108786},
        {-0.1700890,  1.3059548, -0.1358648},
        {-0.0252057, -0.1544678,  1.1796737}
    };
    static const double kRec2020To709[3][3] = {
        { 1.6604910, -0.5876411, -0.0728499},
        {-0.1245505,  1.1328999, -0.0083494},
        {-0.0181508, -0.1005789,  1.1187297}
    };
    const double (*baseMat)[3] = usesRec2020 ? kRec2020To709 : kCinemaGamutTo709;

    double mat[3][3]{};
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
            mat[r][c] = (r == c ? (1.0 - matStrength) : 0.0) + matStrength * baseMat[r][c];
    }

    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t idx = 0; idx < pixelCount; ++idx)
    {
        uint8_t* px = dibBits + idx * 4;
        const double lb = invLut[px[0]];
        const double lg = invLut[px[1]];
        const double lr = invLut[px[2]];

        const double outR = mat[0][0] * lr + mat[0][1] * lg + mat[0][2] * lb;
        const double outG = mat[1][0] * lr + mat[1][1] * lg + mat[1][2] * lb;
        const double outB = mat[2][0] * lr + mat[2][1] * lg + mat[2][2] * lb;

        px[0] = LinearToDisplaySrgb8(outB);
        px[1] = LinearToDisplaySrgb8(outG);
        px[2] = LinearToDisplaySrgb8(outR);
    }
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

void ComputeScaledSizeForMaxDim(uint32_t srcW, uint32_t srcH, UINT maxDim, UINT& outW, UINT& outH)
{
    if (srcW == 0 || srcH == 0 || maxDim == 0)
    {
        outW = 0;
        outH = 0;
        return;
    }

    if (srcW <= maxDim && srcH <= maxDim)
    {
        outW = srcW;
        outH = srcH;
        return;
    }

    if (srcW >= srcH)
    {
        outW = maxDim;
        const double scaledH = static_cast<double>(srcH) * static_cast<double>(maxDim) / static_cast<double>(srcW);
        outH = (std::max)(1u, static_cast<UINT>(std::lround(scaledH)));
    }
    else
    {
        outH = maxDim;
        const double scaledW = static_cast<double>(srcW) * static_cast<double>(maxDim) / static_cast<double>(srcH);
        outW = (std::max)(1u, static_cast<UINT>(std::lround(scaledW)));
    }
}

bool ScanCrmFastPreview(IStream* stream, CrmFastPreviewInfo& outInfo)
{
    outInfo = {};
    if (!stream)
        return false;

    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)))
        return false;

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)))
        return false;
    const uint64_t fileSize = stat.cbSize.QuadPart;

    uint64_t offset = 0;
    for (int i = 0; i < 32 && offset + 8 <= fileSize; ++i)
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
        uint64_t hdrBytes = 8;
        if (size32 == 1)
        {
            if (offset + 16 > fileSize || !ReadExact(stream, hdr + 8, 8))
                break;
            boxSize = ReadBE64(hdr + 8);
            hdrBytes = 16;
            if (boxSize < 16)
                break;
        }
        else if (size32 == 0)
        {
            boxSize = fileSize - offset;
        }
        else if (boxSize < 8)
        {
            break;
        }

        if (offset + boxSize > fileSize)
            break;

        if (i == 0)
        {
            if (boxSize < 16 || boxSize > 65536 || std::memcmp(hdr + 4, "ftyp", 4) != 0)
                return false;

            uint8_t brand[4]{};
            if (!ReadExact(stream, brand, 4) || std::memcmp(brand, "crx ", 4) != 0)
                return false;
            outInfo.isFtypCrx = true;
        }
        else if (std::memcmp(hdr + 4, "moov", 4) == 0)
        {
            outInfo.hasMoov = true;
            if (boxSize > hdrBytes && boxSize <= 8ULL * 1024ULL * 1024ULL)
            {
                std::vector<uint8_t> moov(static_cast<size_t>(boxSize - hdrBytes));
                if (ReadExact(stream, moov.data(), static_cast<ULONG>(moov.size())))
                    ParseMoovFastMetadata(moov.data(), moov.size(), offset + hdrBytes, outInfo);
            }
        }
        else if (std::memcmp(hdr + 4, "uuid", 4) == 0)
        {
            TryExtractUuidPreview(stream, offset + hdrBytes, boxSize - hdrBytes, outInfo);
        }
        else if (std::memcmp(hdr + 4, "mdat", 4) == 0)
        {
            break;
        }

        if (offset > (std::numeric_limits<uint64_t>::max)() - boxSize)
            break;
        offset += boxSize;
    }

    FinalizeFlatPreviewFlag(outInfo);
    return outInfo.isFtypCrx;
}

HRESULT DecodeEmbeddedPreviewToHBitmap(
    IStream* stream,
    const CrmFastPreviewInfo& info,
    UINT maxDim,
    bool applyFlatViewingLut,
    HBITMAP* phbmp)
{
    if (!stream || !phbmp || maxDim == 0 || info.thumbOffset == 0 || info.thumbLength == 0 ||
        info.thumbLength > 64u * 1024u * 1024u)
    {
        return E_INVALIDARG;
    }

    *phbmp = nullptr;

    std::vector<uint8_t> jpegBytes(info.thumbLength);
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(info.thumbOffset);
    if (FAILED(stream->Seek(li, STREAM_SEEK_SET, nullptr)) ||
        !ReadExact(stream, jpegBytes.data(), static_cast<ULONG>(jpegBytes.size())))
    {
        return E_FAIL;
    }

    ComInitGuard comGuard;
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory)
        return FAILED(hr) ? hr : E_FAIL;

    IWICStream* memStream = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICBitmapFlipRotator* rotator = nullptr;
    IWICFormatConverter* conv = nullptr;
    HBITMAP hbmp = nullptr;

    hr = factory->CreateStream(&memStream);
    if (SUCCEEDED(hr) && memStream)
        hr = memStream->InitializeFromMemory(jpegBytes.data(), static_cast<DWORD>(jpegBytes.size()));
    if (SUCCEEDED(hr))
        hr = factory->CreateDecoderFromStream(memStream, &GUID_VendorMicrosoft, WICDecodeMetadataCacheOnDemand, &dec);
    if (SUCCEEDED(hr) && dec)
        hr = dec->GetFrame(0, &frame);

    UINT targetW = 0;
    UINT targetH = 0;
    void* dibBits = nullptr;
    if (SUCCEEDED(hr) && frame)
    {
        UINT srcW = 0;
        UINT srcH = 0;
        hr = frame->GetSize(&srcW, &srcH);
        if (SUCCEEDED(hr) && srcW > 0 && srcH > 0)
        {
            uint16_t orient = ReadJpegFrameExifOrientation(frame);
            if (orient == 0)
                orient = info.exifOrientation;

            const WICBitmapTransformOptions xform = MapExifOrientationToWicTransform(orient);
            const bool swapsAxes = (orient >= 5 && orient <= 8);
            const UINT orientedW = swapsAxes ? srcH : srcW;
            const UINT orientedH = swapsAxes ? srcW : srcH;
            ComputeScaledSizeForMaxDim(orientedW, orientedH, maxDim, targetW, targetH);
            const UINT scaleW = swapsAxes ? targetH : targetW;
            const UINT scaleH = swapsAxes ? targetW : targetH;

            IWICBitmapSource* source = frame;
            if (scaleW > 0 && scaleH > 0 && (scaleW != srcW || scaleH != srcH))
            {
                hr = factory->CreateBitmapScaler(&scaler);
                if (SUCCEEDED(hr) && scaler)
                {
                    hr = scaler->Initialize(source, scaleW, scaleH, WICBitmapInterpolationModeFant);
                    if (SUCCEEDED(hr))
                        source = scaler;
                }
            }

            if (SUCCEEDED(hr) && xform != WICBitmapTransformRotate0)
            {
                hr = factory->CreateBitmapFlipRotator(&rotator);
                if (SUCCEEDED(hr) && rotator)
                {
                    hr = rotator->Initialize(source, xform);
                    if (SUCCEEDED(hr))
                        source = rotator;
                }
            }

            if (SUCCEEDED(hr))
            {
                hr = factory->CreateFormatConverter(&conv);
                if (SUCCEEDED(hr) && conv)
                {
                    hr = conv->Initialize(
                        source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
                    if (SUCCEEDED(hr))
                        source = conv;
                }
            }

            if (SUCCEEDED(hr) && targetW > 0 && targetH > 0)
            {
                BITMAPINFO bmi{};
                bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth = static_cast<LONG>(targetW);
                bmi.bmiHeader.biHeight = -static_cast<LONG>(targetH);
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;

                hbmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
                if (!hbmp || !dibBits)
                {
                    hr = E_OUTOFMEMORY;
                }
                else
                {
                    const UINT dstStride = targetW * 4u;
                    const UINT dstSize = dstStride * targetH;
                    hr = source->CopyPixels(nullptr, dstStride, dstSize, static_cast<BYTE*>(dibBits));
                    if (FAILED(hr))
                    {
                        DeleteObject(hbmp);
                        hbmp = nullptr;
                        dibBits = nullptr;
                    }
                }
            }
        }
        else if (SUCCEEDED(hr))
        {
            hr = E_FAIL;
        }
    }

    if (conv)
        conv->Release();
    if (rotator)
        rotator->Release();
    if (scaler)
        scaler->Release();
    if (frame)
        frame->Release();
    if (dec)
        dec->Release();
    if (memStream)
        memStream->Release();
    factory->Release();

    if (SUCCEEDED(hr) && hbmp && dibBits)
    {
        if (applyFlatViewingLut && info.hasFlatEmbeddedPreview)
            ApplyViewingLutToBgraDib(static_cast<uint8_t*>(dibBits), targetW, targetH, info);

        *phbmp = hbmp;
        return S_OK;
    }
    return FAILED(hr) ? hr : E_FAIL;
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

    CrmFastPreviewInfo fastMeta{};
    if (ScanCrmFastPreview(stream, fastMeta))
    {
        outReport.customGammaFlags = fastMeta.customGammaFlags;
        outReport.customGammaId = fastMeta.customGammaId;
    }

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
        (outReport.customGammaId == 0x19 || outReport.customGammaId == 0x24 ||
         outReport.customGammaId == 0x26 || outReport.customGammaId == 0x27);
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
