<#
.SYNOPSIS
    Verifies release package checksums, portable ZIP contents (excluding test binaries), and live Setup/Upgrade/Uninstall E2E behavior.
#>
[CmdletBinding()]
param(
    [ValidateSet("auto", "x64", "arm64")]
    [string]$Arch = "auto",
    [switch]$IncludeInstallTests
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "TestHelpers.ps1")
$ctx = Resolve-CrmTestContext -Arch $Arch

if (Test-Path $ctx.DistDir) {
    $sumsPath = Join-Path $ctx.DistDir "SHA256SUMS.txt"
    $zipPath = Join-Path $ctx.DistDir "CRMCodec-$($ctx.Arch)-portable.zip"
    if (Test-Path $sumsPath) {
        Get-Content -Path $sumsPath | ForEach-Object {
            if ($_ -match "^([0-9a-fA-F]{64})\s+\*?(.+)$") {
                $expected = $Matches[1].ToLowerInvariant()
                $targetFile = Join-Path $ctx.DistDir $Matches[2].Trim()
                if (-not (Test-Path $targetFile)) { throw "Missing asset from SHA256SUMS.txt: $targetFile" }
                $actual = (Get-FileHash -Path $targetFile -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($actual -ne $expected) { throw "SHA256 mismatch for $($Matches[2]): expected $expected, got $actual" }
            }
        }
        Write-Host "   SHA256SUMS.txt verified." -ForegroundColor Green
    }
    if (Test-Path $zipPath) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
        try {
            $entryNames = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
            foreach ($e in $zip.Entries) {
                if ($e.FullName.Contains("\")) {
                    throw "Portable ZIP entry contains backslash instead of forward slash: $($e.FullName)"
                }
                if ($e.Length -le 0) {
                    throw "Portable ZIP entry is empty: $($e.FullName)"
                }
                $s = $e.Open()
                $s.Dispose()
                [void]$entryNames.Add($e.FullName)
            }
            foreach ($req in @("CRMThumbnailProvider.dll", "CRMMediaSource.dll", "CRMVideoDecoder.dll", "libraw.dll", "Install.exe", "Uninstall.exe", "crm_probe.exe", "LICENSE", "THIRD_PARTY_NOTICES.md", "scripts/install.ps1", "scripts/uninstall.ps1", "scripts/update.ps1")) {
                if (-not $entryNames.Contains($req)) {
                    throw "Portable ZIP missing required entry: $req"
                }
            }
            foreach ($forbidden in @("test_thumb.exe", "test_mf_source.exe", "test_mf_decoder.exe", "test_mf_playback.exe")) {
                if ($entryNames.Contains($forbidden)) {
                    throw "Portable ZIP must not ship internal test binary: $forbidden"
                }
            }
        } finally {
            $zip.Dispose()
        }
        Write-Host "   Portable ZIP entries & slash layout verified ($zipPath)." -ForegroundColor Green
    }
}

if (-not $IncludeInstallTests) {
    Write-Host "=== Live Install/Uninstall E2E tests skipped (pass -IncludeInstallTests to run) ===" -ForegroundColor Gray
    return
}

Write-Host "=== End-to-End Setup / Shell / Lock-Safe Upgrade / Uninstall tests ===" -ForegroundColor Cyan
$setupExe = Join-Path $ctx.DistDir "CRMCodec-Setup-$($ctx.Arch)-v$($ctx.AppVersion).exe"
if (-not (Test-Path $setupExe)) {
    throw "Setup installer not found at $setupExe. Run scripts\build.ps1 -Package first."
}

$testThumbExe = Join-Path $ctx.BuildBin "test_thumb.exe"
$localCrm = Get-FirstLocalCrmSample -RepoRoot $ctx.RepoRoot
$clsidGuid = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
$propClsidGuid = "{A2C4E891-5D73-4F02-9B14-6E8A0D3C7519}"
$srcClsidGuid = "{D4E91F0A-6C2B-4B8E-9D1A-3F58C207E4A1}"
$decClsidGuid = "{E7A3C519-2B48-4D91-A0E2-8C31F954B217}"
$tmpE2eDir = Join-Path $env:TEMP "CRME2E_$([Guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force $tmpE2eDir | Out-Null

$userDir = Join-Path $env:LOCALAPPDATA "Programs\CRMCodec"
$userUninstall = Join-Path $userDir "Uninstall.exe"
$hkcuClsid = "HKCU:\SOFTWARE\Classes\CLSID\$clsidGuid"
$hkcuSrcClsid = "HKCU:\SOFTWARE\Classes\CLSID\$srcClsidGuid"
$hkcuDecClsid = "HKCU:\SOFTWARE\Classes\CLSID\$decClsidGuid"

try {
    Invoke-WithHkcuThumbMode -Mode $null -ScriptBlock {
        # Per-User Setup install + Live Shell / PropertyStore / MF COM Playback verification
        $p = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet" -Wait -PassThru
        if ($p.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet failed with $($p.ExitCode)" }
        Assert-RegisteredShellWorks "PerUser" "HKCU:" $userDir $testThumbExe $localCrm $tmpE2eDir

        # Thumbnails-only toggle E2E (--thumbnails-only -> cleanly unregisters MF Source/MFT while preserving Thumbnails + Properties)
        $pThumbsOnly = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet --thumbnails-only" -Wait -PassThru
        if ($pThumbsOnly.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet --thumbnails-only failed with $($pThumbsOnly.ExitCode)" }
        $thumbsOnlyVal = (Get-ItemProperty -Path "HKCU:\SOFTWARE\CRMCodec" -Name "ThumbnailsOnly" -ErrorAction SilentlyContinue).ThumbnailsOnly
        if ($thumbsOnlyVal -ne 1) { throw "Setup.exe --thumbnails-only did not set ThumbnailsOnly=1 (got '$thumbsOnlyVal')" }
        Assert-RegisteredShellWorks "PerUser-ThumbsOnly" "HKCU:" $userDir $testThumbExe $localCrm $tmpE2eDir -ThumbnailsOnly
        Remove-ItemProperty -Path "HKCU:\SOFTWARE\CRMCodec" -Name "ThumbnailsOnly" -ErrorAction SilentlyContinue

        # Restore full package before LUT & Lock-Safe Swap tests
        $pFull = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet --full-package" -Wait -PassThru
        if ($pFull.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet --full-package failed with $($pFull.ExitCode)" }
        Assert-RegisteredShellWorks "PerUser-RestoredFull" "HKCU:" $userDir $testThumbExe $localCrm $tmpE2eDir

        # Installer --thumb-lut / --video-lut preferences & HKCU Registry Tuning
        Invoke-WithHkcuThumbMode -Mode $null -ScriptBlock {
            $hkcuReg = "HKCU:\SOFTWARE\CRMCodec"
            $hadLogKey = Test-Path $hkcuReg
            $prevLogMode = if ($hadLogKey) { (Get-ItemProperty -Path $hkcuReg -Name "LogLutMode" -ErrorAction SilentlyContinue).LogLutMode } else { $null }
            try {
                $pLut = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet --thumb-lut --video-lut" -Wait -PassThru
                if ($pLut.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet --thumb-lut --video-lut failed with $($pLut.ExitCode)" }
                $lutModeVal = (Get-ItemProperty -Path $hkcuReg -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode
                if ($lutModeVal -ne 0) { throw "Setup.exe --thumb-lut did not set ThumbnailMode=0 (got '$lutModeVal')" }
                $videoLutVal = (Get-ItemProperty -Path $hkcuReg -Name "LogLutMode" -ErrorAction SilentlyContinue).LogLutMode
                if ($videoLutVal -ne 1) { throw "Setup.exe --video-lut did not set LogLutMode=1 (got '$videoLutVal')" }
                Assert-RegisteredShellWorks "PerUser-SetupLuts" "HKCU:" $userDir $testThumbExe $localCrm $tmpE2eDir

                $pNoLut = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet" -Wait -PassThru
                if ($pNoLut.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet (default no-lut) failed with $($pNoLut.ExitCode)" }
                $defaultModeVal = (Get-ItemProperty -Path $hkcuReg -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode
                if ($null -ne $defaultModeVal) { throw "Setup.exe without --thumb-lut should clear ThumbnailMode to default original preview (got '$defaultModeVal')" }
                $defaultVideoVal = (Get-ItemProperty -Path $hkcuReg -Name "LogLutMode" -ErrorAction SilentlyContinue).LogLutMode
                if ($null -ne $defaultVideoVal) { throw "Setup.exe without --video-lut should clear LogLutMode to default authentic playback (got '$defaultVideoVal')" }
                Assert-RegisteredShellWorks "PerUser-SetupDefault" "HKCU:" $userDir $testThumbExe $localCrm $tmpE2eDir

                New-Item -Path $hkcuReg -Force | Out-Null
                New-ItemProperty -Path $hkcuReg -Name "ThumbnailMode" -PropertyType DWord -Value 2 -Force | Out-Null
                Assert-RegisteredShellWorks "PerUser-Tuning" "HKCU:" $userDir $testThumbExe $localCrm $tmpE2eDir
            } finally {
                if ($null -ne $prevLogMode) {
                    New-Item -Path $hkcuReg -Force | Out-Null
                    Set-ItemProperty -Path $hkcuReg -Name "LogLutMode" -Value $prevLogMode -Force
                } elseif (Test-Path $hkcuReg) {
                    Remove-ItemProperty -Path $hkcuReg -Name "LogLutMode" -ErrorAction SilentlyContinue
                }
            }
        }

        # Lock-safe in-place Setup upgrade & update.ps1 while CRMThumbnailProvider.dll is loaded
        foreach ($stale in @("obsolete_file.txt", "scripts\obsolete_script.ps1")) {
            New-Item -ItemType File -Path (Join-Path $userDir $stale) -Force | Out-Null
        }
        $dllToLock = Join-Path $userDir "CRMThumbnailProvider.dll"
        $lockScript = "Add-Type -MemberDefinition '[DllImport(`"kernel32.dll`", CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibraryW(string p);' -Name K32 -Namespace LockTest; [void][LockTest.K32]::LoadLibraryW('$($dllToLock.Replace("'", "''"))'); Start-Sleep -Seconds 8"
        $lockEnc = [Convert]::ToBase64String([System.Text.Encoding]::Unicode.GetBytes($lockScript))
        $lockHolder = Start-Process -FilePath "powershell.exe" -ArgumentList "-NoProfile -EncodedCommand $lockEnc" -PassThru -WindowStyle Hidden
        Start-Sleep -Milliseconds 1000
        try {
            $pUp = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet" -Wait -PassThru
            if ($pUp.ExitCode -ne 0) { throw "Locked-DLL in-place Setup upgrade failed with $($pUp.ExitCode)" }
            foreach ($stale in @("obsolete_file.txt", "scripts\obsolete_script.ps1")) {
                if (Test-Path (Join-Path $userDir $stale)) { throw "Setup upgrade left obsolete file behind: $stale" }
            }
            New-Item -ItemType File -Path (Join-Path $userDir "obsolete_update.txt") -Force | Out-Null
            & (Join-Path $ctx.RepoRoot "scripts\update.ps1") -SourceDir $ctx.BuildBin -Force
            if ($LASTEXITCODE -ne 0) { throw "update.ps1 in-place per-user update failed" }
            if (Test-Path (Join-Path $userDir "obsolete_update.txt")) { throw "update.ps1 left obsolete file behind" }
        } finally {
            if ($lockHolder -and -not $lockHolder.HasExited) {
                $lockHolder.WaitForExit(10000) | Out-Null
            }
        }

        # Uninstall.exe /quiet --currentuser verification
        if (-not (Test-Path $userUninstall)) { throw "Missing $userUninstall" }
        $pUn = Start-Process -FilePath $userUninstall -ArgumentList "/quiet --currentuser" -Wait -PassThru
        if ($pUn.ExitCode -ne 0) { throw "Per-user Uninstall.exe /quiet failed with $($pUn.ExitCode)" }
        if ((Test-Path $hkcuClsid) -or
            (Test-Path "HKCU:\SOFTWARE\Classes\CLSID\$propClsidGuid") -or
            (Test-Path $hkcuSrcClsid) -or
            (Test-Path $hkcuDecClsid) -or
            (Test-Path (Join-Path $userDir "CRMThumbnailProvider.dll")) -or
            (Test-Path (Join-Path $userDir "CRMMediaSource.dll")) -or
            (Test-Path (Join-Path $userDir "CRMVideoDecoder.dll")) -or
            (Test-Path (Join-Path $userDir "libraw.dll"))) {
            throw "Per-user uninstall left codec artifacts behind (hkcu=$(Test-Path $hkcuClsid), src=$(Test-Path $hkcuSrcClsid), dec=$(Test-Path $hkcuDecClsid), dll=$(Test-Path (Join-Path $userDir 'CRMThumbnailProvider.dll')))"
        }
        Write-Host "   Per-User Setup + Shell/Props/MF-COM + ThumbnailsOnly + Lock-Safe Swap + Uninstall: OK" -ForegroundColor Green

        # Machine-Wide Setup install + shadowing HKCU cleanup (if elevated, e.g. CI runners)
        $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
        $principal = New-Object Security.Principal.WindowsPrincipal($identity)
        if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
            foreach ($oldClsid in @($hkcuClsid, $hkcuSrcClsid, $hkcuDecClsid)) {
                New-Item -Path "$oldClsid\InprocServer32" -Force | Out-Null
                Set-ItemProperty -Path "$oldClsid\InprocServer32" -Name "(default)" -Value "C:\NonExistent\OldCodec.dll"
            }

            $pSys = Start-Process -FilePath $setupExe -ArgumentList "/ALLUSERS /quiet" -Wait -PassThru
            if ($pSys.ExitCode -ne 0) { throw "Setup.exe /ALLUSERS /quiet failed with $($pSys.ExitCode)" }
            if ((Test-Path $hkcuClsid) -or (Test-Path $hkcuSrcClsid) -or (Test-Path $hkcuDecClsid)) {
                throw "System-wide Setup did not clean up shadowing HKCU CLSID registrations!"
            }
            $sysDir = Join-Path $env:ProgramFiles "CRMCodec"
            Assert-RegisteredShellWorks "MachineWide" "HKLM:" $sysDir $testThumbExe $localCrm $tmpE2eDir

            $sysUn = Join-Path $sysDir "Uninstall.exe"
            $pSysUn = Start-Process -FilePath $sysUn -ArgumentList "/quiet" -Wait -PassThru
            if ($pSysUn.ExitCode -ne 0) { throw "Machine-wide Uninstall.exe /quiet failed with $($pSysUn.ExitCode)" }
            $hklmClsid = "HKLM:\SOFTWARE\Classes\CLSID\$clsidGuid"
            $hklmSrcClsid = "HKLM:\SOFTWARE\Classes\CLSID\$srcClsidGuid"
            $hklmDecClsid = "HKLM:\SOFTWARE\Classes\CLSID\$decClsidGuid"
            if ((Test-Path $hklmClsid) -or (Test-Path $hklmSrcClsid) -or (Test-Path $hklmDecClsid) -or
                (Test-Path (Join-Path $sysDir "CRMThumbnailProvider.dll")) -or
                (Test-Path (Join-Path $sysDir "CRMMediaSource.dll")) -or
                (Test-Path (Join-Path $sysDir "CRMVideoDecoder.dll")) -or
                (Test-Path (Join-Path $sysDir "libraw.dll"))) {
                throw "Machine-wide uninstall left codec artifacts behind!"
            }
            Write-Host "   Machine-Wide Setup + Shadowing HKCU Cleanup + Uninstall: OK" -ForegroundColor Green
        } else {
            Write-Host "   Machine-Wide E2E test skipped (not running elevated)." -ForegroundColor Gray
        }
    }
} finally {
    Remove-Item -Path $tmpE2eDir -Recurse -Force -ErrorAction SilentlyContinue
}
