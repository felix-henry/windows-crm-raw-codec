#pragma once

#include "SetupCommon.h"
#include "SetupUi.h"
#include "UninstallCore.h"
#include "../src/Version.h"
#include <urlmon.h>

namespace crmsetup
{
#if defined(_M_ARM64)
inline constexpr wchar_t kVcRegSubKey[] = L"SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\ARM64";
inline constexpr wchar_t kVcDownloadUrl[] = L"https://aka.ms/vs/17/release/vc_redist.arm64.exe";
inline constexpr wchar_t kVcTempFileName[] = L"vc_redist.arm64.exe";
inline constexpr wchar_t kArchLabel[] = L"ARM64";
inline constexpr bool kBinaryIsArm64 = true;
#else
inline constexpr wchar_t kVcRegSubKey[] = L"SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x64";
inline constexpr wchar_t kVcDownloadUrl[] = L"https://aka.ms/vs/17/release/vc_redist.x64.exe";
inline constexpr wchar_t kVcTempFileName[] = L"vc_redist.x64.exe";
inline constexpr wchar_t kArchLabel[] = L"x64";
inline constexpr bool kBinaryIsArm64 = false;
#endif

inline bool CheckHostArchitecture(bool quiet)
{
    bool hostIsArm64 = false;
    bool known = false;

    using IsWow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll"))
    {
        auto fn = reinterpret_cast<IsWow64Process2Fn>(GetProcAddress(k32, "IsWow64Process2"));
        if (fn)
        {
            USHORT procMachine = 0;
            USHORT nativeMachine = 0;
            if (fn(GetCurrentProcess(), &procMachine, &nativeMachine))
            {
                known = true;
                hostIsArm64 = (nativeMachine == IMAGE_FILE_MACHINE_ARM64);
            }
        }
    }

    if (!known)
    {
        SYSTEM_INFO si{};
        GetNativeSystemInfo(&si);
        hostIsArm64 = (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64);
    }

    if (hostIsArm64 == kBinaryIsArm64)
        return true;

    if (!quiet)
    {
        const wchar_t* msg = kBinaryIsArm64
            ? L(
                  L"This ARM64 installer is built for Snapdragon / ARM64 Windows PCs.\n"
                  L"Your PC uses x64 (Intel/AMD). Please download CRMCodec-Setup-x64-*.exe instead.",
                  L"Dieser ARM64-Installer ist für Snapdragon-/ARM64-Windows-PCs gedacht.\n"
                  L"Ihr PC nutzt x64 (Intel/AMD). Bitte laden Sie stattdessen CRMCodec-Setup-x64-*.exe herunter.")
            : L(
                  L"This x64 installer is for Intel/AMD PCs, while your PC runs native Windows ARM64.\n"
                  L"Windows ARM64 Explorer requires CRMCodec-Setup-arm64-*.exe.",
                  L"Dieser x64-Installer ist für Intel/AMD-PCs gedacht, Ihr PC nutzt jedoch Windows ARM64.\n"
                  L"Der Windows-ARM64-Explorer benötigt CRMCodec-Setup-arm64-*.exe.");
        MessageBoxW(nullptr, msg, kAppTitle, MB_OK | MB_ICONERROR);
    }
    return false;
}

inline bool IsVCRedistInstalled()
{
    DWORD installed = 0;
    DWORD size = sizeof(installed);
    if (RegGetValueW(
            HKEY_LOCAL_MACHINE,
            kVcRegSubKey,
            L"Installed",
            RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY,
            nullptr,
            &installed,
            &size) == ERROR_SUCCESS &&
        installed == 1)
    {
        return true;
    }

    const std::wstring sysDir = GetSystemDirectoryPath();
    return FileExists(sysDir + L"\\vcruntime140.dll") &&
           FileExists(sysDir + L"\\vcruntime140_1.dll") &&
           FileExists(sysDir + L"\\msvcp140.dll");
}

inline bool DownloadAndInstallVCRedist(bool needElevation)
{
    wchar_t tempDir[MAX_PATH]{};
    const DWORD tempLen = GetTempPathW(MAX_PATH, tempDir);
    if (tempLen == 0 || tempLen >= MAX_PATH)
        return false;

    const std::wstring installerPath = std::wstring(tempDir) + kVcTempFileName;
    DeleteFileW(installerPath.c_str());

    const HRESULT dlHr = URLDownloadToFileW(nullptr, kVcDownloadUrl, installerPath.c_str(), 0, nullptr);
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    const bool validFile = SUCCEEDED(dlHr) &&
                           GetFileAttributesExW(installerPath.c_str(), GetFileExInfoStandard, &fad) &&
                           !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                           ((static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow) >= 512ULL * 1024ULL;
    if (!validFile)
    {
        DeleteFileW(installerPath.c_str());
        return false;
    }

    DWORD exitCode = 1;
    const bool launched = RunShellProcessWait(installerPath, L"/install /passive /norestart", needElevation, exitCode);
    DeleteFileW(installerPath.c_str());

    return launched && (exitCode == 0 || exitCode == 3010 || exitCode == 1638) && IsVCRedistInstalled();
}

inline bool EnsureVCRedistReady(bool needElevation, bool quiet)
{
    if (IsVCRedistInstalled())
        return true;

    if (!quiet)
    {
        const std::wstring promptMsg =
            std::wstring(L"Microsoft Visual C++ 2015-2022 Redistributable (") +
            kArchLabel +
            L(
                L") is not installed.\nLibRaw requires this runtime library.\n\n"
                L"Download and install it automatically from Microsoft now?",
                L") ist nicht installiert.\nLibRaw benötigt diese Laufzeitbibliothek.\n\n"
                L"Jetzt automatisch von Microsoft herunterladen und installieren?");

        const int choice = MessageBoxW(nullptr, promptMsg.c_str(), kAppTitle, MB_YESNO | MB_ICONWARNING);
        if (choice != IDYES)
            return false;
    }

    if (!DownloadAndInstallVCRedist(needElevation))
    {
        if (!quiet)
        {
            const int openBrowser = MessageBoxW(
                nullptr,
                L(
                    L"Automatic download or installation failed (e.g. offline or cancelled).\n\n"
                    L"Open the official Microsoft download page in your browser instead?",
                    L"Automatischer Download oder Installation ist fehlgeschlagen (z. B. offline oder abgebrochen).\n\n"
                    L"Stattdessen die offizielle Microsoft-Downloadseite im Browser öffnen?"),
                kAppTitle,
                MB_YESNO | MB_ICONERROR);
            if (openBrowser == IDYES)
                ShellExecuteW(nullptr, L"open", kVcDownloadUrl, nullptr, nullptr, SW_SHOWNORMAL);
        }
        return false;
    }
    return true;
}

inline void SetRegDwordValue(HKEY root, const std::wstring& subKey, const wchar_t* name, DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(
            root,
            subKey.c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_WRITE | KEY_WOW64_64KEY,
            nullptr,
            &key,
            nullptr) == ERROR_SUCCESS)
    {
        RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
        RegCloseKey(key);
    }
}

inline void ApplyDwordPreferenceOrClear(HKEY root, const wchar_t* valueName, bool enable, DWORD enabledValue)
{
    const wchar_t* subKey = L"SOFTWARE\\CRMCodec";
    if (enable)
    {
        SetRegDwordValue(root, subKey, valueName, enabledValue);
        return;
    }

    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, valueName);
        DWORD subKeys = 0;
        DWORD values = 0;
        const bool empty = (RegQueryInfoKeyW(
                                key, nullptr, nullptr, nullptr, &subKeys, nullptr, nullptr, &values,
                                nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) &&
                           (subKeys == 0 && values == 0);
        RegCloseKey(key);
        if (empty)
            RegDeleteTreeW(root, subKey);
    }
}

