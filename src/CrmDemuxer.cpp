#include "CrmDemuxer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numeric>

namespace
{
using namespace crm::isobmff;

constexpr uint64_t kMaxMoovBytes = 64ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxTracks = 32;
constexpr size_t kMaxVideoSamples = 2000000;
constexpr uint32_t kAudioReadAheadBytes = 64u * 1024u;

int64_t TicksTo100ns(uint64_t ticks, uint32_t timescale)
{
    if (timescale == 0 || ticks == 0)
        return 0;
    const uint64_t wholeSec = ticks / timescale;
    const uint64_t remTicks = ticks % timescale;
    const uint64_t hns = wholeSec * 10000000ULL + (remTicks * 10000000ULL) / timescale;
    if (hns > static_cast<uint64_t>(INT64_MAX))
        return INT64_MAX;
    return static_cast<int64_t>(hns);
}

uint64_t ComputeSampleByteOffset(
    const std::vector<CrmAudioChunk>& chunks,
    uint64_t sampleIdx,
    uint32_t sampleSize,
    uint64_t* outAvailableInChunk = nullptr,
    uint64_t* outChunkEndOffset = nullptr)
{
    if (chunks.empty() || sampleSize == 0)
        return 0;

    auto it = std::upper_bound(
        chunks.begin(),
        chunks.end(),
        sampleIdx,
        [](uint64_t idx, const CrmAudioChunk& c) { return idx < c.firstSample; });
    if (it == chunks.begin())
        return 0;
    --it;

    if (sampleIdx < it->firstSample || sampleIdx >= it->firstSample + it->sampleCount)
        return 0;

    const uint64_t delta = sampleIdx - it->firstSample;
    if (outAvailableInChunk)
        *outAvailableInChunk = it->sampleCount - delta;
    if (outChunkEndOffset)
        *outChunkEndOffset = it->offset + static_cast<uint64_t>(it->sampleCount) * static_cast<uint64_t>(sampleSize);
    return it->offset + delta * static_cast<uint64_t>(sampleSize);
}

struct BoxSlice
{
    uint32_t type = 0;
    size_t hdrSize = 0;
    size_t start = 0;
    size_t end = 0;
    size_t payloadStart() const { return start + hdrSize; }
    size_t payloadSize() const { return end - (start + hdrSize); }
};

bool NextChildBox(const uint8_t* buf, size_t start, size_t end, size_t& cursor, BoxSlice& out)
{
    if (cursor < start || cursor + 8 > end)
        return false;

    const uint32_t sz32 = ReadBE32(buf + cursor);
    const uint32_t type = ReadBE32(buf + cursor + 4);
    uint64_t fullSz = sz32;
    size_t hdr = 8;
    if (sz32 == 1)
    {
        if (cursor + 16 > end)
            return false;
        fullSz = ReadBE64(buf + cursor + 8);
        hdr = 16;
    }
    else if (sz32 == 0)
    {
        fullSz = static_cast<uint64_t>(end - cursor);
    }

    if (fullSz < hdr || fullSz > static_cast<uint64_t>(end - cursor))
        return false;

    out.type = type;
    out.hdrSize = hdr;
    out.start = cursor;
    out.end = cursor + static_cast<size_t>(fullSz);
    cursor = out.end;
    return true;
}

bool FindDirectChild(const uint8_t* buf, size_t start, size_t end, uint32_t targetType, BoxSlice& out)
{
    size_t cur = start;
    BoxSlice child{};
    while (NextChildBox(buf, start, end, cur, child))
    {
        if (child.type == targetType)
        {
            out = child;
            return true;
        }
    }
    return false;
}

void WriteBE32At(std::vector<uint8_t>& buf, size_t offset, uint32_t v)
{
    buf[offset + 0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    buf[offset + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    buf[offset + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    buf[offset + 3] = static_cast<uint8_t>(v & 0xFF);
}

void WriteBE64At(std::vector<uint8_t>& buf, size_t offset, uint64_t v)
{
    WriteBE32At(buf, offset, static_cast<uint32_t>(v >> 32));
    WriteBE32At(buf, offset + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

void AppendBE32Vec(std::vector<uint8_t>& buf, uint32_t v)
{
    const size_t off = buf.size();
    buf.resize(off + 4);
    WriteBE32At(buf, off, v);
}

void AppendBE64Vec(std::vector<uint8_t>& buf, uint64_t v)
{
    const size_t off = buf.size();
    buf.resize(off + 8);
    WriteBE64At(buf, off, v);
}

bool RebuildSingleFrameStbl(
    const uint8_t* srcBuf,
    const BoxSlice& srcStbl,
    std::vector<uint8_t>& outStbl,
    uint32_t& outRelStszOff,
    uint32_t& outRelCo64Off)
{
    BoxSlice stsd{};
    if (!FindDirectChild(srcBuf, srcStbl.payloadStart(), srcStbl.end, MakeFourCC('s', 't', 's', 'd'), stsd))
        return false;

    outStbl.clear();
    AppendBE32Vec(outStbl, 0); // stbl size placeholder
    AppendBE32Vec(outStbl, MakeFourCC('s', 't', 'b', 'l'));

    // Preserve stsd (CRAW + CMP1 + CDI1/IAD1) verbatim
    outStbl.insert(outStbl.end(), srcBuf + stsd.start, srcBuf + stsd.end);

    // 1-sample stts
    AppendBE32Vec(outStbl, 24u);
    AppendBE32Vec(outStbl, MakeFourCC('s', 't', 't', 's'));
    AppendBE32Vec(outStbl, 0u);
    AppendBE32Vec(outStbl, 1u);
    AppendBE32Vec(outStbl, 1u);
    AppendBE32Vec(outStbl, 1000u);

    // 1-sample stsc
    AppendBE32Vec(outStbl, 28u);
    AppendBE32Vec(outStbl, MakeFourCC('s', 't', 's', 'c'));
    AppendBE32Vec(outStbl, 0u);
    AppendBE32Vec(outStbl, 1u);
    AppendBE32Vec(outStbl, 1u);
    AppendBE32Vec(outStbl, 1u);
    AppendBE32Vec(outStbl, 1u);

    // 1-sample stsz (variable entry[0] patched per frame)
    AppendBE32Vec(outStbl, 24u);
    AppendBE32Vec(outStbl, MakeFourCC('s', 't', 's', 'z'));
    AppendBE32Vec(outStbl, 0u);
    AppendBE32Vec(outStbl, 0u);
    AppendBE32Vec(outStbl, 1u);
    outRelStszOff = static_cast<uint32_t>(outStbl.size());
    AppendBE32Vec(outStbl, 0u);

    // 1-entry co64 pointing directly past the mdat header
    AppendBE32Vec(outStbl, 24u);
    AppendBE32Vec(outStbl, MakeFourCC('c', 'o', '6', '4'));
    AppendBE32Vec(outStbl, 0u);
    AppendBE32Vec(outStbl, 1u);
    outRelCo64Off = static_cast<uint32_t>(outStbl.size());
    AppendBE64Vec(outStbl, 0ULL);

    WriteBE32At(outStbl, 0, static_cast<uint32_t>(outStbl.size()));
    return true;
}

bool RebuildVideoTrakSingleFrame(
    const uint8_t* moovBuf,
    const BoxSlice& srcTrak,
    std::vector<uint8_t>& outTrak,
    uint32_t& outRelStszOff,
    uint32_t& outRelCo64Off)
{
    BoxSlice mdia{}, minf{}, stbl{};
    if (!FindDirectChild(moovBuf, srcTrak.payloadStart(), srcTrak.end, MakeFourCC('m', 'd', 'i', 'a'), mdia) ||
        !FindDirectChild(moovBuf, mdia.payloadStart(), mdia.end, MakeFourCC('m', 'i', 'n', 'f'), minf) ||
        !FindDirectChild(moovBuf, minf.payloadStart(), minf.end, MakeFourCC('s', 't', 'b', 'l'), stbl))
    {
        return false;
    }

    std::vector<uint8_t> newStbl;
    uint32_t stblStsz = 0, stblCo64 = 0;
    if (!RebuildSingleFrameStbl(moovBuf, stbl, newStbl, stblStsz, stblCo64))
        return false;

    std::vector<uint8_t> newMinf;
    AppendBE32Vec(newMinf, 0);
    AppendBE32Vec(newMinf, MakeFourCC('m', 'i', 'n', 'f'));
    size_t cur = minf.payloadStart();
    BoxSlice child{};
    uint32_t minfStsz = 0, minfCo64 = 0;
    while (NextChildBox(moovBuf, minf.payloadStart(), minf.end, cur, child))
    {
        if (child.type == MakeFourCC('s', 't', 'b', 'l'))
        {
            minfStsz = static_cast<uint32_t>(newMinf.size()) + stblStsz;
            minfCo64 = static_cast<uint32_t>(newMinf.size()) + stblCo64;
            newMinf.insert(newMinf.end(), newStbl.begin(), newStbl.end());
        }
        else
        {
            newMinf.insert(newMinf.end(), moovBuf + child.start, moovBuf + child.end);
        }
    }
    WriteBE32At(newMinf, 0, static_cast<uint32_t>(newMinf.size()));

    std::vector<uint8_t> newMdia;
    AppendBE32Vec(newMdia, 0);
    AppendBE32Vec(newMdia, MakeFourCC('m', 'd', 'i', 'a'));
    cur = mdia.payloadStart();
    uint32_t mdiaStsz = 0, mdiaCo64 = 0;
    while (NextChildBox(moovBuf, mdia.payloadStart(), mdia.end, cur, child))
    {
        if (child.type == MakeFourCC('m', 'i', 'n', 'f'))
        {
            mdiaStsz = static_cast<uint32_t>(newMdia.size()) + minfStsz;
            mdiaCo64 = static_cast<uint32_t>(newMdia.size()) + minfCo64;
            newMdia.insert(newMdia.end(), newMinf.begin(), newMinf.end());
        }
        else
        {
            newMdia.insert(newMdia.end(), moovBuf + child.start, moovBuf + child.end);
        }
    }
    WriteBE32At(newMdia, 0, static_cast<uint32_t>(newMdia.size()));

    outTrak.clear();
    AppendBE32Vec(outTrak, 0);
    AppendBE32Vec(outTrak, MakeFourCC('t', 'r', 'a', 'k'));
    cur = srcTrak.payloadStart();
    while (NextChildBox(moovBuf, srcTrak.payloadStart(), srcTrak.end, cur, child))
    {
        if (child.type == MakeFourCC('m', 'd', 'i', 'a'))
        {
            outRelStszOff = static_cast<uint32_t>(outTrak.size()) + mdiaStsz;
            outRelCo64Off = static_cast<uint32_t>(outTrak.size()) + mdiaCo64;
            outTrak.insert(outTrak.end(), newMdia.begin(), newMdia.end());
        }
        else if (child.type != MakeFourCC('e', 'd', 't', 's'))
        {
            outTrak.insert(outTrak.end(), moovBuf + child.start, moovBuf + child.end);
        }
    }
    WriteBE32At(outTrak, 0, static_cast<uint32_t>(outTrak.size()));
    return true;
}

void BuildSingleFrameCrxTemplate(
    IStream* stream,
    const uint8_t* moovPayload,
    size_t moovSize,
    const CrmMetadataTrackInfo& meta,
    CrmVideoTrackInfo& video)
{
    video.singleFrameTemplate.clear();
    video.templateStszSizeOffset = 0;
    video.templateMdatSizeOffset = 0;

    std::vector<uint8_t> ctmdSample0;
    if (stream && meta.present && meta.fourcc == "CTMD")
    {
        uint64_t ctmdOff = 0;
        uint32_t ctmdSz = 0;
        if (!meta.variableSamples.empty())
        {
            ctmdOff = meta.variableSamples[0].offset;
            ctmdSz = meta.variableSamples[0].size;
        }
        else if (!meta.chunks.empty() && meta.constantSampleSize > 0)
        {
            ctmdOff = meta.chunks[0].offset;
            ctmdSz = meta.constantSampleSize;
        }
        if (ctmdOff > 0 && ctmdSz > 0 && ctmdSz <= 262144u)
        {
            std::vector<uint8_t> tmp(ctmdSz);
            if (SeekStreamAbs(stream, ctmdOff) && ReadExactStream(stream, tmp.data(), ctmdSz))
                ctmdSample0 = std::move(tmp);
        }
    }

    std::vector<uint8_t> out;
    out.reserve((std::min<size_t>)(moovSize + ctmdSample0.size() + 64u, 262144u));

    // ftyp ("crx ") - 24 bytes
    AppendBE32Vec(out, 24u);
    AppendBE32Vec(out, MakeFourCC('f', 't', 'y', 'p'));
    AppendBE32Vec(out, MakeFourCC('c', 'r', 'x', ' '));
    AppendBE32Vec(out, 0u);
    AppendBE32Vec(out, MakeFourCC('c', 'r', 'x', ' '));
    AppendBE32Vec(out, MakeFourCC('i', 's', 'o', 'm'));

    const size_t moovStart = out.size();
    AppendBE32Vec(out, 0); // moov size placeholder
    AppendBE32Vec(out, MakeFourCC('m', 'o', 'o', 'v'));

    bool copiedVideoTrak = false;
    bool copiedCtmdTrak = false;
    uint32_t stszAbsOff = 0;
    uint32_t co64AbsOff = 0;
    uint32_t ctmdStszOff = 0;
    uint32_t ctmdCo64Off = 0;

    size_t cur = 0;
    BoxSlice child{};
    while (NextChildBox(moovPayload, 0, moovSize, cur, child))
    {
        if (child.type == MakeFourCC('t', 'r', 'a', 'k'))
        {
            BoxSlice mdia{}, hdlr{};
            if (FindDirectChild(moovPayload, child.payloadStart(), child.end, MakeFourCC('m', 'd', 'i', 'a'), mdia) &&
                FindDirectChild(moovPayload, mdia.payloadStart(), mdia.end, MakeFourCC('h', 'd', 'l', 'r'), hdlr) &&
                hdlr.payloadSize() >= 12)
            {
                const uint32_t hType = ReadBE32(moovPayload + hdlr.payloadStart() + 8);
                if (!copiedVideoTrak && hType == MakeFourCC('v', 'i', 'd', 'e'))
                {
                    std::vector<uint8_t> newTrak;
                    uint32_t relStsz = 0, relCo64 = 0;
                    if (RebuildVideoTrakSingleFrame(moovPayload, child, newTrak, relStsz, relCo64))
                    {
                        stszAbsOff = static_cast<uint32_t>(out.size()) + relStsz;
                        co64AbsOff = static_cast<uint32_t>(out.size()) + relCo64;
                        out.insert(out.end(), newTrak.begin(), newTrak.end());
                        copiedVideoTrak = true;
                    }
                }
                else if (!copiedCtmdTrak && !ctmdSample0.empty() && hType == MakeFourCC('m', 'e', 't', 'a'))
                {
                    std::vector<uint8_t> newTrak;
                    uint32_t relStsz = 0, relCo64 = 0;
                    if (RebuildVideoTrakSingleFrame(moovPayload, child, newTrak, relStsz, relCo64))
                    {
                        ctmdStszOff = static_cast<uint32_t>(out.size()) + relStsz;
                        ctmdCo64Off = static_cast<uint32_t>(out.size()) + relCo64;
                        out.insert(out.end(), newTrak.begin(), newTrak.end());
                        copiedCtmdTrak = true;
                    }
                }
            }
        }
        else
        {
            out.insert(out.end(), moovPayload + child.start, moovPayload + child.end);
        }
    }

    if (!copiedVideoTrak || stszAbsOff == 0 || co64AbsOff == 0)
        return;

    WriteBE32At(out, moovStart, static_cast<uint32_t>(out.size() - moovStart));

    // 64-bit mdat header (16 bytes) so arbitrary frame sizes fit cleanly
    AppendBE32Vec(out, 1u);
    AppendBE32Vec(out, MakeFourCC('m', 'd', 'a', 't'));
    const uint32_t mdatSizeOff = static_cast<uint32_t>(out.size());
    AppendBE64Vec(out, 16ULL);

    if (copiedCtmdTrak && !ctmdSample0.empty() && ctmdStszOff > 0 && ctmdCo64Off > 0)
    {
        WriteBE32At(out, ctmdStszOff, static_cast<uint32_t>(ctmdSample0.size()));
        WriteBE64At(out, ctmdCo64Off, static_cast<uint64_t>(out.size()));
        out.insert(out.end(), ctmdSample0.begin(), ctmdSample0.end());
    }

    // Finalize constant data offset pointing directly past the template (+ embedded CTMD sample 0)
    WriteBE64At(out, co64AbsOff, static_cast<uint64_t>(out.size()));

    video.singleFrameTemplate = std::move(out);
    video.templateStszSizeOffset = stszAbsOff;
    video.templateMdatSizeOffset = mdatSizeOff;
}

struct TrackEditInfo
{
    int64_t emptyDelay100ns = 0;
    int64_t mediaStartTicks = 0;
};

TrackEditInfo ParseEditListBox(const uint8_t* buf, const BoxSlice& trak, uint32_t movieTimescale)
{
    TrackEditInfo edit{};
    BoxSlice edts{}, elst{};
    if (!FindDirectChild(buf, trak.payloadStart(), trak.end, MakeFourCC('e', 'd', 't', 's'), edts) ||
        !FindDirectChild(buf, edts.payloadStart(), edts.end, MakeFourCC('e', 'l', 's', 't'), elst) ||
        elst.payloadSize() < 8)
    {
        return edit;
    }

    const uint8_t* p = buf + elst.payloadStart();
    const uint8_t ver = p[0];
    const uint32_t entryCount = ReadBE32(p + 4);
    const size_t entrySize = (ver == 1) ? 20u : 12u;
    if (static_cast<uint64_t>(entryCount) * entrySize + 8ULL > elst.payloadSize())
        return edit;

    for (uint32_t i = 0; i < entryCount; ++i)
    {
        const uint8_t* ep = p + 8 + static_cast<size_t>(i) * entrySize;
        uint64_t segDur = 0;
        int64_t mediaTime = 0;
        if (ver == 1)
        {
            segDur = ReadBE64(ep);
            mediaTime = static_cast<int64_t>(ReadBE64(ep + 8));
        }
        else
        {
            segDur = ReadBE32(ep);
            mediaTime = static_cast<int32_t>(ReadBE32(ep + 4));
        }

        if (mediaTime < 0)
        {
            edit.emptyDelay100ns += TicksTo100ns(segDur, movieTimescale);
        }
        else
        {
            edit.mediaStartTicks = mediaTime;
            break;
        }
    }
    return edit;
}

struct StscRun
{
    uint32_t firstChunk = 0; // 1-based
    uint32_t samplesPerChunk = 0;
    uint32_t sdi = 0;
};

struct SttsRun
{
    uint32_t count = 0;
    uint32_t duration = 0;
};

struct RawStblData
{
    std::vector<SttsRun> stts;
    std::vector<StscRun> stsc;
    uint32_t constantSampleSize = 0;
    uint32_t sampleCount = 0;
    std::vector<uint32_t> variableSizes;
    std::vector<uint64_t> chunkOffsets;

    bool Parse(const uint8_t* buf, size_t stblStart, size_t stblEnd)
    {
        BoxSlice box{};
        if (FindDirectChild(buf, stblStart, stblEnd, MakeFourCC('s', 't', 't', 's'), box) &&
            box.payloadSize() >= 8)
        {
            const uint8_t* p = buf + box.payloadStart();
            const uint32_t n = ReadBE32(p + 4);
            if (static_cast<uint64_t>(n) * 8ULL + 8ULL <= box.payloadSize() && n <= 1048576u)
            {
                stts.reserve(n);
                for (uint32_t i = 0; i < n; ++i)
                    stts.push_back({ReadBE32(p + 8 + i * 8), ReadBE32(p + 12 + i * 8)});
            }
        }

        if (FindDirectChild(buf, stblStart, stblEnd, MakeFourCC('s', 't', 's', 'c'), box) &&
            box.payloadSize() >= 8)
        {
            const uint8_t* p = buf + box.payloadStart();
            const uint32_t n = ReadBE32(p + 4);
            if (static_cast<uint64_t>(n) * 12ULL + 8ULL <= box.payloadSize() && n <= 1048576u)
            {
                stsc.reserve(n);
                for (uint32_t i = 0; i < n; ++i)
                {
                    stsc.push_back({
                        ReadBE32(p + 8 + i * 12),
                        ReadBE32(p + 12 + i * 12),
                        ReadBE32(p + 16 + i * 12)});
                }
            }
        }

        if (FindDirectChild(buf, stblStart, stblEnd, MakeFourCC('s', 't', 's', 'z'), box) &&
            box.payloadSize() >= 12)
        {
            const uint8_t* p = buf + box.payloadStart();
            constantSampleSize = ReadBE32(p + 4);
            sampleCount = ReadBE32(p + 8);
            if (constantSampleSize == 0)
            {
                if (static_cast<uint64_t>(sampleCount) * 4ULL + 12ULL > box.payloadSize() ||
                    sampleCount > kMaxVideoSamples)
                {
                    return false;
                }
                variableSizes.resize(sampleCount);
                for (uint32_t i = 0; i < sampleCount; ++i)
                    variableSizes[i] = ReadBE32(p + 12 + i * 4);
            }
        }

        if (FindDirectChild(buf, stblStart, stblEnd, MakeFourCC('c', 'o', '6', '4'), box) &&
            box.payloadSize() >= 8)
        {
            const uint8_t* p = buf + box.payloadStart();
            const uint32_t n = ReadBE32(p + 4);
            if (static_cast<uint64_t>(n) * 8ULL + 8ULL > box.payloadSize() || n > kMaxVideoSamples)
                return false;
            chunkOffsets.resize(n);
            for (uint32_t i = 0; i < n; ++i)
                chunkOffsets[i] = ReadBE64(p + 8 + i * 8);
        }
        else if (FindDirectChild(buf, stblStart, stblEnd, MakeFourCC('s', 't', 'c', 'o'), box) &&
                 box.payloadSize() >= 8)
        {
            const uint8_t* p = buf + box.payloadStart();
            const uint32_t n = ReadBE32(p + 4);
            if (static_cast<uint64_t>(n) * 4ULL + 8ULL > box.payloadSize() || n > kMaxVideoSamples)
                return false;
            chunkOffsets.resize(n);
            for (uint32_t i = 0; i < n; ++i)
                chunkOffsets[i] = ReadBE32(p + 8 + i * 4);
        }

        return !chunkOffsets.empty() && !stsc.empty();
    }

    void BuildChunkTable(std::vector<CrmAudioChunk>& outChunks, uint64_t& outTotalSamples) const
    {
        outChunks.clear();
        outTotalSamples = 0;
        if (chunkOffsets.empty() || stsc.empty())
            return;

        const size_t numChunks = chunkOffsets.size();
        outChunks.reserve(numChunks);

        size_t stscIdx = 0;
        uint64_t runningSample = 0;
        for (size_t chunkIdx = 0; chunkIdx < numChunks; ++chunkIdx)
        {
            const uint32_t chunkNum1Based = static_cast<uint32_t>(chunkIdx + 1);
            while (stscIdx + 1 < stsc.size() && stsc[stscIdx + 1].firstChunk <= chunkNum1Based)
                ++stscIdx;

            uint32_t spc = stsc[stscIdx].samplesPerChunk;
            if (sampleCount > 0 && runningSample < sampleCount)
            {
                const uint64_t remaining = static_cast<uint64_t>(sampleCount) - runningSample;
                if (spc > remaining)
                    spc = static_cast<uint32_t>(remaining);
            }
            else if (sampleCount > 0 && runningSample >= sampleCount)
            {
                spc = 0;
            }

            if (spc > 0)
                outChunks.push_back({chunkOffsets[chunkIdx], runningSample, spc});
            runningSample += spc;
        }
        outTotalSamples = (sampleCount > 0) ? (std::min<uint64_t>)(runningSample, sampleCount) : runningSample;
    }
};

void ParseCrawSampleEntry(const uint8_t* buf, const BoxSlice& entry, CrmVideoTrackInfo& video)
{
    const size_t pStart = entry.payloadStart();
    const size_t pEnd = entry.end;
    if (pStart + 78 > pEnd)
        return;

    video.width = ReadBE16(buf + pStart + 24);
    video.height = ReadBE16(buf + pStart + 26);

    size_t scanStart = pStart + 78;
    for (size_t probe = pStart + 78; probe + 8 <= (std::min)(pEnd, pStart + 96); ++probe)
    {
        const uint32_t t = ReadBE32(buf + probe + 4);
        if (t == MakeFourCC('C', 'M', 'P', '1') || t == MakeFourCC('C', 'D', 'I', '1'))
        {
            scanStart = probe;
            break;
        }
    }

    size_t cur = scanStart;
    BoxSlice sub{};
    while (NextChildBox(buf, scanStart, pEnd, cur, sub))
    {
        if (sub.type == MakeFourCC('C', 'M', 'P', '1'))
        {
            video.cmp1Box.assign(buf + sub.start, buf + sub.end);
            if (sub.payloadSize() >= 20)
            {
                video.rawWidth = ReadBE32(buf + sub.payloadStart() + 8);
                video.rawHeight = ReadBE32(buf + sub.payloadStart() + 12);
            }
        }
        else if (sub.type == MakeFourCC('C', 'D', 'I', '1'))
        {
            BoxSlice iad1{};
            if (FindDirectChild(buf, sub.payloadStart() + 4, sub.end, MakeFourCC('I', 'A', 'D', '1'), iad1) ||
                FindDirectChild(buf, sub.payloadStart(), sub.end, MakeFourCC('I', 'A', 'D', '1'), iad1))
            {
                video.iad1Box.assign(buf + iad1.start, buf + iad1.end);
            }
        }
    }
}

void ParseAudioSampleEntry(const uint8_t* buf, const BoxSlice& entry, CrmAudioTrackInfo& audio)
{
    audio.fourcc = FourCCToString(entry.type);
    const size_t pStart = entry.payloadStart();
    const size_t pEnd = entry.end;
    if (pStart + 28 > pEnd)
        return;

    const uint16_t version = ReadBE16(buf + pStart + 8);
    audio.channels = ReadBE16(buf + pStart + 16);
    audio.bitsPerSample = ReadBE16(buf + pStart + 18);
    audio.sampleRate = ReadBE16(buf + pStart + 24);

    if (audio.fourcc == "in24")
    {
        audio.bitsPerSample = 24;
        audio.isBigEndian = true;
        audio.isSigned = true;
    }
    else if (audio.fourcc == "sowt")
    {
        audio.isBigEndian = false;
        audio.isSigned = true;
    }
    else if (audio.fourcc == "twos")
    {
        audio.isBigEndian = true;
        audio.isSigned = true;
    }
    else if (audio.fourcc == "ipcm")
    {
        audio.isBigEndian = false;
        audio.isSigned = true;
    }

    size_t extStart = pStart + 28;
    if (version == 1 && pStart + 44 <= pEnd)
        extStart = pStart + 44;
    else if (version == 2 && pStart + 64 <= pEnd)
    {
        extStart = pStart + 64;
        if (pStart + 40 <= pEnd)
            audio.channels = static_cast<uint16_t>(ReadBE32(buf + pStart + 32));
        if (pStart + 44 <= pEnd)
            audio.bitsPerSample = static_cast<uint16_t>(ReadBE32(buf + pStart + 40));
    }

    size_t cur = extStart;
    BoxSlice sub{};
    while (NextChildBox(buf, extStart, pEnd, cur, sub))
    {
        if (sub.type == MakeFourCC('p', 'c', 'm', 'C') && sub.payloadSize() >= 6)
        {
            const uint8_t fmtFlags = buf[sub.payloadStart() + 4];
            const uint8_t pcmBits = buf[sub.payloadStart() + 5];
            audio.isBigEndian = (fmtFlags & 0x01u) == 0;
            if (pcmBits > 0)
                audio.bitsPerSample = pcmBits;
        }
        else if (sub.type == MakeFourCC('w', 'a', 'v', 'e'))
        {
            BoxSlice enda{};
            if (FindDirectChild(buf, sub.payloadStart(), sub.end, MakeFourCC('e', 'n', 'd', 'a'), enda) &&
                enda.payloadSize() >= 2)
            {
                audio.isBigEndian = (ReadBE16(buf + enda.payloadStart()) == 0);
            }
        }
    }

    if (audio.sampleRate == 0 && audio.timescale > 0)
        audio.sampleRate = audio.timescale;
    if (audio.channels == 0)
        audio.channels = 1;
}

void BuildVideoFrames(const RawStblData& stbl, const TrackEditInfo& edit, CrmVideoTrackInfo& video)
{
    std::vector<CrmAudioChunk> chunks;
    uint64_t totalSamples = 0;
    stbl.BuildChunkTable(chunks, totalSamples);
    if (totalSamples == 0 || totalSamples > kMaxVideoSamples)
        return;

    const size_t count = static_cast<size_t>(totalSamples);
    video.frames.resize(count);
    video.editStartOffset100ns = edit.emptyDelay100ns;

    size_t frameIdx = 0;
    uint64_t totalVideoBytes = 0;
    for (const auto& c : chunks)
    {
        uint64_t off = c.offset;
        for (uint32_t j = 0; j < c.sampleCount && frameIdx < count; ++j, ++frameIdx)
        {
            const uint32_t sz = (stbl.constantSampleSize > 0)
                                    ? stbl.constantSampleSize
                                    : stbl.variableSizes[frameIdx];
            video.frames[frameIdx].offset = off;
            video.frames[frameIdx].size = sz;
            totalVideoBytes += sz;
            off += sz;
        }
    }
    video.totalBytes = totalVideoBytes;

    size_t sttsIdx = 0;
    uint32_t sttsRem = stbl.stts.empty() ? 0 : stbl.stts[0].count;
    uint32_t curDur = stbl.stts.empty() ? 1000u : stbl.stts[0].duration;
    uint64_t ptsTicks = 0;
    const int64_t shift100ns = edit.emptyDelay100ns - TicksTo100ns(
        static_cast<uint64_t>((std::max<int64_t>)(0, edit.mediaStartTicks)), video.timescale);

    for (size_t i = 0; i < count; ++i)
    {
        while (sttsRem == 0 && sttsIdx + 1 < stbl.stts.size())
        {
            ++sttsIdx;
            sttsRem = stbl.stts[sttsIdx].count;
            curDur = stbl.stts[sttsIdx].duration;
        }
        if (sttsRem > 0)
            --sttsRem;

        video.frames[i].ptsTicks = ptsTicks;
        video.frames[i].durationTicks = curDur;
        const int64_t rawPts100ns = TicksTo100ns(ptsTicks, video.timescale) + shift100ns;
        video.frames[i].pts100ns = (std::max<int64_t>)(0, rawPts100ns);
        video.frames[i].duration100ns = TicksTo100ns(curDur, video.timescale);
        ptsTicks += curDur;
    }

    if (!video.frames.empty() && video.timescale > 0 && video.frames[0].durationTicks > 0)
    {
        const uint32_t g = std::gcd(video.timescale, video.frames[0].durationTicks);
        video.fpsNum = video.timescale / g;
        video.fpsDen = video.frames[0].durationTicks / g;
    }
    video.present = !video.frames.empty();
}

void FormatTimecode(uint32_t frameNum, uint8_t nominalFps, bool dropFrame, char (&out)[32])
{
    const uint32_t fps = (nominalFps > 0) ? nominalFps : 25u;
    const uint32_t ff = frameNum % fps;
    const uint32_t totalSec = frameNum / fps;
    const uint32_t ss = totalSec % 60u;
    const uint32_t mm = (totalSec / 60u) % 60u;
    const uint32_t hh = totalSec / 3600u;
    std::snprintf(out, sizeof(out), "%02u:%02u:%02u%c%02u", hh, mm, ss, dropFrame ? ';' : ':', ff);
}

void ParseTrackBox(
    IStream* stream,
    const uint8_t* buf,
    const BoxSlice& trak,
    CrmContainerInfo& info)
{
    BoxSlice tkhd{}, mdia{};
    uint32_t trackId = 0;
    if (FindDirectChild(buf, trak.payloadStart(), trak.end, MakeFourCC('t', 'k', 'h', 'd'), tkhd) &&
        tkhd.payloadSize() >= 24)
    {
        const uint8_t ver = buf[tkhd.payloadStart()];
        trackId = (ver == 1 && tkhd.payloadSize() >= 28)
                      ? ReadBE32(buf + tkhd.payloadStart() + 20)
                      : ReadBE32(buf + tkhd.payloadStart() + 12);
    }

    const TrackEditInfo edit = ParseEditListBox(buf, trak, info.movieTimescale);

    if (!FindDirectChild(buf, trak.payloadStart(), trak.end, MakeFourCC('m', 'd', 'i', 'a'), mdia))
        return;

    BoxSlice mdhd{}, hdlr{}, minf{}, stbl{};
    uint32_t mdTimescale = 0;
    uint64_t mdDuration = 0;
    if (FindDirectChild(buf, mdia.payloadStart(), mdia.end, MakeFourCC('m', 'd', 'h', 'd'), mdhd) &&
        mdhd.payloadSize() >= 24)
    {
        const uint8_t ver = buf[mdhd.payloadStart()];
        if (ver == 1 && mdhd.payloadSize() >= 32)
        {
            mdTimescale = ReadBE32(buf + mdhd.payloadStart() + 20);
            mdDuration = ReadBE64(buf + mdhd.payloadStart() + 24);
        }
        else
        {
            mdTimescale = ReadBE32(buf + mdhd.payloadStart() + 12);
            mdDuration = ReadBE32(buf + mdhd.payloadStart() + 16);
        }
    }

    if (!FindDirectChild(buf, mdia.payloadStart(), mdia.end, MakeFourCC('h', 'd', 'l', 'r'), hdlr) ||
        hdlr.payloadSize() < 12)
    {
        return;
    }
    const uint32_t handlerType = ReadBE32(buf + hdlr.payloadStart() + 8);

    if (!FindDirectChild(buf, mdia.payloadStart(), mdia.end, MakeFourCC('m', 'i', 'n', 'f'), minf) ||
        !FindDirectChild(buf, minf.payloadStart(), minf.end, MakeFourCC('s', 't', 'b', 'l'), stbl))
    {
        return;
    }

    BoxSlice stsd{};
    if (!FindDirectChild(buf, stbl.payloadStart(), stbl.end, MakeFourCC('s', 't', 's', 'd'), stsd) ||
        stsd.payloadSize() < 16)
    {
        return;
    }

    BoxSlice entry0{};
    size_t stsdCur = stsd.payloadStart() + 8;
    if (!NextChildBox(buf, stsd.payloadStart() + 8, stsd.end, stsdCur, entry0))
        return;

    RawStblData rawStbl{};
    if (!rawStbl.Parse(buf, stbl.payloadStart(), stbl.end))
        return;

    if (handlerType == MakeFourCC('v', 'i', 'd', 'e') && !info.video.present)
    {
        info.video.trackId = trackId;
        info.video.timescale = mdTimescale;
        info.video.durationTicks = mdDuration;
        info.video.duration100ns = TicksTo100ns(mdDuration, mdTimescale);
        info.video.fourcc = FourCCToString(entry0.type);
        ParseCrawSampleEntry(buf, entry0, info.video);
        BuildVideoFrames(rawStbl, edit, info.video);
    }
    else if (handlerType == MakeFourCC('s', 'o', 'u', 'n'))
    {
        CrmAudioTrackInfo audio{};
        audio.trackId = trackId;
        audio.timescale = mdTimescale;
        audio.durationTicks = mdDuration;
        audio.editStartOffset100ns = edit.emptyDelay100ns;
        audio.constantSampleSize = rawStbl.constantSampleSize;
        ParseAudioSampleEntry(buf, entry0, audio);
        if (audio.constantSampleSize == 0 && audio.bitsPerSample > 0 && audio.channels > 0)
            audio.constantSampleSize = static_cast<uint32_t>((audio.bitsPerSample / 8u) * audio.channels);
        if (edit.mediaStartTicks > 0 && mdTimescale > 0 && audio.sampleRate > 0)
        {
            audio.editSkipSamples =
                (static_cast<uint64_t>(edit.mediaStartTicks) * audio.sampleRate) / mdTimescale;
        }
        rawStbl.BuildChunkTable(audio.chunks, audio.totalSamples);
        if (audio.totalSamples > audio.editSkipSamples && !audio.chunks.empty())
            info.audioTracks.push_back(std::move(audio));
    }
    else if (handlerType == MakeFourCC('t', 'm', 'c', 'd') && !info.timecode.present)
    {
        info.timecode.present = true;
        info.timecode.trackId = trackId;
        info.timecode.timescale = mdTimescale;
        info.timecode.durationTicks = mdDuration;
        if (entry0.payloadSize() >= 22)
        {
            info.timecode.flags = ReadBE32(buf + entry0.payloadStart() + 12);
            info.timecode.dropFrame = (info.timecode.flags & 0x0001u) != 0;
            info.timecode.frameDuration = ReadBE32(buf + entry0.payloadStart() + 20);
            info.timecode.numberOfFrames = (entry0.payloadSize() >= 25) ? buf[entry0.payloadStart() + 24] : 25;
        }
        if (!rawStbl.chunkOffsets.empty())
        {
            uint8_t tcBytes[4]{};
            if (SeekStreamAbs(stream, rawStbl.chunkOffsets[0]) && ReadExactStream(stream, tcBytes, 4))
            {
                info.timecode.startFrameNumber = ReadBE32(tcBytes);
                char fmtBuf[32]{};
                FormatTimecode(
                    info.timecode.startFrameNumber,
                    info.timecode.numberOfFrames,
                    info.timecode.dropFrame,
                    fmtBuf);
                info.timecode.formattedStart = fmtBuf;
            }
        }
    }
    else if (handlerType == MakeFourCC('m', 'e', 't', 'a') && !info.metadata.present)
    {
        info.metadata.present = true;
        info.metadata.trackId = trackId;
        info.metadata.timescale = mdTimescale;
        info.metadata.durationTicks = mdDuration;
        info.metadata.constantSampleSize = rawStbl.constantSampleSize;
        info.metadata.fourcc = FourCCToString(entry0.type);
        uint64_t totalMetaSamples = 0;
        rawStbl.BuildChunkTable(info.metadata.chunks, totalMetaSamples);

        if (rawStbl.constantSampleSize == 0 && totalMetaSamples > 0 &&
            totalMetaSamples <= rawStbl.variableSizes.size())
        {
            info.metadata.variableSamples.resize(static_cast<size_t>(totalMetaSamples));
            size_t mIdx = 0;
            for (const auto& c : info.metadata.chunks)
            {
                uint64_t off = c.offset;
                for (uint32_t j = 0; j < c.sampleCount && mIdx < info.metadata.variableSamples.size(); ++j, ++mIdx)
                {
                    const uint32_t sz = rawStbl.variableSizes[mIdx];
                    info.metadata.variableSamples[mIdx] = {off, sz};
                    off += sz;
                }
            }
        }
    }
}

void ConvertSampleToLittleEndian(const uint8_t* src, uint8_t* dst, uint16_t srcBits, bool srcBigEndian)
{
    if (srcBits == 24)
    {
        if (srcBigEndian)
        {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
        }
        else
        {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
        }
    }
    else if (srcBits == 16)
    {
        if (srcBigEndian)
        {
            dst[0] = src[1];
            dst[1] = src[0];
        }
        else
        {
            dst[0] = src[0];
            dst[1] = src[1];
        }
    }
    else if (srcBits == 32)
    {
        if (srcBigEndian)
        {
            dst[0] = src[3];
            dst[1] = src[2];
            dst[2] = src[1];
            dst[3] = src[0];
        }
        else
        {
            std::memcpy(dst, src, 4);
        }
    }
}

} // namespace

CrmDemuxer::~CrmDemuxer()
{
    Close();
}

void CrmDemuxer::Close()
{
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (stream_)
    {
        stream_->Release();
        stream_ = nullptr;
    }
    audioCaches_.clear();
    info_ = {};
}

HRESULT CrmDemuxer::Open(IStream* stream)
{
    Close();
    if (!stream)
        return E_INVALIDARG;

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)))
        return E_FAIL;

    CrmContainerInfo parsed{};
    parsed.fileSize = static_cast<uint64_t>(stat.cbSize.QuadPart);
    if (parsed.fileSize < 16)
        return E_FAIL;

    if (!SeekStreamAbs(stream, 0))
        return E_FAIL;

    std::vector<uint8_t> moovBuf;
    uint64_t moovPayloadOffset = 0;
    uint64_t cursor = 0;

    while (cursor + 8 <= parsed.fileSize)
    {
        if (!SeekStreamAbs(stream, cursor))
            return E_FAIL;

        uint8_t hdr[16]{};
        if (!ReadExactStream(stream, hdr, 8))
            break;

        const uint32_t sz32 = ReadBE32(hdr);
        const uint32_t type = ReadBE32(hdr + 4);
        uint64_t boxSize = sz32;
        uint64_t hdrSize = 8;
        bool is64 = false;

        if (sz32 == 1)
        {
            if (cursor + 16 > parsed.fileSize || !ReadExactStream(stream, hdr + 8, 8))
                break;
            boxSize = ReadBE64(hdr + 8);
            hdrSize = 16;
            is64 = true;
        }
        else if (sz32 == 0)
        {
            boxSize = parsed.fileSize - cursor;
        }

        if (boxSize < hdrSize || cursor + boxSize > parsed.fileSize)
            break;

        CrmContainerTopBox tb{};
        const std::string tStr = FourCCToString(type);
        std::memcpy(tb.type, tStr.c_str(), 4);
        tb.offset = cursor;
        tb.size = boxSize;
        tb.is64BitSize = is64;
        parsed.topBoxes.push_back(tb);

        if (type == MakeFourCC('f', 't', 'y', 'p') && boxSize >= 12)
        {
            uint8_t brand[4]{};
            if (ReadExactStream(stream, brand, 4))
            {
                parsed.majorBrand.assign(reinterpret_cast<const char*>(brand), 4);
                parsed.isFtypCrx = (parsed.majorBrand == "crx ");
            }
        }
        else if (type == MakeFourCC('m', 'o', 'o', 'v') && !parsed.hasMoov)
        {
            const uint64_t payloadSz = boxSize - hdrSize;
            if (payloadSz > kMaxMoovBytes)
                return E_OUTOFMEMORY;
            parsed.hasMoov = true;
            moovPayloadOffset = cursor + hdrSize;
            moovBuf.resize(static_cast<size_t>(payloadSz));
            if (!ReadExactStream(stream, moovBuf.data(), static_cast<ULONG>(payloadSz)))
                return E_FAIL;
        }

        cursor += boxSize;
        if (parsed.topBoxes.size() > 256)
            break;
    }

    if (!parsed.isFtypCrx || !parsed.hasMoov || moovBuf.empty())
        return E_FAIL;

    ParseMoovCanonTiffAndThmb(moovBuf.data(), moovBuf.size(), moovPayloadOffset, parsed.gamma);

    size_t moovCur = 0;
    BoxSlice child{};
    size_t trackCounter = 0;
    while (NextChildBox(moovBuf.data(), 0, moovBuf.size(), moovCur, child))
    {
        if (child.type == MakeFourCC('m', 'v', 'h', 'd') && child.payloadSize() >= 24)
        {
            const uint8_t* p = moovBuf.data() + child.payloadStart();
            if (p[0] == 1 && child.payloadSize() >= 32)
            {
                parsed.movieTimescale = ReadBE32(p + 20);
                parsed.movieDuration = ReadBE64(p + 24);
            }
            else
            {
                parsed.movieTimescale = ReadBE32(p + 12);
                parsed.movieDuration = ReadBE32(p + 16);
            }
            parsed.duration100ns = TicksTo100ns(parsed.movieDuration, parsed.movieTimescale);
        }
        else if (child.type == MakeFourCC('t', 'r', 'a', 'k') && trackCounter < kMaxTracks)
        {
            ParseTrackBox(stream, moovBuf.data(), child, parsed);
            ++trackCounter;
        }
    }

    if (!parsed.video.present)
        return E_FAIL;

    BuildSingleFrameCrxTemplate(stream, moovBuf.data(), moovBuf.size(), parsed.metadata, parsed.video);

    std::lock_guard<std::mutex> lock(ioMutex_);
    info_ = std::move(parsed);
    audioCaches_.resize(info_.audioTracks.size());
    stream_ = stream;
    stream_->AddRef();
    return S_OK;
}

CrmAudioOutputSpec CrmDemuxer::BuildAudioOutputSpec(uint16_t preferredChannels) const
{
    CrmAudioOutputSpec spec{};
    if (info_.audioTracks.empty())
        return spec;

    const auto& trk0 = info_.audioTracks[0];
    if (trk0.sampleRate == 0 || (trk0.bitsPerSample != 16 && trk0.bitsPerSample != 24 && trk0.bitsPerSample != 32))
        return spec;

    if (trk0.channels > 1)
    {
        if (trk0.totalSamples <= trk0.editSkipSamples)
            return spec;
        spec.valid = true;
        spec.sampleRate = trk0.sampleRate;
        spec.bitsPerSample = trk0.bitsPerSample;
        spec.channels = trk0.channels;
        spec.bytesPerFrame = static_cast<uint16_t>((trk0.bitsPerSample / 8u) * spec.channels);
        spec.startSkipFrames = trk0.editSkipSamples;
        spec.totalFrames = trk0.totalSamples - trk0.editSkipSamples;
        spec.sourceTrackIndices.push_back(0);
        return spec;
    }

    uint16_t ch = (preferredChannels == 0) ? 2 : preferredChannels;
    ch = static_cast<uint16_t>((std::min<size_t>)(ch, info_.audioTracks.size()));
    uint64_t minFrames = trk0.totalSamples - (std::min)(trk0.totalSamples, trk0.editSkipSamples);
    for (uint16_t i = 0; i < ch; ++i)
    {
        const auto& t = info_.audioTracks[i];
        if (t.sampleRate != trk0.sampleRate || t.bitsPerSample != trk0.bitsPerSample || t.channels != 1)
        {
            ch = i;
            break;
        }
        const uint64_t netFrames = t.totalSamples - (std::min)(t.totalSamples, t.editSkipSamples);
        minFrames = (std::min)(minFrames, netFrames);
        spec.sourceTrackIndices.push_back(i);
    }

    if (spec.sourceTrackIndices.empty() || minFrames == 0)
        return {};

    spec.valid = true;
    spec.sampleRate = trk0.sampleRate;
    spec.bitsPerSample = trk0.bitsPerSample;
    spec.channels = static_cast<uint16_t>(spec.sourceTrackIndices.size());
    spec.bytesPerFrame = static_cast<uint16_t>((spec.bitsPerSample / 8u) * spec.channels);
    spec.startSkipFrames = trk0.editSkipSamples;
    spec.totalFrames = minFrames;
    return spec;
}

HRESULT CrmDemuxer::ReadVideoFrameIntoBuffer(size_t frameIndex, uint8_t* dst, size_t dstBytes) const
{
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (!stream_)
        return E_ABORT;
    if (frameIndex >= info_.video.frames.size())
        return E_INVALIDARG;

    const auto& frame = info_.video.frames[frameIndex];
    if (frame.size == 0 || frame.offset + frame.size > info_.fileSize)
        return E_FAIL;
    if (!dst || dstBytes < frame.size)
        return E_INVALIDARG;

    return (SeekStreamAbs(stream_, frame.offset) &&
            ReadExactStream(stream_, dst, static_cast<ULONG>(frame.size)))
               ? S_OK
               : E_FAIL;
}

HRESULT CrmDemuxer::ReadVideoFramePayload(size_t frameIndex, std::vector<uint8_t>& outPayload) const
{
    outPayload.clear();
    if (frameIndex >= info_.video.frames.size())
        return E_INVALIDARG;
    const uint32_t frameSize = info_.video.frames[frameIndex].size;
    if (frameSize == 0)
        return E_FAIL;

    outPayload.resize(frameSize);
    const HRESULT hr = ReadVideoFrameIntoBuffer(frameIndex, outPayload.data(), outPayload.size());
    if (FAILED(hr))
        outPayload.clear();
    return hr;
}

HRESULT CrmDemuxer::ReadMetadataFramePayload(size_t frameIndex, std::vector<uint8_t>& outPayload) const
{
    outPayload.clear();
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (!stream_)
        return E_ABORT;
    if (!info_.metadata.present || info_.metadata.chunks.empty())
        return E_INVALIDARG;

    uint64_t off = 0;
    uint32_t sz = info_.metadata.constantSampleSize;
    if (sz > 0)
    {
        off = ComputeSampleByteOffset(info_.metadata.chunks, frameIndex, sz);
    }
    else if (frameIndex < info_.metadata.variableSamples.size())
    {
        off = info_.metadata.variableSamples[frameIndex].offset;
        sz = info_.metadata.variableSamples[frameIndex].size;
    }
    else
    {
        return E_INVALIDARG;
    }

    if (off == 0 || sz == 0 || off + sz > info_.fileSize)
        return E_FAIL;

    outPayload.resize(sz);
    if (!SeekStreamAbs(stream_, off) || !ReadExactStream(stream_, outPayload.data(), static_cast<ULONG>(sz)))
    {
        outPayload.clear();
        return E_FAIL;
    }
    return S_OK;
}

HRESULT CrmDemuxer::ReadAudioRangeCachedLocked(
    size_t trackIdx,
    uint64_t absOffset,
    uint64_t chunkEndOffset,
    uint32_t bytesNeeded,
    uint8_t* dst) const
{
    if (trackIdx >= audioCaches_.size() || !stream_)
        return E_FAIL;

    auto& cache = audioCaches_[trackIdx];
    const uint64_t cacheEnd = cache.offset + cache.bytes.size();
    if (!cache.bytes.empty() && absOffset >= cache.offset && (absOffset + bytesNeeded) <= cacheEnd)
    {
        std::memcpy(dst, cache.bytes.data() + static_cast<size_t>(absOffset - cache.offset), bytesNeeded);
        return S_OK;
    }

    const uint64_t availToEnd = (chunkEndOffset > absOffset) ? (chunkEndOffset - absOffset) : bytesNeeded;
    const uint32_t readWindow = static_cast<uint32_t>(
        (std::max<uint64_t>)(bytesNeeded, (std::min<uint64_t>)(availToEnd, kAudioReadAheadBytes)));

    if (!SeekStreamAbs(stream_, absOffset))
        return E_FAIL;

    cache.offset = absOffset;
    cache.bytes.resize(readWindow);
    if (!ReadExactStream(stream_, cache.bytes.data(), static_cast<ULONG>(readWindow)))
    {
        cache.bytes.clear();
        return E_FAIL;
    }

    std::memcpy(dst, cache.bytes.data(), bytesNeeded);
    return S_OK;
}

HRESULT CrmDemuxer::ReadSynchronizedPcmFrames(
    const CrmAudioOutputSpec& spec,
    uint64_t startFrame,
    uint32_t requestedFrames,
    std::vector<uint8_t>& outPcm,
    uint32_t& outFramesRead) const
{
    outFramesRead = 0;
    outPcm.clear();
    if (!spec.valid || spec.sourceTrackIndices.empty())
        return E_INVALIDARG;

    if (startFrame >= spec.totalFrames || requestedFrames == 0)
        return S_OK;

    const uint64_t avail = spec.totalFrames - startFrame;
    const uint32_t framesToRead = static_cast<uint32_t>((std::min<uint64_t>)(avail, requestedFrames));
    const uint16_t sampleBytes = static_cast<uint16_t>(spec.bitsPerSample / 8u);

    outPcm.resize(static_cast<size_t>(framesToRead) * spec.bytesPerFrame);
    std::vector<uint8_t> scratch;

    std::lock_guard<std::mutex> lock(ioMutex_);
    if (!stream_)
    {
        outPcm.clear();
        return E_ABORT;
    }

    if (spec.sourceTrackIndices.size() == 1 && info_.audioTracks[spec.sourceTrackIndices[0]].channels == spec.channels)
    {
        const size_t trackIdx = spec.sourceTrackIndices[0];
        const auto& trk = info_.audioTracks[trackIdx];
        const uint64_t physStart = trk.editSkipSamples + startFrame;
        const uint32_t srcFrameBytes = trk.constantSampleSize;
        scratch.resize(static_cast<size_t>(framesToRead) * srcFrameBytes);

        uint32_t done = 0;
        while (done < framesToRead)
        {
            uint64_t chunkAvail = 0;
            uint64_t chunkEnd = 0;
            const uint64_t off = ComputeSampleByteOffset(
                trk.chunks, physStart + done, srcFrameBytes, &chunkAvail, &chunkEnd);
            if (off == 0 || chunkAvail == 0)
                return E_FAIL;

            const uint32_t step = static_cast<uint32_t>((std::min<uint64_t>)(framesToRead - done, chunkAvail));
            if (FAILED(ReadAudioRangeCachedLocked(
                    trackIdx,
                    off,
                    chunkEnd,
                    step * srcFrameBytes,
                    scratch.data() + static_cast<size_t>(done) * srcFrameBytes)))
            {
                return E_FAIL;
            }
            done += step;
        }

        const size_t totalScalars = static_cast<size_t>(framesToRead) * spec.channels;
        for (size_t s = 0; s < totalScalars; ++s)
        {
            ConvertSampleToLittleEndian(
                scratch.data() + s * sampleBytes,
                outPcm.data() + s * sampleBytes,
                spec.bitsPerSample,
                trk.isBigEndian);
        }
        outFramesRead = framesToRead;
        return S_OK;
    }

    scratch.resize(static_cast<size_t>(framesToRead) * sampleBytes);
    for (size_t ch = 0; ch < spec.sourceTrackIndices.size(); ++ch)
    {
        const size_t trackIdx = spec.sourceTrackIndices[ch];
        const auto& trk = info_.audioTracks[trackIdx];
        const uint64_t physStart = trk.editSkipSamples + startFrame;
        uint32_t done = 0;
        while (done < framesToRead)
        {
            uint64_t chunkAvail = 0;
            uint64_t chunkEnd = 0;
            const uint64_t off = ComputeSampleByteOffset(
                trk.chunks, physStart + done, sampleBytes, &chunkAvail, &chunkEnd);
            if (off == 0 || chunkAvail == 0)
                return E_FAIL;

            const uint32_t step = static_cast<uint32_t>((std::min<uint64_t>)(framesToRead - done, chunkAvail));
            if (FAILED(ReadAudioRangeCachedLocked(
                    trackIdx,
                    off,
                    chunkEnd,
                    step * sampleBytes,
                    scratch.data() + static_cast<size_t>(done) * sampleBytes)))
            {
                return E_FAIL;
            }
            done += step;
        }

        for (uint32_t f = 0; f < framesToRead; ++f)
        {
            ConvertSampleToLittleEndian(
                scratch.data() + static_cast<size_t>(f) * sampleBytes,
                outPcm.data() + static_cast<size_t>(f) * spec.bytesPerFrame + ch * sampleBytes,
                spec.bitsPerSample,
                trk.isBigEndian);
        }
    }

    outFramesRead = framesToRead;
    return S_OK;
}

CrmSeekResult CrmDemuxer::Seek100ns(int64_t target100ns, const CrmAudioOutputSpec* spec) const
{
    CrmSeekResult res{};
    res.requested100ns = (target100ns < 0) ? 0 : target100ns;
    if (info_.video.frames.empty())
        return res;

    auto it = std::upper_bound(
        info_.video.frames.begin(),
        info_.video.frames.end(),
        res.requested100ns,
        [](int64_t ts, const CrmVideoFrameEntry& f) { return ts < f.pts100ns; });

    size_t idx = (it == info_.video.frames.begin())
                     ? 0
                     : static_cast<size_t>(std::distance(info_.video.frames.begin(), it) - 1);
    if (idx >= info_.video.frames.size())
        idx = info_.video.frames.size() - 1;

    res.videoFrameIndex = idx;
    res.actualVideo100ns = info_.video.frames[idx].pts100ns;
    res.videoOffset = info_.video.frames[idx].offset;
    res.videoSize = info_.video.frames[idx].size;

    const CrmAudioOutputSpec localSpec = spec ? *spec : BuildAudioOutputSpec(2);
    if (localSpec.valid && localSpec.sampleRate > 0 && !localSpec.sourceTrackIndices.empty())
    {
        const uint64_t sampleIdx = (static_cast<uint64_t>(res.actualVideo100ns) * localSpec.sampleRate) / 10000000ULL;
        res.audioSampleIndex = (std::min)(sampleIdx, localSpec.totalFrames > 0 ? localSpec.totalFrames - 1 : 0);
        const auto& trk0 = info_.audioTracks[localSpec.sourceTrackIndices[0]];
        res.audioChunkOffset = ComputeSampleByteOffset(
            trk0.chunks, trk0.editSkipSamples + res.audioSampleIndex, trk0.constantSampleSize);
    }
    return res;
}

HRESULT CrmDemuxer::ExportWav(const wchar_t* wavPath, uint16_t preferredChannels) const
{
    if (!wavPath)
        return E_INVALIDARG;

    const CrmAudioOutputSpec spec = BuildAudioOutputSpec(preferredChannels);
    if (!spec.valid || spec.totalFrames == 0)
        return E_FAIL;

    const uint64_t pcmBytes64 = spec.totalFrames * static_cast<uint64_t>(spec.bytesPerFrame);
    const bool useExtensible = (spec.channels > 2);
    const uint32_t fmtChunkSize = useExtensible ? 40u : 16u;
    const uint64_t riffPayload64 = 4ULL + (8ULL + fmtChunkSize) + (8ULL + pcmBytes64);
    if (riffPayload64 > static_cast<uint64_t>(UINT32_MAX))
        return E_OUTOFMEMORY;

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, wavPath, L"wb") != 0 || !fp)
        return E_FAIL;

