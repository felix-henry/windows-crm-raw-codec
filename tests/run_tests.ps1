<#
.SYNOPSIS
    Main test runner for CRM Codec. Dispatches modular verification suites under tests\.
.PARAMETER Arch
    Target architecture (auto, x64, arm64).
.PARAMETER IncludeInstallTests
    Runs live install/upgrade/lock-swap/uninstall E2E tests when Setup/installer packages exist.
.PARAMETER Suite
    Select a single suite (Releases, Stack, Thumbnails, Media, Packaging) or All.
#>
[CmdletBinding()]
param(
    [ValidateSet("auto", "x64", "arm64")]
    [string]$Arch = "auto",
    [switch]$IncludeInstallTests,
    [ValidateSet("All", "Releases", "Stack", "Thumbnails", "Media", "Packaging")]
    [string]$Suite = "All"
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "TestHelpers.ps1")
$ctx = Resolve-CrmTestContext -Arch $Arch

function Test-PowerShellAst {
    foreach ($dir in @((Join-Path $ctx.RepoRoot "scripts"), $PSScriptRoot)) {
        if (-not (Test-Path $dir)) { continue }
        Get-ChildItem -Path $dir -Filter "*.ps1" | Sort-Object Name | ForEach-Object {
            $tokens = $null; $errs = $null
            [void][System.Management.Automation.Language.Parser]::ParseFile($_.FullName, [ref]$tokens, [ref]$errs)
            if ($errs -and $errs.Count -gt 0) {
                throw "Syntax error in $($_.Name): $($errs[0].Message)"
            }
            Write-Host "   OK: $($_.Name)" -ForegroundColor Green
        }
    }
}

if ($Suite -in @("All", "Releases")) {
    Write-Host "=== [1/5] PowerShell AST & RELEASES.md ===" -ForegroundColor Cyan
    Test-PowerShellAst
    & (Join-Path $PSScriptRoot "test_releases.ps1")
}

if (-not (Test-Path $ctx.CmakePath)) {
    Write-Host "`nAll scaffolding test checks passed!" -ForegroundColor Green
    return
}

if ($Suite -in @("All", "Stack")) {
    Write-Host "=== [2/5] Stack-frame (< 4096 bytes) & binary version audit ===" -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot "test_stack_audit.ps1") -Arch $ctx.Arch
}

if ($Suite -in @("All", "Thumbnails")) {
    Write-Host "=== [3/5] Explorer thumbnail contract, LUT & Zero-LibRaw tests ===" -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot "test_thumbnails.ps1") -Arch $ctx.Arch
}

if ($Suite -in @("All", "Media")) {
    Write-Host "=== [4/5] Media Foundation demuxer, decoder MFT (CPU/GPU) & LightRaw tests ===" -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot "test_media_pipeline.ps1") -Arch $ctx.Arch
}

if ($Suite -in @("All", "Packaging")) {
    Write-Host "=== [5/5] Package integrity & install/uninstall E2E ===" -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot "test_packaging_e2e.ps1") -Arch $ctx.Arch -IncludeInstallTests:$IncludeInstallTests
}

Write-Host "`nAll requested test checks passed!" -ForegroundColor Green
