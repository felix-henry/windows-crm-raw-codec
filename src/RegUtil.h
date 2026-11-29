#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>
#include <string>

namespace crm::reg
{

inline HRESULT SetRegString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const wchar_t* data)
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

inline HRESULT DeleteRegTreeSafe(HKEY root, const wchar_t* subKey)
{
    const LONG res = RegDeleteTreeW(root, subKey);
    if (res == ERROR_SUCCESS || res == ERROR_FILE_NOT_FOUND)
        return S_OK;
    return HRESULT_FROM_WIN32(res);
}

inline void DeleteRegValueSafe(HKEY root, const wchar_t* subKey, const wchar_t* valueName)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_WRITE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, valueName);
        RegCloseKey(key);
    }
}

inline std::wstring GetModulePath(HMODULE moduleHandle)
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

inline HRESULT RegisterComInprocServer(
    HMODULE moduleHandle,
    HKEY regRoot,
    const wchar_t* clsidStr,
    const wchar_t* friendlyName,
    const wchar_t* versionStr)
{
    const std::wstring dllPath = GetModulePath(moduleHandle);
    if (dllPath.empty())
        return HRESULT_FROM_WIN32(GetLastError());

    const std::wstring clsidBase = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + clsidStr;
    const std::wstring inprocKey = clsidBase + L"\\InprocServer32";

    HRESULT hr = S_OK;
    if (FAILED(hr = SetRegString(regRoot, clsidBase.c_str(), nullptr, friendlyName)))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, clsidBase.c_str(), L"Version", versionStr)))
        return hr;
    if (FAILED(hr = SetRegString(regRoot, inprocKey.c_str(), nullptr, dllPath.c_str())))
        return hr;
    return SetRegString(regRoot, inprocKey.c_str(), L"ThreadingModel", L"Both");
}

inline HRESULT UnregisterComInprocServer(HKEY regRoot, const wchar_t* clsidStr)
{
    const std::wstring clsidBase = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + clsidStr;
    return DeleteRegTreeSafe(regRoot, clsidBase.c_str());
}

} // namespace crm::reg
