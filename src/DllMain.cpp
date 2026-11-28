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
#include "ClassFactory.h"
#include "Registry.h"

namespace
{
HMODULE g_moduleHandle = nullptr;
std::mutex g_librawLoadMutex;
HMODULE g_vcompHandle = nullptr;
std::atomic<HMODULE> g_librawHandle{nullptr};
std::atomic<LONG> g_moduleRefCount{0};

std::wstring GetCurrentModuleDir()
{
    if (!g_moduleHandle)
        return {};

    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD len = GetModuleFileNameW(g_moduleHandle, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0)
            return {};
        if (len < path.size() - 1)
        {
            path.resize(len);
            break;
        }
        if (path.size() >= 32768)
            return {};
        path.resize(path.size() * 2);
    }

    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? std::wstring{} : path.substr(0, slash + 1);
}
} // namespace

bool EnsureLibRawLoaded()
{
    if (g_librawHandle.load(std::memory_order_acquire) != nullptr)
        return true;

    std::lock_guard<std::mutex> lock(g_librawLoadMutex);
    if (g_librawHandle.load(std::memory_order_relaxed) != nullptr)
        return true;

    const std::wstring dir = GetCurrentModuleDir();
    if (!dir.empty())
    {
        if (!g_vcompHandle)
        {
            const std::wstring vcompPath = dir + L"vcomp140.dll";
            g_vcompHandle = LoadLibraryExW(vcompPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }

        const std::wstring librawPath = dir + L"libraw.dll";
        HMODULE mod = LoadLibraryExW(librawPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (mod)
        {
            g_librawHandle.store(mod, std::memory_order_release);
            return true;
        }
    }

    HMODULE fallback = LoadLibraryW(L"libraw.dll");
    if (fallback)
    {
        g_librawHandle.store(fallback, std::memory_order_release);
        return true;
    }
    return false;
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
    if (rclsid != CLSID_CRMThumbnailProvider)
        return CLASS_E_CLASSNOTAVAILABLE;

    CrmClassFactory* factory = new (std::nothrow) CrmClassFactory();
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
