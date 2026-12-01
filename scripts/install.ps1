<#
.SYNOPSIS
    Installs and registers the Canon CRM codec DLLs (x64/ARM64): Explorer thumbnails/properties and Media Foundation playback.
.PARAMETER DllPath
    Optional path to the compiled CRMThumbnailProvider.dll.
.PARAMETER PerUser
    Installs and registers per-user under %LocalAppData%\Programs\CRMCodec & HKCU without Administrator rights.
.PARAMETER InPlace
    Registers the DLLs directly in the build/package folder instead of copying to Program Files\CRMCodec.
.PARAMETER ThumbnailsOnly
    Registers only Explorer .crm thumbnails and metadata properties (skips Media Foundation video/audio playback).
.PARAMETER RestartExplorer
    Gracefully restarts explorer.exe in the user context to flush cached thumbnails immediately.
#>
[CmdletBinding()]
param(
    [string]$DllPath = "",
    [switch]$PerUser,
    [switch]$InPlace,
    [switch]$ThumbnailsOnly,
    [switch]$RestartExplorer
)

$ErrorActionPreference = "Stop"

$IsGerman = ([System.Globalization.CultureInfo]::CurrentUICulture.TwoLetterISOLanguageName -eq 'de')
function T([string]$En, [string]$De) { if ($IsGerman) { $De } else { $En } }

$ClsidCodec = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
$ClsidPropHandler = "{A2C4E891-5D73-4F02-9B14-6E8A0D3C7519}"
$ClsidMediaSource = "{D4E91F0A-6C2B-4B8E-9D1A-3F58C207E4A1}"
$ClsidVideoDecoder = "{E7A3C519-2B48-4D91-A0E2-8C31F954B217}"
$ThumbShellExGuid = "{E357FCCD-A995-4576-B01F-234630154E96}"

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $PerUser -and -not $isAdmin) {
    Write-Error (T "System-wide installation requires Administrator rights (or pass -PerUser)." "Systemweite Installation erfordert Administratorrechte (oder -PerUser angeben).")
    exit 1
}

function Schedule-DeleteOnReboot([string]$Path) {
    if (-not ("CrmWin32InstallOps" -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class CrmWin32InstallOps {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool MoveFileEx(string lpExistingFileName, string lpNewFileName, int dwFlags);
}
"@
    }
    [void][CrmWin32InstallOps]::MoveFileEx($Path, $null, 4)
}

function Copy-FileSafe([string]$Src, [string]$Dst) {
    try {
        Copy-Item -Path $Src -Destination $Dst -Force -ErrorAction Stop
    } catch {
        if (Test-Path $Dst) {
            $oldPath = "$Dst.old.$([DateTime]::UtcNow.Ticks)"
            Move-Item -Path $Dst -Destination $oldPath -Force
            Schedule-DeleteOnReboot $oldPath
            Copy-Item -Path $Src -Destination $Dst -Force
        } else {
            throw
        }
    }
}

function Clear-InstallDirectorySafe([string]$Dir) {
    if (-not (Test-Path $Dir)) { return }
    Get-ChildItem -Path $Dir -Recurse -Force -ErrorAction SilentlyContinue |
        Where-Object { -not $_.PSIsContainer } |
        ForEach-Object {
            try {
                if ($_.Attributes -band [IO.FileAttributes]::ReadOnly) {
                    $_.Attributes = ($_.Attributes -band (-bnot [IO.FileAttributes]::ReadOnly))
                }
                Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop
            } catch {
                if ($_.Name -like "*.old.*") {
                    Schedule-DeleteOnReboot $_.FullName
                } else {
                    $oldPath = "$($_.FullName).old.$([DateTime]::UtcNow.Ticks)"
                    try {
                        Move-Item -LiteralPath $_.FullName -Destination $oldPath -Force -ErrorAction Stop
                        Schedule-DeleteOnReboot $oldPath
                    } catch {
                        Schedule-DeleteOnReboot $_.FullName
                    }
                }
            }
        }
    Get-ChildItem -Path $Dir -Recurse -Force -ErrorAction SilentlyContinue |
        Where-Object { $_.PSIsContainer } |
        Sort-Object { $_.FullName.Length } -Descending |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue }
}