inline void ApplyThumbnailLutPreference(HKEY root, bool applyThumbLut)
{
    ApplyDwordPreferenceOrClear(root, L"ThumbnailMode", applyThumbLut, 0u);
}

inline void ApplyVideoLutPreference(HKEY root, bool applyVideoLut)
{
    ApplyDwordPreferenceOrClear(root, L"LogLutMode", applyVideoLut, 1u);
}

inline void ApplyThumbnailsOnlyPreference(HKEY root, bool thumbnailsOnly)
{
    ApplyDwordPreferenceOrClear(root, L"ThumbnailsOnly", thumbnailsOnly, 1u);
}

inline void SetRegStringValue(HKEY key, const wchar_t* name, const std::wstring& value)
{
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
}

inline void RegisterUninstallEntry(HKEY regRoot, const std::wstring& targetDir, uint64_t totalBytes)
{
    UnregisterUninstallEntry(regRoot);

    HKEY key = nullptr;
    if (RegCreateKeyExW(
            regRoot,
            kUninstallSubKey,
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_WRITE | KEY_WOW64_64KEY,
            nullptr,
            &key,
            nullptr) != ERROR_SUCCESS)
    {
        return;
    }

    const std::wstring uninstallExe = targetDir + L"\\Uninstall.exe";
    SetRegStringValue(key, L"DisplayName", kAppTitle);
    SetRegStringValue(key, L"DisplayVersion", CRM_VER_STR_W);
    SetRegStringValue(key, L"Publisher", L"CRM Codec Project");
    SetRegStringValue(key, L"URLInfoAbout", L"https://github.com/felix-henry/windows-crm-raw-codec");
    SetRegStringValue(key, L"InstallLocation", targetDir);
    SetRegStringValue(key, L"DisplayIcon", uninstallExe + L",0");
    SetRegStringValue(key, L"UninstallString", L"\"" + uninstallExe + L"\"");
    SetRegStringValue(key, L"QuietUninstallString", L"\"" + uninstallExe + L"\" /quiet");

    const DWORD estKb = static_cast<DWORD>((totalBytes + 1023ULL) / 1024ULL);
    RegSetValueExW(key, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&estKb), sizeof(estKb));
    const DWORD one = 1;
    RegSetValueExW(key, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));

    RegCloseKey(key);
}

