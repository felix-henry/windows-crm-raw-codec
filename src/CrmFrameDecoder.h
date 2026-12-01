#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CrmColorEngine.h"
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class CrmProxyScale : uint32_t
{
    Full = 0,
    Half = 1,
    Quarter = 2
};

enum class CrmOutputPixelFormat : uint32_t
{
    RGB32 = 0, // 32-bit BGRX top-down
    NV12 = 1,  // 8-bit 4:2:0 Y + interleaved UV
    P010 = 2   // 10-bit 4:2:0 MSB-aligned Y + interleaved UV
};

struct CrmColorMetadata
{
    bool valid = false;
    bool isLogOrHdr = false;
    bool applyCubeLut = false;
    bool useBt2020Yuv = false;
    uint32_t transferCurve = 0; // static_cast<uint32_t>(CrmTransferCurve)
    uint32_t rawWidth = 0;
    uint32_t rawHeight = 0;
    uint32_t cropLeft = 0;
    uint32_t cropTop = 0;
    uint8_t bayerQuadColor[4]{}; // colors for (0,0),(0,1),(1,0),(1,1) relative to active crop top/left: 0=R,1=G,2=B
    float black[4]{};
    float scale[4]{};
    float matrix[3][3]{}; // camera RGB -> linear output working gamut (Rec.709 or Rec.2020)
    float exposureBoost = 1.15f;
    float shoulderFactor = 0.14f;
    std::shared_ptr<const CrmCubeLut> customCubeLut;
};

struct CrmFrameDecoderConfig
{
    std::vector<uint8_t> singleFrameTemplate;
    uint32_t stszSizeOffset = 0;
    uint32_t mdatSizeOffset = 0;
    uint32_t srcWidth = 0;
    uint32_t srcHeight = 0;
    uint32_t gammaId = 0;
    uint32_t gammaFlags = 0;
    bool rawOnly = false;
    CrmProxyScale proxyScale = CrmProxyScale::Half;
    CrmOutputPixelFormat outputFormat = CrmOutputPixelFormat::NV12;
    CrmLogLutMode logLutMode = CrmLogLutMode::Authentic;
    std::shared_ptr<const CrmCubeLut> customCubeLut;
};

struct CrmDecodedFrame
{
    HRESULT hr = E_FAIL;
    uint64_t sequence = 0;
    int64_t pts100ns = 0;
    int64_t duration100ns = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0; // bytes per Y/RGB row
    CrmOutputPixelFormat format = CrmOutputPixelFormat::NV12;
    std::vector<uint8_t> data;
    CrmColorMetadata colorMeta{};
    std::vector<uint16_t> rawBayer;
    double openMs = 0.0;
    double unpackMs = 0.0;
    double convertMs = 0.0;
};

void ComputeProxyOutputDimensions(
    uint32_t srcWidth,
    uint32_t srcHeight,
    CrmProxyScale scale,
    uint32_t& outWidth,
    uint32_t& outHeight);

/**
 * Reusable single-worker Zero-Reopen CRX decoder context.
 * Owns a heap-allocated LibRaw instance and precomputed color/gamma tables.
 */
class CrmWorkerDecoder
{
public:
    CrmWorkerDecoder();
    ~CrmWorkerDecoder();

    CrmWorkerDecoder(const CrmWorkerDecoder&) = delete;
    CrmWorkerDecoder& operator=(const CrmWorkerDecoder&) = delete;

    HRESULT Configure(const CrmFrameDecoderConfig& cfg);

    HRESULT DecodeFrame(
        const uint8_t* frameBytes,
        size_t frameSize,
        int64_t pts100ns,
        int64_t duration100ns,
        uint64_t sequence,
        bool allowOpenMpConvert,
        CrmDecodedFrame& outFrame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * Multi-threaded frame-ahead ring-buffer decoder pool for real-time CRX playback.
 * Accepts encoded CRX frame payloads in FIFO order, decodes them concurrently across N
 * worker threads (each owning a CrmWorkerDecoder), and delivers completed frames strictly in order.
 */
class CrmFrameAheadPool
{
public:
    CrmFrameAheadPool() = default;
    ~CrmFrameAheadPool();

    CrmFrameAheadPool(const CrmFrameAheadPool&) = delete;
    CrmFrameAheadPool& operator=(const CrmFrameAheadPool&) = delete;

    HRESULT Start(const CrmFrameDecoderConfig& cfg, uint32_t threadCount = 0);
    void Stop();
    void Flush();
    void Drain();

    bool IsRunning() const { return running_; }
    bool CanAcceptInput() const;
    bool HasReadyOutput() const;

    HRESULT EnqueueFrame(
        std::vector<uint8_t>&& frameBytes,
        int64_t pts100ns,
        int64_t duration100ns);

    HRESULT PopCompletedFrame(CrmDecodedFrame& outFrame, DWORD timeoutMs = INFINITE);

    uint32_t ThreadCount() const { return workerCount_; }
    uint32_t Capacity() const { return maxInFlight_; }

private:
    struct Job
    {
        uint64_t sequence = 0;
        uint64_t generation = 0;
        int64_t pts100ns = 0;
        int64_t duration100ns = 0;
        std::vector<uint8_t> payload;
    };

    void WorkerLoop(uint32_t workerIndex);

    CrmFrameDecoderConfig cfg_{};
    uint32_t workerCount_ = 0;
    uint32_t maxInFlight_ = 0;
    bool running_ = false;
    bool stopping_ = false;
    bool draining_ = false;
    uint64_t generation_ = 1;
    uint64_t nextInputSeq_ = 0;
    uint64_t nextOutputSeq_ = 0;
    size_t inFlightCount_ = 0;

    mutable std::mutex mutex_;
    std::condition_variable cvWork_;
    std::condition_variable cvOutput_;
    std::condition_variable cvSpace_;
    std::deque<Job> pendingJobs_;
    std::vector<CrmDecodedFrame> completedSlots_;
    std::vector<std::thread> workers_;
};
