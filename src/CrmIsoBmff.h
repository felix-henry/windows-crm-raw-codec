#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objidl.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

namespace crm::isobmff
{

inline uint16_t ReadBE16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t ReadBE32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t ReadBE64(const uint8_t* p)
{
    return (static_cast<uint64_t>(ReadBE32(p)) << 32) | ReadBE32(p + 4);
}

inline std::string FourCCToString(uint32_t cc)
{
    char buf[5]{
        static_cast<char>((cc >> 24) & 0xFF),
        static_cast<char>((cc >> 16) & 0xFF),
        static_cast<char>((cc >> 8) & 0xFF),
        static_cast<char>(cc & 0xFF),
        '\0'};
    return std::string(buf);
}

inline constexpr uint32_t MakeFourCC(char a, char b, char c, char d)
{
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

inline bool ReadExactStream(IStream* stream, void* dst, ULONG bytes)
{
    if (!stream)
        return false;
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

inline bool SeekStreamAbs(IStream* stream, uint64_t offset)
{
    if (!stream || offset > static_cast<uint64_t>(INT64_MAX))
        return false;
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    return SUCCEEDED(stream->Seek(li, STREAM_SEEK_SET, nullptr));
}

inline uint16_t ReadOrderedU16(const uint8_t* p, unsigned int ord)
{
    if (ord == 0x4d4d)
        return ReadBE16(p);
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t ReadOrderedU32(const uint8_t* p, unsigned int ord)
{
    if (ord == 0x4d4d)
        return ReadBE32(p);
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline bool HasValidTiffHeader(const uint8_t* buf, size_t len, unsigned int& outOrder)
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

struct Cmt3GammaInfo
{
    int canonLog = 0;
    uint16_t customGammaFlags = 0;
    uint32_t customGammaId = 0;
    uint16_t exifOrientation = 0;
    uint16_t canonQuality = 0; // CMT3 tag 0x0001[3]: 130 = LightRaw, 131 = StandardRaw
    bool hasFlatEmbeddedPreview = false;
    std::string cameraMake;
    std::string cameraModel;

    void UpdateFlatFlag()
    {
        hasFlatEmbeddedPreview =
            (canonLog > 0) ||
            (customGammaFlags == 0x8002) ||
            (customGammaId == 0x19 || customGammaId == 0x24 ||
             customGammaId == 0x26 || customGammaId == 0x27);
    }

    const char* GammaLabel() const
    {
        switch (customGammaId)
        {
        case 0x00: return (customGammaFlags == 0x8002) ? "Canon Log" : "Normal";
        case 0x10: return "BT.709 Standard";
        case 0x19: return "Canon Log 2 (CLog2)";
        case 0x24: return "Canon Log 3 (CLog3)";
        case 0x26: return "HDR PQ";
        case 0x27: return "HDR HLG";
        case 0x2E: return "Canon 709";
        default: return (customGammaFlags == 0x8002) ? "Canon Log (Unknown ID)" : "Unknown";
        }
    }

    const char* QualityLabel() const
    {
        switch (canonQuality)
        {
        case 130: return "LightRaw";
        case 131: return "StandardRaw";
        default: return "";
        }
    }
};

inline std::string ReadTiffAsciiTag(
    const uint8_t* buf,
    size_t len,
    const uint8_t* entry,
    uint32_t count,
    uint32_t valOff)
{
    if (count == 0)
        return {};
    const uint8_t* src = nullptr;
    if (count <= 4)
        src = entry + 8;
    else if (static_cast<uint64_t>(valOff) + count <= len)
        src = buf + valOff;
    if (!src)
        return {};

    size_t n = 0;
    while (n < count && src[n] != '\0')
        ++n;
    while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == '\t' || src[n - 1] == '\r' || src[n - 1] == '\n'))
        --n;
    return std::string(reinterpret_cast<const char*>(src), n);
}

inline void ParseCanonTiffTags(const uint8_t* buf, size_t len, bool isCmt1, Cmt3GammaInfo& info)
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
            else if (entryTag == 0x010F && entryType == 2)
                info.cameraMake = ReadTiffAsciiTag(buf, len, e, count, valOff);
            else if (entryTag == 0x0110 && entryType == 2)
                info.cameraModel = ReadTiffAsciiTag(buf, len, e, count, valOff);
            continue;
        }

        if (entryTag == 0x0001 && entryType == 3 && count >= 4 &&
            static_cast<uint64_t>(valOff) + 8 <= len)
        {
            info.canonQuality = ReadOrderedU16(buf + valOff + 6, tiffOrd);
        }
        else if (entryTag == 0x4041 && entryType == 3 && count == 1)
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

inline bool FindJpegSoiOffset(const uint8_t* buf, size_t len, size_t maxSearch, size_t& outRelPos)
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

inline void ParseMoovCanonTiffAndThmb(
    const uint8_t* moovPayload,
    size_t moovLen,
    uint64_t moovPayloadFileOffset,
    Cmt3GammaInfo& outGamma,
    uint64_t* outThmbOffset = nullptr,
    uint32_t* outThmbLength = nullptr)
{
    uint64_t thmbOff = 0;
    uint32_t thmbLen = 0;

    for (size_t pos = 0; pos + 8 <= moovLen; ++pos)
    {
        const uint32_t tag = ReadBE32(moovPayload + pos + 4);
        if (tag == MakeFourCC('C', 'M', 'T', '1') || tag == MakeFourCC('C', 'M', 'T', '3'))
        {
            const uint32_t cmtSz = ReadBE32(moovPayload + pos);
            if (cmtSz >= 24 && pos + cmtSz <= moovLen)
            {
                unsigned int ignoredOrd = 0;
                if (HasValidTiffHeader(moovPayload + pos + 8, cmtSz - 8, ignoredOrd))
                {
                    ParseCanonTiffTags(
                        moovPayload + pos + 8,
                        cmtSz - 8,
                        tag == MakeFourCC('C', 'M', 'T', '1'),
                        outGamma);
                }
            }
        }
        else if (outThmbOffset && outThmbLength &&
                 tag == MakeFourCC('T', 'H', 'M', 'B') && thmbLen == 0)
        {
            const uint32_t thmbSz = ReadBE32(moovPayload + pos);
            if (thmbSz >= 32 && pos + thmbSz <= moovLen)
            {
                size_t soiRel = 0;
                if (FindJpegSoiOffset(moovPayload + pos + 8, thmbSz - 8, 64, soiRel))
                {
                    thmbOff = moovPayloadFileOffset + pos + 8 + soiRel;
                    thmbLen = static_cast<uint32_t>((pos + thmbSz) - (pos + 8 + soiRel));
                }
            }
        }
    }

    outGamma.UpdateFlatFlag();
    if (outThmbOffset && outThmbLength && thmbLen > 0)
    {
        *outThmbOffset = thmbOff;
        *outThmbLength = thmbLen;
    }
}

} // namespace crm::isobmff