inline void CleanupShadowingUserRegistration(const std::wstring& sysDir)
{
    const std::wstring userDll = ReadRegisteredDllPath(HKEY_CURRENT_USER);
    UnregisterCrmShellScope(HKEY_CURRENT_USER, sysDir, userDll, true);
    UnregisterUninstallEntry(HKEY_CURRENT_USER);

    const std::wstring userDir = GetPerUserInstallDir();
    if (DirExists(userDir))
    {
        CleanInstallDirectoryLockSafe(userDir);
        RemoveDirectoryW(userDir.c_str());
    }
}

inline std::wstring BuildInstallSuccessSummary(
    const std::wstring& targetDir,
    bool applyThumbLut,
    bool applyVideoLut,
    bool thumbnailsOnly)
{
    const wchar_t* pkgNote = thumbnailsOnly
        ? L(
              L"\n\nInstalled components: Explorer .crm thumbnails & properties only (Media Foundation video/audio codec skipped).",
              L"\n\nInstallierte Komponenten: Nur Explorer-.crm-Thumbnails & Metadaten (Media-Foundation-Video-/Audio-Codec übersprungen).")
        : L(
              L"\n\nInstalled components: Explorer .crm thumbnails, property metadata & Media Foundation video/audio playback.",
              L"\n\nInstallierte Komponenten: Explorer-.crm-Thumbnails, Metadaten & Media-Foundation-Video-/Audio-Wiedergabe.");
    const wchar_t* thumbNote = applyThumbLut
        ? L(
              L"\nExplorer thumbnails: automatic Log/HDR Viewing-LUT enabled (CLog2, CLog3, PQ & HLG).",
              L"\nExplorer-Vorschaubilder: automatischer Log/HDR-Viewing-LUT aktiv (CLog2, CLog3, PQ & HLG).")
        : L(
              L"\nExplorer thumbnails: authentic embedded camera previews without LUT filtering (CLog2/CLog3/PQ/HLG stay flat as shot).",
              L"\nExplorer-Vorschaubilder: unveränderte Kamera-Vorschau ohne LUT-Filterung (CLog2/CLog3/PQ/HLG bleiben originalgetreu).");
    const wchar_t* videoNote = thumbnailsOnly
        ? L""
        : (applyVideoLut
               ? L(
                     L"\nVideo playback: automatic Rec.709 Viewing-LUT enabled for Log/HDR clips.",
                     L"\nVideo-Wiedergabe: automatischer Rec.709-Viewing-LUT für Log/HDR-Clips aktiv.")
               : L(
                     L"\nVideo playback: authentic camera Log/HDR output without Viewing-LUT.",
                     L"\nVideo-Wiedergabe: originalgetreue Log/HDR-Wiedergabe ohne Viewing-LUT."));
    return std::wstring(L(
               L"Install path:\n",
               L"Installationspfad:\n")) +
           targetDir + pkgNote + thumbNote + videoNote +
           L(
               L"\n\nTip: If old cached icons remain visible, clear them via Windows Disk Cleanup (cleanmgr.exe -> Thumbnails).",
               L"\n\nTipp: Falls alte gecachte Symbole sichtbar bleiben, können Sie diese über die Windows-Datenträgerbereinigung (cleanmgr.exe -> Miniaturansichten) leeren.");
}

