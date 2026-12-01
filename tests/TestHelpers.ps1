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
        [string]$TempOutDir
    )
    $clsidGuid = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
    $shellExGuid = "{E357FCCD-A995-4576-B01F-234630154E96}"
    $inproc = "$HivePrefix\SOFTWARE\Classes\CLSID\$clsidGuid\InprocServer32"
    $extShellEx = "$HivePrefix\SOFTWARE\Classes\.crm\ShellEx\$shellExGuid"
    $assocShellEx = "$HivePrefix\SOFTWARE\Classes\SystemFileAssociations\.crm\ShellEx\$shellExGuid"
    $uninst = "$HivePrefix\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\CRMCodec"
    foreach ($rk in @($inproc, $extShellEx, $assocShellEx, $uninst)) {
        if (-not (Test-Path $rk)) {
            throw "[$ScopeLabel] Missing expected registry key: $rk"
        }
    }
    $regDll = (Get-ItemProperty -Path $inproc -ErrorAction Stop)."(default)"
    $expectedDll = Join-Path $ExpectedDir "CRMThumbnailProvider.dll"
    if ([System.IO.Path]::GetFullPath($regDll) -ine [System.IO.Path]::GetFullPath($expectedDll)) {
        throw "[$ScopeLabel] InprocServer32 mismatch: expected $expectedDll, got $regDll"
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
    } elseif (Test-Path $TestThumbExe) {
        $comLines = & $TestThumbExe --com-check 2>&1
        $ec = $LASTEXITCODE
        $comLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
        if ($ec -ne 0) { throw "[$ScopeLabel] test_thumb.exe --com-check failed with exit code $ec" }
    }
}
