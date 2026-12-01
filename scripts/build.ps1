<#
.SYNOPSIS
    Builds LibRaw (OpenMP), CRMThumbnailProvider.dll, crm_probe.exe, Install.exe, Uninstall.exe, test binaries, and optional release packages in dist\.
.PARAMETER LibRawPath
    Optional path to an existing LibRaw checkout (default: third_party\LibRaw).
.PARAMETER Arch
    Target architecture: auto (detects host OS), x64, or arm64.
.PARAMETER Package
    Creates portable ZIP archive, standalone Setup EXE, and SHA256SUMS.txt under dist\.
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
    Write-Host "[1/4] Cloning latest LibRaw source..." -ForegroundColor Cyan
    New-Item -ItemType Directory -Force (Split-Path -Parent $LibRawPath) | Out-Null
    & git clone --depth 1 https://github.com/LibRaw/LibRaw.git $LibRawPath
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    Write-Host "[1/4] Using existing LibRaw at: $LibRawPath" -ForegroundColor Gray
}

$librawDll = Join-Path $LibRawPath "bin\libraw.dll"
$librawLib = Join-Path $LibRawPath "lib\libraw.lib"
Write-Host "[2/4] Building LibRaw ($Arch) with OpenMP..." -ForegroundColor Cyan
$nmakeCmd = "$vcInitCmd && cd /d `"$LibRawPath`" && nmake -f Makefile.msvc `"COPT_OPT=/openmp`" bin\libraw.dll lib\libraw.lib"
cmd /c $nmakeCmd
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $librawDll) -or -not (Test-Path $librawLib)) {
    Write-Error "LibRaw build ($Arch) failed."
    exit 1
}

Write-Host "[3/4] Configuring and building CRMCodec ($Arch)..." -ForegroundColor Cyan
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
    Write-Host "[4/4] Creating release packages ($Arch) under dist\..." -ForegroundColor Cyan
    $distDir = Join-Path $RepoRoot "dist"
    $stageDir = Join-Path $distDir "CRMCodec-$Arch"
    Remove-Item -Path $stageDir -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $stageDir | Out-Null
    New-Item -ItemType Directory -Force (Join-Path $stageDir "scripts") | Out-Null

    foreach ($file in @("Install.exe", "Uninstall.exe", "CRMThumbnailProvider.dll", "CRMMediaSource.dll", "CRMVideoDecoder.dll", "libraw.dll", "vcomp140.dll", "crm_probe.exe")) {
        $src = Join-Path $binDir $file
        if (Test-Path $src) {
            Copy-Item -Path $src -Destination $stageDir -Force
        }
    }

    foreach ($sn in @("install.ps1", "uninstall.ps1", "update.ps1")) {
        Copy-Item -Path (Join-Path $RepoRoot "scripts\$sn") -Destination (Join-Path $stageDir "scripts\$sn") -Force
    }
    Copy-Item -Path (Join-Path $RepoRoot "README.md") -Destination $stageDir -Force
    Copy-Item -Path (Join-Path $RepoRoot "LICENSE") -Destination $stageDir -Force
    Copy-Item -Path (Join-Path $RepoRoot "THIRD_PARTY_NOTICES.md") -Destination $stageDir -Force

    foreach ($lic in @("LICENSE.LGPL", "LICENSE.CDDL", "COPYRIGHT")) {
        $licPath = Join-Path $LibRawPath $lic
        if (Test-Path $licPath) {
            Copy-Item -Path $licPath -Destination (Join-Path $stageDir "$lic.LibRaw.txt") -Force
        }
    }

    $zipPath = Join-Path $distDir "CRMCodec-$Arch-portable.zip"
    if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zipArchive = [System.IO.Compression.ZipFile]::Open($zipPath, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        $stagePrefixLen = $stageDir.TrimEnd('\').Length + 1
        Get-ChildItem -Path $stageDir -Recurse -File | Sort-Object FullName | ForEach-Object {
            $entryName = $_.FullName.Substring($stagePrefixLen) -replace '\\', '/'
            [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zipArchive,
                $_.FullName,
                $entryName,
                [System.IO.Compression.CompressionLevel]::Optimal)
        }
    } finally {
        $zipArchive.Dispose()
    }
    Write-Host "   Portable ZIP created: $zipPath" -ForegroundColor Green

    $appVersion = "0.0.0"
    $cmakeTxt = Get-Content -Path (Join-Path $RepoRoot "CMakeLists.txt") -Raw
    if ($cmakeTxt -match "project\s*\(\s*CRM\w*\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)") {
        $appVersion = $Matches[1]
    }

    $payloadPath = (Join-Path $buildDir "payload-$Arch.bin") -replace '\\', '/'
    & (Join-Path $RepoRoot "scripts\pack_payload.ps1") -SourceDir $stageDir -OutFile $payloadPath
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    $setupBuildCmd = "$vcInitCmd && cmake -S `"$RepoRoot`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release $sysProcArg -DLIBRAW_ROOT=`"$LibRawPath`" -DCRM_PAYLOAD_FILE=`"$payloadPath`" && cmake --build `"$buildDir`" --target Setup"
    cmd /c $setupBuildCmd
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Setup.exe build ($Arch) failed."
        exit 1
    }

    $setupOutName = "CRMCodec-Setup-$Arch-v$appVersion.exe"
    Copy-Item -Path (Join-Path $binDir "Setup.exe") -Destination (Join-Path $distDir $setupOutName) -Force
    Write-Host "   Standalone Setup ($Arch) created: $(Join-Path $distDir $setupOutName)" -ForegroundColor Green

    $sumsPath = Join-Path $distDir "SHA256SUMS.txt"
    $hashLines = Get-ChildItem -Path $distDir -File | Where-Object { $_.Extension -in @(".zip", ".exe") } | Sort-Object Name | ForEach-Object {
        $h = (Get-FileHash -Path $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        "$h  $($_.Name)"
    }
    if ($hashLines) {
        Set-Content -Path $sumsPath -Value $hashLines -Encoding ASCII
        Write-Host "   SHA256SUMS.txt created: $sumsPath" -ForegroundColor Green
    }
} else {
    Write-Host "[4/4] Packaging skipped (pass -Package to create dist\ assets)." -ForegroundColor Gray
}
