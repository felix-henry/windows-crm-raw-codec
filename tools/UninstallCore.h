#pragma once

#include "SetupCommon.h"
#include "SetupUi.h"
#include <shlobj.h>

namespace crmsetup
{
struct CleanupResult
{
    bool otherFilesScheduledForReboot = false;
    std::wstring deferredSelfDir;
};

inline void RemoveDirectoryContentsOrSchedule(
    const std::wstring& dir,
    const std::wstring& selfExePath,
    CleanupResult& result)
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
                RemoveDirectoryContentsOrSchedule(full, selfExePath, result);
            }
            else
            {
                bool deleted = DeleteFileW(full.c_str()) != FALSE;
                for (int attempt = 0; !deleted && attempt < 4; ++attempt)
                {
                    // Short retry absorbs transient Windows Defender / Explorer handle releases.
                    const DWORD err = GetLastError();
                    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                    {
                        deleted = true;
                        break;
                    }
                    Sleep(150);
                    deleted = DeleteFileW(full.c_str()) != FALSE;
                }
                if (!deleted)
                {
                    if (!selfExePath.empty() && _wcsicmp(full.c_str(), selfExePath.c_str()) == 0)
                        result.deferredSelfDir = dir;
                    else
                        result.otherFilesScheduledForReboot = true;
                    MoveFileExW(full.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
                }
            }
        } while (FindNextFileW(hFind, &ffd));
        FindClose(hFind);
    }

    if (!RemoveDirectoryW(dir.c_str()))
        MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

struct InstalledScopesInfo
{
    std::wstring userDir;
    std::wstring adminDir;
    std::wstring hkcuDll;
    std::wstring hklmDll;
    bool hasUserInstall = false;
    bool hasSystemInstall = false;
    std::wstring userVersion;
    std::wstring systemVersion;
};

inline std::wstring ReadInstalledDisplayVersion(HKEY regRoot)
{
    wchar_t buf[64]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(
            regRoot,
            kUninstallSubKey,
            L"DisplayVersion",
            RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
            nullptr,
            buf,
            &size) == ERROR_SUCCESS &&
        buf[0] != L'\0')
    {
        return buf;
    }
    return {};
}

inline DWORD ReadCrmCodecDword(HKEY regRoot, const wchar_t* valueName, DWORD defaultValue)
{
    DWORD value = defaultValue;
    DWORD size = sizeof(value);
    if (RegGetValueW(
            regRoot,
            L"SOFTWARE\\CRMCodec",
            valueName,
            RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY,
            nullptr,
            &value,
            &size) == ERROR_SUCCESS)
    {
        return value;
    }
    return defaultValue;
}

inline bool ReadThumbnailLutSetting(HKEY regRoot, bool defaultValue = false)
{
    return ReadCrmCodecDword(regRoot, L"ThumbnailMode", defaultValue ? 0u : 2u) == 0u;
}

inline bool ReadVideoLutSetting(HKEY regRoot, bool defaultValue = false)
{
    return ReadCrmCodecDword(regRoot, L"LogLutMode", defaultValue ? 1u : 0u) == 1u;
}

inline bool ReadThumbnailsOnlySetting(HKEY regRoot, bool defaultValue = false)
{
    return ReadCrmCodecDword(regRoot, L"ThumbnailsOnly", defaultValue ? 1u : 0u) != 0u;
}

inline InstalledScopesInfo DetectInstalledScopes()
{
    InstalledScopesInfo info;
    info.userDir = GetPerUserInstallDir();
    info.adminDir = GetProgramFilesInstallDir();
    info.hkcuDll = ReadRegisteredDllPath(HKEY_CURRENT_USER);
    info.hklmDll = ReadRegisteredDllPath(HKEY_LOCAL_MACHINE);
    info.hasUserInstall =
        !info.hkcuDll.empty() ||
        FileExists(info.userDir + L"\\" + kMainDllName) ||
        RegKeyExists(HKEY_CURRENT_USER, kUninstallSubKey);
    info.hasSystemInstall =
        !info.hklmDll.empty() ||
        FileExists(info.adminDir + L"\\" + kMainDllName) ||
        RegKeyExists(HKEY_LOCAL_MACHINE, kUninstallSubKey);
    if (info.hasUserInstall)
        info.userVersion = ReadInstalledDisplayVersion(HKEY_CURRENT_USER);
    if (info.hasSystemInstall)
        info.systemVersion = ReadInstalledDisplayVersion(HKEY_LOCAL_MACHINE);
    return info;
}

