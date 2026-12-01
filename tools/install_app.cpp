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

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const std::wstring exeDir = crmsetup::GetExecutableDir();
    const std::wstring srcDir = ResolveSourceDir(exeDir);

    const int exitCode = crmsetup::RunCodecSetupApp(
        hInstance,
        [&](std::wstring& outErr) {
            if (srcDir.empty() ||
                !crmsetup::FileExists(srcDir + L"\\" + crmsetup::kMediaSourceDllName) ||
                !crmsetup::FileExists(srcDir + L"\\" + crmsetup::kVideoDecoderDllName) ||
                !crmsetup::FileExists(srcDir + L"\\libraw.dll"))
            {
                outErr = crmsetup::L(
                    L"Required codec files (CRMThumbnailProvider.dll, CRMMediaSource.dll, CRMVideoDecoder.dll, or libraw.dll) were not found in the package folder.\n"
                    L"Please extract the complete release ZIP before running Install.exe.",
                    L"Erforderliche Codec-Dateien (CRMThumbnailProvider.dll, CRMMediaSource.dll, CRMVideoDecoder.dll oder libraw.dll) wurden im Paketordner nicht gefunden.\n"
                    L"Bitte entpacken Sie zuerst das vollständige Release-ZIP vor dem Start von Install.exe.");
                return false;
            }
            return true;
        },
        [&](const std::wstring& targetDir,
            const crmsetup::ProgressReporter* progress,
            uint64_t& outWrittenBytes,
            std::wstring& outErr) {
            outWrittenBytes = 0;
            if (progress)
                progress->Report(42, crmsetup::L(L"Cleaning target folder...", L"Zielordner wird bereinigt..."));

            if (_wcsicmp(srcDir.c_str(), targetDir.c_str()) != 0)
                crmsetup::CleanInstallDirectoryLockSafe(targetDir);
            else
                crmsetup::CleanupLegacyFilesInPlace(targetDir);

            const wchar_t* requiredFiles[] = {
                crmsetup::kMainDllName,
                crmsetup::kMediaSourceDllName,
                crmsetup::kVideoDecoderDllName,
                L"libraw.dll"};
            for (const wchar_t* name : requiredFiles)
            {
                if (progress)
                {
                    progress->Report(
                        52,
                        std::wstring(crmsetup::L(L"Copying ", L"Kopiere ")) + name + L"...");
                }
                const std::wstring src = srcDir + L"\\" + name;
                const std::wstring dst = targetDir + L"\\" + name;
                DWORD copyErr = ERROR_SUCCESS;
                if (!crmsetup::CopyFileLockSafe(src, dst, copyErr))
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
                    outErr =
                        std::wstring(crmsetup::L(L"Failed to copy ", L"Fehler beim Kopieren von ")) +
                        name +
                        crmsetup::L(L" to:\n", L" nach:\n") +
                        dst + L"\n\n" + crmsetup::FormatWin32Error(copyErr) + hint;
                    return false;
                }
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fad))
                    outWrittenBytes += (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
            }

            if (progress)
                progress->Report(68, crmsetup::L(L"Copying tools & notices...", L"Werkzeuge & Hinweise werden kopiert..."));

            const wchar_t* optionalFiles[] = {
                L"vcomp140.dll",
                L"crm_probe.exe",
                L"Uninstall.exe",
                L"README.md",
                L"LICENSE",
                L"THIRD_PARTY_NOTICES.md",
                L"LICENSE.LGPL.LibRaw.txt",
                L"LICENSE.CDDL.LibRaw.txt",
                L"COPYRIGHT.LibRaw.txt"};
            for (const wchar_t* name : optionalFiles)
            {
                const std::wstring src = crmsetup::FileExists(srcDir + L"\\" + name)
                    ? (srcDir + L"\\" + name)
                    : (exeDir + L"\\" + name);
                if (crmsetup::FileExists(src))
                {
                    const std::wstring dst = targetDir + L"\\" + name;
                    DWORD ignoredErr = 0;
                    if (crmsetup::CopyFileLockSafe(src, dst, ignoredErr))
                    {
                        WIN32_FILE_ATTRIBUTE_DATA fad{};
                        if (GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fad))
                            outWrittenBytes += (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                    }
                }
            }

            if (progress)
                progress->Report(78, crmsetup::L(L"Copying helper scripts...", L"Hilfsskripte werden kopiert..."));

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
            return true;
        });

    CoUninitialize();
    return exitCode;
}
