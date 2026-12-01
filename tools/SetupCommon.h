#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include "../src/Guid.h"

namespace crmsetup
{
inline constexpr wchar_t kAppTitle[] = L"Canon CRM Cinema RAW Light Codec";
inline constexpr wchar_t kAppFolderName[] = L"CRMCodec";
inline constexpr wchar_t kMainDllName[] = L"CRMThumbnailProvider.dll";
inline constexpr wchar_t kMediaSourceDllName[] = L"CRMMediaSource.dll";
inline constexpr wchar_t kVideoDecoderDllName[] = L"CRMVideoDecoder.dll";
inline constexpr wchar_t kUninstallSubKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\CRMCodec";

inline bool IsGermanUI()
{
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN;
}

inline const wchar_t* L(const wchar_t* en, const wchar_t* de)
{
    return IsGermanUI() ? de : en;
}

inline std::wstring GetExecutablePath()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD len = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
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

inline std::wstring GetExecutableDir()
{
    const std::wstring path = GetExecutablePath();
    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? std::wstring{} : path.substr(0, slash);
}

inline std::wstring GetSystemDirectoryPath()
{
    UINT size = MAX_PATH;
    std::wstring dir(size, L'\0');
    for (;;)
    {
        const UINT len = GetSystemDirectoryW(dir.data(), static_cast<UINT>(dir.size()));
        if (len == 0)
            return L"C:\\Windows\\System32";
        if (len < dir.size())
        {
            dir.resize(len);
            return dir;
        }
        dir.resize(len + 1);
    }
}

inline bool IsProcessElevated()
{
    return IsUserAnAdmin() != FALSE;
}

inline std::wstring GetProgramFilesInstallDir()
{
    PWSTR rawPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &rawPath)) && rawPath)
    {
        std::wstring result = std::wstring(rawPath) + L"\\" + kAppFolderName;
        CoTaskMemFree(rawPath);
        return result;
    }
    return std::wstring(L"C:\\Program Files\\") + kAppFolderName;
}

inline std::wstring GetPerUserInstallDir()
{
    PWSTR rawPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath)) && rawPath)
    {
        std::wstring result = std::wstring(rawPath) + L"\\Programs\\" + kAppFolderName;
        CoTaskMemFree(rawPath);
        return result;
    }
    return kAppFolderName;
}

inline int EnsureDirRecursive(const std::wstring& path)
{
    return SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
}

inline std::wstring ReadRegisteredDllPath(HKEY root)
{
    const std::wstring keyPath = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMThumbnailProviderStr + L"\\InprocServer32";
    DWORD bytes = 0;
    const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_SUBKEY_WOW6464KEY;
    if (RegGetValueW(root, keyPath.c_str(), nullptr, flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t))
    {
        return {};
    }

    std::wstring buf(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, keyPath.c_str(), nullptr, flags, nullptr, buf.data(), &bytes) != ERROR_SUCCESS)
        return {};

    while (!buf.empty() && buf.back() == L'\0')
        buf.pop_back();
    return buf;
}

inline bool RunShellProcessWait(const std::wstring& exePath, const std::wstring& params, bool runAsAdmin, DWORD& exitCode)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = runAsAdmin ? L"runas" : nullptr;
    sei.lpFile = exePath.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOW;

    if (!ShellExecuteExW(&sei))
    {
        exitCode = GetLastError();
        return false;
    }

    if (sei.hProcess)
    {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
    }
    else
    {
        exitCode = 0;
    }
    return true;
}

inline bool FileExists(const std::wstring& path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool DirExists(const std::wstring& path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::wstring FormatWin32Error(DWORD err)
{
    wchar_t* msg = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&msg),
        0,
        nullptr);
    std::wstring out = (len > 0 && msg) ? std::wstring(msg, len) : std::wstring(L"Error code ") + std::to_wstring(err);
    if (msg)
        LocalFree(msg);
    return out;
}

