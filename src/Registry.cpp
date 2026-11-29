#include "Registry.h"
#include "Guid.h"
#include "RegUtil.h"
#include "Version.h"
#include <shlobj.h>
#include <string>

namespace
{
using crm::reg::DeleteRegTreeSafe;
using crm::reg::DeleteRegValueSafe;
using crm::reg::RegisterComInprocServer;
using crm::reg::SetRegString;
using crm::reg::UnregisterComInprocServer;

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
} // namespace

HRESULT RegisterCRMCodec(HMODULE moduleHandle, HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    constexpr wchar_t kFriendlyName[] = L"Canon CRM Cinema RAW Light Thumbnail Provider";
    HRESULT hr = RegisterComInprocServer(
        moduleHandle, regRoot, kClsidCRMThumbnailProviderStr, kFriendlyName, CRM_VER_STR_W);
    if (FAILED(hr))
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

    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx =
        std::wstring(L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;

    DeleteShellExIfOwned(regRoot, extShellEx.c_str());
    DeleteShellExIfOwned(regRoot, assocShellEx.c_str());
    DeleteRegValueSafe(
        regRoot,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
        kClsidCRMThumbnailProviderStr);

    const HRESULT hr = UnregisterComInprocServer(regRoot, kClsidCRMThumbnailProviderStr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return hr;
}
