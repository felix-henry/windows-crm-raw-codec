#pragma once

#include "CrmIsoBmff.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct CrmVideoFrameEntry
{
    uint64_t offset = 0;
    uint32_t size = 0;
    uint64_t ptsTicks = 0;
    uint32_t durationTicks = 0;
    int64_t pts100ns = 0;
    int64_t duration100ns = 0;
};

struct CrmVideoTrackInfo
{
    bool present = false;
    uint32_t trackId = 0;
    uint32_t timescale = 0;
    uint64_t durationTicks = 0;
    int64_t duration100ns = 0;
    int64_t editStartOffset100ns = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t rawWidth = 0;
    uint32_t rawHeight = 0;
    uint32_t fpsNum = 0;
    uint32_t fpsDen = 1;
    uint64_t totalBytes = 0;
    std::string fourcc;
    std::vector<uint8_t> cmp1Box;
    std::vector<uint8_t> iad1Box;
    std::vector<uint8_t> singleFrameTemplate;
    uint32_t templateStszSizeOffset = 0;
    uint32_t templateMdatSizeOffset = 0;
    std::vector<CrmVideoFrameEntry> frames;
};

struct CrmAudioChunk
{
    uint64_t offset = 0;
    uint64_t firstSample = 0;
    uint32_t sampleCount = 0;
};

struct CrmAudioTrackInfo
{
    uint32_t trackId = 0;
    uint32_t timescale = 0;
    uint64_t durationTicks = 0;
    uint64_t editSkipSamples = 0;
    int64_t editStartOffset100ns = 0;
    uint32_t sampleRate = 0;
    uint16_t channels = 0;
    uint16_t bitsPerSample = 0;
    uint32_t constantSampleSize = 0;
    bool isBigEndian = true;
    bool isSigned = true;
    bool isFloat = false;
    uint64_t totalSamples = 0;
    std::string fourcc;
    std::vector<CrmAudioChunk> chunks;
};

struct CrmTimecodeTrackInfo
{
    bool present = false;
    uint32_t trackId = 0;
    uint32_t timescale = 0;
    uint64_t durationTicks = 0;
    uint32_t frameDuration = 0;
    uint8_t numberOfFrames = 0;
    uint32_t flags = 0;
    bool dropFrame = false;
    uint32_t startFrameNumber = 0;
    std::string formattedStart;
};

struct CrmMetadataSampleLoc
{
    uint64_t offset = 0;
    uint32_t size = 0;
};

struct CrmMetadataTrackInfo
{
    bool present = false;
    uint32_t trackId = 0;
    uint32_t timescale = 0;
    uint64_t durationTicks = 0;
    uint32_t constantSampleSize = 0;
    std::string fourcc;
    std::vector<CrmAudioChunk> chunks;
    std::vector<CrmMetadataSampleLoc> variableSamples;
};

struct CrmContainerTopBox
{
    char type[5]{};
    uint64_t offset = 0;
    uint64_t size = 0;
    bool is64BitSize = false;
};

struct CrmContainerInfo
{
    uint64_t fileSize = 0;
    std::string majorBrand;
    bool isFtypCrx = false;
    bool hasMoov = false;
    uint32_t movieTimescale = 0;
    uint64_t movieDuration = 0;
    int64_t duration100ns = 0;
    crm::isobmff::Cmt3GammaInfo gamma{};
    std::vector<CrmContainerTopBox> topBoxes;
    CrmVideoTrackInfo video{};
    std::vector<CrmAudioTrackInfo> audioTracks;
    CrmTimecodeTrackInfo timecode{};
    CrmMetadataTrackInfo metadata{};
};

struct CrmAudioOutputSpec
{
    bool valid = false;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    uint16_t channels = 0;
    uint16_t bytesPerFrame = 0;
    uint64_t totalFrames = 0;
    uint64_t startSkipFrames = 0;
    std::vector<size_t> sourceTrackIndices;
};

struct CrmSeekResult
{
    int64_t requested100ns = 0;
    int64_t actualVideo100ns = 0;
    size_t videoFrameIndex = 0;
    uint64_t videoOffset = 0;
    uint32_t videoSize = 0;
    uint64_t audioSampleIndex = 0;
    uint64_t audioChunkOffset = 0;
};

/**
 * Streaming ISO-BMFF demuxer for Canon .CRM (Cinema RAW Light) files over COM IStream.
 * Reads only ftyp/moov metadata during Open(), supports > 4 GB 64-bit offsets, zero-copy
 * frame reads, per-track 64 KB audio read-ahead caching, BE->LE PCM conversion, edts/elst
 * start offsets, timecode (tmcd), and fixed or variable CTMD metadata.
 */
class CrmDemuxer
{
public:
    CrmDemuxer() = default;
    ~CrmDemuxer();

    CrmDemuxer(const CrmDemuxer&) = delete;
    CrmDemuxer& operator=(const CrmDemuxer&) = delete;

    HRESULT Open(IStream* stream);
    void Close();

    bool IsOpen() const { return stream_ != nullptr && info_.video.present; }
    const CrmContainerInfo& Info() const { return info_; }

    /**
     * Plans a synchronized PCM output layout from the source audio tracks (e.g. combining the first
     * 2 or 4 mono in24 tracks into an interleaved little-endian PCM stream).
     */
    CrmAudioOutputSpec BuildAudioOutputSpec(uint16_t preferredChannels = 2) const;

    /**
     * Zero-copy read of one raw compressed CRX frame payload directly into caller-owned memory.
     */
    HRESULT ReadVideoFrameIntoBuffer(size_t frameIndex, uint8_t* dst, size_t dstBytes) const;

    /**
     * Reads one raw compressed CRX frame payload from mdat into outPayload.
     */
    HRESULT ReadVideoFramePayload(size_t frameIndex, std::vector<uint8_t>& outPayload) const;

    /**
     * Reads one CTMD metadata payload (constant or variable size) corresponding to frameIndex.
     */
    HRESULT ReadMetadataFramePayload(size_t frameIndex, std::vector<uint8_t>& outPayload) const;

    /**
     * Reads up to requestedFrames of synchronized, little-endian interleaved PCM frames starting at
     * logical frame startFrame according to spec, using per-track 64 KB read-ahead caching and
     * in-place BE->LE conversion.
     */
    HRESULT ReadSynchronizedPcmFrames(
        const CrmAudioOutputSpec& spec,
        uint64_t startFrame,
        uint32_t requestedFrames,
        std::vector<uint8_t>& outPcm,
        uint32_t& outFramesRead) const;

    /**
     * Locates the video frame and synchronized audio sample for target100ns.
     */
    CrmSeekResult Seek100ns(int64_t target100ns, const CrmAudioOutputSpec* spec = nullptr) const;

    /**
     * Exports synchronized little-endian PCM audio to a standard RIFF/WAVE file.
     */
    HRESULT ExportWav(const wchar_t* wavPath, uint16_t preferredChannels = 2) const;

private:
    struct AudioTrackReadCache
    {
        uint64_t offset = 0;
        std::vector<uint8_t> bytes;
    };

    HRESULT ReadAudioRangeCachedLocked(
        size_t trackIdx,
        uint64_t absOffset,
        uint64_t chunkEndOffset,
        uint32_t bytesNeeded,
        uint8_t* dst) const;

    mutable std::mutex ioMutex_;
    IStream* stream_ = nullptr; // AddRef'd
    CrmContainerInfo info_{};
    mutable std::vector<AudioTrackReadCache> audioCaches_;
};
