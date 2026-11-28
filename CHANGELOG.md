# Changelog

All notable technical changes to **Canon CRM Cinema RAW Light Codec** are documented in this file.  
For short, plain-English release notes used automatically on GitHub Releases (`v*`), see [RELEASES.md](RELEASES.md).

## Unreleased

- Aligned repository structure with `windows-cr3-raw-codec` (`v1.6.0` conventions):
  - Added `tests/run_tests.ps1` and `tests/test_releases.ps1` (PowerShell AST validation, `RELEASES.md` template verification, and binary stack-frame audit `< 4096 bytes`).
  - Added `.github/workflows/build-release.yml` with the 4-stage `checks -> build -> test -> release` pipeline for x64 & ARM64 (auto-gated until `CMakeLists.txt` and `scripts/build.ps1` exist, with releases only on `v*` tags).
  - Added `src/ComUtil.h` (`ComInitGuard`) and `## Release Downloads Template` in `RELEASES.md`.
- Initial repository setup modeled after `windows-cr3-raw-codec`.
