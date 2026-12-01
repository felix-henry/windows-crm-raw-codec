# Canon CRM Cinema RAW Light Codec (Windows 10 / 11)

Native Windows 10 and 11 codec and thumbnail support for **Canon `.CRM` (Cinema RAW Light)** files across **4K to 8K** (including **Canon EOS R6 Mark III**, EOS C50, R5 / R5 C / R5 Mark II, R1, R3, C80, C400, C70, C200, C300 Mark III, and C500 Mark II), powered by **LibRaw**.

> **Status:** Active **`v0.6.0` pre-release** — Explorer thumbnails (`IThumbnailProvider`), Explorer metadata (`IPropertyStore`), native Windows 11 dark 3-DLL `Setup.exe` (with Maintenance Mode & `--thumbnails-only`), the Media Foundation demuxer/source (`CRMMediaSource.dll`), the CPU + Direct3D 11 GPU video-decoder MFT (`CRMVideoDecoder.dll`), and the Canon Log / HDR Color Engine (including `.cube` 3D-LUTs) are tagged as a source-only pre-release under [GitHub Releases](https://github.com/felix-henry/windows-crm-raw-codec/releases) (build locally via `scripts/build.ps1 -Package`); prebuilt binary installers will ship with **`v1.0.0`**.

---

## Architecture Notes

- **Container & Bitstream:** Canon `.CRM` uses an ISO-BMFF (`ftypcrx `) container with Canon's proprietary CRX RAW compression—closely related to `.CR3`, extended for multi-frame Cinema RAW Light tracks and multi-gigabyte video files (`> 4 GB` 64-bit offsets).
- **Clean Coexistence with `.CR3`:** Registered exclusively on the `.crm` extension (`IThumbnailProvider`, `PerceivedType = video`) rather than global `ftypcrx ` WIC pattern matching, avoiding conflicts with [windows-cr3-raw-codec](https://github.com/felix-henry/windows-cr3-raw-codec) or Windows Photos.
- **Zero-LibRaw Thumbnail & Metadata Fast Path (`CRMThumbnailProvider.dll`):**
  - **Thumbnails (`IThumbnailProvider`):** Parses `moov`/`CMT1`+`CMT3` and `uuid`/`PRVW` directly in ISO-BMFF without loading `libraw.dll` or OpenMP in Explorer workers and downscales JPEG frames natively via WIC. By default (`ThumbnailMode = 2`), Explorer displays the unmodified camera preview (`CLog2` / `CLog3` / `PQ` / `HLG` stay authentically flat as shot); checking the installer's optional Viewing-LUT box (or setting `ThumbnailMode = 0` via registry) enables calibrated in-place `CLog2` / `CLog3` / `PQ` / `HLG` → sRGB transforms (`ThumbnailMode = 1` keeps full `LibRaw` CRX RAW decoding with automatic `CRM LightRaw` WB handling).
  - **Explorer Properties (`IPropertyStore`):** Displays clip duration, resolution, frame rate, Canon compression (`StandardRaw` / `LightRaw` + gamma/HDR profile), bitrates, PCM audio layout, and camera Make/Model (`CMT1`) in Windows Explorer columns, Details pane, and InfoTips without locking `.CRM` files or loading `libraw.dll`.
- **Media Foundation Playback Pipeline (`CRMMediaSource.dll` + `CRMVideoDecoder.dll`):** Provides streaming 64-bit ISO-BMFF demuxing (including automatic stereo pairing or 4-channel PCM audio), multi-threaded RAW decoding, Direct3D 11 HLSL GPU debayering, and native Log/HDR output (with optional Rec.709 / `.cube` 3D-LUT viewing transforms) — or can be skipped during setup with `--thumbnails-only` if only Explorer thumbnails and metadata are needed.
- **Explorer Thread-Stack Safety:** `LibRaw` and working buffers are always heap-allocated (`std::make_unique`) and verified in CI (`0` stack frames `>= 4096` bytes) to stay safe inside Windows Explorer's 512 KB worker stacks.
- **Large-File Efficiency:** Combines a 4 × 64 KB `IStream` LRU cache with `LIBRAW_RAWOPTIONS_CR3_DYNAMIC_FRAME_LIMIT` (`cr3_maxframes = 1` for thumbnails) so multi-gigabyte clips open in ~1 ms without scanning the full sample table.

---

## Building, Packaging & Testing Locally

```powershell
# Build LibRaw (OpenMP) + CRMThumbnailProvider.dll, CRMMediaSource.dll, CRMVideoDecoder.dll, Setup.exe & dist/ ZIP
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Package

# Register all codec components per-user without Admin rights (add -ThumbnailsOnly to skip video/audio playback)
powershell -ExecutionPolicy Bypass -File .\scripts\install.ps1 -PerUser

# Run PowerShell AST, stack-frame audit (< 4096 bytes), smoke/MF-playback checks, and live Setup/Upgrade/Uninstall E2E tests
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run_tests.ps1 -IncludeInstallTests

# Inspect container tracks, timecode, audio sync, export a 24-bit WAV, or benchmark RAW decoding via crm_probe.exe
.\build\bin\crm_probe.exe "clip.CRM" --tracks --audio-info --seek-ms 1000 --audio-out "audio.wav"
.\build\bin\crm_probe.exe "clip.CRM" --bench --bench-frames 12 --proxy half --fmt nv12 --threads 4
.\build\bin\crm_probe.exe "clip.CRM" --bench --bench-frames 12 --proxy full --fmt nv12 --gpu --demosaic hq --threads 4
```

---

## Supported Cameras

Designed generically across all **Canon `.CRM` (Cinema RAW Light — HQ / ST / LT)** resolutions from **4K to 8K** (including 17:9 DCI and 3:2 Open Gate):

- **Verified & Natively Supported in LibRaw (Full Preview + RAW Decode):**
  - **7K:** **Canon EOS R6 Mark III** *(Open Gate 3:2 & DCI 17:9)*, **EOS C50**
  - **8K:** EOS R5, EOS R5 C, EOS R5 Mark II
  - **6K:** EOS R1, EOS R3
- **Cinema EOS `.CRM` Lineup (Embedded Container Previews + Generic CRX Support):**
  - **6K / 5.9K:** EOS C400, EOS C80, EOS C500 Mark II
  - **4K:** EOS C300 Mark III, EOS C200, EOS C70 *(firmware update)*

*(And all cropped 4K / Super 35 / Super 16 `.CRM` modes recorded by the cameras above.)*

---

## Docs & Release History

- **[Wiki](https://github.com/felix-henry/windows-crm-raw-codec/wiki)** — Registry tuning, architecture, build instructions, and troubleshooting
- **[Release Notes](RELEASES.md)** — Short summaries of each version *(or full technical notes in [CHANGELOG.md](CHANGELOG.md))*
- **Privacy & Sample Policy:** No private `.CRM` test recordings or rendered frame previews from private footage are stored in or committed to this repository; any public preview images will only use explicitly approved CC0 / public-domain samples.

---

<div align="center">

[![Website](https://img.shields.io/badge/Website-felixhenry.de-111827?style=for-the-badge&labelColor=1f2937&color=0284c7)](https://felixhenry.de/projekte/windows-crm-raw-codec)
[![Latest Release](https://img.shields.io/badge/Download-Latest%20Release-16a34a?style=for-the-badge)](https://github.com/felix-henry/windows-crm-raw-codec/releases/latest)
[![Wiki](https://img.shields.io/badge/Docs-Wiki-6366f1?style=for-the-badge)](https://github.com/felix-henry/windows-crm-raw-codec/wiki)

**Built for Canon videographers on Windows 10 / 11** · **[felixhenry.de](https://felixhenry.de/projekte/windows-crm-raw-codec)**

[![Build and Release Windows (x64 & ARM64)](https://github.com/felix-henry/windows-crm-raw-codec/actions/workflows/build-release.yml/badge.svg)](https://github.com/felix-henry/windows-crm-raw-codec/actions/workflows/build-release.yml)

<sub>[MIT License](LICENSE) · Powered by [LibRaw](https://www.libraw.org/) (LGPL 2.1 / CDDL 1.0) · [Third-Party Notices](THIRD_PARTY_NOTICES.md)</sub>

</div>
