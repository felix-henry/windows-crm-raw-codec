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

constexpr wchar_t kPropHandlerExtKey[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\PropertySystem\\PropertyHandlers\\.crm";
constexpr wchar_t kApprovedShellExKey[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved";
constexpr wchar_t kSysAssocCrmKey[] =
    L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm";

void DeleteShellExIfOwned(HKEY root, const wchar_t* shellExKey, const wchar_t* expectedClsid)
{
    wchar_t buf[128]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, shellExKey, nullptr, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buf, &size) == ERROR_SUCCESS)
    {
        if (_wcsicmp(buf, expectedClsid) == 0)
            DeleteRegTreeSafe(root, shellExKey);
    }
}
} // namespace

HRESULT RegisterCRMCodec(HMODULE moduleHandle, HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    constexpr wchar_t kThumbFriendlyName[] = L"Canon CRM Cinema RAW Light Thumbnail Provider";
    HRESULT hr = RegisterComInprocServer(
        moduleHandle, regRoot, kClsidCRMThumbnailProviderStr, kThumbFriendlyName, CRM_VER_STR_W);
    if (FAILED(hr))
        return hr;

    constexpr wchar_t kPropFriendlyName[] = L"Canon CRM Cinema RAW Light Property Handler";
    hr = RegisterComInprocServer(
        moduleHandle, regRoot, kClsidCRMPropertyHandlerStr, kPropFriendlyName, CRM_VER_STR_W);
    if (FAILED(hr))
        return hr;

    // Bind strictly to .crm (not global ftypcrx WIC patterns) to coexist cleanly with CR3WICCodec.
    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx =
        std::wstring(kSysAssocCrmKey) + L"\\ShellEx\\" + kThumbnailProviderShellExGuidStr;

    if (FAILED(hr = SetRegString(regRoot, L"SOFTWARE\\Classes\\.crm", L"PerceivedType", L"video")))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, L"SOFTWARE\\Classes\\.crm", L"Content Type", L"video/x-canon-crm")))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, extShellEx.c_str(), nullptr, kClsidCRMThumbnailProviderStr)))
        return hr;

    if (FAILED(hr = SetRegString(regRoot, kSysAssocCrmKey, L"PerceivedType", L"video")))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, assocShellEx.c_str(), nullptr, kClsidCRMThumbnailProviderStr)))
        return hr;

    if (FAILED(hr = SetRegString(regRoot, kPropHandlerExtKey, nullptr, kClsidCRMPropertyHandlerStr)))
        return hr;

    SetRegString(
        regRoot,
        kSysAssocCrmKey,
        L"PreviewDetails",
        L"prop:*System.Media.Duration;*System.Size;*System.Video.FrameWidth;*System.Video.FrameHeight;"
        L"*System.Video.FrameRate;*System.Video.Compression;*System.Photo.CameraModel;"
        L"*System.Audio.ChannelCount;*System.Comment");
    SetRegString(
        regRoot,
        kSysAssocCrmKey,
        L"FullDetails",
        L"prop:System.PropGroup.Video;System.Media.Duration;System.Video.FrameWidth;System.Video.FrameHeight;"
        L"System.Video.FrameRate;System.Video.Compression;System.Video.EncodingBitrate;System.Video.TotalBitrate;"
        L"System.PropGroup.Audio;System.Audio.EncodingBitrate;System.Audio.ChannelCount;System.Audio.SampleRate;"
        L"System.Audio.SampleSize;System.PropGroup.Camera;System.Photo.CameraManufacturer;System.Photo.CameraModel;"
        L"System.Comment;System.PropGroup.FileSystem;System.ItemNameDisplay;System.ItemType;"
        L"System.ItemFolderPathDisplay;System.DateCreated;System.DateModified;System.Size");
    SetRegString(
        regRoot,
        kSysAssocCrmKey,
        L"InfoTip",
        L"prop:System.ItemType;System.Media.Duration;System.Video.FrameWidth;System.Video.FrameHeight;"
        L"System.Video.FrameRate;System.Photo.CameraModel;System.Comment;System.Size");
    SetRegString(
        regRoot,
        kSysAssocCrmKey,
        L"ExtendedTileInfo",
        L"prop:System.ItemType;System.Size;System.Media.Duration;System.Video.FrameWidth;System.Video.FrameHeight");

    SetRegString(regRoot, kApprovedShellExKey, kClsidCRMThumbnailProviderStr, kThumbFriendlyName);
    SetRegString(regRoot, kApprovedShellExKey, kClsidCRMPropertyHandlerStr, kPropFriendlyName);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

HRESULT UnregisterCRMCodec(HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx =
        std::wstring(kSysAssocCrmKey) + L"\\ShellEx\\" + kThumbnailProviderShellExGuidStr;

    DeleteShellExIfOwned(regRoot, extShellEx.c_str(), kClsidCRMThumbnailProviderStr);
    DeleteShellExIfOwned(regRoot, assocShellEx.c_str(), kClsidCRMThumbnailProviderStr);
    DeleteShellExIfOwned(regRoot, kPropHandlerExtKey, kClsidCRMPropertyHandlerStr);

    DeleteRegValueSafe(regRoot, kSysAssocCrmKey, L"PreviewDetails");
    DeleteRegValueSafe(regRoot, kSysAssocCrmKey, L"FullDetails");
    DeleteRegValueSafe(regRoot, kSysAssocCrmKey, L"InfoTip");
    DeleteRegValueSafe(regRoot, kSysAssocCrmKey, L"ExtendedTileInfo");

    DeleteRegValueSafe(regRoot, kApprovedShellExKey, kClsidCRMThumbnailProviderStr);
    DeleteRegValueSafe(regRoot, kApprovedShellExKey, kClsidCRMPropertyHandlerStr);

    const HRESULT hrThumb = UnregisterComInprocServer(regRoot, kClsidCRMThumbnailProviderStr);
    const HRESULT hrProp = UnregisterComInprocServer(regRoot, kClsidCRMPropertyHandlerStr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return FAILED(hrThumb) ? hrThumb : hrProp;
}
