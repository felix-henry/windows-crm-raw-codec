<#
.SYNOPSIS
    Verifies Windows Explorer thumbnail contract, Viewing-LUT vs. original camera preview, Zero-LibRaw fast path, and fallback decoding.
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
$testThumbExe = Join-Path $ctx.BuildBin "test_thumb.exe"
$codecDll = Join-Path $ctx.BuildBin "CRMThumbnailProvider.dll"

if ((Test-Path $codecDll) -and (Test-Path $testThumbExe)) {
    Invoke-WithHkcuThumbMode -Mode $null -ScriptBlock {
        & $testThumbExe --contract $codecDll
        if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe --contract (default original preview) failed with exit code $LASTEXITCODE" }
    }
    Invoke-WithHkcuThumbMode -Mode 0 -ScriptBlock {
        & $testThumbExe --contract-lut $codecDll
        if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe --contract-lut (ThumbnailMode=0) failed with exit code $LASTEXITCODE" }
    }
}

$localCrm = Get-FirstLocalCrmSample -RepoRoot $ctx.RepoRoot
if (-not $localCrm -or -not (Test-Path $probeExe)) {
    Write-Host "   No local .CRM sample present; skipping live thumbnail smoke checks." -ForegroundColor Gray
    return
}

$tmpOut = Join-Path $env:TEMP "CRMProbeSmoke_$([Guid]::NewGuid().ToString('N')).png"
$tmpThumbOut = Join-Path $env:TEMP "CRMThumbSmoke_$([Guid]::NewGuid().ToString('N')).png"
$tmpShellThumbOut = Join-Path $env:TEMP "CRMThumbShellSmoke_$([Guid]::NewGuid().ToString('N')).png"
try {
    & $probeExe $localCrm.FullName --low-stack --half --out $tmpOut
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpOut) -or (Get-Item $tmpOut).Length -le 0) {
        throw "crm_probe.exe --half failed on $($localCrm.Name)"
    }

    & $probeExe $localCrm.FullName --low-stack --maxframes 1 --thumb --out $tmpThumbOut
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpThumbOut) -or (Get-Item $tmpThumbOut).Length -le 0) {
        throw "crm_probe.exe --thumb failed on $($localCrm.Name)"
    }

    if ((Test-Path $codecDll) -and (Test-Path $testThumbExe)) {
        & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $codecDll
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpShellThumbOut) -or (Get-Item $tmpShellThumbOut).Length -le 0) {
            throw "test_thumb.exe (auto mode) failed on $($localCrm.Name)"
        }

        # Isolated Zero-LibRaw fast path check (no libraw.dll / vcomp140.dll present)
        $noLibRawDir = Join-Path $env:TEMP "CRMNoLibRaw_$([Guid]::NewGuid().ToString('N'))"
        New-Item -ItemType Directory -Force $noLibRawDir | Out-Null
        try {
            $isoDll = Join-Path $noLibRawDir "CRMThumbnailProvider.dll"
            Copy-Item -Path $codecDll -Destination $isoDll -Force

            Invoke-WithHkcuThumbMode -Mode 0 -ScriptBlock {
                & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $isoDll
                if ($LASTEXITCODE -ne 0) { throw "Zero-LibRaw fast path failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                & $testThumbExe --props $localCrm.FullName --dll $isoDll
                if ($LASTEXITCODE -ne 0) { throw "Zero-LibRaw PropertyStore failed on $($localCrm.Name) with exit code $LASTEXITCODE" }

                $flatCrm = $null
                foreach ($cand in (Get-AllLocalCrmSamples -RepoRoot $ctx.RepoRoot)) {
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

                & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --strip-preview --dll $codecDll
                if ($LASTEXITCODE -ne 0) { throw "Preview-stripped LibRaw delay-load fallback failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
                Write-Host "   Preview-stripped LibRaw delay-load fallback OK ($($localCrm.Name))." -ForegroundColor Green
            }
        } finally {
            Remove-Item -Path $noLibRawDir -Recurse -Force -ErrorAction SilentlyContinue
        }

        # Forced LibRaw CRX RAW path concurrently on 4 x 256 KB worker stacks
        Invoke-WithHkcuThumbMode -Mode 1 -ScriptBlock {
            & $testThumbExe $localCrm.FullName $tmpShellThumbOut --cx 256 --low-stack --threads 4 --dll $codecDll
            if ($LASTEXITCODE -ne 0) { throw "test_thumb.exe (4x256KB forced RAW) failed on $($localCrm.Name) with exit code $LASTEXITCODE" }
        }
    }
    Write-Host "   Local .CRM --low-stack probe & thumbnail smoke tests OK ($($localCrm.Name))." -ForegroundColor Green
} finally {
    Remove-Item -Path $tmpOut, $tmpThumbOut, $tmpShellThumbOut -Force -ErrorAction SilentlyContinue
}
