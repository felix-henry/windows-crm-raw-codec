# Release Notes (Plain English)

Short, easy-to-read release descriptions used by GitHub Releases when a new version tag (`v*`) is pushed.  
For full technical details, see [CHANGELOG.md](CHANGELOG.md).

## v0.6.0

Milestone pre-release adding a **Windows Explorer `.crm` Property Handler (`IPropertyStore`)**, uniting thumbnails, metadata, and Media Foundation video/audio playback into a single **3-DLL installer (`--thumbnails-only` optional)**, and verifying live `IMFMediaSession` playback end-to-end.

### 📄 Windows Explorer `.crm` Metadata (`IPropertyStore`)
- **Zero-LibRaw Property Details (`CRMThumbnailProvider.dll`):** Explorer columns, Details pane, and hover InfoTips now display clip duration, dimensions, frame rate, Canon compression (`StandardRaw` / `LightRaw` + gamma/HDR profile), bitrates, PCM audio layout, and camera Make/Model (`CMT1`) without loading `libraw.dll` or holding open file locks on `.CRM` clips.

### 📦 Unified 3-DLL Installer, Per-User Playback & `--thumbnails-only`
- **Complete Codec Bundle (`Setup.exe` / `Install.exe` / PowerShell Scripts):** Packages and registers `CRMThumbnailProvider.dll`, `CRMMediaSource.dll`, and `CRMVideoDecoder.dll` together across both system-wide (`HKLM`) and non-admin per-user (`HKCU\SOFTWARE\Classes\MediaFoundation\Transforms`) installations so Windows Media Foundation discovers and plays `.CRM` clips out of the box.
- **Optional Thumbnails-Only Mode:** Added a checkbox in the Setup wizard (plus `--thumbnails-only` / `--full-package` CLI flags and `-ThumbnailsOnly` PowerShell parameter, stored as `ThumbnailsOnly = 1` when enabled) for users who want Explorer thumbnails and metadata without Media Foundation playback registration.

### 🧪 Headless Playback & Packaging Verification
- **End-to-End `IMFMediaSession` Tests (`test_mf_playback.exe`):** Verifies `CRMMediaSource.dll` + `CRMVideoDecoder.dll` + synchronized PCM audio, `250 ms` A/V seeking, `MFCreateSourceResolver` / `MFTopoLoader` registry discovery, clean COM teardown (`DllCanUnloadNow() == S_OK`), `IPropertyStore`, and `--thumbnails-only` upgrade/uninstall flows under `256 KB` worker stacks.

## v0.5.0

Milestone pre-release introducing the **Canon Log / HDR Color Engine** across both CPU and Direct3D 11 GPU shaders—preserving authentic Log/HDR camera curves by default while supporting optional Rec.709 Viewing-LUTs, custom `.cube` 3D-LUTs, and configurable 2- or 4-channel PCM audio.

### 🎨 Canon Log / HDR Color Engine & `.cube` 3D-LUTs
- **Authentic Log/HDR Playback by Default (`LogLutMode = 0`):** `CLog2` (`0x19`) and `CLog3` (`0x24`) encode true Canon Log 2 / 3 curves calibrated to camera previews, while `HDR PQ` (`0x26`) and `HDR HLG` (`0x27`) map linear sensor data into **BT.2020** (`ST.2084` / `BT.2100 HLG`) with matching Media Foundation color signaling (`MF_MT_VIDEO_PRIMARIES`, `MF_MT_TRANSFER_FUNCTION`, `MF_MT_YUV_MATRIX`) across `P010` and `NV12`.
- **Optional Rec.709 Viewing-LUT (`LogLutMode = 1`) & Custom `.cube` 3D-LUTs (`LogLutMode = 2`):** Identical CPU and HLSL `Texture3D` GPU trilinear paths configured via `CustomCubeLutPath` (with clean fallback if a `.cube` file is missing or invalid).
- **Audio Channel Selection & CLI Color Flags:** Added `AudioChannelMode` (`2` stereo pair default vs. `4` discrete mono PCM channels) in `CRMMediaSource.dll`, plus `--log-lut auto|off|rec709|cube`, `--cube <lut.cube>`, and `--video-out <frame.png>` in `crm_probe.exe`.

