<#
.SYNOPSIS
    Updates Canon CRM Cinema RAW Light Codec in-place (from GitHub Releases or a local package folder).
    Automatically detects system-wide (Program Files / HKLM) or per-user (%LocalAppData% / HKCU) installs.
.PARAMETER SourceDir
    Optional local directory containing the new CRMThumbnailProvider.dll and libraw.dll.
.PARAMETER FromGitHub
    Forces checking and downloading the latest release from GitHub even if local files exist.
.PARAMETER Force
    Reinstalls even if the installed version matches or exceeds the latest release.
.PARAMETER CheckOnly
    Only checks and displays the installed vs. latest GitHub release version without making changes.
#>
[CmdletBinding()]
param(
    [string]$SourceDir = "",
    [switch]$FromGitHub,
    [switch]$Force,
    [switch]$CheckOnly
)

$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

$IsGerman = ([System.Globalization.CultureInfo]::CurrentUICulture.TwoLetterISOLanguageName -eq 'de')
function T([string]$En, [string]$De) { if ($IsGerman) { $De } else { $En } }

$RepoApiUrl = "https://api.github.com/repos/felix-henry/windows-crm-raw-codec/releases/latest"
$ClsidCodec = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
$ThumbShellExGuid = "{E357FCCD-A995-4576-B01F-234630154E96}"
$MainDllName = "CRMThumbnailProvider.dll"

$SystemDir = Join-Path $env:ProgramFiles "CRMCodec"
$UserDir = Join-Path $env:LOCALAPPDATA "Programs\CRMCodec"
$HkcuClsid = "HKCU:\SOFTWARE\Classes\CLSID\$ClsidCodec"
$HklmClsid = "HKLM:\SOFTWARE\Classes\CLSID\$ClsidCodec"

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

$TargetScope = "Machine"
$TargetDir = $SystemDir
if ((Test-Path "$HkcuClsid\InprocServer32") -or ((Test-Path (Join-Path $UserDir $MainDllName)) -and -not (Test-Path (Join-Path $SystemDir $MainDllName)))) {
    $TargetScope = "User"
    $TargetDir = $UserDir
    $regDll = (Get-ItemProperty -Path "$HkcuClsid\InprocServer32" -ErrorAction SilentlyContinue)."(default)"
    if ($regDll -and (Test-Path (Split-Path -Parent $regDll))) {
        $TargetDir = Split-Path -Parent $regDll
    }
} elseif (Test-Path "$HklmClsid\InprocServer32") {
    $regDll = (Get-ItemProperty -Path "$HklmClsid\InprocServer32" -ErrorAction SilentlyContinue)."(default)"
    if ($regDll -and (Test-Path (Split-Path -Parent $regDll))) {
        $TargetDir = Split-Path -Parent $regDll
    }
}

function Get-InstalledCodecVersion {
    $dll = Join-Path $TargetDir $MainDllName
    if (-not (Test-Path $dll)) { return $null }
    try {
        $rawVer = (Get-Item $dll).VersionInfo.FileVersion
        if ($rawVer) { return [version]($rawVer.Split(' ')[0]) }
    } catch {}
    return $null
}

function Normalize-Version([string]$tag) {
    $clean = ($tag.Trim().TrimStart('v', 'V') -split '-')[0]
    $parts = $clean.Split('.')
    while ($parts.Count -lt 4) { $parts += "0" }
    return [version](($parts[0..3]) -join '.')
}

