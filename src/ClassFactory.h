#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <unknwn.h>
#include <atomic>

class CrmClassFactory final : public IClassFactory
{
public:
    CrmClassFactory();
    ~CrmClassFactory();

    CrmClassFactory(const CrmClassFactory&) = delete;
    CrmClassFactory& operator=(const CrmClassFactory&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IClassFactory
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override;
    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override;

private:
    std::atomic<ULONG> refCount_{1};
};
