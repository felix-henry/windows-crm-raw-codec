#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include "Guid.h"
#include "DllLoadUtil.h"
#include "ClassFactory.h"
#include "Registry.h"

namespace
{
HMODULE g_moduleHandle = nullptr;
crm::dll::SiblingLibRawLoader g_librawLoader;
std::atomic<LONG> g_moduleRefCount{0};
} // namespace

bool EnsureLibRawLoaded()
{
    return g_librawLoader.EnsureLoaded(g_moduleHandle);
}

void ModuleAddRef()
{
    ++g_moduleRefCount;
}

void ModuleRelease()
{
    --g_moduleRefCount;
}

LONG GetModuleRefCount()
{
    return g_moduleRefCount.load();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        g_moduleHandle = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow()
{
    return GetModuleRefCount() == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv)
        return E_INVALIDARG;

    *ppv = nullptr;
    if (rclsid != CLSID_CRMThumbnailProvider && rclsid != CLSID_CRMPropertyHandler)
        return CLASS_E_CLASSNOTAVAILABLE;

    CrmClassFactory* factory = new (std::nothrow) CrmClassFactory(rclsid);
    if (!factory)
        return E_OUTOFMEMORY;

    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllRegisterServer()
{
    return RegisterCRMCodec(g_moduleHandle, HKEY_LOCAL_MACHINE);
}

STDAPI DllUnregisterServer()
{
    return UnregisterCRMCodec(HKEY_LOCAL_MACHINE);
}

STDAPI DllInstall(BOOL bInstall, PCWSTR pszCmdLine)
{
    const HKEY regRoot = (pszCmdLine && _wcsicmp(pszCmdLine, L"user") == 0)
                             ? HKEY_CURRENT_USER
                             : HKEY_LOCAL_MACHINE;
    return bInstall ? RegisterCRMCodec(g_moduleHandle, regRoot)
                    : UnregisterCRMCodec(regRoot);
}
