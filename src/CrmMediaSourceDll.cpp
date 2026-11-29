#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CrmMediaSource.h"
#include "Guid.h"
#include "MediaSourceRegistry.h"

#include <atomic>
#include <new>
#include <unknwn.h>
#include <windows.h>

namespace
{
HMODULE g_hModule = nullptr;
std::atomic<LONG> g_moduleRefCount{0};

class CrmMediaSourceClassFactory final : public IClassFactory
{
public:
    CrmMediaSourceClassFactory() { MediaSourceModuleAddRef(); }
    ~CrmMediaSourceClassFactory() { MediaSourceModuleRelease(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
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

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG rem = --refCount_;
        if (rem == 0)
            delete this;
        return rem;
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override
    {
        if (!ppvObject)
            return E_INVALIDARG;
        *ppvObject = nullptr;
        if (pUnkOuter != nullptr)
            return CLASS_E_NOAGGREGATION;

        auto* handler = new (std::nothrow) CrmByteStreamHandler();
        if (!handler)
            return E_OUTOFMEMORY;

        const HRESULT hr = handler->QueryInterface(riid, ppvObject);
        handler->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override
    {
        if (fLock)
            MediaSourceModuleAddRef();
        else
            MediaSourceModuleRelease();
        return S_OK;
    }

private:
    std::atomic<ULONG> refCount_{1};
};
} // namespace

void MediaSourceModuleAddRef()
{
    ++g_moduleRefCount;
}

void MediaSourceModuleRelease()
{
    --g_moduleRefCount;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow()
{
    return (g_moduleRefCount.load() == 0) ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv)
        return E_INVALIDARG;
    *ppv = nullptr;
    if (rclsid != CLSID_CRMMediaByteStreamHandler)
        return CLASS_E_CLASSNOTAVAILABLE;

    auto* factory = new (std::nothrow) CrmMediaSourceClassFactory();
    if (!factory)
        return E_OUTOFMEMORY;

    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllRegisterServer()
{
    return RegisterCrmMediaSource(g_hModule, HKEY_LOCAL_MACHINE);
}

STDAPI DllUnregisterServer()
{
    const HRESULT hrUser = UnregisterCrmMediaSource(HKEY_CURRENT_USER);
    const HRESULT hrMach = UnregisterCrmMediaSource(HKEY_LOCAL_MACHINE);
    return (SUCCEEDED(hrUser) || SUCCEEDED(hrMach)) ? S_OK : hrMach;
}

STDAPI DllInstall(BOOL bInstall, LPCWSTR pszCmdLine)
{
    const bool perUser = (pszCmdLine && _wcsicmp(pszCmdLine, L"user") == 0);
    const HKEY root = perUser ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    return bInstall ? RegisterCrmMediaSource(g_hModule, root) : UnregisterCrmMediaSource(root);
}
