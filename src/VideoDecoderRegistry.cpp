#include "VideoDecoderRegistry.h"
#include "Guid.h"
#include "RegUtil.h"
#include "Version.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>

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

    // Per-user (HKCU) regsvr32 calls without Admin rights may receive E_ACCESSDENIED from HKLM MFTRegister
    if (regRoot == HKEY_LOCAL_MACHINE && FAILED(mftHr))
        return mftHr;

    return S_OK;
}

HRESULT UnregisterCrmVideoDecoder(HKEY regRoot)
{
    if (regRoot != HKEY_LOCAL_MACHINE && regRoot != HKEY_CURRENT_USER)
        return E_INVALIDARG;

    if (regRoot == HKEY_LOCAL_MACHINE)
        MFTUnregister(CLSID_CRMVideoDecoderMFT);

    return crm::reg::UnregisterComInprocServer(regRoot, kClsidCrmVideoDecoderMftStr);
}
