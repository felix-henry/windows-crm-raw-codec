<#
.SYNOPSIS
    Shared helper functions for modular CRM Codec test scripts.
#>

function Resolve-CrmTestContext {
    param(
        [string]$Arch = "auto"
    )
    $repoRoot = Split-Path -Parent $PSScriptRoot
    $resolvedArch = $Arch
    if ([string]::IsNullOrWhiteSpace($resolvedArch) -or $resolvedArch -eq "auto") {
        $resolvedArch = "x64"
        try {
            if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant() -eq "arm64") {
                $resolvedArch = "arm64"
            }
        } catch {
            if ($env:PROCESSOR_ARCHITECTURE -ieq "ARM64") { $resolvedArch = "arm64" }
        }
    }

    $cmakePath = Join-Path $repoRoot "CMakeLists.txt"
    $appVersion = "0.0.0"
    if (Test-Path $cmakePath) {
        $cmakeTxt = Get-Content -Path $cmakePath -Raw
        if ($cmakeTxt -match "project\s*\(\s*CRM\w*\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)") {
            $appVersion = $Matches[1]
        }
    }

    return [pscustomobject]@{
        RepoRoot   = $repoRoot
        BuildBin   = Join-Path $repoRoot "build\bin"
        DistDir    = Join-Path $repoRoot "dist"
        CmakePath  = $cmakePath
        Arch       = $resolvedArch
        AppVersion = $appVersion
    }
}

function Get-FirstLocalCrmSample {
    param([string]$RepoRoot)
    return Get-ChildItem -Path (Join-Path $RepoRoot ".local\test_videos"), $RepoRoot -Filter "*.CRM" -File -ErrorAction SilentlyContinue | Select-Object -First 1
}

function Get-AllLocalCrmSamples {
    param([string]$RepoRoot)
    return Get-ChildItem -Path (Join-Path $RepoRoot ".local\test_videos"), $RepoRoot -Filter "*.CRM" -File -ErrorAction SilentlyContinue
}

