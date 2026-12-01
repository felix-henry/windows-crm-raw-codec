#include "SetupCommon.h"
#include <shlobj.h>

namespace
{
struct CleanupResult
{
    bool otherFilesScheduledForReboot = false;
    std::wstring deferredSelfDir;
};

void RemoveDirectoryContentsOrSchedule(
    const std::wstring& dir,
    const std::wstring& selfExePath,
    CleanupResult& result)
{
    if (!crmsetup::DirExists(dir))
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
            else if (!DeleteFileW(full.c_str()))
            {
                if (!selfExePath.empty() && _wcsicmp(full.c_str(), selfExePath.c_str()) == 0)
                    result.deferredSelfDir = dir;
                else
                    result.otherFilesScheduledForReboot = true;
                MoveFileExW(full.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            }
        } while (FindNextFileW(hFind, &ffd));
        FindClose(hFind);
    }

    if (!RemoveDirectoryW(dir.c_str()))
        MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool quiet = false;
    bool currentUserOnly = false;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc))
    {
        for (int i = 1; i < argc; ++i)
        {
            if (_wcsicmp(argv[i], L"/quiet") == 0 || _wcsicmp(argv[i], L"--quiet") == 0 ||
                _wcsicmp(argv[i], L"/SILENT") == 0 || _wcsicmp(argv[i], L"/VERYSILENT") == 0)
                quiet = true;
            else if (_wcsicmp(argv[i], L"--currentuser") == 0 || _wcsicmp(argv[i], L"/CURRENTUSER") == 0)
                currentUserOnly = true;
        }
        LocalFree(argv);
    }

    if (!quiet)
    {
        const int answer = MessageBoxW(
            nullptr,
            crmsetup::L(
                L"Do you really want to uninstall the Canon CRM Cinema RAW Light Codec?",
                L"Möchten Sie den Canon CRM Cinema RAW Light Codec wirklich vollständig deinstallieren?"),
            crmsetup::kAppTitle,
            MB_YESNO | MB_ICONQUESTION);
        if (answer != IDYES)
        {
            CoUninitialize();
            return 0;
        }
    }

    const std::wstring adminDir = crmsetup::GetProgramFilesInstallDir();
    const std::wstring userDir = crmsetup::GetPerUserInstallDir();
    const std::wstring hklmDll = crmsetup::ReadRegisteredDllPath(HKEY_LOCAL_MACHINE);
    const std::wstring hkcuDll = crmsetup::ReadRegisteredDllPath(HKEY_CURRENT_USER);
    const bool hasSystemInstall =
        !hklmDll.empty() ||
        crmsetup::DirExists(adminDir) ||
        crmsetup::RegKeyExists(HKEY_LOCAL_MACHINE, crmsetup::kUninstallSubKey);

    const std::wstring selfPath = crmsetup::GetExecutablePath();

    if (!currentUserOnly && hasSystemInstall && !crmsetup::IsProcessElevated())
    {
        if (selfPath.empty())
        {
            CoUninitialize();
            return 1;
        }
        DWORD elevExit = 0;
        if (!crmsetup::RunShellProcessWait(selfPath, quiet ? L"/quiet" : L"", true, elevExit))
        {
            if (!quiet)
            {
                MessageBoxW(
                    nullptr,
                    crmsetup::L(
                        L"Administrator privileges are required to uninstall the system-wide installation.",
                        L"Für die systemweite Deinstallation sind Administratorrechte erforderlich."),
                    crmsetup::kAppTitle,
                    MB_OK | MB_ICONWARNING);
            }
            CoUninitialize();
            return 1;
        }
        CoUninitialize();
        return static_cast<int>(elevExit);
    }

    const std::wstring sysDir = crmsetup::GetSystemDirectoryPath();
    CleanupResult cleanup;

    auto unregisterScope = [&](HKEY root, const std::wstring& registeredDll, const std::wstring& folder, bool perUser) {
        std::wstring dllPath = registeredDll;
        if (dllPath.empty())
        {
            const std::wstring fallback = folder + L"\\" + crmsetup::kMainDllName;
            if (crmsetup::FileExists(fallback))
                dllPath = fallback;
        }
        crmsetup::UnregisterCrmShellScope(root, sysDir, dllPath, perUser);
        crmsetup::UnregisterUninstallEntry(root);
        RemoveDirectoryContentsOrSchedule(folder, selfPath, cleanup);
    };

    unregisterScope(HKEY_CURRENT_USER, hkcuDll, userDir, true);
    if (!currentUserOnly && crmsetup::IsProcessElevated())
        unregisterScope(HKEY_LOCAL_MACHINE, hklmDll, adminDir, false);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (!quiet)
    {
        MessageBoxW(
            nullptr,
            cleanup.otherFilesScheduledForReboot
                ? crmsetup::L(
                      L"Canon CRM Cinema RAW Light Codec has been unregistered.\n"
                      L"Some in-use DLL files are scheduled for automatic removal on the next Windows restart.",
                      L"Canon CRM Cinema RAW Light Codec wurde deregistriert.\n"
                      L"Einige geöffnete DLL-Dateien werden beim nächsten Windows-Neustart automatisch entfernt.")
                : crmsetup::L(
                      L"Canon CRM Cinema RAW Light Codec has been completely removed.",
                      L"Canon CRM Cinema RAW Light Codec wurde vollständig entfernt."),
            crmsetup::kAppTitle,
            MB_OK | MB_ICONINFORMATION);
    }

    CoUninitialize();
    return 0;
}