### 🖥️ Installer Option & Reliability Fixes
- **Optional Video Viewing-LUT Toggle (`Setup.exe` / `Install.exe`):** Added a second off-by-default checkbox (*"Apply automatic Viewing-LUT during video playback"*, `--video-lut` / `--no-video-lut` → `LogLutMode = 1`) cleanly separated in the dark installer window.
- **Safer Uninstall File Removal (`UninstallCore.h`):** Added a short delete retry loop before scheduling reboot cleanup to avoid transient Windows Defender / handle locks during uninstalls.

## v0.4.2

Maintenance pre-release separating internal C++ and PowerShell test suites from end-user packages (`tools/` vs. `tests/`), making user installs cleaner and allowing targeted test runs in CI and local builds.

### 🧹 Modular Test Suite & Cleaner End-User Packages
- **Test Binaries Excluded from User Downloads:** Moved `test_thumb.cpp`, `test_mf_source.cpp`, and `test_mf_decoder.cpp` into `tests/cpp/` and removed `test_thumb.exe` from the portable ZIP, `Setup.exe` payload, `Install.exe`, `install.ps1`, and `update.ps1`—keeping user packages focused on the codec, installers, and `crm_probe.exe`.
- **Modular Test Runner (`tests/run_tests.ps1`):** Split verification into focused scripts (`test_releases.ps1`, `test_stack_audit.ps1`, `test_thumbnails.ps1`, `test_media_pipeline.ps1`, `test_packaging_e2e.ps1` + `TestHelpers.ps1`) with optional `-Suite` filtering while preserving CI `test_*.exe` coverage (`x64` & `ARM64`).

## v0.4.1

UX pre-release replacing the default Windows dialogs in `Setup.exe`, `Install.exe`, and `Uninstall.exe` with a native Windows 11 dark installer interface, context-aware maintenance actions, and per-user/all-users uninstall selection.

### 🎨 Native Windows 11 Dark Setup & Smart Maintenance Mode
- **Cohesive Native Dark Wizard (`Setup.exe` / `Install.exe` / `Uninstall.exe`):** Built natively with Win32, Direct2D, DirectWrite, and DWM (`DWMWA_USE_IMMERSIVE_DARK_MODE`) plus the live Windows OS UAC shield icon—keeping a single lightweight static EXE with no `.NET` or WebView2 dependencies and full `/quiet` CLI compatibility.
- **Context-Aware Maintenance Mode:** When an existing installation is detected, `Setup.exe` / `Install.exe` automatically show the active install status, switch to **Repair / Update** for the already-installed scope (preserving your current Viewing-LUT setting), and add a direct **Uninstall** option inside the same window.
- **Per-User vs. All-Users Uninstall Choice:** When both per-user and system-wide installations exist, `Uninstall.exe` (and `Setup.exe` uninstall view) let non-admin users select **Remove for me only** without requiring administrator privileges.

## v0.4.0

Milestone pre-release adding Direct3D 11 hardware-accelerated HLSL compute-shader Bayer debayering (`IMFDXGIDeviceManager`) to `CRMVideoDecoder.dll`, cutting 7K color/demosaic work onto the GPU with zero-readback texture output.

### 🚀 Direct3D 11 GPU Debayer Pipeline & HLSL Shaders
- **Zero-Readback Direct3D 11 MFT Interop (`MF_SA_D3D11_AWARE`):** Accepts `IMFDXGIDeviceManager` via `MFT_MESSAGE_SET_D3D_MANAGER` and outputs hardware `ID3D11Texture2D` / `IMFDXGIBuffer` samples (`NV12`, `P010`, and `RGB32`), falling back automatically to the CPU pool when no DXGI manager is provided.
- **Precompiled `cs_5_0` HLSL Compute Shaders (`CrmDebayer.hlsl`):** Uploads unpacked 16-bit Bayer frames (`R16_UINT`) and performs `Quarter` 4×4, `Half` 2×2, `Full` Bilinear (`GpuDemosaicQuality=0`), or 1-pass **Malvar-He-Cutler 5×5 HQ** (`GpuDemosaicQuality=1`) debayering, per-channel black/WB calibration, `rgb_cam` matrix transform, sRGB curve, and BT.709 YUV packing on the GPU.
- **GPU Benchmarking & Pipeline Tests:** Extended `crm_probe.exe --bench --gpu [--demosaic hq|bilinear]` and `test_mf_decoder.exe --gpu` (more than 3× faster Full 7K `6960×4640` throughput on `NVIDIA GeForce RTX 2060`: `11.08 fps` GPU `MalvarHQ` vs. `3.58 fps` CPU).

