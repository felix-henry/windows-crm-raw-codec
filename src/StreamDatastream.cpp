#include "StreamDatastream.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

namespace
{
void SafeAddClamped(INT64 base, INT64 offset, INT64 maxVal, INT64& outResult)
{
    if (offset > 0 && base > (std::numeric_limits<INT64>::max)() - offset)
    {
        outResult = maxVal;
        return;
    }
    if (offset < 0 && base < (std::numeric_limits<INT64>::min)() - offset)
    {
        outResult = 0;
        return;
    }

    INT64 target = base + offset;
    if (target < 0)
        target = 0;
    else if (target > maxVal)
        target = maxVal;

    outResult = target;
}
} // namespace

StreamDatastream::StreamDatastream(IStream* stream)
{
    if (!stream)
        return;

    try
    {
        for (auto& slot : cache_)
            slot.data.resize(kBlockSize);
    }
    catch (...)
    {
        valid_ = false;
        return;
    }

    stream_ = stream;
    stream_->AddRef();

    STATSTG stat{};
    if (SUCCEEDED(stream_->Stat(&stat, STATFLAG_NONAME)))
    {
        if (stat.cbSize.QuadPart <= static_cast<ULONGLONG>((std::numeric_limits<INT64>::max)()))
        {
            totalSize_ = static_cast<INT64>(stat.cbSize.QuadPart);
            valid_ = seekUnderlying(0);
        }
    }
    else
    {
        LARGE_INTEGER zero{};
        ULARGE_INTEGER endPos{};
        if (SUCCEEDED(stream_->Seek(zero, STREAM_SEEK_END, &endPos)) &&
            endPos.QuadPart <= static_cast<ULONGLONG>((std::numeric_limits<INT64>::max)()))
        {
            totalSize_ = static_cast<INT64>(endPos.QuadPart);
            streamPos_ = totalSize_;
            valid_ = seekUnderlying(0);
        }
    }

    if (!valid_)
    {
        stream_->Release();
        stream_ = nullptr;
    }
}

StreamDatastream::~StreamDatastream()
{
    if (stream_)
    {
        stream_->Release();
        stream_ = nullptr;
    }
}

int StreamDatastream::valid()
{
    return valid_ ? 1 : 0;
}

bool StreamDatastream::seekUnderlying(INT64 offset)
{
    if (!stream_ || offset < 0)
        return false;
    if (streamPos_ == offset)
        return true;

    LARGE_INTEGER li{};
    li.QuadPart = offset;
    ULARGE_INTEGER newPos{};
    if (FAILED(stream_->Seek(li, STREAM_SEEK_SET, &newPos)))
    {
        streamPos_ = -1;
        return false;
    }

    streamPos_ = (newPos.QuadPart <= static_cast<ULONGLONG>((std::numeric_limits<INT64>::max)()))
                     ? static_cast<INT64>(newPos.QuadPart)
                     : -1;
    return true;
}

StreamDatastream::CacheSlot* StreamDatastream::findSlotForOffset(INT64 offset)
{
    for (auto& slot : cache_)
    {
        if (slot.blockStart >= 0 && offset >= slot.blockStart && offset < slot.blockEnd)
        {
            slot.lastUsedSeq = ++accessSeq_;
            return &slot;
        }
    }
    return nullptr;
}

StreamDatastream::CacheSlot* StreamDatastream::loadBlockForOffset(INT64 offset)
{
    if (!valid_ || offset < 0 || offset >= totalSize_)
        return nullptr;

    const INT64 alignedStart = (offset / static_cast<INT64>(kBlockSize)) * static_cast<INT64>(kBlockSize);
    if (!seekUnderlying(alignedStart))
        return nullptr;

    CacheSlot* victim = &cache_[0];
    for (auto& slot : cache_)
    {
        if (slot.blockStart < 0)
        {
            victim = &slot;
            break;
        }
        if (slot.lastUsedSeq < victim->lastUsedSeq)
            victim = &slot;
    }

    const ULONG toRead = static_cast<ULONG>((std::min<INT64>)(kBlockSize, totalSize_ - alignedStart));
    ULONG totalRead = 0;
    bool readError = false;
    while (totalRead < toRead)
    {
        ULONG chunk = 0;
        const HRESULT hr = stream_->Read(victim->data.data() + totalRead, toRead - totalRead, &chunk);
        if (FAILED(hr))
        {
            readError = true;
            break;
        }
        if (chunk == 0)
            break;
        totalRead += chunk;
    }

    streamPos_ = readError ? -1 : (alignedStart + static_cast<INT64>(totalRead));
    if (totalRead == 0)
        return nullptr;

    victim->blockStart = alignedStart;
    victim->blockEnd = alignedStart + totalRead;
    victim->lastUsedSeq = ++accessSeq_;

    if (offset >= victim->blockEnd)
        return nullptr;
    return victim;
}