inline bool RunProcessSilent(const std::wstring& cmdLine, DWORD& exitCode)
{
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        exitCode = GetLastError();
        return false;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

inline bool GrantAppContainerReadAccess(const std::wstring& folderPath)
{
    PSID appPkgSid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &appPkgSid))
        return false;

    PACL oldDacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD res = GetNamedSecurityInfoW(
        folderPath.c_str(),
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION,
        nullptr,
        nullptr,
        &oldDacl,
        nullptr,
        &sd);

    if (res == ERROR_SUCCESS)
    {
        EXPLICIT_ACCESSW ea{};
        ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = static_cast<LPWSTR>(appPkgSid);

        PACL newDacl = nullptr;
        res = SetEntriesInAclW(1, &ea, oldDacl, &newDacl);
        if (res == ERROR_SUCCESS && newDacl)
        {
            res = SetNamedSecurityInfoW(
                const_cast<LPWSTR>(folderPath.c_str()),
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION,
                nullptr,
                nullptr,
                newDacl,
                nullptr);
            LocalFree(newDacl);
        }
        if (sd)
            LocalFree(sd);
    }

    LocalFree(appPkgSid);
    return res == ERROR_SUCCESS;
}

inline bool RegKeyExists(HKEY root, const std::wstring& subKey)
{
    HKEY key = nullptr;
    const LONG res = RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &key);
    if (res == ERROR_SUCCESS)
    {
        RegCloseKey(key);
        return true;
    }
    return false;
}

inline void DeleteShellExIfOwned(HKEY root, const std::wstring& shellExKey, const wchar_t* expectedClsid)
{
    wchar_t buf[128]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, shellExKey.c_str(), nullptr, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buf, &size) == ERROR_SUCCESS)
    {
        if (_wcsicmp(buf, expectedClsid) == 0)
            RegDeleteTreeW(root, shellExKey.c_str());
    }
}

inline void DeleteRegValueWow64(HKEY root, const wchar_t* subKey, const wchar_t* valueName)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_WRITE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, valueName);
        RegCloseKey(key);
    }
}

inline void UnregisterCrmVideoStackScope(HKEY root, const std::wstring& sysDir, const std::wstring& dllDir, bool perUser)
{
    if (!dllDir.empty())
    {
        for (const wchar_t* dllName : {kMediaSourceDllName, kVideoDecoderDllName})
        {
            const std::wstring full = dllDir + L"\\" + dllName;
            if (FileExists(full))
            {
                const std::wstring regCmd = std::wstring(L"\"") + sysDir + L"\\regsvr32.exe\" /u /s" +
                    (perUser ? L" /n /i:user" : L"") + L" \"" + full + L"\"";
                DWORD unused = 0;
                RunProcessSilent(regCmd, unused);
            }
        }
    }

    DeleteRegValueWow64(
        root, L"SOFTWARE\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\.crm", kClsidCrmByteStreamHandlerStr);
    DeleteRegValueWow64(
        root,
        L"SOFTWARE\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\video/x-canon-crm",
        kClsidCrmByteStreamHandlerStr);

    RegDeleteTreeW(root, (std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCrmByteStreamHandlerStr).c_str());
    RegDeleteTreeW(root, (std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCrmVideoDecoderMftStr).c_str());
    RegDeleteTreeW(
        root,
        L"SOFTWARE\\Classes\\MediaFoundation\\Transforms\\Categories\\d6c02d4b-6833-45b4-971a-05a4b04bab91\\e7a3c519-2b48-4d91-a0e2-8c31f954b217");
    RegDeleteTreeW(
        root,
        L"SOFTWARE\\Classes\\MediaFoundation\\Transforms\\e7a3c519-2b48-4d91-a0e2-8c31f954b217");
}

