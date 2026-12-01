#pragma once
#pragma comment(linker,"\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#include "SetupCommon.h"
#include "../src/Version.h"
#include <commctrl.h>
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

inline void ApplyThumbnailLutPreference(HKEY root, bool applyThumbLut)
{
    const wchar_t* subKey = L"SOFTWARE\\CRMCodec";
    if (applyThumbLut)
    {
        SetRegDwordValue(root, subKey, L"ThumbnailMode", 0u);
        return;
    }

    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, L"ThumbnailMode");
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

inline bool FinalizeCodecInstall(
    const std::wstring& targetDir,
    bool isAdmin,
    bool quiet,
    uint64_t totalBytes,
    std::wstring* outError = nullptr,
    bool applyThumbLut = false)
{
    const std::wstring sysDir = GetSystemDirectoryPath();

    if (isAdmin)
    {
        GrantAppContainerReadAccess(targetDir);
        // Remove any prior per-user HKCU COM registration so HKCR resolves to the new machine-wide DLL.
        CleanupShadowingUserRegistration(sysDir);
    }

    const std::wstring targetDll = targetDir + L"\\" + kMainDllName;
    const std::wstring regCmd = isAdmin
        ? (L"\"" + sysDir + L"\\regsvr32.exe\" /s \"" + targetDll + L"\"")
        : (L"\"" + sysDir + L"\\regsvr32.exe\" /s /n /i:user \"" + targetDll + L"\"");

    DWORD regExit = 1;
    if (!RunProcessSilent(regCmd, regExit) || regExit != 0)
    {
        const std::wstring msg =
            std::wstring(L(
                L"COM/Shell registration (regsvr32) failed (code ",
                L"COM/Shell-Registrierung (regsvr32) ist fehlgeschlagen (Code ")) +
            std::to_wstring(regExit) + L").";
        if (outError)
            *outError = msg;
        if (!quiet)
            MessageBoxW(nullptr, msg.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    const HKEY regRoot = isAdmin ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    const std::wstring clsidInproc = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidCRMThumbnailProviderStr + L"\\InprocServer32";
    const std::wstring extShellEx = std::wstring(L"SOFTWARE\\Classes\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;
    const std::wstring assocShellEx = std::wstring(L"SOFTWARE\\Classes\\SystemFileAssociations\\.crm\\ShellEx\\") + kThumbnailProviderShellExGuidStr;

    if (!RegKeyExists(regRoot, clsidInproc) ||
        !RegKeyExists(regRoot, extShellEx) ||
        !RegKeyExists(regRoot, assocShellEx))
    {
        const std::wstring msg = L(
            L"Could not verify the .crm Shell thumbnail registry entries.",
            L"Die .crm-Shell-Thumbnail-Registry-Einträge konnten nicht verifiziert werden.");
        if (outError)
            *outError = msg;
        if (!quiet)
            MessageBoxW(nullptr, msg.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    ApplyThumbnailLutPreference(regRoot, applyThumbLut);
    RegisterUninstallEntry(regRoot, targetDir, totalBytes);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (!quiet)
    {
        const wchar_t* thumbNote = applyThumbLut
            ? L(
                  L"\n\n.CRM Cinema RAW Light clips in Windows Explorer will render thumbnails with automatic Log/HDR Viewing-LUTs enabled (CLog2, CLog3, PQ & HLG).",
                  L"\n\n.CRM-Cinema-RAW-Light-Clips erhalten im Windows Explorer nun Thumbnails mit automatischem Log/HDR-Viewing-LUT (CLog2, CLog3, PQ & HLG).")
            : L(
                  L"\n\n.CRM Cinema RAW Light clips in Windows Explorer will now display their original embedded camera previews cleanly without LUT filtering (CLog2/CLog3/PQ/HLG stay flat/authentic as shot).",
                  L"\n\n.CRM-Cinema-RAW-Light-Clips zeigen im Windows Explorer nun direkt die unveränderte Kamera-Vorschau ohne LUT-Filterung an (CLog2/CLog3/PQ/HLG bleiben originalgetreu wie aufgenommen).");
        const std::wstring successMsg =
            std::wstring(L(
                L"Canon CRM Cinema RAW Light Codec has been installed successfully!\n\nInstall path:\n",
                L"Canon CRM Cinema RAW Light Codec wurde erfolgreich installiert!\n\nInstallationspfad:\n")) +
            targetDir + thumbNote +
            L(
                L"\n\nTip: If old cached icons remain visible, clear them via "
                L"Windows Disk Cleanup (cleanmgr.exe -> Thumbnails).",
                L"\n\nTipp: Falls alte gecachte Symbole sichtbar bleiben, können Sie diese über "
                L"die Windows-Datenträgerbereinigung (cleanmgr.exe -> Miniaturansichten) leeren.");

        MessageBoxW(nullptr, successMsg.c_str(), kAppTitle, MB_OK | MB_ICONINFORMATION);
    }

    return true;
}

inline constexpr int kBtnScopePerUser = 101;
inline constexpr int kBtnScopeAllUsers = 102;

inline HRESULT CALLBACK InstallScopeDialogCallback(HWND hwnd, UINT msg, WPARAM, LPARAM, LONG_PTR lpRefData)
{
    if (msg == TDN_CREATED && lpRefData == 1)
        SendMessageW(hwnd, TDM_SET_BUTTON_ELEVATION_REQUIRED_STATE, kBtnScopeAllUsers, TRUE);
    return S_OK;
}

enum class InstallScopeChoice
{
    Cancel,
    PerUser,
    AllUsers
};

inline InstallScopeChoice PromptInstallScope(
    HINSTANCE hInstance,
    bool currentlyElevated,
    const std::wstring& userDir,
    const std::wstring& adminDir,
    bool& outApplyThumbLut)
{
    const std::wstring title = std::wstring(kAppTitle) + L" v" + CRM_VER_STR_W + L" – Setup";
    const std::wstring perUserText = std::wstring(L(
        L"Install for me only (no administrator rights)\n",
        L"Nur für mich installieren (ohne Administratorrechte)\n")) + userDir;
    const std::wstring allUsersText = std::wstring(L(
        L"Install for all users (administrator)\n",
        L"Für alle Benutzer installieren (Administratorrechte)\n")) + adminDir;

    TASKDIALOG_BUTTON buttons[2]{};
    if (currentlyElevated)
    {
        buttons[0] = {kBtnScopeAllUsers, allUsersText.c_str()};
        buttons[1] = {kBtnScopePerUser, perUserText.c_str()};
    }
    else
    {
        buttons[0] = {kBtnScopePerUser, perUserText.c_str()};
        buttons[1] = {kBtnScopeAllUsers, allUsersText.c_str()};
    }

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hInstance = hInstance;
    cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainIcon = MAKEINTRESOURCEW(1);
    cfg.pszMainInstruction = L(
        L"Install Canon CRM Cinema RAW Light Codec",
        L"Canon CRM Cinema RAW Light Codec installieren");
    cfg.pszContent = L(
        L"Renders .CRM Cinema RAW Light thumbnails in Windows Explorer without colliding with .CR3 photo codecs. "
        L"By default, Log/HDR clips stay faithful to the original camera preview (unfiltered); use the checkbox below if you prefer automatic Viewing-LUT contrast correction in Explorer.",
        L"Erzeugt .CRM-Cinema-RAW-Light-Thumbnails im Windows Explorer ohne Konflikt mit .CR3-Foto-Codecs. "
        L"Standardmäßig bleibt die Original-Kamera-Vorschau bei Log/HDR unverändert; über die Option unten kann optional eine automatische Viewing-LUT-Korrektur für den Explorer aktiviert werden.");
    cfg.pszVerificationText = L(
        L"Apply automatic Viewing-LUT to Log/HDR Explorer thumbnails (CLog2/CLog3/PQ/HLG)",
        L"Log/HDR auch in Explorer-Vorschaubildern automatisch per Viewing-LUT korrigieren");
    cfg.cButtons = 2;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = currentlyElevated ? kBtnScopeAllUsers : kBtnScopePerUser;
    cfg.pfCallback = InstallScopeDialogCallback;
    cfg.lpCallbackData = currentlyElevated ? 0 : 1;

    int selectedButton = 0;
    BOOL verificationChecked = outApplyThumbLut ? TRUE : FALSE;
    const HRESULT hr = TaskDialogIndirect(&cfg, &selectedButton, nullptr, &verificationChecked);
    outApplyThumbLut = (verificationChecked == TRUE);
    if (FAILED(hr) || selectedButton == IDCANCEL)
        return InstallScopeChoice::Cancel;
    if (selectedButton == kBtnScopeAllUsers)
        return InstallScopeChoice::AllUsers;
    if (selectedButton == kBtnScopePerUser)
        return InstallScopeChoice::PerUser;
    return InstallScopeChoice::Cancel;
}

enum class ScopeResolveOutcome
{
    Proceed,
    Done
};

inline ScopeResolveOutcome ResolveInstallScope(
    HINSTANCE hInstance,
    bool& outInstallAllUsers,
    bool& outQuiet,
    bool& outCurrentlyElevated,
    int& outDoneExitCode,
    bool* outApplyThumbLut = nullptr)
{
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    bool forceAllUsers = false;
    bool forceCurrentUser = false;
    bool applyThumbLut = false;
    outQuiet = false;

    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc))
    {
        for (int i = 1; i < argc; ++i)
        {
            if (_wcsicmp(argv[i], L"--allusers") == 0 || _wcsicmp(argv[i], L"/ALLUSERS") == 0)
                forceAllUsers = true;
            else if (_wcsicmp(argv[i], L"--currentuser") == 0 || _wcsicmp(argv[i], L"/CURRENTUSER") == 0)
                forceCurrentUser = true;
            else if (_wcsicmp(argv[i], L"--thumb-lut") == 0 || _wcsicmp(argv[i], L"/THUMBLUT") == 0)
                applyThumbLut = true;
            else if (_wcsicmp(argv[i], L"--no-thumb-lut") == 0 || _wcsicmp(argv[i], L"/NOTHUMBLUT") == 0)
                applyThumbLut = false;
            else if (_wcsicmp(argv[i], L"/SILENT") == 0 || _wcsicmp(argv[i], L"/VERYSILENT") == 0 ||
                     _wcsicmp(argv[i], L"/quiet") == 0 || _wcsicmp(argv[i], L"--quiet") == 0)
                outQuiet = true;
        }
        LocalFree(argv);
    }

    if (!CheckHostArchitecture(outQuiet))
    {
        outDoneExitCode = 1;
        return ScopeResolveOutcome::Done;
    }

    outCurrentlyElevated = IsProcessElevated();
    const std::wstring adminDir = GetProgramFilesInstallDir();
    const std::wstring userDir = GetPerUserInstallDir();

    auto relaunchElevated = [&](const std::wstring& params) -> ScopeResolveOutcome {
        const std::wstring selfPath = GetExecutablePath();
        if (selfPath.empty())
        {
            outDoneExitCode = 1;
            return ScopeResolveOutcome::Done;
        }
        DWORD elevExit = 1;
        const bool ok = RunShellProcessWait(selfPath, params, true, elevExit);
        outDoneExitCode = ok ? static_cast<int>(elevExit) : 1;
        return ScopeResolveOutcome::Done;
    };

    outInstallAllUsers = false;
    if (forceAllUsers)
    {
        if (!outCurrentlyElevated)
        {
            std::wstring args = L"--allusers";
            if (outQuiet)
                args += L" /quiet";
            if (applyThumbLut)
                args += L" --thumb-lut";
            return relaunchElevated(args);
        }
        outInstallAllUsers = true;
    }
    else if (forceCurrentUser)
    {
        outInstallAllUsers = false;
    }
    else if (outQuiet)
    {
        outInstallAllUsers = outCurrentlyElevated;
    }
    else
    {
        const InstallScopeChoice mode = PromptInstallScope(hInstance, outCurrentlyElevated, userDir, adminDir, applyThumbLut);
        if (mode == InstallScopeChoice::Cancel)
        {
            outDoneExitCode = 0;
            return ScopeResolveOutcome::Done;
        }
        if (mode == InstallScopeChoice::AllUsers)
        {
            if (!outCurrentlyElevated)
            {
                std::wstring args = L"--allusers";
                if (applyThumbLut)
                    args += L" --thumb-lut";
                return relaunchElevated(args);
            }
            outInstallAllUsers = true;
        }
    }

    if (outApplyThumbLut)
        *outApplyThumbLut = applyThumbLut;
    return ScopeResolveOutcome::Proceed;
}
} // namespace crmsetup
