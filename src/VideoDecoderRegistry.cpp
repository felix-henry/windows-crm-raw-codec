#include "VideoDecoderRegistry.h"
#include "Guid.h"
#include "RegUtil.h"
#include "Version.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>

namespace
{
constexpr wchar_t kMftGuidBareStr[] = L"e7a3c519-2b48-4d91-a0e2-8c31f954b217";
constexpr wchar_t kMftVideoDecoderCatBareStr[] = L"d6c02d4b-6833-45b4-971a-05a4b04bab91";

HRESULT SetRegBinary(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const void* data, DWORD bytes)
{
    HKEY key = nullptr;
    const LONG res = RegCreateKeyExW(
        root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
    if (res != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(res);
    const LONG setRes = RegSetValueExW(key, valueName, 0, REG_BINARY, static_cast<const BYTE*>(data), bytes);
    RegCloseKey(key);
    return setRes == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(setRes);
}
} // namespace

HRESULT RegisterCrmVideoDecoder(HMODULE moduleHandle, HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    constexpr wchar_t kFriendlyName[] = L"Canon CRM Cinema RAW Light Video Decoder MFT";
    HRESULT hr = crm::reg::RegisterComInprocServer(
        moduleHandle, regRoot, kClsidCrmVideoDecoderMftStr, kFriendlyName, CRM_VER_STR_W);
    if (FAILED(hr))
        return hr;

    // Register MFT transform category for MFVideoFormat_CCRX -> NV12 / P010 / RGB32
    const MFT_REGISTER_TYPE_INFO inTypes[1]{{MFMediaType_Video, MFVideoFormat_CCRX}};
    const MFT_REGISTER_TYPE_INFO outTypes[3]{
        {MFMediaType_Video, MFVideoFormat_NV12},
        {MFMediaType_Video, MFVideoFormat_P010},
        {MFMediaType_Video, MFVideoFormat_RGB32}};

    if (regRoot == HKEY_LOCAL_MACHINE)
    {
        const HRESULT mftHr = MFTRegister(
            CLSID_CRMVideoDecoderMFT,
            MFT_CATEGORY_VIDEO_DECODER,
            const_cast<LPWSTR>(kFriendlyName),
            0,
            1,
            const_cast<MFT_REGISTER_TYPE_INFO*>(inTypes),
            3,
            const_cast<MFT_REGISTER_TYPE_INFO*>(outTypes),
            nullptr);
        if (FAILED(mftHr))
            return mftHr;
    }
    else
    {
        // Per-user (HKCU) MF Transform registration mirrors MFTRegister under HKCU\SOFTWARE\Classes
        // so non-admin installs remain discoverable via HKCR MFTEnumEx / Topology Loader.
        const std::wstring mftKey =
            std::wstring(L"SOFTWARE\\Classes\\MediaFoundation\\Transforms\\") + kMftGuidBareStr;
        const std::wstring catKey =
            std::wstring(L"SOFTWARE\\Classes\\MediaFoundation\\Transforms\\Categories\\") +
            kMftVideoDecoderCatBareStr + L"\\" + kMftGuidBareStr;
        if (FAILED(hr = crm::reg::SetRegString(regRoot, mftKey.c_str(), nullptr, kFriendlyName)))
            return hr;
        if (FAILED(hr = SetRegBinary(regRoot, mftKey.c_str(), L"InputTypes", inTypes, sizeof(inTypes))))
            return hr;
        if (FAILED(hr = SetRegBinary(regRoot, mftKey.c_str(), L"OutputTypes", outTypes, sizeof(outTypes))))
            return hr;
        if (FAILED(hr = crm::reg::SetRegString(regRoot, catKey.c_str(), nullptr, L"")))
            return hr;
    }

    return S_OK;
}

HRESULT UnregisterCrmVideoDecoder(HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    if (regRoot == HKEY_LOCAL_MACHINE)
    {
        MFTUnregister(CLSID_CRMVideoDecoderMFT);
    }
    else
    {
        const std::wstring mftKey =
            std::wstring(L"SOFTWARE\\Classes\\MediaFoundation\\Transforms\\") + kMftGuidBareStr;
        const std::wstring catKey =
            std::wstring(L"SOFTWARE\\Classes\\MediaFoundation\\Transforms\\Categories\\") +
            kMftVideoDecoderCatBareStr + L"\\" + kMftGuidBareStr;
        crm::reg::DeleteRegTreeSafe(regRoot, catKey.c_str());
        crm::reg::DeleteRegTreeSafe(regRoot, mftKey.c_str());
    }

    return crm::reg::UnregisterComInprocServer(regRoot, kClsidCrmVideoDecoderMftStr);
}