    auto writeLE16 = [&](uint16_t v) {
        const uint8_t b[2]{static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF)};
        return std::fwrite(b, 1, 2, fp) == 2;
    };
    auto writeLE32 = [&](uint32_t v) {
        const uint8_t b[4]{
            static_cast<uint8_t>(v & 0xFF),
            static_cast<uint8_t>((v >> 8) & 0xFF),
            static_cast<uint8_t>((v >> 16) & 0xFF),
            static_cast<uint8_t>((v >> 24) & 0xFF)};
        return std::fwrite(b, 1, 4, fp) == 4;
    };

    const uint32_t byteRate = spec.sampleRate * spec.bytesPerFrame;
    bool ok = std::fwrite("RIFF", 1, 4, fp) == 4 &&
              writeLE32(static_cast<uint32_t>(riffPayload64)) &&
              std::fwrite("WAVE", 1, 4, fp) == 4 &&
              std::fwrite("fmt ", 1, 4, fp) == 4 &&
              writeLE32(fmtChunkSize) &&
              writeLE16(useExtensible ? 0xFFFEu : 1u) &&
              writeLE16(spec.channels) &&
              writeLE32(spec.sampleRate) &&
              writeLE32(byteRate) &&
              writeLE16(spec.bytesPerFrame) &&
              writeLE16(spec.bitsPerSample);

    if (ok && useExtensible)
    {
        const uint32_t chMask = (spec.channels == 4) ? 0x33u : 0x03u;
        const uint8_t subformatPcm[16]{
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
        ok = writeLE16(22u) &&
             writeLE16(spec.bitsPerSample) &&
             writeLE32(chMask) &&
             (std::fwrite(subformatPcm, 1, 16, fp) == 16);
    }

    ok = ok &&
         std::fwrite("data", 1, 4, fp) == 4 &&
         writeLE32(static_cast<uint32_t>(pcmBytes64));

    std::vector<uint8_t> block;
    uint64_t pos = 0;
    constexpr uint32_t kBlockFrames = 48000;
    while (ok && pos < spec.totalFrames)
    {
        uint32_t framesRead = 0;
        if (FAILED(ReadSynchronizedPcmFrames(spec, pos, kBlockFrames, block, framesRead)) || framesRead == 0)
        {
            ok = false;
            break;
        }
        if (std::fwrite(block.data(), 1, block.size(), fp) != block.size())
            ok = false;
        pos += framesRead;
    }

    std::fclose(fp);
    return ok ? S_OK : E_FAIL;
}
