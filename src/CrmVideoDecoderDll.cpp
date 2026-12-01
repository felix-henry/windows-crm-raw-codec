#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CrmVideoDecoderMft.h"
#include "DllLoadUtil.h"
#include "Guid.h"
#include "VideoDecoderRegistry.h"

#include <atomic>
#include <new>
#include <unknwn.h>
#include <windows.h>

namespace
{
HMODULE g_hModule = nullptr;
crm::dll::SiblingLibRawLoader g_librawLoader;
std::atomic<LONG> g_moduleRefCount{0};

class CrmVideoDecoderClassFactory final : public IClassFactory
{
public:
    CrmVideoDecoderClassFactory() { VideoDecoderModuleAddRef(); }
    ~CrmVideoDecoderClassFactory() { VideoDecoderModuleRelease(); }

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

        auto* mft = new (std::nothrow) CrmVideoDecoderMft();
        if (!mft)
            return E_OUTOFMEMORY;

        const HRESULT hr = mft->QueryInterface(riid, ppvObject);
        mft->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override
    {
        if (fLock)
            VideoDecoderModuleAddRef();
        else
            VideoDecoderModuleRelease();
        return S_OK;
    }

private:
    std::atomic<ULONG> refCount_{1};
};
} // namespace

void VideoDecoderModuleAddRef()
{
    ++g_moduleRefCount;
}

void VideoDecoderModuleRelease()
{
    --g_moduleRefCount;
}

bool EnsureVideoDecoderLibRawLoaded()
{
    return g_librawLoader.EnsureLoaded(g_hModule);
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
    if (rclsid != CLSID_CRMVideoDecoderMFT)
        return CLASS_E_CLASSNOTAVAILABLE;

    auto* factory = new (std::nothrow) CrmVideoDecoderClassFactory();
    if (!factory)
        return E_OUTOFMEMORY;

    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllRegisterServer()
{
    return RegisterCrmVideoDecoder(g_hModule, HKEY_LOCAL_MACHINE);
}

STDAPI DllUnregisterServer()
{
    const HRESULT hrUser = UnregisterCrmVideoDecoder(HKEY_CURRENT_USER);
    const HRESULT hrMach = UnregisterCrmVideoDecoder(HKEY_LOCAL_MACHINE);
    return (SUCCEEDED(hrUser) || SUCCEEDED(hrMach)) ? S_OK : hrMach;
}

STDAPI DllInstall(BOOL bInstall, LPCWSTR pszCmdLine)
{
    const bool perUser = (pszCmdLine && _wcsicmp(pszCmdLine, L"user") == 0);
    const HKEY root = perUser ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    return bInstall ? RegisterCrmVideoDecoder(g_hModule, root) : UnregisterCrmVideoDecoder(root);
}
