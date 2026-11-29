<#
.SYNOPSIS
    Builds LibRaw (OpenMP) and CRMCodec targets (CRMThumbnailProvider.dll, crm_probe.exe, test_thumb.exe).
.PARAMETER LibRawPath
    Optional path to an existing LibRaw checkout (default: third_party\LibRaw).
.PARAMETER Arch
    Target architecture: auto (detects host OS), x64, or arm64.
.PARAMETER Package
    Creates portable ZIP / Setup packages in dist\ when installer targets are present.
#>
[CmdletBinding()]
param(
    [string]$LibRawPath = "",
    [ValidateSet("auto", "x64", "arm64")]
    [string]$Arch = "auto",
    [switch]$Package
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot

if ([string]::IsNullOrWhiteSpace($LibRawPath)) {
    $LibRawPath = Join-Path $RepoRoot "third_party\LibRaw"
}

$HostArch = "x64"
try {
    $osArch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant()
    if ($osArch -eq "arm64") { $HostArch = "arm64" }
} catch {
    if ($env:PROCESSOR_ARCHITECTURE -ieq "ARM64") { $HostArch = "arm64" }
}

if ($Arch -eq "auto") {
    $Arch = $HostArch
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    Write-Error "vswhere.exe not found. Please install Visual Studio 2022/2026 (Desktop development with C++)."
    exit 1
}

$reqComponent = if ($Arch -eq "arm64") { "Microsoft.VisualStudio.Component.VC.Tools.ARM64" } else { "Microsoft.VisualStudio.Component.VC.Tools.x86.x64" }
$vsPath = & $vswhere -latest -products * -requires $reqComponent -property installationPath | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($vsPath)) {
    $vsPath = & $vswhere -latest -products * -property installationPath | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($vsPath)) {
    Write-Error "No suitable Visual Studio C++ toolchain ($Arch) found."
    exit 1
}

$vsDevCmd = Join-Path $vsPath "Common7\Tools\VsDevCmd.bat"
if (-not (Test-Path $vsDevCmd)) {
    Write-Error "VsDevCmd.bat not found at: $vsDevCmd"
    exit 1
}

$vcTargetArg = if ($Arch -eq "arm64") { "arm64" } else { "amd64" }
$vcHostArg = if ($HostArch -eq "arm64") { "arm64" } else { "amd64" }
$vcInitCmd = "`"$vsDevCmd`" -no_logo -arch=$vcTargetArg -host_arch=$vcHostArg"

if (-not (Test-Path $LibRawPath)) {
    Write-Host "[1/3] Cloning latest LibRaw source..." -ForegroundColor Cyan
    New-Item -ItemType Directory -Force (Split-Path -Parent $LibRawPath) | Out-Null
    & git clone --depth 1 https://github.com/LibRaw/LibRaw.git $LibRawPath
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    Write-Host "[1/3] Using existing LibRaw at: $LibRawPath" -ForegroundColor Gray
}

$librawDll = Join-Path $LibRawPath "bin\libraw.dll"
$librawLib = Join-Path $LibRawPath "lib\libraw.lib"
Write-Host "[2/3] Building LibRaw ($Arch) with OpenMP..." -ForegroundColor Cyan
$nmakeCmd = "$vcInitCmd && cd /d `"$LibRawPath`" && nmake -f Makefile.msvc `"COPT_OPT=/openmp`" bin\libraw.dll lib\libraw.lib"
cmd /c $nmakeCmd
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $librawDll) -or -not (Test-Path $librawLib)) {
    Write-Error "LibRaw build ($Arch) failed."
    exit 1
}

Write-Host "[3/3] Configuring and building CRMCodec ($Arch)..." -ForegroundColor Cyan
$buildDir = Join-Path $RepoRoot "build"
$sysProcArg = if ($Arch -eq "arm64") { "-DCMAKE_SYSTEM_PROCESSOR=ARM64" } else { "-DCMAKE_SYSTEM_PROCESSOR=AMD64" }
$cmakeCmd = "$vcInitCmd && cmake -S `"$RepoRoot`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release $sysProcArg -DLIBRAW_ROOT=`"$LibRawPath`" && cmake --build `"$buildDir`""
cmd /c $cmakeCmd
if ($LASTEXITCODE -ne 0) {
    Write-Error "CMake build ($Arch) failed."
    exit 1
}

$binDir = Join-Path $buildDir "bin"
Write-Host "   Build succeeded ($Arch): $binDir" -ForegroundColor Green

if ($Package) {
    $setupExe = Get-ChildItem -Path $binDir -Filter "Setup*.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $setupExe) {
        Write-Host "   Packaging skipped (Setup/ZIP installer targets pending)." -ForegroundColor Gray
    }
}