Write-Host (T "[1/5] Checking prerequisites..." "[1/5] Pruefe Systemvoraussetzungen...") -ForegroundColor Cyan
$isArm64 = $false
try {
    $isArm64 = ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant() -eq "arm64")
} catch {
    $isArm64 = ($env:PROCESSOR_ARCHITECTURE -ieq "ARM64")
}
$vcArchLabel = if ($isArm64) { "ARM64" } else { "x64" }
$vcRedistUrl = if ($isArm64) { "https://aka.ms/vs/17/release/vc_redist.arm64.exe" } else { "https://aka.ms/vs/17/release/vc_redist.x64.exe" }
$vcRuntimeKey = "HKLM:\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\$vcArchLabel"
$vcInstalled = (Test-Path $vcRuntimeKey) -and ((Get-ItemProperty -Path $vcRuntimeKey -ErrorAction SilentlyContinue).Installed -eq 1)
if (-not $vcInstalled -and -not (Test-Path "$env:SystemRoot\System32\vcruntime140_1.dll")) {
    Write-Warning (T "Microsoft Visual C++ 2015-2022 Redistributable ($vcArchLabel) does not appear to be installed." "Microsoft Visual C++ 2015-2022 Redistributable ($vcArchLabel) scheint nicht installiert zu sein.")
    Write-Warning (T "If the codec fails to load, install: $vcRedistUrl" "Falls der Codec nicht laedt, installiere: $vcRedistUrl")
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($DllPath)) {
    foreach ($c in @(
        (Join-Path $RepoRoot "CRMThumbnailProvider.dll"),
        (Join-Path $RepoRoot "build\bin\Release\CRMThumbnailProvider.dll"),
        (Join-Path $RepoRoot "build\bin\CRMThumbnailProvider.dll"),
        (Join-Path $RepoRoot "build\Release\CRMThumbnailProvider.dll"),
        (Join-Path $RepoRoot "build\CRMThumbnailProvider.dll")
    )) {
        if (Test-Path $c) { $DllPath = $c; break }
    }
}

if ([string]::IsNullOrWhiteSpace($DllPath) -or -not (Test-Path $DllPath)) {
    Write-Error (T "CRMThumbnailProvider.dll not found. Build first (scripts\build.ps1) or pass -DllPath." "CRMThumbnailProvider.dll wurde nicht gefunden. Bitte zuerst bauen (scripts\build.ps1) oder -DllPath angeben.")
    exit 1
}

$SourceDir = Split-Path -Parent (Resolve-Path $DllPath)
$LibRawDll = Join-Path $SourceDir "libraw.dll"
if (-not (Test-Path $LibRawDll)) {
    $fallbackLibRaw = Join-Path $RepoRoot "third_party\LibRaw\bin\libraw.dll"
    if (Test-Path $fallbackLibRaw) {
        $LibRawDll = $fallbackLibRaw
    } else {
        Write-Error (T "libraw.dll not found alongside CRMThumbnailProvider.dll or in third_party\LibRaw\bin." "libraw.dll wurde nicht neben CRMThumbnailProvider.dll oder in third_party\LibRaw\bin gefunden.")
        exit 1
    }
}
$VcompDll = Join-Path $SourceDir "vcomp140.dll"

