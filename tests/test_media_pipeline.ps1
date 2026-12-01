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
$thumbDll = Join-Path $ctx.BuildBin "CRMThumbnailProvider.dll"
$mediaSourceDll = Join-Path $ctx.BuildBin "CRMMediaSource.dll"
$testMfExe = Join-Path $ctx.BuildBin "test_mf_source.exe"
$videoDecoderDll = Join-Path $ctx.BuildBin "CRMVideoDecoder.dll"
$testDecoderExe = Join-Path $ctx.BuildBin "test_mf_decoder.exe"
$testPlaybackExe = Join-Path $ctx.BuildBin "test_mf_playback.exe"

if ((Test-Path $mediaSourceDll) -and (Test-Path $testMfExe)) {
    & $testMfExe --contract $mediaSourceDll
    if ($LASTEXITCODE -ne 0) { throw "test_mf_source.exe --contract failed with exit code $LASTEXITCODE" }
}
if ((Test-Path $videoDecoderDll) -and (Test-Path $testDecoderExe)) {
    & $testDecoderExe --contract $videoDecoderDll
    if ($LASTEXITCODE -ne 0) { throw "test_mf_decoder.exe --contract failed with exit code $LASTEXITCODE" }
}
if (Test-Path $testPlaybackExe) {
    $contractArgs = @("--contract")
    if (Test-Path $thumbDll) { $contractArgs += $thumbDll }
    & $testPlaybackExe @contractArgs
    if ($LASTEXITCODE -ne 0) { throw "test_mf_playback.exe --contract failed with exit code $LASTEXITCODE" }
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
            if (Test-Path $testPlaybackExe) {
                & $testPlaybackExe $localCrm.FullName --source-dll $mediaSourceDll --decoder-dll $videoDecoderDll --frames 50 --seek-ms 250 --low-stack
                if ($LASTEXITCODE -ne 0) { throw "test_mf_playback.exe IMFMediaSession E2E failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
            }
            Write-Host "   CRMVideoDecoder.dll CPU + GPU(D3D11) MFT pipeline, IMFMediaSession A/V E2E & --bench OK ($($localCrm.Name))." -ForegroundColor Green

            $tmpCube = Join-Path $env:TEMP "CRMWarmTest_$([Guid]::NewGuid().ToString('N')).cube"
            $tmpOffPng = Join-Path $env:TEMP "CRMColorOff_$([Guid]::NewGuid().ToString('N')).png"
            $tmpRecPng = Join-Path $env:TEMP "CRMColorRec_$([Guid]::NewGuid().ToString('N')).png"
            $tmpCubePng = Join-Path $env:TEMP "CRMColorCube_$([Guid]::NewGuid().ToString('N')).png"
            try {
                $sb = [System.Text.StringBuilder]::new()
                [void]$sb.AppendLine('TITLE "WarmChannelBoost"')
                [void]$sb.AppendLine('LUT_3D_SIZE 4')
                [void]$sb.AppendLine('DOMAIN_MIN 0.0 0.0 0.0')
                [void]$sb.AppendLine('DOMAIN_MAX 1.0 1.0 1.0')
                for ($b = 0; $b -lt 4; $b++) {
                    for ($g = 0; $g -lt 4; $g++) {
                        for ($r = 0; $r -lt 4; $r++) {
                            $rr = [Math]::Min(1.0, ($r / 3.0) * 1.15 + 0.10)
                            $gg = ($g / 3.0) * 0.90
                            $bb = ($b / 3.0) * 0.75
                            [void]$sb.AppendLine(("{0:F4} {1:F4} {2:F4}" -f $rr, $gg, $bb).Replace(',', '.'))
                        }
                    }
                }
                [System.IO.File]::WriteAllText($tmpCube, $sb.ToString(), [System.Text.Encoding]::ASCII)

                & $probeExe $localCrm.FullName --log-lut off --video-out $tmpOffPng --low-stack | Out-Null
                if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpOffPng)) { throw "crm_probe.exe --log-lut off failed" }
                & $probeExe $localCrm.FullName --log-lut rec709 --video-out $tmpRecPng --low-stack | Out-Null
                if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpRecPng)) { throw "crm_probe.exe --log-lut rec709 failed" }
                & $probeExe $localCrm.FullName --cube $tmpCube --gpu --video-out $tmpCubePng --low-stack | Out-Null
                if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpCubePng)) { throw "crm_probe.exe --cube --gpu failed" }

                Add-Type -AssemblyName System.Drawing
                $bOff = [System.Drawing.Bitmap]::new($tmpOffPng)
                $bCube = [System.Drawing.Bitmap]::new($tmpCubePng)
                try {
                    $c0 = $bOff.GetPixel($bOff.Width / 2, $bOff.Height / 2)
                    $c1 = $bCube.GetPixel($bCube.Width / 2, $bCube.Height / 2)
                    if (($c1.R - $c1.B) -le ($c0.R - $c0.B)) {
                        throw "GPU .cube LUT failed to shift warm channel balance on $($localCrm.Name)"
                    }
                } finally {
                    $bOff.Dispose()
                    $bCube.Dispose()
                }
                Write-Host "   Color engine modes (--log-lut off/rec709 + GPU .cube 3D-LUT) OK ($($localCrm.Name))." -ForegroundColor Green
            } finally {
                Remove-Item -Path $tmpCube, $tmpOffPng, $tmpRecPng, $tmpCubePng -Force -ErrorAction SilentlyContinue
            }
        }
    } finally {
        Remove-Item -Path $tmpWav -Force -ErrorAction SilentlyContinue
    }
}

