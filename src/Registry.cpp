#include "Registry.h"
#include "Guid.h"
#include "Version.h"
#include <shlobj.h>
#include <cstring>
#include <string>

namespace
{
HRESULT SetRegString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const wchar_t* data)
{
    HKEY key = nullptr;
    const LONG res = RegCreateKeyExW(
        root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
    if (res != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(res);

    const DWORD bytes = static_cast<DWORD>((std::wcslen(data) + 1) * sizeof(wchar_t));
    const LONG setRes = RegSetValueExW(
        key, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(data), bytes);
    RegCloseKey(key);
    return setRes == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(setRes);
}

HRESULT DeleteRegTreeSafe(HKEY root, const wchar_t* subKey)
{
    const LONG res = RegDeleteTreeW(root, subKey);
    if (res == ERROR_SUCCESS || res == ERROR_FILE_NOT_FOUND)
        return S_OK;
    return HRESULT_FROM_WIN32(res);
}

void DeleteRegValueSafe(HKEY root, const wchar_t* subKey, const wchar_t* valueName)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_WRITE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, valueName);
        RegCloseKey(key);
    }
}

void DeleteShellExIfOwned(HKEY root, const wchar_t* shellExKey)
{
    wchar_t buf[128]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, shellExKey, nullptr, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
    {
        if (_wcsicmp(buf, kClsidCRMThumbnailProviderStr) == 0)
            DeleteRegTreeSafe(root, shellExKey);
    }
}

std::wstring GetModulePath(HMODULE moduleHandle)
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD len = GetModuleFileNameW(moduleHandle, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0)
            return {};
        if (len < path.size() - 1)
        {
            path.resize(len);
            return path;
        }
        if (path.size() >= 32768)
            return {};
        path.resize(path.size() * 2);
    }
}
} // namespace

HRESULT RegisterCRMCodec(HMODULE moduleHandle, HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    const std::wstring dllPath = GetModulePath(moduleHandle);
    if (dllPath.empty())
        return HRESULT_FROM_WIN32(GetLastError());

    constexpr wchar_t kFriendlyName[] = L"Canon CRM Cinema RAW Light Thumbnail Provider";
    const std::wstring clsidBase = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMThumbnailProviderStr;
    const std::wstring inprocKey = clsidBase + L"\\InprocServer32";

    HRESULT hr = S_OK;
    if (FAILED(hr = SetRegString(regRoot, clsidBase.c_str(), nullptr, kFriendlyName)))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, clsidBase.c_str(), L"Version", CRM_VER_STR_W)))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, inprocKey.c_str(), nullptr, dllPath.c_str())))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, inprocKey.c_str(), L"ThreadingModel", L"Both")))
        return hr;

    // Bind strictly to .crm (not global ftypcrx WIC patterns) to coexist cleanly with CR3WICCodec.
    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx =
        std::wstring(L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;

    if (FAILED(hr = SetRegString(regRoot, L"SOFTWARE\\Classes\\.crm", L"PerceivedType", L"video")))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, L"SOFTWARE\\Classes\\.crm", L"Content Type", L"video/x-canon-crm")))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, extShellEx.c_str(), nullptr, kClsidCRMThumbnailProviderStr)))
        return hr;

    if (FAILED(hr = SetRegString(regRoot, L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm", L"PerceivedType", L"video")))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, assocShellEx.c_str(), nullptr, kClsidCRMThumbnailProviderStr)))
        return hr;

    SetRegString(
        regRoot,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
        kClsidCRMThumbnailProviderStr,
        kFriendlyName);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

HRESULT UnregisterCRMCodec(HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    const std::wstring clsidBase = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMThumbnailProviderStr;
    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx =
        std::wstring(L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;

    DeleteShellExIfOwned(regRoot, extShellEx.c_str());
    DeleteShellExIfOwned(regRoot, assocShellEx.c_str());
    DeleteRegValueSafe(
        regRoot,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
        kClsidCRMThumbnailProviderStr);

    const HRESULT hr = DeleteRegTreeSafe(regRoot, clsidBase.c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return hr;
}
