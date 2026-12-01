<#
.SYNOPSIS
    Audits built DLL FileVersion stamps and verifies zero >= 4096-byte stack frames or __chkstk calls across all binaries.
#>
[CmdletBinding()]
param(
    [ValidateSet("auto", "x64", "arm64")]
    [string]$Arch = "auto"
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "TestHelpers.ps1")
$ctx = Resolve-CrmTestContext -Arch $Arch

if (-not (Test-Path $ctx.CmakePath)) {
    Write-Host "   Stack-frame & binary audit skipped (pre-build scaffolding)." -ForegroundColor Gray
    return
}

$probeExe = Join-Path $ctx.BuildBin "crm_probe.exe"
$codecDll = Join-Path $ctx.BuildBin "CRMThumbnailProvider.dll"
if (-not (Test-Path $codecDll) -and -not (Test-Path $probeExe)) {
    throw "Build outputs missing under $($ctx.BuildBin). Run scripts\build.ps1 first."
}

function Invoke-StackFrameAudit([string]$BinaryPath, [string]$TargetArch) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return }
    $vsPath = & $vswhere -latest -products * -property installationPath | Select-Object -First 1
    $vsDev = if ($vsPath) { Join-Path $vsPath "Common7\Tools\VsDevCmd.bat" } else { $null }
    if (-not $vsDev -or -not (Test-Path $vsDev)) { return }

    $vcArch = if ($TargetArch -eq "arm64") { "arm64" } else { "amd64" }
    $vcHost = if ([Environment]::Is64BitOperatingSystem) {
        try {
            if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant() -eq "arm64") { "arm64" } else { "amd64" }
        } catch { "amd64" }
    } else { "amd64" }

    $dis = cmd /c "`"$vsDev`" -no_logo -arch=$vcArch -host_arch=$vcHost >nul && dumpbin /disasm `"$BinaryPath`""
    if ($LASTEXITCODE -eq 0 -and $dis) {
        $oversized = [System.Collections.Generic.List[string]]::new()
        foreach ($line in $dis) {
            if ($TargetArch -eq "x64" -and $line -match "sub\s+rsp,([0-9A-Fa-f]+)h?") {
                $sz = [Convert]::ToInt32($Matches[1], 16)
                if ($sz -ge 4096) { $oversized.Add("$sz bytes: $($line.Trim())") }
            } elseif ($TargetArch -eq "arm64" -and $line -match "sub\s+sp,sp,#(0x[0-9A-Fa-f]+|[0-9]+)") {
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

$binaries = @(
    "crm_probe.exe",
    "test_thumb.exe",
    "CRMThumbnailProvider.dll",
    "CRMMediaSource.dll",
    "test_mf_source.exe",
    "CRMVideoDecoder.dll",
    "test_mf_decoder.exe",
    "test_mf_playback.exe",
    "Install.exe",
    "Uninstall.exe",
    "Setup.exe"
)

foreach ($name in $binaries) {
    $bin = Join-Path $ctx.BuildBin $name
    if (Test-Path $bin) {
        if ($name.EndsWith(".dll")) {
            $dllVer = (Get-Item $bin).VersionInfo.FileVersion.Split(' ')[0]
            if (-not $dllVer.StartsWith("$($ctx.AppVersion).")) {
                throw "$name FileVersion mismatch: expected $($ctx.AppVersion).*, got $dllVer"
            }
            Write-Host "   $name FileVersion: $dllVer" -ForegroundColor Green
        }
        Invoke-StackFrameAudit -BinaryPath $bin -TargetArch $ctx.Arch
    }
}