inline void UnregisterCrmShellScope(HKEY root, const std::wstring& sysDir, const std::wstring& registeredDll, bool perUser)
{
    std::wstring dllDir;
    if (!registeredDll.empty())
    {
        const size_t slash = registeredDll.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dllDir = registeredDll.substr(0, slash);
        if (FileExists(registeredDll))
        {
            const std::wstring regCmd = std::wstring(L"\"") + sysDir + L"\\regsvr32.exe\" /u /s" +
                (perUser ? L" /n /i:user" : L"") + L" \"" + registeredDll + L"\"";
            DWORD unused = 0;
            RunProcessSilent(regCmd, unused);
        }
    }
    if (dllDir.empty())
        dllDir = perUser ? GetPerUserInstallDir() : GetProgramFilesInstallDir();

    UnregisterCrmVideoStackScope(root, sysDir, dllDir, perUser);

    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx = std::wstring(L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    DeleteShellExIfOwned(root, extShellEx, kClsidCRMThumbnailProviderStr);
    DeleteShellExIfOwned(root, assocShellEx, kClsidCRMThumbnailProviderStr);
    DeleteShellExIfOwned(
        root,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\PropertySystem\\PropertyHandlers\\.crm",
        kClsidCRMPropertyHandlerStr);

    for (const wchar_t* propVal : {L"PreviewDetails", L"FullDetails", L"InfoTip", L"ExtendedTileInfo"})
        DeleteRegValueWow64(root, L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm", propVal);

    DeleteRegValueWow64(
        root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved", kClsidCRMThumbnailProviderStr);
    DeleteRegValueWow64(
        root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved", kClsidCRMPropertyHandlerStr);

    RegDeleteTreeW(root, (std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMThumbnailProviderStr).c_str());
    RegDeleteTreeW(root, (std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMPropertyHandlerStr).c_str());
}

inline void UnregisterUninstallEntry(HKEY regRoot)
{
    RegDeleteTreeW(regRoot, kUninstallSubKey);
}

inline bool ReplaceLockedFileStep(const std::wstring& dst, DWORD err, DWORD& outErr);

inline void CleanupLegacyFilesInPlace(const std::wstring& dir)
{
    if (!DirExists(dir))
        return;

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*.old.*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            DeleteFileW((dir + L"\\" + ffd.cFileName).c_str());
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

// Removes all previous files and subdirectories under dir before a fresh install,
// renaming any currently Explorer-locked DLLs to *.old.* for cleanup on reboot.
inline void CleanInstallDirectoryLockSafe(const std::wstring& dir, const std::wstring& skipFilePath = L"")
{
    if (!DirExists(dir))
        return;

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*").c_str(), &ffd);
    if (hFind != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0)
                continue;

            const std::wstring full = dir + L"\\" + ffd.cFileName;
            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                CleanInstallDirectoryLockSafe(full, skipFilePath);
                RemoveDirectoryW(full.c_str());
            }
            else
            {
                if (!skipFilePath.empty() && _wcsicmp(full.c_str(), skipFilePath.c_str()) == 0)
                    continue;

                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(full.c_str()))
                {
                    const DWORD err = GetLastError();
                    const std::wstring name(ffd.cFileName);
                    if (name.find(L".old.") != std::wstring::npos)
                    {
                        MoveFileExW(full.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
                    }
                    else
                    {
                        DWORD ignoredErr = 0;
                        if (!ReplaceLockedFileStep(full, err, ignoredErr))
                            MoveFileExW(full.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
                    }
                }
            }
        } while (FindNextFileW(hFind, &ffd));
        FindClose(hFind);
    }
}

inline bool ReplaceLockedFileStep(const std::wstring& dst, DWORD err, DWORD& outErr)
{
    if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED)
    {
        outErr = err;
        return false;
    }

    static std::atomic<uint64_t> oldSeq{0};
    const uint64_t seq = ++oldSeq;
    const std::wstring oldDst = dst + L".old." + std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(seq);
    if (MoveFileExW(dst.c_str(), oldDst.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        MoveFileExW(oldDst.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        return true;
    }
    outErr = GetLastError();
    return false;
}

inline bool CopyFileLockSafe(const std::wstring& src, const std::wstring& dst, DWORD& outErr)
{
    outErr = ERROR_SUCCESS;
    if (CopyFileW(src.c_str(), dst.c_str(), FALSE))
        return true;

    const DWORD err = GetLastError();
    if (ReplaceLockedFileStep(dst, err, outErr))
    {
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE))
            return true;
        outErr = GetLastError();
    }
    return false;
}

inline bool WriteBytesLockSafe(const void* data, DWORD size, const std::wstring& dst, DWORD& outErr)
{
    auto writeOnce = [&]() -> bool {
        HANDLE h = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        DWORD total = 0;
        const BYTE* p = static_cast<const BYTE*>(data);
        while (total < size)
        {
            DWORD written = 0;
            if (!WriteFile(h, p + total, size - total, &written, nullptr))
            {
                const DWORD err = GetLastError();
                CloseHandle(h);
                SetLastError(err);
                return false;
            }
            total += written;
        }
        CloseHandle(h);
        return true;
    };

    outErr = ERROR_SUCCESS;
    if (writeOnce())
        return true;

    const DWORD err = GetLastError();
    if (ReplaceLockedFileStep(dst, err, outErr))
    {
        if (writeOnce())
            return true;
        outErr = GetLastError();
    }
    return false;
}
} // namespace crmsetup