function Invoke-WithHkcuThumbMode {
    param(
        [Nullable[int]]$Mode,
        [scriptblock]$ScriptBlock
    )
    $hkcuKey = "HKCU:\SOFTWARE\CRMCodec"
    $hadKey = Test-Path $hkcuKey
    $prevMode = if ($hadKey) { (Get-ItemProperty -Path $hkcuKey -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode } else { $null }
    try {
        if ($null -eq $Mode) {
            if ($hadKey) { Remove-ItemProperty -Path $hkcuKey -Name "ThumbnailMode" -ErrorAction SilentlyContinue }
        } else {
            New-Item -Path $hkcuKey -Force | Out-Null
            New-ItemProperty -Path $hkcuKey -Name "ThumbnailMode" -PropertyType DWord -Value $Mode -Force | Out-Null
        }
        & $ScriptBlock
    } finally {
        if ($hadKey) {
            New-Item -Path $hkcuKey -Force | Out-Null
            if ($null -ne $prevMode) {
                Set-ItemProperty -Path $hkcuKey -Name "ThumbnailMode" -Value $prevMode -Force
            } else {
                Remove-ItemProperty -Path $hkcuKey -Name "ThumbnailMode" -ErrorAction SilentlyContinue
            }
        } else {
            Remove-Item -Path $hkcuKey -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

function Assert-RegisteredShellWorks {
    param(
        [string]$ScopeLabel,
        [string]$HivePrefix,
        [string]$ExpectedDir,
        [string]$TestThumbExe,
        $LocalCrm,
        [string]$TempOutDir,
        [switch]$ThumbnailsOnly
    )
    $clsidGuid = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
    $propGuid = "{A2C4E891-5D73-4F02-9B14-6E8A0D3C7519}"
    $srcGuid = "{D4E91F0A-6C2B-4B8E-9D1A-3F58C207E4A1}"
    $decGuid = "{E7A3C519-2B48-4D91-A0E2-8C31F954B217}"
    $shellExGuid = "{E357FCCD-A995-4576-B01F-234630154E96}"
    $inproc = "$HivePrefix\SOFTWARE\Classes\CLSID\$clsidGuid\InprocServer32"
    $propInproc = "$HivePrefix\SOFTWARE\Classes\CLSID\$propGuid\InprocServer32"
    $propExt = "$HivePrefix\SOFTWARE\Microsoft\Windows\CurrentVersion\PropertySystem\PropertyHandlers\.crm"
    $extShellEx = "$HivePrefix\SOFTWARE\Classes\.crm\ShellEx\$shellExGuid"
    $assocShellEx = "$HivePrefix\SOFTWARE\Classes\SystemFileAssociations\.crm\ShellEx\$shellExGuid"
    $uninst = "$HivePrefix\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\CRMCodec"
    foreach ($rk in @($inproc, $propInproc, $propExt, $extShellEx, $assocShellEx, $uninst)) {
        if (-not (Test-Path $rk)) {
            throw "[$ScopeLabel] Missing expected registry key: $rk"
        }
    }
    $regDll = (Get-ItemProperty -Path $inproc -ErrorAction Stop)."(default)"
    $expectedDll = Join-Path $ExpectedDir "CRMThumbnailProvider.dll"
    if ([System.IO.Path]::GetFullPath($regDll) -ine [System.IO.Path]::GetFullPath($expectedDll)) {
        throw "[$ScopeLabel] InprocServer32 mismatch: expected $expectedDll, got $regDll"
    }

    $srcInproc = "$HivePrefix\SOFTWARE\Classes\CLSID\$srcGuid\InprocServer32"
    $decInproc = "$HivePrefix\SOFTWARE\Classes\CLSID\$decGuid\InprocServer32"
    $bshCrm = "$HivePrefix\SOFTWARE\Microsoft\Windows Media Foundation\ByteStreamHandlers\.crm"
    if ($ThumbnailsOnly) {
        if ((Test-Path $srcInproc) -or (Test-Path $decInproc)) {
            throw "[$ScopeLabel] Thumbnails-only mode should not register Media Foundation Source/Decoder CLSIDs"
        }
    } else {
        foreach ($mfk in @($srcInproc, $decInproc, $bshCrm)) {
            if (-not (Test-Path $mfk)) {
                throw "[$ScopeLabel] Missing expected Media Foundation registry key: $mfk"
            }
        }
    }

    if ($LocalCrm -and (Test-Path $TestThumbExe)) {
        $shellOut = Join-Path $TempOutDir "shell_$($ScopeLabel).png"
        $outLines = & $TestThumbExe $LocalCrm.FullName $shellOut --cx 256 --low-stack 2>&1
        $ec = $LASTEXITCODE
        $outLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
        if ($ec -ne 0) { throw "[$ScopeLabel] Live Windows Shell test_thumb failed with exit code $ec" }
        if (-not ($outLines -join "`n").Contains("mode=Windows Shell")) {
            throw "[$ScopeLabel] test_thumb did not report Windows Shell mode!"
        }
        if (-not (Test-Path $shellOut) -or (Get-Item $shellOut).Length -le 0) {
            throw "[$ScopeLabel] Live Windows Shell test did not produce PNG output."
        }
        $propLines = & $TestThumbExe --props $LocalCrm.FullName 2>&1
        $ecProp = $LASTEXITCODE
        $propLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
        if ($ecProp -ne 0) { throw "[$ScopeLabel] Live Windows Shell PropertyStore failed with exit code $ecProp" }
    } elseif (Test-Path $TestThumbExe) {
        $comLines = & $TestThumbExe --com-check 2>&1
        $ec = $LASTEXITCODE
        $comLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
        if ($ec -ne 0) { throw "[$ScopeLabel] test_thumb.exe --com-check failed with exit code $ec" }
    }

    if (-not $ThumbnailsOnly) {
        $testPlaybackExe = Join-Path (Split-Path -Parent $TestThumbExe) "test_mf_playback.exe"
        if (Test-Path $testPlaybackExe) {
            $mfComLines = & $testPlaybackExe --com-check 2>&1
            $ecMfCom = $LASTEXITCODE
            $mfComLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
            if ($ecMfCom -ne 0) { throw "[$ScopeLabel] test_mf_playback.exe --com-check failed with exit code $ecMfCom" }
            if ($LocalCrm) {
                $mfPlayLines = & $testPlaybackExe $LocalCrm.FullName --com --frames 25 --seek-ms 250 --low-stack 2>&1
                $ecMfPlay = $LASTEXITCODE
                $mfPlayLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
                if ($ecMfPlay -ne 0) { throw "[$ScopeLabel] Live COM IMFMediaSession playback failed with exit code $ecMfPlay" }
            }
        }
    }
}
