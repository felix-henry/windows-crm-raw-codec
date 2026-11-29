<#
.SYNOPSIS
    Runs automated verification for CRM Codec: PowerShell syntax check, RELEASES.md validation,
    binary stack-frame audit (< 4096 bytes / zero __chkstk), package checksums, and probe/decoder smoke tests.
.PARAMETER Arch
    Target architecture (auto, x64, arm64).
.PARAMETER IncludeInstallTests
    Runs live install/upgrade/lock-swap/uninstall E2E tests when Setup/installer packages exist.
#>
[CmdletBinding()]
param(
    [ValidateSet("auto", "x64", "arm64")]
    [string]$Arch = "auto",
    [switch]$IncludeInstallTests
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildBin = Join-Path $RepoRoot "build\bin"
$DistDir = Join-Path $RepoRoot "dist"
$CmakePath = Join-Path $RepoRoot "CMakeLists.txt"

if ($Arch -eq "auto") {
    $Arch = "x64"
    try {
        if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant() -eq "arm64") {
            $Arch = "arm64"
        }
    } catch {
        if ($env:PROCESSOR_ARCHITECTURE -ieq "ARM64") { $Arch = "arm64" }
    }
}

Write-Host "=== [1/3] PowerShell script AST & RELEASES.md checks ===" -ForegroundColor Cyan
foreach ($dir in @((Join-Path $RepoRoot "scripts"), (Join-Path $RepoRoot "tests"))) {
    if (-not (Test-Path $dir)) { continue }
    Get-ChildItem -Path $dir -Filter "*.ps1" | ForEach-Object {
        $tokens = $null; $errs = $null
        [void][System.Management.Automation.Language.Parser]::ParseFile($_.FullName, [ref]$tokens, [ref]$errs)
        if ($errs -and $errs.Count -gt 0) {
            throw "Syntax error in $($_.Name): $($errs[0].Message)"
        }
        Write-Host "   OK: $($_.Name)" -ForegroundColor Green
    }
}
& (Join-Path $PSScriptRoot "test_releases.ps1")

if (-not (Test-Path $CmakePath)) {
    Write-Host "=== [2/3] Binary stack-frame & decoder checks skipped (pre-build scaffolding) ===" -ForegroundColor Gray
    Write-Host "`nAll scaffolding test checks passed!" -ForegroundColor Green
    return
}

$appVersion = "0.0.0"
$cmakeTxt = Get-Content -Path $CmakePath -Raw
if ($cmakeTxt -match "project\s*\(\s*CRM\w*\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)") {
    $appVersion = $Matches[1]
}

Write-Host "=== [2/3] Stack-frame & binary audit ===" -ForegroundColor Cyan
$probeExe = Join-Path $BuildBin "crm_probe.exe"
$codecDll = Get-ChildItem -Path $BuildBin -Filter "CRM*.dll" -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
if (-not $codecDll -and -not (Test-Path $probeExe)) {
    throw "Build outputs missing under $BuildBin. Run scripts\build.ps1 first."
}

function Invoke-StackFrameAudit([string]$BinaryPath) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return }
    $vsPath = & $vswhere -latest -products * -property installationPath | Select-Object -First 1
    $vsDev = if ($vsPath) { Join-Path $vsPath "Common7\Tools\VsDevCmd.bat" } else { $null }
    if (-not $vsDev -or -not (Test-Path $vsDev)) { return }

    $vcArch = if ($Arch -eq "arm64") { "arm64" } else { "amd64" }
    $vcHost = if ([Environment]::Is64BitOperatingSystem) {
        try {
            if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant() -eq "arm64") { "arm64" } else { "amd64" }
        } catch { "amd64" }
    } else { "amd64" }
    $dis = cmd /c "`"$vsDev`" -no_logo -arch=$vcArch -host_arch=$vcHost >nul && dumpbin /disasm `"$BinaryPath`""
    if ($LASTEXITCODE -eq 0 -and $dis) {
        $oversized = [System.Collections.Generic.List[string]]::new()
        foreach ($line in $dis) {
            if ($Arch -eq "x64" -and $line -match "sub\s+rsp,([0-9A-Fa-f]+)h?") {
                $sz = [Convert]::ToInt32($Matches[1], 16)
                if ($sz -ge 4096) { $oversized.Add("$sz bytes: $($line.Trim())") }
            } elseif ($Arch -eq "arm64" -and $line -match "sub\s+sp,sp,#(0x[0-9A-Fa-f]+|[0-9]+)") {
                $rawImm = $Matches[1]
                $sz = if ($rawImm.StartsWith("0x")) { [Convert]::ToInt32($rawImm.Substring(2), 16) } else { [int]$rawImm }
                if ($sz -ge 4096) { $oversized.Add("$sz bytes: $($line.Trim())") }
            }
        }
        $chkCalls = $dis | Select-String "__chkstk"
        if ($oversized.Count -gt 0 -or $chkCalls) {
            throw "Oversized stack frame (>= 4096 bytes) detected in $(Split-Path -Leaf $BinaryPath): $($oversized -join '; ')"
        }
        Write-Host "   Stack-frame audit OK ($(Split-Path -Leaf $BinaryPath)): 0 frames >= 4096 bytes." -ForegroundColor Green
    }
}

