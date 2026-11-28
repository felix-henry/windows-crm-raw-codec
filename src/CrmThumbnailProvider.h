#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <propsys.h>
#include <thumbcache.h>
#include <atomic>
#include <mutex>

void ModuleAddRef();
void ModuleRelease();
LONG GetModuleRefCount();
bool EnsureLibRawLoaded();

/**
 * Windows Shell IThumbnailProvider + IInitializeWithStream implementation for Canon .CRM files.
 * Bound strictly to the .crm extension to coexist cleanly with CR3 WIC codecs.
 */
class CrmThumbnailProvider final : public IInitializeWithStream, public IThumbnailProvider
{
public:
    CrmThumbnailProvider();
    ~CrmThumbnailProvider();

    CrmThumbnailProvider(const CrmThumbnailProvider&) = delete;
    CrmThumbnailProvider& operator=(const CrmThumbnailProvider&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IInitializeWithStream
    HRESULT STDMETHODCALLTYPE Initialize(IStream* pstream, DWORD grfMode) override;

    // IThumbnailProvider
    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha) override;

private:
    std::atomic<ULONG> refCount_{1};
    std::mutex mutex_;
    IStream* stream_ = nullptr;
};