inline std::wstring BuildInstalledStatusSummary(const InstalledScopesInfo& info)
{
    if (info.hasUserInstall && info.hasSystemInstall)
    {
        return L(L"Installed: User & All Users", L"Bereits installiert: Benutzer & Systemweit");
    }
    if (info.hasSystemInstall)
    {
        std::wstring s = L(L"Installed: All Users", L"Bereits installiert: Systemweit");
        if (!info.systemVersion.empty())
            s += L" (v" + info.systemVersion + L")";
        return s;
    }
    if (info.hasUserInstall)
    {
        std::wstring s = L(L"Installed: Per-User", L"Bereits installiert: Benutzer");
        if (!info.userVersion.empty())
            s += L" (v" + info.userVersion + L")";
        return s;
    }
    return {};
}

inline std::wstring BuildUninstallScopeSummary(const InstalledScopesInfo& info, bool currentUserOnly)
{
    std::wstring summary;
    if (info.hasUserInstall)
        summary += std::wstring(L(L"• Per-User: ", L"• Benutzer-Installation: ")) + info.userDir + L"\n";
    if (!currentUserOnly && info.hasSystemInstall)
        summary += std::wstring(L(L"• All Users (Admin): ", L"• Systemweit (Admin): ")) + info.adminDir + L"\n";
    if (summary.empty())
    {
        return L(
            L"No active CRM Codec folder was detected; running cleanup will clear any leftover registry entries.",
            L"Kein aktiver CRM-Codec-Ordner erkannt; die Bereinigung entfernt eventuell verbliebene Registry-Reste.");
    }
    if (summary.back() == L'\n')
        summary.pop_back();
    return summary;
}

inline void RunCodecUninstallWork(
    const InstalledScopesInfo& info,
    bool removeAllUsers,
    const std::wstring& selfPath,
    const ProgressReporter* progress,
    bool& outSuccess,
    std::wstring& outTitle,
    std::wstring& outBody)
{
    const std::wstring sysDir = GetSystemDirectoryPath();
    CleanupResult cleanup;

    auto unregisterScope = [&](HKEY root, const std::wstring& registeredDll, const std::wstring& folder, bool perUser) {
        std::wstring dllPath = registeredDll;
        if (dllPath.empty())
        {
            const std::wstring fallback = folder + L"\\" + kMainDllName;
            if (FileExists(fallback))
                dllPath = fallback;
        }
        UnregisterCrmShellScope(root, sysDir, dllPath, perUser);
        UnregisterUninstallEntry(root);
        RemoveDirectoryContentsOrSchedule(folder, selfPath, cleanup);
    };

    if (progress)
        progress->Report(28, L(L"Removing per-user registration...", L"Benutzer-Registrierung wird entfernt..."));
    unregisterScope(HKEY_CURRENT_USER, info.hkcuDll, info.userDir, true);

    if (removeAllUsers && IsProcessElevated())
    {
        if (progress)
            progress->Report(62, L(L"Removing system-wide registration...", L"Systemweite Registrierung wird entfernt..."));
        unregisterScope(HKEY_LOCAL_MACHINE, info.hklmDll, info.adminDir, false);
    }

    if (progress)
        progress->Report(88, L(L"Refreshing Windows Explorer shell cache...", L"Windows-Explorer-Cache wird aktualisiert..."));
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (progress)
        progress->Report(100, L(L"Completed", L"Abgeschlossen"));

    outSuccess = true;
    outTitle = L(L"Uninstall complete", L"Deinstallation abgeschlossen");
    outBody = cleanup.otherFilesScheduledForReboot
        ? L(
              L"Canon CRM Cinema RAW Light Codec has been unregistered.\n"
              L"Some in-use DLL files are scheduled for automatic removal on the next Windows restart.",
              L"Canon CRM Cinema RAW Light Codec wurde deregistriert.\n"
              L"Einige geöffnete DLL-Dateien werden beim nächsten Windows-Neustart automatisch entfernt.")
        : L(
              L"Canon CRM Cinema RAW Light Codec has been completely removed.",
              L"Canon CRM Cinema RAW Light Codec wurde vollständig entfernt.");
}
} // namespace crmsetup