int StreamDatastream::read(void* ptr, size_t size, size_t nmemb)
{
    if (!valid_ || !ptr || size == 0 || nmemb == 0)
        return 0;

    if (nmemb > (std::numeric_limits<size_t>::max)() / size)
        return 0;

    if (pos_ < 0 || pos_ >= totalSize_)
        return 0;

    size_t remaining = size * nmemb;
    const INT64 avail = totalSize_ - pos_;
    if (avail <= 0)
        return 0;
    const size_t availSz = static_cast<size_t>(avail);
    if (remaining > availSz)
        remaining = availSz;

    uint8_t* dst = static_cast<uint8_t*>(ptr);
    size_t totalCopied = 0;

    while (remaining > 0)
    {
        CacheSlot* slot = findSlotForOffset(pos_);
        if (slot)
        {
            const size_t offsetInBuf = static_cast<size_t>(pos_ - slot->blockStart);
            const size_t chunk = (std::min<size_t>)(remaining, static_cast<size_t>(slot->blockEnd - pos_));
            std::memcpy(dst + totalCopied, slot->data.data() + offsetInBuf, chunk);
            pos_ += static_cast<INT64>(chunk);
            totalCopied += chunk;
            remaining -= chunk;
            continue;
        }

        // Bypass the 4-slot LRU cache for large contiguous streaming reads (>= 128 KB)
        if (remaining >= kBlockSize * 2)
        {
            if (!seekUnderlying(pos_))
                break;

            const ULONG chunkReq = static_cast<ULONG>(
                (std::min<size_t>)(remaining, static_cast<size_t>((std::numeric_limits<ULONG>::max)())));
            ULONG chunkRead = 0;
            const HRESULT hr = stream_->Read(dst + totalCopied, chunkReq, &chunkRead);
            if (FAILED(hr))
            {
                streamPos_ = -1;
                break;
            }
            if (chunkRead == 0)
                break;

            streamPos_ += chunkRead;
            pos_ += chunkRead;
            totalCopied += chunkRead;
            remaining -= chunkRead;
        }
        else
        {
            if (!loadBlockForOffset(pos_))
                break;
        }
    }

    const size_t itemsRead = totalCopied / size;
    return static_cast<int>(
        (std::min<size_t>)(itemsRead, static_cast<size_t>((std::numeric_limits<int>::max)())));
}

int StreamDatastream::seek(INT64 offset, int whence)
{
    if (!valid_)
        return -1;

    INT64 base = 0;
    switch (whence)
    {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = pos_;
        break;
    case SEEK_END:
        base = totalSize_;
        break;
    default:
        return -1;
    }

    INT64 target = 0;
    SafeAddClamped(base, offset, totalSize_, target);
    pos_ = target;
    return 0;
}

INT64 StreamDatastream::tell()
{
    return pos_;
}

INT64 StreamDatastream::size()
{
    return totalSize_;
}

int StreamDatastream::get_char()
{
    if (!valid_ || pos_ < 0 || pos_ >= totalSize_)
        return -1;

    CacheSlot* slot = findSlotForOffset(pos_);
    if (!slot)
        slot = loadBlockForOffset(pos_);
    if (!slot)
        return -1;

    return slot->data[static_cast<size_t>(pos_++ - slot->blockStart)];
}

char* StreamDatastream::gets(char* str, int sz)
{
    if (!valid_ || !str || sz < 1 || pos_ < 0 || pos_ >= totalSize_)
        return nullptr;

    int i = 0;
    while (i < sz - 1)
    {
        const int ch = get_char();
        if (ch < 0)
            break;
        str[i++] = static_cast<char>(ch);
        if (ch == '\n')
            break;
    }
    if (i == 0)
        return nullptr;
    str[i] = '\0';
    return str;
}

int StreamDatastream::scanf_one(const char* fmt, void* val)
{
    if (!valid_ || !fmt || !val)
        return EOF;

    char token[64]{};
    int ch = get_char();
    while (ch >= 0 && (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'))
        ch = get_char();
    if (ch < 0)
        return EOF;

    size_t idx = 0;
    while (ch >= 0 && ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n' && idx < sizeof(token) - 1)
    {
        token[idx++] = static_cast<char>(ch);
        ch = get_char();
    }
    token[idx] = '\0';

    char* endPtr = nullptr;
    errno = 0;
    if (std::strcmp(fmt, "%d") == 0)
    {
        const long parsed = std::strtol(token, &endPtr, 10);
        if (endPtr == token || errno == ERANGE)
            return EOF;
        *static_cast<int*>(val) = static_cast<int>(parsed);
        return 1;
    }

    const float parsed = std::strtof(token, &endPtr);
    if (endPtr == token || errno == ERANGE)
        return EOF;
    *static_cast<float*>(val) = parsed;
    return 1;
}

int StreamDatastream::eof()
{
    return (!valid_ || pos_ >= totalSize_) ? 1 : 0;
}