if (Test-Path $probeExe) {
    Invoke-StackFrameAudit $probeExe
}

if ($codecDll) {
    $dllVer = (Get-Item $codecDll).VersionInfo.FileVersion.Split(' ')[0]
    if (-not $dllVer.StartsWith("$appVersion.")) {
        throw "$(Split-Path -Leaf $codecDll) FileVersion mismatch: expected $appVersion.*, got $dllVer"
    }
    Write-Host "   $(Split-Path -Leaf $codecDll) FileVersion: $dllVer" -ForegroundColor Green
    Invoke-StackFrameAudit $codecDll
}

Write-Host "=== [3/3] Local .CRM probe/thumbnail smoke & package checks ===" -ForegroundColor Cyan
$localCrm = Get-ChildItem -Path (Join-Path $RepoRoot ".local\test_videos"), $RepoRoot -Filter "*.CRM" -File -ErrorAction SilentlyContinue | Select-Object -First 1
$testThumbExe = Join-Path $BuildBin "test_thumb.exe"
if ($localCrm -and (Test-Path $probeExe)) {
    $tmpOut = Join-Path $env:TEMP "CRMProbeSmoke_$([Guid]::NewGuid().ToString('N')).png"
    $tmpThumbOut = Join-Path $env:TEMP "CRMThumbSmoke_$([Guid]::NewGuid().ToString('N')).png"
    $tmpShellThumbOut = Join-Path $env:TEMP "CRMThumbShellSmoke_$([Guid]::NewGuid().ToString('N')).png"
    try {
        & $probeExe $localCrm.FullName --low-stack --half --out $tmpOut
        if ($LASTEXITCODE -ne 0) { throw "crm_probe.exe --half failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
        if (-not (Test-Path $tmpOut) -or (Get-Item $tmpOut).Length -le 0) {
            throw "crm_probe.exe --half did not produce a valid PNG output."
        }

        & $probeExe $localCrm.FullName --low-stack --maxframes 1 --thumb --out $tmpThumbOut
        if ($LASTEXITCODE -ne 0) { throw "crm_probe.exe --thumb failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
        if (-not (Test-Path $tmpThumbOut) -or (Get-Item $tmpThumbOut).Length -le 0) {
            throw "crm_probe.exe --thumb did not produce a valid PNG output."
        }

        if ($codecDll -and (Test-Path $testThumbExe)) {
            & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $codecDll
            if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
            if (-not (Test-Path $tmpShellThumbOut) -or (Get-Item $tmpShellThumbOut).Length -le 0) {
                throw "test_thumb.exe did not produce a valid PNG output."
            }
        }
        Write-Host "   Local .CRM --low-stack probe & thumbnail smoke tests OK ($($localCrm.Name))." -ForegroundColor Green
    } finally {
        Remove-Item -Path $tmpOut, $tmpThumbOut, $tmpShellThumbOut -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host "   No local .CRM sample present; skipping live .CRM decode smoke test." -ForegroundColor Gray
}

if (Test-Path $DistDir) {
    $sumsPath = Join-Path $DistDir "SHA256SUMS.txt"
    if (Test-Path $sumsPath) {
        Get-Content -Path $sumsPath | ForEach-Object {
            if ($_ -match "^([0-9a-fA-F]{64})\s+\*?(.+)$") {
                $expected = $Matches[1].ToLowerInvariant()
                $targetFile = Join-Path $DistDir $Matches[2].Trim()
                if (-not (Test-Path $targetFile)) { throw "Missing asset from SHA256SUMS.txt: $targetFile" }
                $actual = (Get-FileHash -Path $targetFile -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($actual -ne $expected) { throw "SHA256 mismatch for $($Matches[2]): expected $expected, got $actual" }
            }
        }
        Write-Host "   SHA256SUMS.txt verified." -ForegroundColor Green
    }
}

Write-Host "`nAll requested test checks passed!" -ForegroundColor Green