Write-Host (T "[2/5] Installing codec files..." "[2/5] Installiere Codec-Dateien...") -ForegroundColor Cyan
if ($InPlace) {
    $TargetDir = $SourceDir
    $TargetDll = (Resolve-Path $DllPath).Path
    $TargetLibRaw = Join-Path $SourceDir "libraw.dll"
    if (-not (Test-Path $TargetLibRaw)) {
        Copy-FileSafe $LibRawDll $TargetLibRaw
    }
} else {
    $TargetDir = if ($PerUser) { Join-Path $env:LOCALAPPDATA "Programs\CRMCodec" } else { Join-Path $env:ProgramFiles "CRMCodec" }
    New-Item -ItemType Directory -Path $TargetDir -Force | Out-Null
    $srcNorm = [System.IO.Path]::GetFullPath($SourceDir).TrimEnd('\')
    $dstNorm = [System.IO.Path]::GetFullPath($TargetDir).TrimEnd('\')
    if ($srcNorm -ine $dstNorm) {
        Clear-InstallDirectorySafe $TargetDir
    } else {
        Get-ChildItem -Path $TargetDir -Filter "*.old.*" -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    }
    $TargetDll = Join-Path $TargetDir "CRMThumbnailProvider.dll"
    $TargetMediaSourceDll = Join-Path $TargetDir "CRMMediaSource.dll"
    $TargetVideoDecoderDll = Join-Path $TargetDir "CRMVideoDecoder.dll"
    $TargetLibRaw = Join-Path $TargetDir "libraw.dll"
    $SrcMediaSourceDll = Join-Path $SourceDir "CRMMediaSource.dll"
    $SrcVideoDecoderDll = Join-Path $SourceDir "CRMVideoDecoder.dll"
    if (-not $ThumbnailsOnly -and (-not (Test-Path $SrcMediaSourceDll) -or -not (Test-Path $SrcVideoDecoderDll))) {
        Write-Error (T "CRMMediaSource.dll or CRMVideoDecoder.dll not found alongside CRMThumbnailProvider.dll." "CRMMediaSource.dll oder CRMVideoDecoder.dll wurde nicht neben CRMThumbnailProvider.dll gefunden.")
        exit 1
    }
    try {
        Copy-FileSafe $DllPath $TargetDll
        if (Test-Path $SrcMediaSourceDll) { Copy-FileSafe $SrcMediaSourceDll $TargetMediaSourceDll }
        if (Test-Path $SrcVideoDecoderDll) { Copy-FileSafe $SrcVideoDecoderDll $TargetVideoDecoderDll }
        Copy-FileSafe $LibRawDll $TargetLibRaw
        if (Test-Path $VcompDll) {
            Copy-FileSafe $VcompDll (Join-Path $TargetDir "vcomp140.dll")
        }
        foreach ($extra in @("Install.exe", "Uninstall.exe", "crm_probe.exe", "README.md", "LICENSE", "THIRD_PARTY_NOTICES.md", "LICENSE.LGPL.LibRaw.txt", "LICENSE.CDDL.LibRaw.txt", "COPYRIGHT.LibRaw.txt")) {
            $srcExtra = Join-Path $SourceDir $extra
            if (Test-Path $srcExtra) {
                Copy-FileSafe $srcExtra (Join-Path $TargetDir $extra)
            }
        }
        $srcScriptsDir = Join-Path $RepoRoot "scripts"
        if (-not (Test-Path (Join-Path $srcScriptsDir "install.ps1"))) {
            $srcScriptsDir = Join-Path $SourceDir "scripts"
        }
        if (Test-Path $srcScriptsDir) {
            $dstScriptsDir = Join-Path $TargetDir "scripts"
            New-Item -ItemType Directory -Force $dstScriptsDir | Out-Null
            foreach ($sn in @("install.ps1", "uninstall.ps1", "update.ps1")) {
                $sp = Join-Path $srcScriptsDir $sn
                if (Test-Path $sp) {
                    Copy-FileSafe $sp (Join-Path $dstScriptsDir $sn)
                }
            }
        }
    } catch {
        Write-Error (T "Target file in $TargetDir is currently locked and could not be swapped. Close Explorer windows/sign out or pass -RestartExplorer." "Zieldatei in $TargetDir ist gesperrt und konnte nicht getauscht werden. Bitte Explorer schliessen/abmelden oder -RestartExplorer nutzen.")
        exit 1
    }
}
if ($InPlace) {
    $TargetMediaSourceDll = Join-Path $TargetDir "CRMMediaSource.dll"
    $TargetVideoDecoderDll = Join-Path $TargetDir "CRMVideoDecoder.dll"
}

if (-not $PerUser) {
    foreach ($hkcuKey in @(
        "HKCU:\SOFTWARE\Classes\CLSID\$ClsidCodec",
        "HKCU:\SOFTWARE\Classes\CLSID\$ClsidPropHandler",
        "HKCU:\SOFTWARE\Classes\CLSID\$ClsidMediaSource",
        "HKCU:\SOFTWARE\Classes\CLSID\$ClsidVideoDecoder",
        "HKCU:\SOFTWARE\Classes\MediaFoundation\Transforms\e7a3c519-2b48-4d91-a0e2-8c31f954b217",
        "HKCU:\SOFTWARE\Classes\MediaFoundation\Transforms\Categories\d6c02d4b-6833-45b4-971a-05a4b04bab91\e7a3c519-2b48-4d91-a0e2-8c31f954b217",
        "HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\PropertySystem\PropertyHandlers\.crm",
        "HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\CRMCodec"
    )) {
        if (Test-Path $hkcuKey) {
            Remove-Item -Path $hkcuKey -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    foreach ($bshKey in @(
        "HKCU:\SOFTWARE\Microsoft\Windows Media Foundation\ByteStreamHandlers\.crm",
        "HKCU:\SOFTWARE\Microsoft\Windows Media Foundation\ByteStreamHandlers\video/x-canon-crm"
    )) {
        if (Test-Path $bshKey) {
            Remove-ItemProperty -Path $bshKey -Name $ClsidMediaSource -Force -ErrorAction SilentlyContinue
        }
    }
    $OldUserDir = Join-Path $env:LOCALAPPDATA "Programs\CRMCodec"
    if ((Test-Path $OldUserDir) -and ([System.IO.Path]::GetFullPath($OldUserDir).TrimEnd('\') -ine [System.IO.Path]::GetFullPath($TargetDir).TrimEnd('\'))) {
        Clear-InstallDirectorySafe $OldUserDir
        Remove-Item -Path $OldUserDir -Force -ErrorAction SilentlyContinue
    }
    & "$env:SystemRoot\System32\icacls.exe" "$TargetDir" /grant "*S-1-15-2-1:(OI)(CI)(RX)" /Q | Out-Null
}
Write-Host "   DLL: $TargetDll" -ForegroundColor Gray

Write-Host (T "[3/5] Registering .crm Shell & Media Foundation handlers via regsvr32..." "[3/5] Registriere .crm Shell- & Media-Foundation-Handler via regsvr32...") -ForegroundColor Cyan
$regArgsThumb = if ($PerUser) { "/s /n /i:user `"$TargetDll`"" } else { "/s `"$TargetDll`"" }
$regProc = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList $regArgsThumb -Wait -PassThru
if ($regProc.ExitCode -ne 0) {
    Write-Error "$(T 'regsvr32 failed with exit code' 'regsvr32 ist fehlgeschlagen mit Exit-Code') $($regProc.ExitCode)."
    exit $regProc.ExitCode
}

$hive = if ($PerUser) { "HKCU:" } else { "HKLM:" }
$crmRegKey = "$hive\SOFTWARE\CRMCodec"
if (-not $ThumbnailsOnly) {
    foreach ($mfDll in @($TargetMediaSourceDll, $TargetVideoDecoderDll)) {
        if (-not (Test-Path $mfDll)) {
            Write-Error (T "Missing Media Foundation binary: $mfDll" "Media-Foundation-DLL fehlt: $mfDll")
            exit 1
        }
        $regArgsMf = if ($PerUser) { "/s /n /i:user `"$mfDll`"" } else { "/s `"$mfDll`"" }
        $mfProc = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList $regArgsMf -Wait -PassThru
        if ($mfProc.ExitCode -ne 0) {
            Write-Error "$(T 'regsvr32 failed for' 'regsvr32 fehlgeschlagen fuer') ${mfDll}: $($mfProc.ExitCode)."
            exit $mfProc.ExitCode
        }
    }
    if (Test-Path $crmRegKey) {
        Remove-ItemProperty -Path $crmRegKey -Name "ThumbnailsOnly" -Force -ErrorAction SilentlyContinue
    }
} else {
    foreach ($mfDll in @($TargetMediaSourceDll, $TargetVideoDecoderDll)) {
        if (Test-Path $mfDll) {
            $unArgsMf = if ($PerUser) { "/u /s /n /i:user `"$mfDll`"" } else { "/u /s `"$mfDll`"" }
            Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList $unArgsMf -Wait -PassThru | Out-Null
        }
    }
    New-Item -Path $crmRegKey -Force | Out-Null
    New-ItemProperty -Path $crmRegKey -Name "ThumbnailsOnly" -PropertyType DWord -Value 1 -Force | Out-Null
}

Write-Host (T "[4/5] Verifying .crm Shell & codec registry entries..." "[4/5] Verifiziere .crm Shell- & Codec-Registry-Eintraege...") -ForegroundColor Cyan
$clsidPath = "$hive\SOFTWARE\Classes\CLSID\$ClsidCodec"
$propClsidPath = "$hive\SOFTWARE\Classes\CLSID\$ClsidPropHandler"
$extShellEx = "$hive\SOFTWARE\Classes\.crm\ShellEx\$ThumbShellExGuid"
$assocShellEx = "$hive\SOFTWARE\Classes\SystemFileAssociations\.crm\ShellEx\$ThumbShellExGuid"
$propExtPath = "$hive\SOFTWARE\Microsoft\Windows\CurrentVersion\PropertySystem\PropertyHandlers\.crm"

$requiredKeys = @(
    "Registry::HKEY_CLASSES_ROOT\CLSID\$ClsidCodec",
    $clsidPath,
    "$clsidPath\InprocServer32",
    "$propClsidPath\InprocServer32",
    $extShellEx,
    $assocShellEx,
    $propExtPath
)
if (-not $ThumbnailsOnly) {
    $requiredKeys += @(
        "$hive\SOFTWARE\Classes\CLSID\$ClsidMediaSource\InprocServer32",
        "$hive\SOFTWARE\Classes\CLSID\$ClsidVideoDecoder\InprocServer32",
        "$hive\SOFTWARE\Microsoft\Windows Media Foundation\ByteStreamHandlers\.crm"
    )
}
foreach ($requiredKey in $requiredKeys) {
    if (-not (Test-Path $requiredKey)) {
        Write-Error "$(T 'Expected registry key missing after regsvr32:' 'Erwarteter Registry-Key fehlt nach regsvr32:') $requiredKey"
        exit 1
    }
}
Write-Host (T "   COM, Shell & codec registry keys verified." "   COM, Shell & Codec Registry-Keys verifiziert.") -ForegroundColor Green

$thumbCacheDir = Join-Path $env:LOCALAPPDATA "Microsoft\Windows\Explorer"
if ($RestartExplorer) {
    Write-Host (T "[5/5] Restarting Explorer cleanly and clearing thumbnail cache..." "[5/5] Beende Explorer geordnet, leere Thumbnail-Cache und starte Explorer im Benutzerkontext neu...") -ForegroundColor Cyan
    & "$env:SystemRoot\System32\taskkill.exe" /IM explorer.exe 2>$null | Out-Null
    Start-Sleep -Milliseconds 1500
    if (Test-Path $thumbCacheDir) {
        Get-ChildItem -Path $thumbCacheDir -Filter "thumbcache_*.db" -Force -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
        Get-ChildItem -Path $thumbCacheDir -Filter "iconcache_*.db" -Force -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    }
    $activeExplorer = Get-Process -Name "explorer" -ErrorAction SilentlyContinue | Where-Object { $_.Threads.Count -gt 5 }
    if (-not $activeExplorer) {
        Start-Process -FilePath "$env:WINDIR\System32\runas.exe" -ArgumentList "/trustlevel:0x20000 `"$env:WINDIR\explorer.exe`"" -WindowStyle Hidden -ErrorAction SilentlyContinue
    }
} else {
    Write-Host (T "[5/5] Explorer left running (no restart)." "[5/5] Explorer bleibt stabil aktiv (kein Neustart).") -ForegroundColor Green
    Write-Host (T "   Tip: If old cached .crm icons remain visible, run Disk Cleanup (cleanmgr.exe -> Thumbnails)." "   Hinweis: Falls alte gecachte .crm-Symbole sichtbar bleiben, einfach ueber Datentraegerbereinigung (cleanmgr.exe -> Miniaturansichten) leeren.") -ForegroundColor Gray
}

Write-Host (T "`nInstallation complete! .CRM files now render thumbnails via CRMThumbnailProvider.dll." "`nInstallation abgeschlossen! .CRM-Dateien zeigen nun Thumbnails ueber CRMThumbnailProvider.dll.") -ForegroundColor Green
