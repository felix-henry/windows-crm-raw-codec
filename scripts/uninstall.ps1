<#
.SYNOPSIS
    Cleanly unregisters and removes CRMThumbnailProvider.dll from Windows Shell & COM (machine-wide and per-user).
.PARAMETER DllPath
    Optional path to CRMThumbnailProvider.dll if not present in the registry.
.PARAMETER RestartExplorer
    Gracefully restarts explorer.exe in the user context.
#>
[CmdletBinding()]
param(
    [string]$DllPath = "",
    [switch]$RestartExplorer
)

$ErrorActionPreference = "Stop"

$IsGerman = ([System.Globalization.CultureInfo]::CurrentUICulture.TwoLetterISOLanguageName -eq 'de')
function T([string]$En, [string]$De) { if ($IsGerman) { $De } else { $En } }

$ClsidCodec = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
$ThumbShellExGuid = "{E357FCCD-A995-4576-B01F-234630154E96}"

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

$hklmClsid = "HKLM:\SOFTWARE\Classes\CLSID\$ClsidCodec"
$hklmUninstall = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\CRMCodec"
$ProgramFilesDir = Join-Path $env:ProgramFiles "CRMCodec"

if (-not $isAdmin -and ((Test-Path $hklmClsid) -or (Test-Path $ProgramFilesDir) -or (Test-Path $hklmUninstall))) {
    Write-Error (T "This script must be run as Administrator to remove the system-wide installation." "Fuer die Entfernung der systemweiten Installation muss dieses Skript als Administrator ausgefuehrt werden.")
    exit 1
}

function Remove-OwnedShellEx([string]$ShellExKey) {
    if (Test-Path $ShellExKey) {
        $val = (Get-ItemProperty -Path $ShellExKey -ErrorAction SilentlyContinue)."(default)"
        if ($val -ieq $ClsidCodec) {
            Remove-Item -Path $ShellExKey -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

function Remove-Scope([string]$ScopeName, [string]$RegHivePrefix, [string]$Folder, [bool]$PerUser) {
    $clsidKey = "$RegHivePrefix\SOFTWARE\Classes\CLSID\$ClsidCodec"
    $uninstKey = "$RegHivePrefix\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\CRMCodec"

    $dllToUnreg = $DllPath
    if ([string]::IsNullOrWhiteSpace($dllToUnreg) -and (Test-Path "$clsidKey\InprocServer32")) {
        $dllToUnreg = (Get-ItemProperty -Path "$clsidKey\InprocServer32" -ErrorAction SilentlyContinue)."(default)"
    }
    if (-not [string]::IsNullOrWhiteSpace($dllToUnreg) -and (Test-Path $dllToUnreg)) {
        $args = if ($PerUser) { "/u /s /n /i:user `"$dllToUnreg`"" } else { "/u /s `"$dllToUnreg`"" }
        $proc = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList $args -Wait -PassThru
        if ($proc.ExitCode -ne 0) {
            Write-Warning "$(T 'regsvr32 /u returned exit code' 'regsvr32 /u lieferte Exit-Code') $($proc.ExitCode) ($ScopeName). $(T 'Cleaning up registry anyway.' 'Registry wird trotzdem bereinigt.')"
        }
    }

    Remove-OwnedShellEx "$RegHivePrefix\SOFTWARE\Classes\.crm\ShellEx\$ThumbShellExGuid"
    Remove-OwnedShellEx "$RegHivePrefix\SOFTWARE\Classes\SystemFileAssociations\.crm\ShellEx\$ThumbShellExGuid"

    $approvedKey = "$RegHivePrefix\SOFTWARE\Microsoft\Windows\CurrentVersion\Shell Extensions\Approved"
    if (Test-Path $approvedKey) {
        Remove-ItemProperty -Path $approvedKey -Name $ClsidCodec -Force -ErrorAction SilentlyContinue
    }

    foreach ($k in @($clsidKey, $uninstKey)) {
        if (Test-Path $k) {
            Remove-Item -Path $k -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    if (Test-Path $Folder) {
        Write-Host (T "   Removing folder ($Folder)..." "   Entferne Installationsverzeichnis ($Folder)...") -ForegroundColor Cyan
        Remove-Item -Path $Folder -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host (T "[1/3] Unregistering .crm Shell handler..." "[1/3] Deregistriere .crm Shell-Handler...") -ForegroundColor Cyan
$UserDir = Join-Path $env:LOCALAPPDATA "Programs\CRMCodec"
Remove-Scope "HKCU" "HKCU:" $UserDir $true
if ($isAdmin) {
    Write-Host (T "[2/3] Removing system-wide installation..." "[2/3] Entferne systemweite Installation...") -ForegroundColor Cyan
    Remove-Scope "HKLM" "HKLM:" $ProgramFilesDir $false
} else {
    Write-Host (T "[2/3] Per-user cleanup complete." "[2/3] Benutzer-Bereinigung abgeschlossen.") -ForegroundColor Green
}

if ($RestartExplorer) {
    Write-Host (T "[3/3] Restarting Explorer cleanly..." "[3/3] Starte Explorer im Benutzerkontext neu...") -ForegroundColor Cyan
    & "$env:SystemRoot\System32\taskkill.exe" /IM explorer.exe 2>$null | Out-Null
    Start-Sleep -Milliseconds 1500
    $thumbCacheDir = Join-Path $env:LOCALAPPDATA "Microsoft\Windows\Explorer"
    if (Test-Path $thumbCacheDir) {
        Get-ChildItem -Path $thumbCacheDir -Filter "thumbcache_*.db" -Force -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    }
    $activeExplorer = Get-Process -Name "explorer" -ErrorAction SilentlyContinue | Where-Object { $_.Threads.Count -gt 5 }
    if (-not $activeExplorer) {
        Start-Process -FilePath "$env:WINDIR\System32\runas.exe" -ArgumentList "/trustlevel:0x20000 `"$env:WINDIR\explorer.exe`"" -WindowStyle Hidden -ErrorAction SilentlyContinue
    }
} else {
    Write-Host (T "[3/3] Explorer left running." "[3/3] Explorer bleibt aktiv.") -ForegroundColor Green
}

Write-Host (T "`nUninstallation complete." "`nDeinstallation abgeschlossen.") -ForegroundColor Green
