#include "ClassFactory.h"
#include "CrmPropertyHandler.h"
#include "CrmThumbnailProvider.h"
#include "Guid.h"
#include <new>

CrmClassFactory::CrmClassFactory(REFCLSID clsid) : clsid_(clsid)
{
    ModuleAddRef();
}

CrmClassFactory::~CrmClassFactory()
{
    ModuleRelease();
}

HRESULT STDMETHODCALLTYPE CrmClassFactory::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;

    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == IID_IClassFactory)
    {
        *ppvObject = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }

    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE CrmClassFactory::AddRef()
{
    return ++refCount_;
}

ULONG STDMETHODCALLTYPE CrmClassFactory::Release()
{
    const ULONG remaining = --refCount_;
    if (remaining == 0)
        delete this;
    return remaining;
}

HRESULT STDMETHODCALLTYPE CrmClassFactory::CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject)
{
    if (!ppvObject)
        return E_INVALIDARG;

    *ppvObject = nullptr;
    if (pUnkOuter != nullptr)
        return CLASS_E_NOAGGREGATION;

    if (clsid_ == CLSID_CRMThumbnailProvider)
    {
        auto* provider = new (std::nothrow) CrmThumbnailProvider();
        if (!provider)
            return E_OUTOFMEMORY;
        const HRESULT hr = provider->QueryInterface(riid, ppvObject);
        provider->Release();
        return hr;
    }

    if (clsid_ == CLSID_CRMPropertyHandler)
    {
        auto* handler = new (std::nothrow) CrmPropertyHandler();
        if (!handler)
            return E_OUTOFMEMORY;
        const HRESULT hr = handler->QueryInterface(riid, ppvObject);
        handler->Release();
        return hr;
    }

    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT STDMETHODCALLTYPE CrmClassFactory::LockServer(BOOL fLock)
{
    if (fLock)
        ModuleAddRef();
    else
        ModuleRelease();
    return S_OK;
}
