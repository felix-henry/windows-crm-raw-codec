#include "InstallCore.h"

namespace
{
std::wstring ResolveSourceDir(const std::wstring& exeDir)
{
    if (crmsetup::FileExists(exeDir + L"\\" + crmsetup::kMainDllName))
        return exeDir;
    if (crmsetup::FileExists(exeDir + L"\\bin\\" + crmsetup::kMainDllName))
        return exeDir + L"\\bin";
    return {};
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool quiet = false;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc))
    {
        for (int i = 1; i < argc; ++i)
        {
            if (_wcsicmp(argv[i], L"/quiet") == 0 || _wcsicmp(argv[i], L"--quiet") == 0 ||
                _wcsicmp(argv[i], L"/SILENT") == 0 || _wcsicmp(argv[i], L"/VERYSILENT") == 0)
            {
                quiet = true;
            }
        }
        LocalFree(argv);
    }

    if (!crmsetup::CheckHostArchitecture(quiet))
    {
        CoUninitialize();
        return 1;
    }

    const std::wstring exeDir = crmsetup::GetExecutableDir();
    const std::wstring srcDir = ResolveSourceDir(exeDir);
    if (srcDir.empty() || !crmsetup::FileExists(srcDir + L"\\libraw.dll"))
    {
        if (!quiet)
        {
            MessageBoxW(
                nullptr,
                crmsetup::L(
                    L"CRMThumbnailProvider.dll or libraw.dll was not found in the package folder.\n"
                    L"Please extract the complete release ZIP before running Install.exe.",
                    L"CRMThumbnailProvider.dll oder libraw.dll wurde im Paketordner nicht gefunden.\n"
                    L"Bitte entpacken Sie zuerst das vollständige Release-ZIP vor dem Start von Install.exe."),
                crmsetup::kAppTitle,
                MB_OK | MB_ICONERROR);
        }
        CoUninitialize();
        return 1;
    }

    const bool isAdmin = crmsetup::IsProcessElevated();
    if (!crmsetup::EnsureVCRedistReady(!isAdmin, quiet))
    {
        CoUninitialize();
        return 1;
    }

    const std::wstring targetDir = isAdmin ? crmsetup::GetProgramFilesInstallDir() : crmsetup::GetPerUserInstallDir();
    const int dirRes = crmsetup::EnsureDirRecursive(targetDir);
    if (dirRes != ERROR_SUCCESS && dirRes != ERROR_ALREADY_EXISTS && dirRes != ERROR_FILE_EXISTS)
    {
        if (!quiet)
        {
            const std::wstring msg = std::wstring(crmsetup::L(
                L"Could not create installation directory:\n",
                L"Installationsordner konnte nicht erstellt werden:\n")) +
                targetDir + L"\n\n" + crmsetup::FormatWin32Error(static_cast<DWORD>(dirRes));
            MessageBoxW(nullptr, msg.c_str(), crmsetup::kAppTitle, MB_OK | MB_ICONERROR);
        }
        CoUninitialize();
        return 1;
    }

    if (_wcsicmp(srcDir.c_str(), targetDir.c_str()) != 0)
        crmsetup::CleanInstallDirectoryLockSafe(targetDir);
    else
        crmsetup::CleanupLegacyFilesInPlace(targetDir);

    uint64_t totalBytes = 0;
    const wchar_t* requiredFiles[] = {crmsetup::kMainDllName, L"libraw.dll"};
    for (const wchar_t* name : requiredFiles)
    {
        const std::wstring src = srcDir + L"\\" + name;
        const std::wstring dst = targetDir + L"\\" + name;
        DWORD copyErr = ERROR_SUCCESS;
        if (!crmsetup::CopyFileLockSafe(src, dst, copyErr))
        {
            if (!quiet)
            {
                std::wstring hint;
                if (copyErr == ERROR_SHARING_VIOLATION || copyErr == ERROR_ACCESS_DENIED)
                {
                    hint = crmsetup::L(
                        L"\n\nHint: The file may currently be locked by Windows Explorer. "
                        L"Please close Explorer windows (or sign out briefly) and try again.",
                        L"\n\nHinweis: Die Datei ist eventuell noch vom Windows Explorer gesperrt. "
                        L"Bitte Explorer-Fenster schließen (oder kurz abmelden) und erneut versuchen.");
                }
                const std::wstring msg =
                    std::wstring(crmsetup::L(L"Failed to copy ", L"Fehler beim Kopieren von ")) +
                    name +
                    crmsetup::L(L" to:\n", L" nach:\n") +
                    dst + L"\n\n" + crmsetup::FormatWin32Error(copyErr) + hint;
                MessageBoxW(nullptr, msg.c_str(), crmsetup::kAppTitle, MB_OK | MB_ICONERROR);
            }
            CoUninitialize();
            return 1;
        }
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fad))
            totalBytes += (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    }

    const wchar_t* optionalFiles[] = {
        L"vcomp140.dll",
        L"crm_probe.exe",
        L"test_thumb.exe",
        L"Uninstall.exe",
        L"README.md",
        L"LICENSE",
        L"THIRD_PARTY_NOTICES.md",
        L"LICENSE.LGPL.LibRaw.txt",
        L"LICENSE.CDDL.LibRaw.txt",
        L"COPYRIGHT.LibRaw.txt"};
    for (const wchar_t* name : optionalFiles)
    {
        const std::wstring src = crmsetup::FileExists(srcDir + L"\\" + name) ? (srcDir + L"\\" + name) : (exeDir + L"\\" + name);
        if (crmsetup::FileExists(src))
        {
            const std::wstring dst = targetDir + L"\\" + name;
            DWORD ignoredErr = 0;
            if (crmsetup::CopyFileLockSafe(src, dst, ignoredErr))
            {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fad))
                    totalBytes += (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
            }
        }
    }

    const std::wstring targetScriptsDir = targetDir + L"\\scripts";
    crmsetup::EnsureDirRecursive(targetScriptsDir);
    const wchar_t* scriptFiles[] = {L"install.ps1", L"uninstall.ps1", L"update.ps1"};
    for (const wchar_t* scriptName : scriptFiles)
    {
        const std::wstring rel = std::wstring(L"\\scripts\\") + scriptName;
        const std::wstring src = crmsetup::FileExists(srcDir + rel) ? (srcDir + rel) : (exeDir + rel);
        if (crmsetup::FileExists(src))
        {
            DWORD ignoredErr = 0;
            crmsetup::CopyFileLockSafe(src, targetScriptsDir + L"\\" + scriptName, ignoredErr);
        }
    }

    const bool done = crmsetup::FinalizeCodecInstall(targetDir, isAdmin, quiet, totalBytes);
    CoUninitialize();
    return done ? 0 : 1;
}
