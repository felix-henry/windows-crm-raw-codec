#include "MediaSourceRegistry.h"
#include "Guid.h"
#include "RegUtil.h"
#include "Version.h"

namespace
{
using crm::reg::DeleteRegValueSafe;
using crm::reg::RegisterComInprocServer;
using crm::reg::SetRegString;
using crm::reg::UnregisterComInprocServer;

constexpr wchar_t kExtHandlerKey[] = L"SOFTWARE\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\.crm";
constexpr wchar_t kMimeHandlerKey[] = L"SOFTWARE\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\video/x-canon-crm";
} // namespace

HRESULT RegisterCrmMediaSource(HMODULE moduleHandle, HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    constexpr wchar_t kFriendlyName[] = L"Canon CRM Cinema RAW Light Byte-Stream Handler";
    HRESULT hr = RegisterComInprocServer(
        moduleHandle, regRoot, kClsidCrmByteStreamHandlerStr, kFriendlyName, CRM_VER_STR_W);
    if (FAILED(hr))
        return hr;

    // Bind strictly to .crm and video/x-canon-crm so .CR3 / generic ftypcrx files are unaffected.
    if (FAILED(hr = SetRegString(regRoot, kExtHandlerKey, kClsidCrmByteStreamHandlerStr, kFriendlyName)))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, kMimeHandlerKey, kClsidCrmByteStreamHandlerStr, kFriendlyName)))
        return hr;

    return S_OK;
}

HRESULT UnregisterCrmMediaSource(HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    DeleteRegValueSafe(regRoot, kExtHandlerKey, kClsidCrmByteStreamHandlerStr);
    DeleteRegValueSafe(regRoot, kMimeHandlerKey, kClsidCrmByteStreamHandlerStr);
    return UnregisterComInprocServer(regRoot, kClsidCrmByteStreamHandlerStr);
}