$clog2Crm = $null
foreach ($cand in (Get-AllLocalCrmSamples -RepoRoot $ctx.RepoRoot)) {
    $probeTxt = (& $probeExe $cand.FullName --maxframes 1) -join "`n"
    if ($probeTxt -match "Canon Log 2 \(CLog2\)") {
        $clog2Crm = $cand
        break
    }
}
if ($clog2Crm) {
    $pOff = Join-Path $env:TEMP "CRMLog2Off_$([Guid]::NewGuid().ToString('N')).png"
    $pRec = Join-Path $env:TEMP "CRMLog2Rec_$([Guid]::NewGuid().ToString('N')).png"
    try {
        & $probeExe $clog2Crm.FullName --log-lut off --video-out $pOff --low-stack | Out-Null
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $pOff)) { throw "CLog2 --log-lut off failed" }
        & $probeExe $clog2Crm.FullName --log-lut rec709 --video-out $pRec --low-stack | Out-Null
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $pRec)) { throw "CLog2 --log-lut rec709 failed" }
        Add-Type -AssemblyName System.Drawing
        $bOff = [System.Drawing.Bitmap]::new($pOff)
        $bRec = [System.Drawing.Bitmap]::new($pRec)
        try {
            $sumOff = 0L; $sumRec = 0L
            for ($y = 0; $y -lt $bOff.Height; $y += 16) {
                for ($x = 0; $x -lt $bOff.Width; $x += 16) {
                    $sumOff += $bOff.GetPixel($x, $y).G
                    $sumRec += $bRec.GetPixel($x, $y).G
                }
            }
            if ($sumOff -le $sumRec) {
                throw "Expected CLog2 Authentic (flat/lifted midtones) mean G ($sumOff) > Rec709 Viewing-LUT ($sumRec)"
            }
            Write-Host "   CLog2 Authentic vs Viewing-LUT distinction check OK ($($clog2Crm.Name))." -ForegroundColor Green
        } finally {
            $bOff.Dispose()
            $bRec.Dispose()
        }
    } finally {
        Remove-Item -Path $pOff, $pRec -Force -ErrorAction SilentlyContinue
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
