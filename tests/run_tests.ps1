<#
.SYNOPSIS
    Runs automated verification for CRM Codec: PowerShell syntax check, RELEASES.md validation,
    binary stack-frame audit (< 4096 bytes / zero __chkstk), package checksums, probe/decoder smoke tests,
    and optional live Setup/Upgrade/Lock-Swap/Uninstall E2E tests.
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

Write-Host "=== [1/4] PowerShell script AST & RELEASES.md checks ===" -ForegroundColor Cyan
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
    Write-Host "=== [2/4] Binary stack-frame & decoder checks skipped (pre-build scaffolding) ===" -ForegroundColor Gray
    Write-Host "`nAll scaffolding test checks passed!" -ForegroundColor Green
    return
}

$appVersion = "0.0.0"
$cmakeTxt = Get-Content -Path $CmakePath -Raw
if ($cmakeTxt -match "project\s*\(\s*CRM\w*\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)") {
    $appVersion = $Matches[1]
}

Write-Host "=== [2/4] Stack-frame & binary audit ===" -ForegroundColor Cyan
$probeExe = Join-Path $BuildBin "crm_probe.exe"
$testThumbExe = Join-Path $BuildBin "test_thumb.exe"
$codecDll = Join-Path $BuildBin "CRMThumbnailProvider.dll"
if (-not (Test-Path $codecDll) -and -not (Test-Path $probeExe)) {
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

foreach ($bin in @($probeExe, $testThumbExe, $codecDll, (Join-Path $BuildBin "CRMMediaSource.dll"), (Join-Path $BuildBin "test_mf_source.exe"), (Join-Path $BuildBin "CRMVideoDecoder.dll"), (Join-Path $BuildBin "test_mf_decoder.exe"), (Join-Path $BuildBin "Install.exe"), (Join-Path $BuildBin "Uninstall.exe"), (Join-Path $BuildBin "Setup.exe"))) {
    if (Test-Path $bin) {
        if ($bin.EndsWith(".dll")) {
            $dllVer = (Get-Item $bin).VersionInfo.FileVersion.Split(' ')[0]
            if (-not $dllVer.StartsWith("$appVersion.")) {
                throw "$(Split-Path -Leaf $bin) FileVersion mismatch: expected $appVersion.*, got $dllVer"
            }
            Write-Host "   $(Split-Path -Leaf $bin) FileVersion: $dllVer" -ForegroundColor Green
        }
        Invoke-StackFrameAudit $bin
    }
}

Write-Host "=== [3/4] Contract, corrupt-stream, local .CRM 256 KB low-stack & package checks ===" -ForegroundColor Cyan
$mediaSourceDll = Join-Path $BuildBin "CRMMediaSource.dll"
$testMfExe = Join-Path $BuildBin "test_mf_source.exe"
$videoDecoderDll = Join-Path $BuildBin "CRMVideoDecoder.dll"
$testDecoderExe = Join-Path $BuildBin "test_mf_decoder.exe"
if ((Test-Path $codecDll) -and (Test-Path $testThumbExe)) {
    $hkcuContract = "HKCU:\SOFTWARE\CRMCodec"
    $hadContractKey = Test-Path $hkcuContract
    $prevContractMode = if ($hadContractKey) { (Get-ItemProperty -Path $hkcuContract -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode } else { $null }
    try {
        if ($hadContractKey) { Remove-ItemProperty -Path $hkcuContract -Name "ThumbnailMode" -ErrorAction SilentlyContinue }
        & $testThumbExe --contract $codecDll
        if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe --contract (default original preview) failed with exit code $LASTEXITCODE" }

        New-Item -Path $hkcuContract -Force | Out-Null
        New-ItemProperty -Path $hkcuContract -Name "ThumbnailMode" -PropertyType DWord -Value 0 -Force | Out-Null
        & $testThumbExe --contract-lut $codecDll
        if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe --contract-lut (ThumbnailMode=0) failed with exit code $LASTEXITCODE" }
    } finally {
        if ($hadContractKey) {
            if ($null -ne $prevContractMode) { Set-ItemProperty -Path $hkcuContract -Name "ThumbnailMode" -Value $prevContractMode -Force }
            else { Remove-ItemProperty -Path $hkcuContract -Name "ThumbnailMode" -ErrorAction SilentlyContinue }
        } else {
            Remove-Item -Path $hkcuContract -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}
if ((Test-Path $mediaSourceDll) -and (Test-Path $testMfExe)) {
    & $testMfExe --contract $mediaSourceDll
    if ($LASTEXITCODE -ne 0) { throw "test_mf_source.exe --contract failed with exit code $LASTEXITCODE" }
}
if ((Test-Path $videoDecoderDll) -and (Test-Path $testDecoderExe)) {
    & $testDecoderExe --contract $videoDecoderDll
    if ($LASTEXITCODE -ne 0) { throw "test_mf_decoder.exe --contract failed with exit code $LASTEXITCODE" }
}
$localCrm = Get-ChildItem -Path (Join-Path $RepoRoot ".local\test_videos"), $RepoRoot -Filter "*.CRM" -File -ErrorAction SilentlyContinue | Select-Object -First 1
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

        if ((Test-Path $codecDll) -and (Test-Path $testThumbExe)) {
            & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $codecDll
            if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe (auto mode) failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
            if (-not (Test-Path $tmpShellThumbOut) -or (Get-Item $tmpShellThumbOut).Length -le 0) {
                throw "test_thumb.exe did not produce a valid PNG output."
            }

            # Also verify Zero-LibRaw Fast-Path (CRMThumbnailProvider.dll alone, no libraw.dll / vcomp140.dll)
            # on both standard and flat Log/PQ clips with 4 x 256 KB Explorer worker stacks
            $noLibRawDir = Join-Path $env:TEMP "CRMNoLibRaw_$([Guid]::NewGuid().ToString('N'))"
            New-Item -ItemType Directory -Force $noLibRawDir | Out-Null
            try {
                $isoDll = Join-Path $noLibRawDir "CRMThumbnailProvider.dll"
                Copy-Item -Path $codecDll -Destination $isoDll -Force

                $hkcuTuningFast = "HKCU:\SOFTWARE\CRMCodec"
                $hadFastKey = Test-Path $hkcuTuningFast
                $prevFastMode = if ($hadFastKey) { (Get-ItemProperty -Path $hkcuTuningFast -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode } else { $null }
                try {
                    New-Item -Path $hkcuTuningFast -Force | Out-Null
                    New-ItemProperty -Path $hkcuTuningFast -Name "ThumbnailMode" -PropertyType DWord -Value 0 -Force | Out-Null

                    & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $isoDll
                    if ($LASTEXITCODE -ne 0) { throw "Zero-LibRaw fast path failed on $($localCrm.Name) with exit code $LASTEXITCODE" }

                    $flatCrm = $null
                    foreach ($cand in (Get-ChildItem -Path (Join-Path $RepoRoot ".local\test_videos"), $RepoRoot -Filter "*.CRM" -File -ErrorAction SilentlyContinue)) {
                        $probeTxt = (& $probeExe $cand.FullName --maxframes 1) -join "`n"
                        if ($probeTxt -match "0x4032=0x(19|24|26)\b") {
                            $flatCrm = $cand
                            break
                        }
                    }
                    if ($flatCrm) {
                        & $testThumbExe $flatCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $isoDll
                        if ($LASTEXITCODE -ne 0) { throw "Zero-LibRaw Log/PQ Viewing-LUT fast path failed on $($flatCrm.Name) with exit code $LASTEXITCODE" }
                        Write-Host "   Zero-LibRaw PRVW/LUT fast path OK ($($localCrm.Name) & $($flatCrm.Name))." -ForegroundColor Green
                    }

                    # Verify Preview-less .CRM fallback dynamically delay-loads libraw.dll under ThumbnailMode = 0
                    & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --strip-preview --dll $codecDll
                    if ($LASTEXITCODE -ne 0) { throw "Preview-stripped LibRaw delay-load fallback failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                    Write-Host "   Preview-stripped LibRaw delay-load fallback OK ($($localCrm.Name))." -ForegroundColor Green
                } finally {
                    if ($hadFastKey) {
                        if ($null -ne $prevFastMode) { Set-ItemProperty -Path $hkcuTuningFast -Name "ThumbnailMode" -Value $prevFastMode -Force }
                        else { Remove-ItemProperty -Path $hkcuTuningFast -Name "ThumbnailMode" -ErrorAction SilentlyContinue }
                    } else {
                        Remove-Item -Path $hkcuTuningFast -Recurse -Force -ErrorAction SilentlyContinue
                    }
                }
            } finally {
                Remove-Item -Path $noLibRawDir -Recurse -Force -ErrorAction SilentlyContinue
            }

            # Also verify forced LibRaw CRX RAW path concurrently on 4 x 256 KB Explorer worker stacks
            $hkcuTuningTmp = "HKCU:\SOFTWARE\CRMCodec"
            $hadTuningKey = Test-Path $hkcuTuningTmp
            $prevModeVal = if ($hadTuningKey) { (Get-ItemProperty -Path $hkcuTuningTmp -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode } else { $null }
            try {
                New-Item -Path $hkcuTuningTmp -Force | Out-Null
                New-ItemProperty -Path $hkcuTuningTmp -Name "ThumbnailMode" -PropertyType DWord -Value 1 -Force | Out-Null
                & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $codecDll
                if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe (4x256KB forced RAW) failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
            } finally {
                if ($hadTuningKey) {
                    if ($null -ne $prevModeVal) { Set-ItemProperty -Path $hkcuTuningTmp -Name "ThumbnailMode" -Value $prevModeVal -Force }
                    else { Remove-ItemProperty -Path $hkcuTuningTmp -Name "ThumbnailMode" -ErrorAction SilentlyContinue }
                } else {
                    Remove-Item -Path $hkcuTuningTmp -Recurse -Force -ErrorAction SilentlyContinue
                }
            }
        }
        Write-Host "   Local .CRM --low-stack probe & thumbnail smoke tests OK ($($localCrm.Name))." -ForegroundColor Green

        if ((Test-Path $mediaSourceDll) -and (Test-Path $testMfExe)) {
            $tmpWav = Join-Path $env:TEMP "CRMAudioSmoke_$([Guid]::NewGuid().ToString('N')).wav"
            try {
                & $probeExe $localCrm.FullName --tracks --audio-info --seek-ms 1000 --audio-out $tmpWav --low-stack
                if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpWav) -or (Get-Item $tmpWav).Length -le 44) {
                    throw "crm_probe.exe --tracks/--audio-out failed on $($localCrm.Name)"
                }
                $wavBytes = [System.IO.File]::ReadAllBytes($tmpWav)
                if ([System.Text.Encoding]::ASCII.GetString($wavBytes, 0, 4) -ne "RIFF" -or
                    [System.Text.Encoding]::ASCII.GetString($wavBytes, 8, 4) -ne "WAVE" -or
                    [System.Text.Encoding]::ASCII.GetString($wavBytes, 36, 4) -ne "data") {
                    throw "Exported WAV header invalid on $($localCrm.Name)"
                }
                $dataChunkBytes = [BitConverter]::ToUInt32($wavBytes, 40)
                if ($dataChunkBytes -eq 0 -or ($dataChunkBytes + 44) -ne $wavBytes.Length) {
                    throw "Exported WAV data size mismatch ($dataChunkBytes vs $($wavBytes.Length - 44)) on $($localCrm.Name)"
                }
                & $testMfExe $localCrm.FullName --dll $mediaSourceDll --low-stack
                if ($LASTEXITCODE -ne 0) { throw "test_mf_source.exe failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                Write-Host "   Demuxer (--tracks/WAV/seek) & CRMMediaSource.dll live/EOS test OK ($($localCrm.Name))." -ForegroundColor Green

                if ((Test-Path $videoDecoderDll) -and (Test-Path $testDecoderExe)) {
                    & $testDecoderExe $localCrm.FullName --source-dll $mediaSourceDll --decoder-dll $videoDecoderDll --frames 4 --low-stack
                    if ($LASTEXITCODE -ne 0) { throw "test_mf_decoder.exe CPU pipeline failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                    & $testDecoderExe $localCrm.FullName --source-dll $mediaSourceDll --decoder-dll $videoDecoderDll --gpu --frames 2 --low-stack
                    if ($LASTEXITCODE -ne 0) { throw "test_mf_decoder.exe GPU(D3D11) pipeline failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                    & $probeExe $localCrm.FullName --bench --bench-frames 6 --proxy half --fmt nv12 --low-stack
                    if ($LASTEXITCODE -ne 0) { throw "crm_probe.exe --bench (CPU) failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                    & $probeExe $localCrm.FullName --bench --bench-frames 6 --proxy full --fmt nv12 --gpu --low-stack
                    if ($LASTEXITCODE -ne 0) { throw "crm_probe.exe --bench --gpu failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                    Write-Host "   CRMVideoDecoder.dll CPU + GPU(D3D11) MFT pipeline (NV12/P010/RGB32 + seek) & --bench OK ($($localCrm.Name))." -ForegroundColor Green
                }
            } finally {
                Remove-Item -Path $tmpWav -Force -ErrorAction SilentlyContinue
            }
        }

        # Verify LightRaw (Quality=130) CRX RAW decode does not double-apply cam_mul (magenta cast)
        $lightCrm = $null
        foreach ($cand in (Get-ChildItem -Path (Join-Path $RepoRoot ".local\test_videos"), $RepoRoot -Filter "*.CRM" -File -ErrorAction SilentlyContinue)) {
            $probeTxt = (& $probeExe $cand.FullName --maxframes 1) -join "`n"
            if ($probeTxt -match "CRM LightRaw \(130\)") {
                $lightCrm = $cand
                break
            }
        }
        if ($lightCrm) {
            $tmpLightOut = Join-Path $env:TEMP "CRMLightBalance_$([Guid]::NewGuid().ToString('N')).png"
            try {
                & $probeExe $lightCrm.FullName --low-stack --half --out $tmpLightOut | Out-Null
                if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpLightOut)) {
                    throw "crm_probe.exe --half failed on LightRaw clip $($lightCrm.Name)"
                }
                Add-Type -AssemblyName System.Drawing
                $bmp = [System.Drawing.Bitmap]::new($tmpLightOut)
                try {
                    $sr = 0L; $sg = 0L; $sb = 0L; $cnt = 0L
                    for ($y = 0; $y -lt $bmp.Height; $y += 16) {
                        for ($x = 0; $x -lt $bmp.Width; $x += 16) {
                            $px = $bmp.GetPixel($x, $y)
                            $sr += $px.R; $sg += $px.G; $sb += $px.B; $cnt++
                        }
                    }
                    if ($cnt -le 0 -or $sg -le 0) {
                        throw "LightRaw sample $($lightCrm.Name) rendered blank/zero green channel."
                    }
                    $rg = [double]$sr / [double]$sg
                    $bg = [double]$sb / [double]$sg
                    if ($rg -gt 1.7 -and $bg -gt 1.7) {
                        throw "LightRaw magenta double-WB regression on $($lightCrm.Name): R/G=$([Math]::Round($rg, 3)) B/G=$([Math]::Round($bg, 3))"
                    }
                    Write-Host ("   LightRaw color-balance regression check OK ({0}: R/G={1:F3}, B/G={2:F3})." -f $lightCrm.Name, $rg, $bg) -ForegroundColor Green
                } finally {
                    $bmp.Dispose()
                }
            } finally {
                Remove-Item -Path $tmpLightOut -Force -ErrorAction SilentlyContinue
            }
        }
    } finally {
        Remove-Item -Path $tmpOut, $tmpThumbOut, $tmpShellThumbOut -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host "   No local .CRM sample present; skipping live .CRM decode smoke test." -ForegroundColor Gray
}

if (Test-Path $DistDir) {
    $sumsPath = Join-Path $DistDir "SHA256SUMS.txt"
    $zipPath = Join-Path $DistDir "CRMCodec-$Arch-portable.zip"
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
            foreach ($req in @("CRMThumbnailProvider.dll", "libraw.dll", "Install.exe", "Uninstall.exe", "crm_probe.exe", "test_thumb.exe", "LICENSE", "THIRD_PARTY_NOTICES.md", "scripts/install.ps1", "scripts/uninstall.ps1", "scripts/update.ps1")) {
                if (-not $entryNames.Contains($req)) {
                    throw "Portable ZIP missing required entry: $req"
                }
            }
        } finally {
            $zip.Dispose()
        }
        Write-Host "   Portable ZIP entries & slash layout verified ($zipPath)." -ForegroundColor Green
    }
}

if ($IncludeInstallTests) {
    Write-Host "=== [4/4] End-to-End Setup / Shell / Lock-Safe Upgrade / Uninstall tests ===" -ForegroundColor Cyan
    $setupExe = Join-Path $DistDir "CRMCodec-Setup-$Arch-v$appVersion.exe"
    if (-not (Test-Path $setupExe)) {
        throw "Setup installer not found at $setupExe. Run scripts\build.ps1 -Package first."
    }

    $clsidGuid = "{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}"
    $shellExGuid = "{E357FCCD-A995-4576-B01F-234630154E96}"
    $tmpE2eDir = Join-Path $env:TEMP "CRME2E_$([Guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Force $tmpE2eDir | Out-Null

    function Assert-RegisteredShellWorks([string]$ScopeLabel, [string]$HivePrefix, [string]$ExpectedDir) {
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

        if ($localCrm -and (Test-Path $testThumbExe)) {
            $shellOut = Join-Path $tmpE2eDir "shell_$($ScopeLabel).png"
            $outLines = & $testThumbExe $localCrm.FullName $shellOut --cx 256 --low-stack 2>&1
            $ec = $LASTEXITCODE
            $outLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
            if ($ec -ne 0) { throw "[$ScopeLabel] Live Windows Shell test_thumb failed with exit code $ec" }
            if (-not ($outLines -join "`n").Contains("mode=Windows Shell")) {
                throw "[$ScopeLabel] test_thumb did not report Windows Shell mode!"
            }
            if (-not (Test-Path $shellOut) -or (Get-Item $shellOut).Length -le 0) {
                throw "[$ScopeLabel] Live Windows Shell test did not produce PNG output."
            }
        } else {
            # Verify HKCR COM activation directly even when no private .CRM file is present (e.g. CI runners).
            $comLines = & $testThumbExe --com-check 2>&1
            $ec = $LASTEXITCODE
            $comLines | ForEach-Object { Write-Host "   [$ScopeLabel] $_" }
            if ($ec -ne 0) { throw "[$ScopeLabel] test_thumb.exe --com-check failed with exit code $ec" }
        }
    }

    $userDir = Join-Path $env:LOCALAPPDATA "Programs\CRMCodec"
    $userUninstall = Join-Path $userDir "Uninstall.exe"
    $hkcuClsid = "HKCU:\SOFTWARE\Classes\CLSID\$clsidGuid"
    $hkcuTuning = "HKCU:\SOFTWARE\CRMCodec"
    $hadOuterTuning = Test-Path $hkcuTuning
    $outerThumbMode = if ($hadOuterTuning) { (Get-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode } else { $null }

    try {

        # 4A. Per-User Setup install + Live Shell / COM verification
        $p = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet" -Wait -PassThru
        if ($p.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet failed with $($p.ExitCode)" }
        Assert-RegisteredShellWorks "PerUser" "HKCU:" $userDir

        # 4B. Installer --thumb-lut preference & HKCU Registry Tuning (ThumbnailMode=0/2) verification
        $hadTuning = Test-Path $hkcuTuning
        $oldThumbMode = $null
        if ($hadTuning) {
            $oldThumbMode = (Get-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode
        }
        try {
            $pLut = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet --thumb-lut" -Wait -PassThru
            if ($pLut.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet --thumb-lut failed with $($pLut.ExitCode)" }
            $lutModeVal = (Get-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode
            if ($lutModeVal -ne 0) { throw "Setup.exe --thumb-lut did not set ThumbnailMode=0 (got '$lutModeVal')" }
            Assert-RegisteredShellWorks "PerUser-SetupThumbLut" "HKCU:" $userDir

            $pNoLut = Start-Process -FilePath $setupExe -ArgumentList "/CURRENTUSER /quiet" -Wait -PassThru
            if ($pNoLut.ExitCode -ne 0) { throw "Setup.exe /CURRENTUSER /quiet (default no-lut) failed with $($pNoLut.ExitCode)" }
            $defaultModeVal = (Get-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -ErrorAction SilentlyContinue).ThumbnailMode
            if ($null -ne $defaultModeVal) { throw "Setup.exe without --thumb-lut should clear ThumbnailMode to default original preview (got '$defaultModeVal')" }
            Assert-RegisteredShellWorks "PerUser-SetupDefault" "HKCU:" $userDir

            New-Item -Path $hkcuTuning -Force | Out-Null
            New-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -PropertyType DWord -Value 2 -Force | Out-Null
            Assert-RegisteredShellWorks "PerUser-Tuning" "HKCU:" $userDir
        } finally {
            if ($hadTuning) {
                if ($null -ne $oldThumbMode) {
                    Set-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -Value $oldThumbMode -Force
                } else {
                    Remove-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -ErrorAction SilentlyContinue
                }
            } else {
                Remove-Item -Path $hkcuTuning -Recurse -Force -ErrorAction SilentlyContinue
            }
        }

        # 4C. Lock-safe in-place Setup upgrade & update.ps1 while CRMThumbnailProvider.dll is loaded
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
            & (Join-Path $RepoRoot "scripts\update.ps1") -SourceDir $BuildBin -Force
            if ($LASTEXITCODE -ne 0) { throw "update.ps1 in-place per-user update failed" }
            if (Test-Path (Join-Path $userDir "obsolete_update.txt")) { throw "update.ps1 left obsolete file behind" }
        } finally {
            if ($lockHolder -and -not $lockHolder.HasExited) {
                $lockHolder.WaitForExit(10000) | Out-Null
            }
        }

        # 4D. Uninstall.exe /quiet --currentuser verification
        if (-not (Test-Path $userUninstall)) { throw "Missing $userUninstall" }
        $pUn = Start-Process -FilePath $userUninstall -ArgumentList "/quiet --currentuser" -Wait -PassThru
        if ($pUn.ExitCode -ne 0) { throw "Per-user Uninstall.exe /quiet failed with $($pUn.ExitCode)" }
        if ((Test-Path $hkcuClsid) -or (Test-Path (Join-Path $userDir "CRMThumbnailProvider.dll")) -or (Test-Path (Join-Path $userDir "libraw.dll"))) {
            throw "Per-user uninstall left codec artifacts behind (hkcu=$(Test-Path $hkcuClsid), dll=$(Test-Path (Join-Path $userDir 'CRMThumbnailProvider.dll')))"
        }
        Write-Host "   Per-User Setup + Shell/COM + Tuning + Lock-Safe Swap + Uninstall: OK" -ForegroundColor Green

        # 4E. Machine-Wide Setup install + shadowing HKCU cleanup (if elevated, e.g. CI runners)
        $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
        $principal = New-Object Security.Principal.WindowsPrincipal($identity)
        if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
            New-Item -Path "$hkcuClsid\InprocServer32" -Force | Out-Null
            Set-ItemProperty -Path "$hkcuClsid\InprocServer32" -Name "(default)" -Value "C:\NonExistent\OldCodec.dll"

            $pSys = Start-Process -FilePath $setupExe -ArgumentList "/ALLUSERS /quiet" -Wait -PassThru
            if ($pSys.ExitCode -ne 0) { throw "Setup.exe /ALLUSERS /quiet failed with $($pSys.ExitCode)" }
            if (Test-Path $hkcuClsid) {
                throw "System-wide Setup did not clean up shadowing HKCU CLSID registration!"
            }
            $sysDir = Join-Path $env:ProgramFiles "CRMCodec"
            Assert-RegisteredShellWorks "MachineWide" "HKLM:" $sysDir

            $sysUn = Join-Path $sysDir "Uninstall.exe"
            $pSysUn = Start-Process -FilePath $sysUn -ArgumentList "/quiet" -Wait -PassThru
            if ($pSysUn.ExitCode -ne 0) { throw "Machine-wide Uninstall.exe /quiet failed with $($pSysUn.ExitCode)" }
            $hklmClsid = "HKLM:\SOFTWARE\Classes\CLSID\$clsidGuid"
            if ((Test-Path $hklmClsid) -or (Test-Path (Join-Path $sysDir "CRMThumbnailProvider.dll")) -or (Test-Path (Join-Path $sysDir "libraw.dll"))) {
                throw "Machine-wide uninstall left codec artifacts behind!"
            }
            Write-Host "   Machine-Wide Setup + Shadowing HKCU Cleanup + Uninstall: OK" -ForegroundColor Green
        } else {
            Write-Host "   Machine-Wide E2E test skipped (not running elevated)." -ForegroundColor Gray
        }
    } finally {
        if ($hadOuterTuning) {
            New-Item -Path $hkcuTuning -Force | Out-Null
            if ($null -ne $outerThumbMode) { Set-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -Value $outerThumbMode -Force }
            else { Remove-ItemProperty -Path $hkcuTuning -Name "ThumbnailMode" -ErrorAction SilentlyContinue }
        } else {
            Remove-Item -Path $hkcuTuning -Recurse -Force -ErrorAction SilentlyContinue
        }
        Remove-Item -Path $tmpE2eDir -Recurse -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host "=== [4/4] Live Install/Uninstall E2E tests skipped (pass -IncludeInstallTests to run) ===" -ForegroundColor Gray
}

Write-Host "`nAll requested test checks passed!" -ForegroundColor Green
