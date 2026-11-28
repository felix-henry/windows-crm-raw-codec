# Changelog

All notable technical changes to **Canon CRM Cinema RAW Light Codec** are documented in this file.  
For short, plain-English release notes used automatically on GitHub Releases (`v*`), see [RELEASES.md](RELEASES.md).

## Unreleased

- **Windows Shell `IThumbnailProvider` (`CRMThumbnailProvider.dll`) & `test_thumb.exe`**:
  - Added `CRMThumbnailProvider.dll` (`src/CrmThumbnailProvider.*`, `src/ClassFactory.*`, `src/Registry.*`, `src/DllMain.cpp`, `src/Guid.h`, `src/CRMCodec.def`, `src/CRMCodec.rc`) implementing `IInitializeWithStream` + `IThumbnailProvider` bound strictly to `.crm` (`PerceivedType = video`, no `ftypcrx ` WIC collision with `CR3WICCodec`).
  - Added `/DELAYLOAD:libraw.dll` sibling loader (`EnsureLibRawLoaded`), `DllInstall` (`user` HKCU non-admin + HKLM machine-wide), and optional `HKCU`/`HKLM\SOFTWARE\CRMCodec` overrides (`ThumbnailMode`, `DemosaicQuality`, `HighlightMode`, `NoAutoBright`).
  - Refined `src/CrmProbe.*` (preview & orientation refinement): picks largest embedded JPEG preview (`PRVW` before `THMB`), applies EXIF / LibRaw orientation transforms, clamps `cr3_maxframes > frameIndex`, and supports non-3-channel bitmap fallback.
  - Added `tools/test_thumb.cpp` (`test_thumb.exe`) and updated `tests/run_tests.ps1` with multi-threaded 512 KB low-stack verification (`--low-stack --threads 4`) and live Windows Shell (`IShellItemImageFactory`) verification (`0` stack frames `>= 4096` bytes).
- **7K `.CRM` Build Setup & Diagnostic Probe (`crm_probe.exe`)**:
  - Added `CMakeLists.txt` (`0.1.0`) and `scripts/build.ps1` (clones & builds `LibRaw` with OpenMP and configures/builds `CRMCodec` via CMake + Ninja for `x64` / `ARM64`).
  - Added `src/StreamDatastream.*` (64-bit `IStream`-to-`LibRaw_abstract_datastream` adapter with 4×64 KB LRU block cache and >=128 KB streaming bypass for multi-gigabyte `.CRM` files).
  - Added `src/CrmProbe.*` and `tools/crm_probe.cpp` (`LIBRAW_RAWOPTIONS_CR3_DYNAMIC_FRAME_LIMIT`, heap-allocated `LibRaw`, ISO-BMFF box scanner, embedded preview & half/full RAW frame decoding, `--frame`, `--maxframes`, `--low-stack` 512 KB thread test, and WIC PNG export).
  - Verified on real 7K Canon EOS R6 Mark III `.CRM` clips (`2.10 GiB` 17:9 & `3.03 GiB` 3:2 Open Gate): `0` stack frames `>= 4096` bytes and ~240 ms Frame-0 half-size RAW decode on a 512 KB stack.
- Tailored repository docs, `RELEASES.md` template, and `AGENTS.md` specifically for `.CRM` video containers (Shell `IThumbnailProvider` on `.crm` without `ftypcrx ` collision with `CR3WICCodec`, no `.CRM` sample binaries in Git).
- Aligned repository structure with `windows-cr3-raw-codec` (`v1.6.0` conventions):
  - Added `tests/run_tests.ps1` and `tests/test_releases.ps1` (PowerShell AST validation, `RELEASES.md` template verification, and binary stack-frame audit `< 4096 bytes`).
  - Added `.github/workflows/build-release.yml` with the 4-stage `checks -> build -> test -> release` pipeline for x64 & ARM64 (auto-gated until `CMakeLists.txt` and `scripts/build.ps1` exist, with releases only on `v*` tags).
  - Added `src/ComUtil.h` (`ComInitGuard`) and `## Release Downloads Template` in `RELEASES.md`.
- Initial repository setup modeled after `windows-cr3-raw-codec`.