function Schedule-DeleteOnReboot([string]$Path) {
    if (-not ("CrmWin32UpdateOps" -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class CrmWin32UpdateOps {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern bool MoveFileEx(string lpExistingFileName, string lpNewFileName, int dwFlags);
}
"@
    }
    [void][CrmWin32UpdateOps]::MoveFileEx($Path, $null, 4)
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

$installedVer = Get-InstalledCodecVersion
Write-Host (T "Install scope     : " "Installations-Typ    : ") -NoNewline -ForegroundColor Cyan
Write-Host "$TargetScope ($TargetDir)"
Write-Host (T "Installed version : " "Installierte Version : ") -NoNewline -ForegroundColor Cyan
Write-Host ($(if ($installedVer) { $installedVer.ToString() } else { T "Not installed" "Nicht installiert" }))

$RepoRoot = Split-Path -Parent $PSScriptRoot
$TargetDirNormalized = [System.IO.Path]::GetFullPath($TargetDir).TrimEnd('\')
$localCandidate = $null
if (-not [string]::IsNullOrWhiteSpace($SourceDir)) {
    $localCandidate = $SourceDir
} elseif (-not $FromGitHub) {
    foreach ($dir in @($RepoRoot, (Join-Path $RepoRoot "build\bin"), (Join-Path $RepoRoot "build\bin\Release"))) {
        if ((Test-Path (Join-Path $dir $MainDllName)) -and (Test-Path (Join-Path $dir "libraw.dll"))) {
            $dirNormalized = [System.IO.Path]::GetFullPath($dir).TrimEnd('\')
            if ($dirNormalized -ieq $TargetDirNormalized) { continue }
            $localCandidate = $dir
            break
        }
    }
}

$tempExtractDir = $null
try {
    if ($CheckOnly -or $FromGitHub -or -not $localCandidate) {
        Write-Host (T "Checking latest release on GitHub..." "Pruefe neuestes Release auf GitHub...") -ForegroundColor Cyan
        $headers = @{ "User-Agent" = "CRMCodec-Updater" }
        $release = Invoke-RestMethod -Uri $RepoApiUrl -Headers $headers -TimeoutSec 30 -UseBasicParsing
        $remoteVer = Normalize-Version $release.tag_name
        Write-Host (T "Latest GitHub tag : " "Neuestes GitHub-Tag  : ") -NoNewline -ForegroundColor Cyan
        Write-Host "$($release.tag_name) ($remoteVer)"

        if ($CheckOnly) {
            if ($installedVer -and $installedVer -ge $remoteVer) {
                Write-Host (T "You are already up to date." "Du bist bereits auf dem neuesten Stand.") -ForegroundColor Green
            } else {
                Write-Host (T "A newer version is available!" "Eine neuere Version ist verfuegbar!") -ForegroundColor Yellow
            }
            return
        }

        if ($installedVer -and ($installedVer -ge $remoteVer) -and -not $Force) {
            Write-Host (T "Already up to date ($installedVer). Use -Force to reinstall." "Bereits aktuell ($installedVer). Nutze -Force fuer eine Neuinstallation.") -ForegroundColor Green
            return
        }

        $targetArch = "x64"
        try {
            if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant() -eq "arm64") {
                $targetArch = "arm64"
            }
        } catch {
            if ($env:PROCESSOR_ARCHITECTURE -ieq "ARM64") { $targetArch = "arm64" }
        }

        $zipAsset = $release.assets | Where-Object { $_.name -like "*$targetArch*portable*.zip" } | Select-Object -First 1
        if (-not $zipAsset -and $targetArch -eq "x64") {
            $zipAsset = $release.assets | Where-Object { $_.name -like "*portable*.zip" -and $_.name -notlike "*arm64*" } | Select-Object -First 1
        }
        if (-not $zipAsset) {
            Write-Error (T "No portable ZIP asset ($targetArch) found in release $($release.tag_name)." "Kein portables ZIP-Asset ($targetArch) im Release $($release.tag_name) gefunden.")
            exit 1
        }

        $tempRoot = Join-Path $env:TEMP "CRMCodecUpdate_$([Guid]::NewGuid().ToString('N'))"
        $zipFile = Join-Path $tempRoot $zipAsset.name
        $tempExtractDir = Join-Path $tempRoot "pkg"
        New-Item -ItemType Directory -Force $tempExtractDir | Out-Null

        Write-Host (T "Downloading $($zipAsset.name)..." "Lade $($zipAsset.name) herunter...") -ForegroundColor Cyan
        Invoke-WebRequest -Uri $zipAsset.browser_download_url -OutFile $zipFile -TimeoutSec 60 -UseBasicParsing

        $sumsAsset = $release.assets | Where-Object { $_.name -eq "SHA256SUMS.txt" } | Select-Object -First 1
        if ($sumsAsset) {
            $sumsFile = Join-Path $tempRoot "SHA256SUMS.txt"
            Invoke-WebRequest -Uri $sumsAsset.browser_download_url -OutFile $sumsFile -TimeoutSec 30 -UseBasicParsing
            $expectedLine = Get-Content -Path $sumsFile | Where-Object { $_ -match ("^([0-9a-fA-F]{64})\s+\*?" + [regex]::Escape($zipAsset.name) + "$") } | Select-Object -First 1
            if ($expectedLine -and ($expectedLine -match "^([0-9a-fA-F]{64})\s+")) {
                $expectedHash = $Matches[1].ToLowerInvariant()
                $actualHash = (Get-FileHash -Path $zipFile -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($actualHash -ne $expectedHash) {
                    Write-Error (T "SHA256 verification failed for $($zipAsset.name)! Expected $expectedHash, got $actualHash." "SHA256-Pruefung fuer $($zipAsset.name) fehlgeschlagen! Erwartet $expectedHash, erhalten $actualHash.")
                    exit 1
                }
                Write-Host (T "SHA256 verified ($($actualHash.Substring(0, 12))...)." "SHA256 geprueft ($($actualHash.Substring(0, 12))...).") -ForegroundColor Green
            }
        }

        for ($attempt = 1; $attempt -le 3; $attempt++) {
            try {
                Expand-Archive -Path $zipFile -DestinationPath $tempExtractDir -Force
                break
            } catch {
                if ($attempt -eq 3) { throw }
                Start-Sleep -Milliseconds 600
                Remove-Item -Path "$tempExtractDir\*" -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
        $localCandidate = $tempExtractDir
    } else {
        Write-Host (T "Using local package : $localCandidate" "Verwende lokales Paket : $localCandidate") -ForegroundColor Gray
        $newDll = Join-Path $localCandidate $MainDllName
        $newVer = [version]((Get-Item $newDll).VersionInfo.FileVersion.Split(' ')[0])
        if ($installedVer -and ($installedVer -ge $newVer) -and -not $Force) {
            Write-Host (T "Installed version ($installedVer) is already >= local version ($newVer). Use -Force to overwrite." "Installierte Version ($installedVer) ist bereits >= lokale Version ($newVer). Nutze -Force zum Ueberschreiben.") -ForegroundColor Green
            return
        }
    }

    if ($TargetScope -eq "Machine" -and -not $isAdmin) {
        Write-Error (T "Administrator privileges are required to update a system-wide installation. Please run PowerShell as Administrator." "Fuer das Update einer systemweiten Installation sind Administratorrechte erforderlich. Bitte PowerShell als Administrator ausfuehren.")
        exit 1
    }

    New-Item -ItemType Directory -Path $TargetDir -Force | Out-Null
    Clear-InstallDirectorySafe $TargetDir

    Write-Host (T "Updating files in $TargetDir..." "Aktualisiere Dateien in $TargetDir...") -ForegroundColor Cyan
    foreach ($req in @($MainDllName, "libraw.dll")) {
        $src = Join-Path $localCandidate $req
        if (-not (Test-Path $src)) {
            Write-Error (T "Missing required file: $src" "Benoetigte Datei fehlt: $src")
            exit 1
        }
        Copy-FileSafe $src (Join-Path $TargetDir $req)
    }

    foreach ($opt in @("vcomp140.dll", "crm_probe.exe", "test_thumb.exe", "Install.exe", "Uninstall.exe", "README.md", "LICENSE", "THIRD_PARTY_NOTICES.md", "LICENSE.LGPL.LibRaw.txt", "LICENSE.CDDL.LibRaw.txt", "COPYRIGHT.LibRaw.txt")) {
        $src = Join-Path $localCandidate $opt
        if (Test-Path $src) {
            Copy-FileSafe $src (Join-Path $TargetDir $opt)
        }
    }

    $srcScriptsDir = Join-Path $localCandidate "scripts"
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

    $targetDll = Join-Path $TargetDir $MainDllName
    if ($TargetScope -eq "Machine") {
        & "$env:SystemRoot\System32\icacls.exe" "$TargetDir" /grant "*S-1-15-2-1:(OI)(CI)(RX)" /Q | Out-Null
        $regArgs = "/s `"$targetDll`""
        $regHive = "HKLM:"
    } else {
        $regArgs = "/s /n /i:user `"$targetDll`""
        $regHive = "HKCU:"
    }

    $regProc = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList $regArgs -Wait -PassThru
    if ($regProc.ExitCode -ne 0) {
        Write-Error "$(T 'regsvr32 failed with exit code' 'regsvr32 ist fehlgeschlagen mit Exit-Code') $($regProc.ExitCode)."
        exit $regProc.ExitCode
    }

    $clsidReg = "$regHive\SOFTWARE\Classes\CLSID\$ClsidCodec"
    $extShellEx = "$regHive\SOFTWARE\Classes\.crm\ShellEx\$ThumbShellExGuid"
    $assocShellEx = "$regHive\SOFTWARE\Classes\SystemFileAssociations\.crm\ShellEx\$ThumbShellExGuid"
    if (-not (Test-Path "$clsidReg\InprocServer32") -or -not (Test-Path $extShellEx) -or -not (Test-Path $assocShellEx)) {
        Write-Error (T ".crm Shell registry verification failed after update." ".crm Shell-Registry-Pruefung nach dem Update fehlgeschlagen.")
        exit 1
    }

    $uninstKey = "$regHive\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\CRMCodec"
    if (Test-Path $uninstKey) {
        $newVerObj = Get-InstalledCodecVersion
        if ($newVerObj) {
            Set-ItemProperty -Path $uninstKey -Name "DisplayVersion" -Value $newVerObj.ToString() -ErrorAction SilentlyContinue
        }
    }

    $updatedVer = Get-InstalledCodecVersion
    Write-Host (T "`nUpdate complete! Active version: $updatedVer" "`nUpdate abgeschlossen! Aktive Version: $updatedVer") -ForegroundColor Green
    if (Get-ChildItem -Path $TargetDir -Filter "*.old.*" -ErrorAction SilentlyContinue) {
        Write-Host (T "Note: Previously loaded DLLs were safely swapped and scheduled for cleanup on next reboot." "Hinweis: Zuvor geladene DLLs wurden sauber ausgetauscht und werden beim naechsten Neustart automatisch bereinigt.") -ForegroundColor Yellow
    }
} finally {
    if ($tempExtractDir) {
        $parent = Split-Path -Parent $tempExtractDir
        Remove-Item -Path $parent -Recurse -Force -ErrorAction SilentlyContinue
    }
}
