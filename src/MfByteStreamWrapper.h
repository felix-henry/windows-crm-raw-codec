#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <mfidl.h>
#include <objidl.h>
#include <windows.h>

#include <atomic>
#include <cstdint>

/**
 * Lightweight COM IStream adapter wrapping a Media Foundation IMFByteStream
 * for 64-bit seeking and synchronous reading inside CrmDemuxer.
 */
class MfByteStreamAsIStream final : public IStream
{
public:
    explicit MfByteStreamAsIStream(IMFByteStream* byteStream)
        : byteStream_(byteStream)
    {
        if (byteStream_)
            byteStream_->AddRef();
    }

    ~MfByteStreamAsIStream()
    {
        if (byteStream_)
            byteStream_->Release();
    }

    MfByteStreamAsIStream(const MfByteStreamAsIStream&) = delete;
    MfByteStreamAsIStream& operator=(const MfByteStreamAsIStream&) = delete;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
    {
        if (!ppvObject)
            return E_INVALIDARG;
        *ppvObject = nullptr;
        if (riid == IID_IUnknown || riid == IID_ISequentialStream || riid == IID_IStream)
        {
            *ppvObject = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG rem = --refCount_;
        if (rem == 0)
            delete this;
        return rem;
    }

    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override
    {
        if (pcbRead)
            *pcbRead = 0;
        if (!pv && cb > 0)
            return E_INVALIDARG;
        if (!byteStream_)
            return E_FAIL;

        ULONG total = 0;
        auto* out = static_cast<BYTE*>(pv);
        while (total < cb)
        {
            ULONG chunk = 0;
            const HRESULT hr = byteStream_->Read(out + total, cb - total, &chunk);
            if (FAILED(hr))
            {
                if (pcbRead)
                    *pcbRead = total;
                return hr;
            }
            if (chunk == 0)
                break;
            total += chunk;
        }
        if (pcbRead)
            *pcbRead = total;
        return (total == cb) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override
    {
        if (!byteStream_)
            return E_FAIL;

        MFBYTESTREAM_SEEK_ORIGIN mfOrigin = msoBegin;
        if (dwOrigin == STREAM_SEEK_SET)
            mfOrigin = msoBegin;
        else if (dwOrigin == STREAM_SEEK_CUR)
            mfOrigin = msoCurrent;
        else if (dwOrigin == STREAM_SEEK_END)
        {
            QWORD len = 0;
            HRESULT hr = byteStream_->GetLength(&len);
            if (FAILED(hr))
                return hr;
            const LONGLONG target = static_cast<LONGLONG>(len) + dlibMove.QuadPart;
            if (target < 0)
                return STG_E_INVALIDFUNCTION;
            QWORD newPos = 0;
            hr = byteStream_->Seek(msoBegin, target, MFBYTESTREAM_SEEK_FLAG_CANCEL_PENDING_IO, &newPos);
            if (SUCCEEDED(hr) && plibNewPosition)
                plibNewPosition->QuadPart = newPos;
            return hr;
        }
        else
        {
            return STG_E_INVALIDFUNCTION;
        }

        QWORD newPos = 0;
        const HRESULT hr = byteStream_->Seek(mfOrigin, dlibMove.QuadPart, MFBYTESTREAM_SEEK_FLAG_CANCEL_PENDING_IO, &newPos);
        if (SUCCEEDED(hr) && plibNewPosition)
            plibNewPosition->QuadPart = newPos;
        return hr;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }

    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD grfStatFlag) override
    {
        if (!pstatstg)
            return E_INVALIDARG;
        *pstatstg = {};
        if (!byteStream_)
            return E_FAIL;

        QWORD len = 0;
        const HRESULT hr = byteStream_->GetLength(&len);
        if (FAILED(hr))
            return hr;

        (void)grfStatFlag;
        pstatstg->type = STGTY_STREAM;
        pstatstg->cbSize.QuadPart = len;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IStream** ppstm) override
    {
        if (ppstm)
            *ppstm = nullptr;
        return E_NOTIMPL;
    }

private:
    IMFByteStream* byteStream_ = nullptr;
    std::atomic<ULONG> refCount_{1};
};