## v0.3.1

Maintenance pre-release switching Windows Explorer `.CRM` thumbnails back to unfiltered original camera previews by default (`CLog2`/`CLog3`/`PQ`/`HLG` appear authentically as shot), with an optional Viewing-LUT checkbox in the installer.

### 🎨 Authentic Original Previews & Installer Option
- **Unmodified Camera Previews by Default (`ThumbnailMode = 2`):** Windows Explorer now displays the camera's embedded `PRVW`/`THMB` preview directly without LUT filtering or contrast lifting, making Log and HDR clips immediately distinguishable from Rec.709 footage.
- **Optional Viewing-LUT Checkbox (`Setup.exe` / `Install.exe`):** Both installers include an off-by-default checkbox (*"Apply automatic Viewing-LUT to Log/HDR Explorer thumbnails"*, plus `--thumb-lut` / `--no-thumb-lut` CLI flags) for users who prefer automatic sRGB contrast adjustment (`ThumbnailMode = 0`) in Explorer.
- **Safer Per-User Uninstall & Split Contract Tests:** Added `--currentuser` support to `Uninstall.exe` so per-user uninstalls leave machine-wide installations untouched without prompting for UAC, and split `test_thumb.exe` into `--contract` (original preview) and `--contract-lut` (`ThumbnailMode = 0`).

## v0.3.0

Milestone pre-release adding the Media Foundation video-decoder MFT (`CRMVideoDecoder.dll`) with zero-reopen CRX template streaming, multi-threaded frame-ahead buffering, proxy scaling, and benchmark diagnostics.

### 🎞️ Video Decoder MFT & Ring-Buffer Performance
- **`CRMVideoDecoder.dll` (`IMFTransform`):** Decodes private `MFVideoFormat_CCRX` frames from `CRMMediaSource.dll` directly into standard `NV12`, `P010` (10-bit), and `RGB32` formats, with `PlaybackQuality` (`Full` / `Half` / `Quarter`) and `DecoderThreads` tuning under `HKCU`/`HKLM\SOFTWARE\CRMCodec`.
- **Zero-Reopen Single-Frame Template with `CTMD`:** Reuses a prebuilt container header + embedded frame-0 `CTMD` metadata per worker, patching only 12 bytes per frame (`~0.7–1.6 ms` open latency) while keeping camera white balance (`StandardRaw` vs. `LightRaw`) and black levels intact.
- **Direct Bayer Converter & Benchmark Mode:** Skips slow `dcraw_process()` via direct Bayer-to-YUV/RGB scaling + OpenMP worker ring buffering, and adds `crm_probe.exe --bench` plus `test_mf_decoder.exe` pipeline/contract verification.

## v0.2.0

Milestone pre-release introducing the streaming ISO-BMFF container demuxer (`CrmDemuxer`) and Media Foundation byte-stream source (`CRMMediaSource.dll`), laying the foundation for native `.CRM` video & audio playback alongside Windows Explorer thumbnails.

### 🎬 Streaming Demuxer & Media Foundation Source
- **64-Bit Streaming ISO-BMFF Demuxer:** Parses `.CRM` (`ftypcrx `) tracks (`CRAW` video with `CMP1`/`IAD1`, `4 × in24` mono 24-bit BE / `ipcm` PCM audio, `tmcd` timecode, and fixed/variable `CTMD` metadata) without buffering multi-gigabyte `mdat` payloads.
- **`CRMMediaSource.dll` (`IMFByteStreamHandler` / `IMFMediaSource`):** Streams `MFVideoFormat_CCRX` frames (zero-copy directly into `IMFMediaBuffer`) and synchronized 24-bit LE `MFAudioFormat_PCM` audio (`64 KB` per-track read-ahead cache) with 100-ns seeking, while rejecting non-`.CRM` streams cleanly.
- **Expanded CLI & Automated Verification:** Added `--tracks`, `--audio-info`, `--audio-out <wav>`, `--audio-channels 2|4`, and `--seek-ms` to `crm_probe.exe`, plus `test_mf_source.exe` covering multi-chunk BE→LE PCM, seeking, and end-of-stream playback.