inline bool RegisterComServerWithRegsvr32(
    const std::wstring& sysDir,
    const std::wstring& dllPath,
    bool isAdmin,
    bool quiet,
    std::wstring* outError,
    const wchar_t* componentLabelEn,
    const wchar_t* componentLabelDe)
{
    const std::wstring regCmd = isAdmin
        ? (L"\"" + sysDir + L"\\regsvr32.exe\" /s \"" + dllPath + L"\"")
        : (L"\"" + sysDir + L"\\regsvr32.exe\" /s /n /i:user \"" + dllPath + L"\"");

    DWORD regExit = 1;
    if (!RunProcessSilent(regCmd, regExit) || regExit != 0)
    {
        const std::wstring msg =
            std::wstring(L(componentLabelEn, componentLabelDe)) +
            L(L" registration (regsvr32) failed (code ", L" Registrierung (regsvr32) fehlgeschlagen (Code ") +
            std::to_wstring(regExit) + L").";
        if (outError)
            *outError = msg;
        if (!quiet)
            MessageBoxW(nullptr, msg.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }
    return true;
}

inline bool FinalizeCodecInstall(
    const std::wstring& targetDir,
    bool isAdmin,
    bool quiet,
    uint64_t totalBytes,
    std::wstring* outError = nullptr,
    bool applyThumbLut = false,
    bool applyVideoLut = false,
    bool thumbnailsOnly = false)
{
    const std::wstring sysDir = GetSystemDirectoryPath();

    if (isAdmin)
    {
        GrantAppContainerReadAccess(targetDir);
        // Remove any prior per-user HKCU COM registration so HKCR resolves to the new machine-wide DLL.
        CleanupShadowingUserRegistration(sysDir);
    }

    const std::wstring thumbDll = targetDir + L"\\" + kMainDllName;
    if (!RegisterComServerWithRegsvr32(
            sysDir, thumbDll, isAdmin, quiet, outError, L"COM/Shell", L"COM/Shell"))
    {
        return false;
    }

    const HKEY regRoot = isAdmin ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    const std::wstring thumbInproc = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMThumbnailProviderStr + L"\\InprocServer32";
    const std::wstring propInproc = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMPropertyHandlerStr + L"\\InprocServer32";
    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx = std::wstring(L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const wchar_t* propHandlerKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\PropertySystem\\PropertyHandlers\\.crm";

    if (!RegKeyExists(regRoot, thumbInproc) ||
        !RegKeyExists(regRoot, propInproc) ||
        !RegKeyExists(regRoot, extShellEx) ||
        !RegKeyExists(regRoot, assocShellEx) ||
        !RegKeyExists(regRoot, propHandlerKey))
    {
        const std::wstring msg = L(
            L"Could not verify the .crm Shell thumbnail and property registry entries.",
            L"Die .crm-Shell-Thumbnail- und Metadaten-Registry-Einträge konnten nicht verifiziert werden.");
        if (outError)
            *outError = msg;
        if (!quiet)
            MessageBoxW(nullptr, msg.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    if (thumbnailsOnly)
    {
        UnregisterCrmVideoStackScope(regRoot, sysDir, targetDir, !isAdmin);
    }
    else
    {
        const std::wstring srcDll = targetDir + L"\\" + kMediaSourceDllName;
        const std::wstring decDll = targetDir + L"\\" + kVideoDecoderDllName;
        if (!RegisterComServerWithRegsvr32(
                sysDir, srcDll, isAdmin, quiet, outError, L"Media Foundation Source", L"Media-Foundation-Source") ||
            !RegisterComServerWithRegsvr32(
                sysDir, decDll, isAdmin, quiet, outError, L"Media Foundation Video Decoder", L"Media-Foundation-Video-Decoder"))
        {
            return false;
        }

        const std::wstring srcInproc = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCrmByteStreamHandlerStr + L"\\InprocServer32";
        const std::wstring decInproc = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCrmVideoDecoderMftStr + L"\\InprocServer32";
        if (!RegKeyExists(regRoot, srcInproc) ||
            !RegKeyExists(regRoot, decInproc) ||
            !RegKeyExists(regRoot, L"SOFTWARE\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\.crm"))
        {
            const std::wstring msg = L(
                L"Could not verify the Media Foundation Source and Decoder registry entries.",
                L"Die Media-Foundation-Source- und Decoder-Registry-Einträge konnten nicht verifiziert werden.");
            if (outError)
                *outError = msg;
            if (!quiet)
                MessageBoxW(nullptr, msg.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
            return false;
        }
    }

    ApplyThumbnailLutPreference(regRoot, applyThumbLut);
    ApplyVideoLutPreference(regRoot, applyVideoLut);
    ApplyThumbnailsOnlyPreference(regRoot, thumbnailsOnly);
    RegisterUninstallEntry(regRoot, targetDir, totalBytes);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (!quiet)
    {
        const std::wstring successMsg =
            std::wstring(L(
                L"Canon CRM Cinema RAW Light Codec has been installed successfully!\n\n",
                L"Canon CRM Cinema RAW Light Codec wurde erfolgreich installiert!\n\n")) +
            BuildInstallSuccessSummary(targetDir, applyThumbLut, applyVideoLut, thumbnailsOnly);

        MessageBoxW(nullptr, successMsg.c_str(), kAppTitle, MB_OK | MB_ICONINFORMATION);
    }

    return true;
}

struct InstallCliOptions
{
    bool forceAllUsers = false;
    bool forceCurrentUser = false;
    bool applyThumbLut = false;
    bool thumbLutSpecified = false;
    bool applyVideoLut = false;
    bool videoLutSpecified = false;
    bool thumbnailsOnly = false;
    bool thumbnailsOnlySpecified = false;
    bool quiet = false;
    bool autoStart = false;
    bool uninstallMode = false;
};

inline InstallCliOptions ParseInstallCliOptions()
{
    InstallCliOptions opts;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc))
    {
        for (int i = 1; i < argc; ++i)
        {
            if (_wcsicmp(argv[i], L"--allusers") == 0 || _wcsicmp(argv[i], L"/ALLUSERS") == 0)
                opts.forceAllUsers = true;
            else if (_wcsicmp(argv[i], L"--currentuser") == 0 || _wcsicmp(argv[i], L"/CURRENTUSER") == 0)
                opts.forceCurrentUser = true;
            else if (_wcsicmp(argv[i], L"--thumb-lut") == 0 || _wcsicmp(argv[i], L"/THUMBLUT") == 0)
            {
                opts.applyThumbLut = true;
                opts.thumbLutSpecified = true;
            }
            else if (_wcsicmp(argv[i], L"--no-thumb-lut") == 0 || _wcsicmp(argv[i], L"/NOTHUMBLUT") == 0)
            {
                opts.applyThumbLut = false;
                opts.thumbLutSpecified = true;
            }
            else if (_wcsicmp(argv[i], L"--video-lut") == 0 || _wcsicmp(argv[i], L"/VIDEOLUT") == 0)
            {
                opts.applyVideoLut = true;
                opts.videoLutSpecified = true;
            }
            else if (_wcsicmp(argv[i], L"--no-video-lut") == 0 || _wcsicmp(argv[i], L"/NOVIDEOLUT") == 0)
            {
                opts.applyVideoLut = false;
                opts.videoLutSpecified = true;
            }
            else if (_wcsicmp(argv[i], L"--thumbnails-only") == 0 || _wcsicmp(argv[i], L"/THUMBNAILSONLY") == 0)
            {
                opts.thumbnailsOnly = true;
                opts.thumbnailsOnlySpecified = true;
            }
            else if (_wcsicmp(argv[i], L"--full-package") == 0 || _wcsicmp(argv[i], L"/FULLPACKAGE") == 0)
            {
                opts.thumbnailsOnly = false;
                opts.thumbnailsOnlySpecified = true;
            }
            else if (_wcsicmp(argv[i], L"/SILENT") == 0 || _wcsicmp(argv[i], L"/VERYSILENT") == 0 ||
                     _wcsicmp(argv[i], L"/quiet") == 0 || _wcsicmp(argv[i], L"--quiet") == 0)
                opts.quiet = true;
            else if (_wcsicmp(argv[i], L"--auto-install") == 0 || _wcsicmp(argv[i], L"--auto-uninstall") == 0)
                opts.autoStart = true;
            else if (_wcsicmp(argv[i], L"--uninstall") == 0 || _wcsicmp(argv[i], L"/UNINSTALL") == 0)
                opts.uninstallMode = true;
        }
        LocalFree(argv);
    }
    return opts;
}

inline int RunCodecSetupApp(
    HINSTANCE hInstance,
    const std::function<bool(std::wstring& outError)>& precheckFn,
    const std::function<bool(
        const std::wstring& targetDir,
        const ProgressReporter* progress,
        uint64_t& outWrittenBytes,
        std::wstring& outError)>& stageFilesFn,
    const std::function<void(const std::wstring&)>& onQuietErrorFn = {})
{
    const InstallCliOptions opts = ParseInstallCliOptions();
    if (!CheckHostArchitecture(opts.quiet))
    {
        if (opts.quiet && onQuietErrorFn)
            onQuietErrorFn(L"Host CPU architecture mismatch.");
        return 1;
    }

    const bool currentlyElevated = IsProcessElevated();
    const InstalledScopesInfo installed = DetectInstalledScopes();
    const std::wstring& adminDir = installed.adminDir;
    const std::wstring& userDir = installed.userDir;
    const std::wstring selfPath = GetExecutablePath();

    auto relaunchElevated = [&](bool quietFlag, bool allUsersFlag, bool thumbLut, bool videoLut, bool thumbsOnly, bool autoRun, bool uninstallFlag) -> int {
        if (selfPath.empty())
        {
            if (quietFlag && onQuietErrorFn)
                onQuietErrorFn(L"Could not resolve installer executable path for elevation.");
            return 1;
        }
        std::wstring args;
        if (uninstallFlag)
            args += L"--uninstall";
        if (allUsersFlag)
        {
            if (!args.empty())
                args += L" ";
            args += L"--allusers";
        }
        if (quietFlag)
        {
            if (!args.empty())
                args += L" ";
            args += L"/quiet";
        }
        if (!uninstallFlag)
        {
            if (!args.empty())
                args += L" ";
            args += thumbLut ? L"--thumb-lut" : L"--no-thumb-lut";
            args += videoLut ? L" --video-lut" : L" --no-video-lut";
            args += thumbsOnly ? L" --thumbnails-only" : L" --full-package";
        }
        if (autoRun)
        {
            if (!args.empty())
                args += L" ";
            args += uninstallFlag ? L"--auto-uninstall" : L"--auto-install";
        }

        DWORD elevExit = 1;
        const bool ok = RunShellProcessWait(selfPath, args, true, elevExit);
        if (!ok && quietFlag && onQuietErrorFn)
            onQuietErrorFn(L"Administrator elevation failed or was declined.");
        return ok ? static_cast<int>(elevExit) : 1;
    };

    if (opts.quiet)
    {
        if (opts.uninstallMode)
        {
            const bool wantAllUsers = !opts.forceCurrentUser && (opts.forceAllUsers || installed.hasSystemInstall);
            if (wantAllUsers && !currentlyElevated)
                return relaunchElevated(true, true, false, false, false, false, true);
            bool ok = false;
            std::wstring unusedTitle;
            std::wstring unusedBody;
            RunCodecUninstallWork(installed, wantAllUsers, selfPath, nullptr, ok, unusedTitle, unusedBody);
            return ok ? 0 : 1;
        }

        std::wstring precheckErr;
        if (precheckFn && !precheckFn(precheckErr))
        {
            if (onQuietErrorFn)
                onQuietErrorFn(precheckErr);
            return 1;
        }

        const bool installAllUsers =
            opts.forceAllUsers ? true : (opts.forceCurrentUser ? false : currentlyElevated);
        if (installAllUsers && !currentlyElevated)
            return relaunchElevated(true, true, opts.applyThumbLut, opts.applyVideoLut, opts.thumbnailsOnly, false, false);

        if (!EnsureVCRedistReady(!currentlyElevated, true))
        {
            if (onQuietErrorFn)
                onQuietErrorFn(L"Required Microsoft Visual C++ Redistributable could not be installed.");
            return 1;
        }

        const std::wstring targetDir = installAllUsers ? adminDir : userDir;
        const int dirRes = EnsureDirRecursive(targetDir);
        if (dirRes != ERROR_SUCCESS && dirRes != ERROR_ALREADY_EXISTS && dirRes != ERROR_FILE_EXISTS)
        {
            if (onQuietErrorFn)
                onQuietErrorFn(std::wstring(L"Could not create installation directory: ") + targetDir);
            return 1;
        }

        uint64_t writtenBytes = 0;
        std::wstring stageErr;
        if (!stageFilesFn(targetDir, nullptr, writtenBytes, stageErr))
        {
            if (onQuietErrorFn)
                onQuietErrorFn(stageErr.empty() ? L"Staging installer files failed." : stageErr);
            return 1;
        }

        std::wstring finalizeErr;
        const bool done = FinalizeCodecInstall(
            targetDir,
            installAllUsers,
            true,
            writtenBytes,
            &finalizeErr,
            opts.applyThumbLut,
            opts.applyVideoLut,
            opts.thumbnailsOnly);
        if (!done && onQuietErrorFn)
            onQuietErrorFn(finalizeErr.empty() ? L"FinalizeCodecInstall returned false." : finalizeErr);
        return done ? 0 : 1;
    }

    if (!opts.uninstallMode)
    {
        std::wstring precheckErr;
        if (precheckFn && !precheckFn(precheckErr))
        {
            MessageBoxW(nullptr, precheckErr.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
            return 1;
        }
    }

    const bool initialThumbLut = opts.thumbLutSpecified
        ? opts.applyThumbLut
        : ReadThumbnailLutSetting(
              HKEY_CURRENT_USER,
              ReadThumbnailLutSetting(HKEY_LOCAL_MACHINE, false));

    const bool initialVideoLut = opts.videoLutSpecified
        ? opts.applyVideoLut
        : ReadVideoLutSetting(
              HKEY_CURRENT_USER,
              ReadVideoLutSetting(HKEY_LOCAL_MACHINE, false));

    const bool initialThumbnailsOnly = opts.thumbnailsOnlySpecified
        ? opts.thumbnailsOnly
        : ReadThumbnailsOnlySetting(
              HKEY_CURRENT_USER,
              ReadThumbnailsOnlySetting(HKEY_LOCAL_MACHINE, false));

    if (opts.forceAllUsers && !currentlyElevated)
        return relaunchElevated(false, true, initialThumbLut, initialVideoLut, initialThumbnailsOnly, true, opts.uninstallMode);

    bool initialAllUsers = currentlyElevated;
    if (opts.forceAllUsers)
        initialAllUsers = true;
    else if (opts.forceCurrentUser)
        initialAllUsers = false;
    else if (opts.uninstallMode)
        initialAllUsers = installed.hasSystemInstall && (currentlyElevated || !installed.hasUserInstall);
    else if (installed.hasSystemInstall && !installed.hasUserInstall)
        initialAllUsers = true;
    else if (installed.hasUserInstall && !installed.hasSystemInstall)
        initialAllUsers = false;

    SetupWizardParams params;
    params.hInstance = hInstance;
    params.currentlyElevated = currentlyElevated;
    params.initialAllUsers = initialAllUsers;
    params.initialThumbLut = initialThumbLut;
    params.initialVideoLut = initialVideoLut;
    params.initialThumbnailsOnly = initialThumbnailsOnly;
    params.autoStart = opts.autoStart;
    params.startInUninstallMode = opts.uninstallMode;
    params.hasUserInstall = installed.hasUserInstall;
    params.hasSystemInstall = installed.hasSystemInstall;
    params.installedBadgeText = BuildInstalledStatusSummary(installed);
    params.userDir = userDir;
    params.adminDir = adminDir;
    params.uninstallScopeSummary = BuildUninstallScopeSummary(installed, opts.forceCurrentUser);
    params.versionStr = CRM_VER_STR_W;
    params.archStr = kArchLabel;
    params.installNeedsElevationFn = [&](bool chosenAllUsers) {
        return chosenAllUsers && !currentlyElevated;
    };
    params.installWorkerFn = [&](bool chosenAllUsers,
                                 bool chosenThumbLut,
                                 bool chosenVideoLut,
                                 bool chosenThumbnailsOnly,
                                 const ProgressReporter& progress,
                                 bool& outSuccess,
                                 std::wstring& outTitle,
                                 std::wstring& outBody) {
        progress.Report(
            14,
            L(
                L"Checking Microsoft Visual C++ Runtime...",
                L"Microsoft Visual C++ Runtime wird geprüft..."));
        if (!IsVCRedistInstalled())
        {
            progress.Report(
                24,
                L(
                    L"Downloading Microsoft Visual C++ Redistributable...",
                    L"Microsoft Visual C++ Redistributable wird heruntergeladen..."));
            if (!DownloadAndInstallVCRedist(!currentlyElevated))
            {
                outSuccess = false;
                outTitle = L(
                    L"Visual C++ Runtime missing",
                    L"Visual C++ Runtime fehlt");
                outBody = L(
                    L"Microsoft Visual C++ 2015–2022 Redistributable could not be downloaded or installed automatically (offline or cancelled).\n\n"
                    L"Please install VC++ Redistributable from Microsoft and run Setup again.",
                    L"Microsoft Visual C++ 2015–2022 Redistributable konnte nicht automatisch heruntergeladen oder installiert werden (offline oder abgebrochen).\n\n"
                    L"Bitte installieren Sie die VC++ Redistributable von Microsoft und starten Sie das Setup erneut.");
                return;
            }
        }

        const std::wstring targetDir = chosenAllUsers ? adminDir : userDir;
        progress.Report(
            36,
            L(
                L"Preparing installation directory...",
                L"Installationsverzeichnis wird vorbereitet..."));
        const int dirRes = EnsureDirRecursive(targetDir);
        if (dirRes != ERROR_SUCCESS && dirRes != ERROR_ALREADY_EXISTS && dirRes != ERROR_FILE_EXISTS)
        {
            outSuccess = false;
            outTitle = L(L"Directory error", L"Verzeichnisfehler");
            outBody = std::wstring(L(
                          L"Could not create installation directory:\n",
                          L"Installationsordner konnte nicht erstellt werden:\n")) +
                      targetDir + L"\n\n" + FormatWin32Error(static_cast<DWORD>(dirRes));
            return;
        }

        uint64_t writtenBytes = 0;
        std::wstring stageErr;
        if (!stageFilesFn(targetDir, &progress, writtenBytes, stageErr))
        {
            outSuccess = false;
            outTitle = L(L"Installation failed", L"Installation fehlgeschlagen");
            outBody = stageErr.empty()
                ? L(L"Could not copy or extract codec binaries.", L"Codec-Dateien konnten nicht kopiert oder entpackt werden.")
                : stageErr;
            return;
        }

        progress.Report(
            86,
            chosenThumbnailsOnly
                ? L(
                      L"Registering Windows Shell handlers...",
                      L"Windows-Shell-Handler werden registriert...")
                : L(
                      L"Registering Shell & Media Foundation components...",
                      L"Shell- & Media-Foundation-Komponenten werden registriert..."));
        std::wstring finalizeErr;
        if (!FinalizeCodecInstall(
                targetDir,
                chosenAllUsers,
                true,
                writtenBytes,
                &finalizeErr,
                chosenThumbLut,
                chosenVideoLut,
                chosenThumbnailsOnly))
        {
            outSuccess = false;
            outTitle = L(L"Registration failed", L"Registrierung fehlgeschlagen");
            outBody = finalizeErr;
            return;
        }

        progress.Report(100, L(L"Completed", L"Abgeschlossen"));
        outSuccess = true;
        outTitle = L(
            L"Canon CRM Codec installed",
            L"Canon CRM Codec installiert");
        outBody = BuildInstallSuccessSummary(targetDir, chosenThumbLut, chosenVideoLut, chosenThumbnailsOnly);
    };
    params.uninstallNeedsElevationFn = [&](bool removeAllUsers) {
        if (opts.forceCurrentUser || !removeAllUsers)
            return false;
        return installed.hasSystemInstall && !currentlyElevated;
    };
    params.uninstallWorkerFn = [&](bool removeAllUsers,
                                   const ProgressReporter& progress,
                                   bool& outSuccess,
                                   std::wstring& outTitle,
                                   std::wstring& outBody) {
        RunCodecUninstallWork(
            installed, removeAllUsers && !opts.forceCurrentUser, selfPath, &progress, outSuccess, outTitle, outBody);
    };

    SetupUiResult uiChoice;
    const int exitCode = RunSetupWizardWindow(params, uiChoice);

    if (uiChoice.accepted)
    {
        return relaunchElevated(
            false,
            uiChoice.allUsers,
            uiChoice.applyThumbLut,
            uiChoice.applyVideoLut,
            uiChoice.thumbnailsOnly,
            true,
            uiChoice.forUninstall);
    }

    return exitCode;
}
} // namespace crmsetup
