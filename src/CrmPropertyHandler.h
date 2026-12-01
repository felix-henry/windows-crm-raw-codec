#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <propsys.h>
#include <atomic>
#include <mutex>
#include <vector>

void ModuleAddRef();
void ModuleRelease();

/**
 * Windows Shell read-only property handler (IInitializeWithStream + IPropertyStore +
 * IPropertyStoreCapabilities) for Canon .CRM files. Reads ISO-BMFF header/moov metadata
 * directly on the heap without loading LibRaw or touching video frame payloads.
 */
class CrmPropertyHandler final
    : public IInitializeWithStream,
      public IPropertyStore,
      public IPropertyStoreCapabilities
{
public:
    CrmPropertyHandler();
    ~CrmPropertyHandler();

    CrmPropertyHandler(const CrmPropertyHandler&) = delete;
    CrmPropertyHandler& operator=(const CrmPropertyHandler&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IInitializeWithStream
    HRESULT STDMETHODCALLTYPE Initialize(IStream* pstream, DWORD grfMode) override;

    // IPropertyStore
    HRESULT STDMETHODCALLTYPE GetCount(DWORD* cProps) override;
    HRESULT STDMETHODCALLTYPE GetAt(DWORD iProp, PROPERTYKEY* pkey) override;
    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY key, PROPVARIANT* pv) override;
    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY key, REFPROPVARIANT propvar) override;
    HRESULT STDMETHODCALLTYPE Commit() override;

    // IPropertyStoreCapabilities
    HRESULT STDMETHODCALLTYPE IsPropertyWritable(REFPROPERTYKEY key) override;

private:
    struct PropertyEntry
    {
        PROPERTYKEY key{};
        PROPVARIANT value{};
    };

    void ClearPropertiesLocked();

    std::atomic<ULONG> refCount_{1};
    std::mutex mutex_;
    bool initialized_ = false;
    std::vector<PropertyEntry> properties_;
};