## v0.1.2

Performance and color pre-release dramatically speeding up Windows Explorer `.CRM` thumbnails while unifying colors across `Normal`, `CLog2`, `CLog3`, `HDR PQ`, and `HDR HLG` profiles.

### ⚡ Performance & Color Improvements
- **Zero-LibRaw Fast Path (~10× Faster & Lower Memory):** Windows Explorer now scans container metadata and embedded `PRVW`/`THMB` previews directly via WIC without loading `libraw.dll` or OpenMP in default mode (`ThumbnailMode = 0`).
- **Calibrated `CLog2`, `CLog3`, `PQ` & `HLG` Viewing LUTs:** Log and HDR clips now receive instant, calibrated sRGB color & gamut transforms directly on the downscaled thumbnail—eliminating the greenish cast on `HDR HLG` previews and giving `CLog2`/`CLog3` thumbnails clean shadows and rich contrast matching `Normal` clips.
- **Full RAW Fallback Preserved:** `ThumbnailMode = 1` continues to decode CRX RAW frames via `LibRaw` on demand (and automatically activates if a `.CRM` clip has no embedded preview).

## v0.1.1

Maintenance pre-release fixing `CRM LightRaw` (`LT`) color rendering for Log/HDR thumbnails and unifying the portable ZIP installer UX with `Setup.exe`.

### 🔧 What Changed
- **Fixed Magenta Tint on `CRM LightRaw` Log/HDR Clips:** Resolved double white-balance multiplication during `LibRaw` CRX RAW decoding so `CRM LightRaw` + `CLog2`, `CLog3`, and `PQ` thumbnails render with accurate, natural colors matching `StandardRaw`.
- **Same Install Scope Prompt in Portable `Install.exe`:** Running `Install.exe` from the portable ZIP now asks whether to **Install for me only** or **Install for all users** (with automatic UAC elevation), matching standalone `Setup.exe`.

## v0.1.0

Initial pre-release: native Windows 10 & 11 Explorer thumbnails, diagnostics CLI, and standalone installer for Canon `.CRM` (Cinema RAW Light) clips across 4K–8K cameras.

### ✨ What's Included
- **Windows Explorer Thumbnails (`CRMThumbnailProvider.dll`):** Displays native thumbnails for `.CRM` files (`4K`–`8K`, DCI 17:9 & 3:2 Open Gate) without colliding with `.CR3` photo codecs or Windows Photos.
- **Automatic `CLog2` / `CLog3` / `PQ` RAW Decoding:** Inspects Canon Custom Picture (`CMT3`) metadata directly so washed-out Log/HDR previews render with rich, natural sRGB contrast in Explorer, while standard profiles use the instant embedded `PRVW` JPEG (`~1–3 ms`).
- **Safe for Large Clips & Explorer Threads:** Streams `2–100+ GB` files cleanly with 64-bit offsets and heap-allocated `LibRaw` (`256 KB` worker-stack verified, `0` frames `>= 4096` bytes).
- **Easy Native Setup:** Single-file `Setup.exe` (or portable ZIP with `Install.exe` / `Uninstall.exe`), supporting both **Install for me only** (no admin rights) and **Install for all users** on `x64` and `ARM64`.
- **Diagnostic Tools:** Includes `crm_probe.exe` and `test_thumb.exe` for container inspection, frame export, and shell verification.

## Release Downloads Template

### 📦 Downloads & Install ({{TAG}})

- **`CRMCodec-Setup-x64-{{TAG}}.exe`** *(Recommended)* — **Intel / AMD PCs:** Double-click to install (works with or without admin rights).
- **`CRMCodec-Setup-arm64-{{TAG}}.exe`** — **Snapdragon / ARM64 PCs:** Double-click to install (works with or without admin rights).
- **`CRMCodec-x64-portable.zip`** — **Intel / AMD PCs (Portable):** Unzip all files first, then double-click `Install.exe`.
- **`CRMCodec-arm64-portable.zip`** — **Snapdragon / ARM64 PCs (Portable):** Unzip all files first, then double-click `Install.exe`.

> **Tip:** Uninstall anytime via **Windows Settings → Apps**. If generic file icons or missing thumbnails still show up after installing, clear **Thumbnails** in **Disk Cleanup (`cleanmgr.exe`)**.
