<#
.SYNOPSIS
    Verifies Media Foundation source demuxer, audio BE->LE WAV export, CPU + D3D11 GPU Video-Decoder MFT, benchmarks, and LightRaw WB balance.
#>
[CmdletBinding()]
param(
    [ValidateSet("auto", "x64", "arm64")]
    [string]$Arch = "auto"
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "TestHelpers.ps1")
$ctx = Resolve-CrmTestContext -Arch $Arch

if (-not (Test-Path $ctx.CmakePath)) { return }

$probeExe = Join-Path $ctx.BuildBin "crm_probe.exe"
$mediaSourceDll = Join-Path $ctx.BuildBin "CRMMediaSource.dll"
$testMfExe = Join-Path $ctx.BuildBin "test_mf_source.exe"
$videoDecoderDll = Join-Path $ctx.BuildBin "CRMVideoDecoder.dll"
$testDecoderExe = Join-Path $ctx.BuildBin "test_mf_decoder.exe"

if ((Test-Path $mediaSourceDll) -and (Test-Path $testMfExe)) {
    & $testMfExe --contract $mediaSourceDll
    if ($LASTEXITCODE -ne 0) { throw "test_mf_source.exe --contract failed with exit code $LASTEXITCODE" }
}
if ((Test-Path $videoDecoderDll) -and (Test-Path $testDecoderExe)) {
    & $testDecoderExe --contract $videoDecoderDll
    if ($LASTEXITCODE -ne 0) { throw "test_mf_decoder.exe --contract failed with exit code $LASTEXITCODE" }
}

$localCrm = Get-FirstLocalCrmSample -RepoRoot $ctx.RepoRoot
if (-not $localCrm -or -not (Test-Path $probeExe)) {
    Write-Host "   No local .CRM sample present; skipping live Media Foundation & LightRaw checks." -ForegroundColor Gray
    return
}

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

$lightCrm = $null
foreach ($cand in (Get-AllLocalCrmSamples -RepoRoot $ctx.RepoRoot)) {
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
