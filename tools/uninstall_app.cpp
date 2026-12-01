#include "UninstallCore.h"
#include "../src/Version.h"

namespace
{
#if defined(_M_ARM64)
inline constexpr wchar_t kUninstallArchLabel[] = L"ARM64";
#else
inline constexpr wchar_t kUninstallArchLabel[] = L"x64";
#endif
} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool quiet = false;
    bool currentUserOnly = false;
    bool forceAllUsers = false;
    bool autoUninstall = false;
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
            else if (_wcsicmp(argv[i], L"--allusers") == 0 || _wcsicmp(argv[i], L"/ALLUSERS") == 0)
                forceAllUsers = true;
            else if (_wcsicmp(argv[i], L"--auto-uninstall") == 0)
                autoUninstall = true;
        }
        LocalFree(argv);
    }

    const bool currentlyElevated = crmsetup::IsProcessElevated();
    const crmsetup::InstalledScopesInfo installed = crmsetup::DetectInstalledScopes();
    const std::wstring selfPath = crmsetup::GetExecutablePath();

    auto relaunchElevated = [&](bool quietMode, bool autoStart, bool allUsersMode) -> int {
        if (selfPath.empty())
            return 1;
        std::wstring args;
        if (quietMode)
            args += L"/quiet";
        if (allUsersMode)
        {
            if (!args.empty())
                args += L" ";
            args += L"--allusers";
        }
        else if (currentUserOnly)
        {
            if (!args.empty())
                args += L" ";
            args += L"--currentuser";
        }
        if (autoStart)
        {
            if (!args.empty())
                args += L" ";
            args += L"--auto-uninstall";
        }
        DWORD elevExit = 1;
        if (!crmsetup::RunShellProcessWait(selfPath, args, true, elevExit))
        {
            if (!quietMode)
            {
                MessageBoxW(
                    nullptr,
                    crmsetup::L(
                        L"Administrator privileges are required to uninstall the system-wide installation.",
                        L"Für die systemweite Deinstallation sind Administratorrechte erforderlich."),
                    crmsetup::kAppTitle,
                    MB_OK | MB_ICONWARNING);
            }
            return 1;
        }
        return static_cast<int>(elevExit);
    };

    if (quiet)
    {
        const bool wantAllUsers = !currentUserOnly && (forceAllUsers || installed.hasSystemInstall);
        if (wantAllUsers && !currentlyElevated)
        {
            const int rc = relaunchElevated(true, false, true);
            CoUninitialize();
            return rc;
        }
        bool ok = false;
        std::wstring unusedTitle;
        std::wstring unusedBody;
        crmsetup::RunCodecUninstallWork(installed, wantAllUsers, selfPath, nullptr, ok, unusedTitle, unusedBody);
        CoUninitialize();
        return ok ? 0 : 1;
    }

    const std::wstring scopeSummary = crmsetup::BuildUninstallScopeSummary(installed, currentUserOnly);
    const bool initialAllUsers =
        currentUserOnly ? false : (forceAllUsers ? true : (installed.hasSystemInstall && (currentlyElevated || !installed.hasUserInstall)));

    bool needsElevation = false;
    bool chosenAllUsers = initialAllUsers;
    const int exitCode = crmsetup::RunUninstallWizardWindow(
        hInstance,
        currentlyElevated,
        !currentUserOnly && installed.hasUserInstall,
        !currentUserOnly && installed.hasSystemInstall,
        initialAllUsers,
        autoUninstall,
        installed.userDir,
        installed.adminDir,
        scopeSummary,
        CRM_VER_STR_W,
        kUninstallArchLabel,
        [&](bool removeAllUsers) {
            if (currentUserOnly || !removeAllUsers)
                return false;
            return installed.hasSystemInstall && !currentlyElevated;
        },
        [&](bool removeAllUsers,
            const crmsetup::ProgressReporter& progress,
            bool& outSuccess,
            std::wstring& outTitle,
            std::wstring& outBody) {
            crmsetup::RunCodecUninstallWork(
                installed, removeAllUsers && !currentUserOnly, selfPath, &progress, outSuccess, outTitle, outBody);
        },
        needsElevation,
        chosenAllUsers);

    if (needsElevation)
    {
        const int rc = relaunchElevated(false, true, chosenAllUsers);
        CoUninitialize();
        return rc;
    }

    CoUninitialize();
    return exitCode;
}
