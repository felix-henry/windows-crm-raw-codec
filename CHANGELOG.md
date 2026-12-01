# Changelog

All notable technical changes to **Canon CRM Cinema RAW Light Codec** are documented in this file.  
For short, plain-English release notes used automatically on GitHub Releases (`v*`), see [RELEASES.md](RELEASES.md).

## v0.6.0

- **Windows Explorer `.crm` Property Handler (`src/CrmPropertyHandler.*`, `src/CrmIsoBmff.h`, `src/Registry.cpp`, `src/ClassFactory.*`)**:
  - Added `CLSID_CRMPropertyHandler` (`{A2C4E891-5D73-4F02-9B14-6E8A0D3C7519}`) inside `CRMThumbnailProvider.dll` implementing `IInitializeWithStream`, `IPropertyStore`, and read-only `IPropertyStoreCapabilities` (`S_FALSE`) backed by heap-allocated `CrmDemuxer` parsing without loading `libraw.dll` or holding open `.CRM` file locks.
  - Exposes duration (`PKEY_Media_Duration`), frame dimensions (`PKEY_Video_FrameWidth` / `PKEY_Video_FrameHeight`), milliframes/s (`PKEY_Video_FrameRate`), compression & bitrates (`PKEY_Video_Compression` with `StandardRaw`/`LightRaw` + gamma profile, `PKEY_Video_EncodingBitrate`, `PKEY_Video_TotalBitrate`), PCM audio layout (`PKEY_Audio_ChannelCount`, `PKEY_Audio_SampleRate`, `PKEY_Audio_SampleSize`, `PKEY_Audio_EncodingBitrate`), camera make/model (`CMT1` `0x010F` / `0x0110`), and summary metadata (`PKEY_Comment`), alongside Explorer `PreviewDetails`, `FullDetails`, `InfoTip`, and `ExtendedTileInfo` schemas on `.crm`.
- **Unified 3-DLL Installer, Per-User MFT Discovery & `--thumbnails-only` Option (`scripts/`, `tools/`, `src/VideoDecoderRegistry.cpp`)**:
  - Bundled `CRMThumbnailProvider.dll`, `CRMMediaSource.dll`, and `CRMVideoDecoder.dll` across `scripts/build.ps1`, portable ZIPs, LZMS `Setup.exe`, `Install.exe`, `Uninstall.exe`, `install.ps1`, `update.ps1`, and `uninstall.ps1`.
  - Added per-user `HKCU\SOFTWARE\Classes\MediaFoundation\Transforms` category & type registration in `src/VideoDecoderRegistry.cpp` so non-admin per-user installs are discoverable via `MFTEnumEx` and Media Foundation topologies, plus full cleanup in both `HKCU` and `HKLM`.
  - Added an optional **Explorer thumbnails & properties only** checkbox in `tools/SetupUi.*` (`--thumbnails-only` / `--full-package` CLI flags and `-ThumbnailsOnly` PowerShell switch, storing `ThumbnailsOnly = 1` when enabled) so users can opt out of registering Media Foundation playback handlers cleanly.
- **Headless `IMFMediaSession` Playback & Property Verification (`tests/cpp/test_mf_playback.cpp`, `tests/cpp/test_thumb.cpp`, `tests/`)**:
  - Added `test_mf_playback.exe` verifying end-to-end `IMFMediaSession` + `MFCreateSampleGrabberSinkActivate` video (`NV12`) and synchronized PCM audio playback (`50` frames + `250 ms` A/V seek + `DllCanUnloadNow() == S_OK`) in both direct-DLL and registered `--com` (`MFCreateSourceResolver` + `MFTopoLoader`) modes on `256 KB` worker stacks, plus `test_thumb.exe --props` and `--thumbnails-only` E2E tests.

## v0.5.0

- **Canon Log / HDR Color Engine, `.cube` 3D-LUTs & Authentic Playback Default (`src/CrmColorEngine.*`, `src/shaders/CrmDebayer.hlsl`, `src/CrmGpuDebayer.cpp`, `src/CrmFrameDecoder.*`, `src/CrmVideoDecoderMft.cpp`, `src/CrmMediaSource.cpp`)**:
  - Added unified `CrmColorEngine` (`CrmLogLutMode::Authentic = 0` default, `AutoRec709 = 1`, `CustomCube = 2`) with dynamic Media Foundation color signaling (`MF_MT_VIDEO_PRIMARIES`, `MF_MT_TRANSFER_FUNCTION`, `MF_MT_YUV_MATRIX`, `MF_MT_VIDEO_NOMINAL_RANGE`) driven by `CMT3` tags (`0x4032` / `0x4041`):
    - **Authentic default (`LogLutMode = 0`):** `CLog2` (`0x19`) and `CLog3` (`0x24` / `0x8002`) encode true Canon Log 2 / Log 3 OETFs calibrated against camera `PRVW` previews; `HDR PQ` (`0x26`) and `HDR HLG` (`0x27`) transform linear RAW into **BT.2020** primaries with **ST.2084 PQ / BT.2100 HLG** transfer curves and **BT.2020** YUV packing for `P010` & `NV12`.
    - **Automatic Rec.709 Viewing-LUT (`LogLutMode = 1`) & Custom `.cube` 3D-LUT (`LogLutMode = 2`):** Identical CPU (`CrmFrameDecoder`) and HLSL D3D11 GPU (`CrmDebayer.hlsl` `Texture3D<float4>` + `SamplerState` trilinear sampling) pipelines, locale-independent ASCII `.cube` parser (`LUT_3D_SIZE`, `DOMAIN_MIN`/`DOMAIN_MAX`) via `CustomCubeLutPath`, and graceful fallback on invalid LUT files.
  - Added `AudioChannelMode` (`2` stereo pair default vs. `4` four-channel mono) registry tuning in `CRMMediaSource.dll`.
  - Extended `tools/SetupUi.cpp` / `tools/InstallCore.h` / `tools/UninstallCore.h` with a second off-by-default Viewing-LUT toggle (*Apply automatic Viewing-LUT during video playback*, `--video-lut` / `--no-video-lut` → `LogLutMode = 1`) and a short retry loop around `DeleteFileW` before `MOVEFILE_DELAY_UNTIL_REBOOT` during uninstall cleanup.
  - Extended `crm_probe.exe` (`--log-lut auto|off|rec709|cube`, `--cube <lut.cube>`, `--video-out <frame.png>`) and automated contract, `.cube` GPU/CPU, CLog2 distinction, and `--video-lut` E2E tests.

## v0.4.2

- **Modular Test Suite & Clean User Packages (`tests/` & `tests/cpp/`)**:
  - Moved C++ test harnesses (`test_thumb.cpp`, `test_mf_source.cpp`, `test_mf_decoder.cpp`) from `tools/` to `tests/cpp/` (updated `CMakeLists.txt` targets and `.github/workflows/build-release.yml` CI test artifact collection) and excluded `test_thumb.exe` from end-user portable ZIPs, `Setup.exe` payloads, and `install.ps1` / `update.ps1` / `Install.exe` installations (`tools/` now holds only user-facing CLI/installer utilities).
  - Split `tests/run_tests.ps1` into focused modules sharing `tests/TestHelpers.ps1`: `tests/test_releases.ps1`, `tests/test_stack_audit.ps1`, `tests/test_thumbnails.ps1`, `tests/test_media_pipeline.ps1`, and `tests/test_packaging_e2e.ps1` (preserving default `-IncludeInstallTests` behavior while adding `-Suite Releases|Stack|Thumbnails|Media|Packaging`).

## v0.4.1

- **Windows 11 Dark Native Installer & Uninstaller UI with Smart Maintenance Mode (`tools/SetupUi.*`, `tools/InstallCore.h`, `tools/UninstallCore.h`)**:
  - Replaced legacy `TaskDialogIndirect` and `MessageBoxW` popups across `Setup.exe`, `Install.exe`, and `Uninstall.exe` with a Per-Monitor DPI v2 aware native Win32/Direct2D (`ID2D1DCRenderTarget` + offscreen 32-bit DIB backbuffer supporting `WM_PRINTCLIENT`), DirectWrite, WIC (`CRMCodec.ico` + live OS UAC shield via `SHGetStockIconInfo(SIID_SHIELD)`), and DWM (`DWMWA_USE_IMMERSIVE_DARK_MODE` / rounded corners) UI compiled statically (`/MT`, `0 frames >= 4096 bytes`) without `.NET` or WebView2.
  - Added **Context-Aware Maintenance Mode** in `Setup.exe` & `Install.exe`: automatically detects active per-user / system-wide installations (`DetectInstalledScopes`), preserves the current Explorer `ThumbnailMode` preference, switches the primary button label to **Repair / Update** when targeting an already installed scope, and provides an in-window **Uninstall** footer button (`--uninstall`) with live progress and completion/error pages (`cleanmgr.exe` shortcut).
  - Extracted shared `tools/UninstallCore.h` and added a **Per-User vs. All-Users removal selector** in the uninstall view whenever both scopes exist (so non-admin users can remove their own per-user installation without UAC), alongside `--allusers`, `--currentuser`, `--thumb-lut`, `--no-thumb-lut`, `--auto-install`, `--auto-uninstall`, and `/quiet` CLI parity.

## v0.4.0

- **Direct3D 11 GPU Debayer Pipeline (`IMFDXGIDeviceManager` & `cs_5_0` HLSL Compute Shaders)**:
  - Added `src/shaders/CrmDebayer.hlsl` compiled at build time via Windows SDK `fxc.exe` (`CRMShaders` target in `CMakeLists.txt` generating `CrmDebayerToRgba.h`, `CrmPackRgbaToNv12.h`, and `CrmPackRgbaToP010.h`) implementing `Quarter` 4×4, `Half` 2×2, `Full` Bilinear (`qualityMode=0`), and 1-pass **Malvar-He-Cutler 5×5 HQ** (`qualityMode=1`) Bayer debayering, per-channel black-level/WB scaling, 3×3 `rgb_cam` color matrix, sRGB curve, and BT.709 `NV12`/`P010` YUV packing.
  - Added `CrmGpuDebayer` (`src/CrmGpuDebayer.h` / `src/CrmGpuDebayer.cpp`) supporting both shared `IMFDXGIDeviceManager` zero-readback `IMFDXGIBuffer` (`ID3D11Texture2D`) output and standalone D3D11 operation (`D3D11_USAGE_DYNAMIC` `R16_UINT` upload, Direct-UAV → `ID3D11VideoProcessor` → WARP split-plane compute fallback for `NV12`/`P010`).
  - Extended `CrmWorkerDecoder` (`src/CrmFrameDecoder.*`) with `rawOnly` unpacked Bayer output and integrated `MF_SA_D3D11_AWARE` / `MFT_MESSAGE_SET_D3D_MANAGER` / `MFT_OUTPUT_STREAM_PROVIDES_SAMPLES` into `CRMVideoDecoder.dll` (`src/CrmVideoDecoderMft.*`), controlled by `EnableGpuDebayer` and `GpuDemosaicQuality` under `HKCU`/`HKLM\SOFTWARE\CRMCodec`.
  - Extended `crm_probe.exe --bench --gpu [--demosaic hq|bilinear]`, `test_mf_decoder.exe --gpu`, and `tests/run_tests.ps1` (`MF_SA_D3D11_AWARE` contract checks plus live `NV12`/`P010`/`RGB32` `IMFDXGIBuffer` pipeline and Full 7K MalvarHQ GPU benchmark checks).

## v0.3.1

- **Authentic Original-Preview Explorer Default (`ThumbnailMode = 2`) & Installer Viewing-LUT Checkbox (`Setup.exe` / `Install.exe`)**:
  - Changed the default fallback of `CRMThumbnailProvider.dll` (`src/CrmThumbnailProvider.cpp`) from `ThumbnailMode = 0` to `2` so Windows Explorer displays embedded camera `PRVW`/`THMB` previews unmodified without automatic LUT filtering (keeping `CLog2`, `CLog3`, `PQ`, and `HLG` visually distinct as shot; `ThumbnailMode = 0` and `1` remain supported via installer option or registry).
  - Added an off-by-default verification checkbox (`TaskDialogIndirect` `pszVerificationText`, plus `--thumb-lut` / `--no-thumb-lut` CLI flags preserved across UAC relaunch) to `tools/InstallCore.h`, `tools/setup_app.cpp`, and `tools/install_app.cpp`, writing `ThumbnailMode = 0` under `SOFTWARE\CRMCodec` only when explicitly enabled.
  - Updated `tools/test_thumb.cpp` (`--contract` vs. `--contract-lut`) and `tests/run_tests.ps1` (`[3/4]` and `[4/4]` `--thumb-lut` / default E2E checks) to validate both the unmodified original-preview default and the explicit Viewing-LUT path.

## v0.3.0

- **Video-Decoder MFT (`CRMVideoDecoder.dll`), Zero-Reopen Frame Template & Multi-Thread Ring Buffer**:
  - Updated `CrmDemuxer::BuildSingleFrameCrxTemplate` and `BuildVideoStreamDescriptor` (`src/CrmDemuxer.*`, `src/CrmMediaSource.cpp`, `src/Guid.h`) to attach a reusable single-frame ISO-BMFF template (`ftyp` + trimmed `moov` with single-sample `vide` and `meta`/`CTMD` tracks + embedded frame-0 `CTMD` metadata + 64-bit `mdat` header) via `CRM_MT_CRX_TEMPLATE` and `CRM_MT_CRX_PATCH_OFFSETS`, avoiding container re-parsing (`~0.7–1.6 ms` open latency) while preserving camera white balance (`cam_mul`), black levels (`cblack[6+]`), and `Quality` metadata across `StandardRaw` and `LightRaw`.
  - Added `src/CrmFrameDecoder.h` / `src/CrmFrameDecoder.cpp` (`CrmWorkerDecoder` + `CrmFrameAheadPool` + `TemplateFrameDatastream`) decoding unpacked 16-bit Bayer `rawdata.raw_image` directly to `NV12`, `P010`, and `RGB32` across `Full` (`1/1`), `Half` (`1/2`), and `Quarter` (`1/4`) proxy scales using per-channel black-level folding, `Quality == 130` `LightRaw` WB handling, `rgb_cam` matrix transformation, and 4096-entry gamma LUTs with OpenMP (`omp_set_nested(0)` under multi-worker pooling) and configurable thread/proxy tuning (`PlaybackQuality`, `DecoderThreads` in `HKCU`/`HKLM\SOFTWARE\CRMCodec`).
  - Added `CRMVideoDecoder.dll` (`src/CrmVideoDecoderMft.*`, `src/VideoDecoderRegistry.*`, `src/CrmVideoDecoderDll.cpp`, `src/CrmVideoDecoder.def`, `src/CrmVideoDecoder.rc`) implementing `IMFTransform` (`MFVideoFormat_CCRX` → `MFVideoFormat_NV12`, `MFVideoFormat_P010`, `MFVideoFormat_RGB32`) with `/DELAYLOAD:libraw.dll` (via shared `src/DllLoadUtil.h`), `MFTRegister` / `MFTUnregister` (`MFT_CATEGORY_VIDEO_DECODER`), and clean `FLUSH`/`DRAIN`/`SetOutputType` state resets.
  - Added `crm_probe.exe --bench` (`--bench-frames`, `--proxy full|half|quarter`, `--fmt nv12|p010|rgb32`, `--threads`) and `tools/test_mf_decoder.cpp` (`test_mf_decoder.exe`) integrated into `tests/run_tests.ps1` (stack-frame audits `0 frames >= 4096 bytes`, `256 KB` low-stack contract + corrupt-frame tests, multi-format `NV12`/`P010`/`RGB32` + seek/flush pipeline checks, PNG export verification, and `--bench` smoke validation).

## v0.2.0

- **Streaming ISO-BMFF Demuxer & `CRMMediaSource.dll` (COM Media Foundation Source)**:
  - Extracted shared Zero-Dependency ISO-BMFF / Canon TIFF metadata helpers into `src/CrmIsoBmff.h` (reused by both `CrmProbe.cpp` and `CrmDemuxer.cpp`) and shared COM registry helpers into `src/RegUtil.h`.
  - Added `CrmDemuxer` (`src/CrmDemuxer.h` / `src/CrmDemuxer.cpp`) parsing `moov` → `trak` (`CRAW` video with `CMP1`/`IAD1` payloads and exact fractional FPS, synchronized multi-track `in24`/`ipcm`/`lpcm`/`twos`/`sowt` 24-bit/16-bit PCM audio via chunk tables, 64 KB per-track read-ahead cache + BE→LE conversion, `edts`/`elst` start offsets, `tmcd` timecode, and constant or variable `CTMD` per-frame metadata) over 64-bit `IStream` offsets with zero-copy `IMFMediaBuffer` video reads (`ReadVideoFrameIntoBuffer`).
  - Extended `tools/crm_probe.cpp` with `--tracks`, `--audio-info`, `--audio-out <wav>`, `--audio-channels <2|4>`, and `--seek-ms <ms>` flags.
  - Added `CRMMediaSource.dll` (`src/CrmMediaSource.*`, `src/MfByteStreamWrapper.h`, `src/MediaSourceRegistry.*`, `src/CrmMediaSourceDll.cpp`) implementing `IMFByteStreamHandler`, `IMFMediaSource`, `IMFMediaStream` (`MFVideoFormat_CCRX` + `MFAudioFormat_PCM` 48 kHz 24-bit LE in `4096`-frame packets with decoupled I/O locking), and `IMFRateControl` with `VT_I8` seeking, registered strictly under `.crm` and `video/x-canon-crm`.
  - Added `tools/test_mf_source.cpp` (`test_mf_source.exe`) and updated `tests/run_tests.ps1` with `CRMMediaSource.dll` contract/reject/256 KB low-stack tests, a synthetic multi-chunk `.CRM` CI end-to-end test (`CRAW` + `2 × in24` BE→LE + `tmcd` + variable `CTMD` + seek + `MEEndOfStream`/`MEEndOfPresentation`), stack-frame audits (`0 frames >= 4096 bytes`), WAV RIFF/data integrity checks, and live tail-EOS verification across `.CRM` clips.

## v0.1.2

- **Zero-LibRaw Fast-Path, Native WIC Downscaling & `CLog2`/`CLog3`/`PQ`/`HLG` Viewing LUT**:
  - Added `ScanCrmFastPreview` and `DecodeEmbeddedPreviewToHBitmap` in `src/CrmProbe.*` and updated `CrmThumbnailProvider::GetThumbnail` so default `ThumbnailMode = 0` (and `2`) decodes `uuid`/`PRVW` (or `moov`/`THMB`) via a single WIC pipeline (`IWICBitmapScaler` DCT downscale → EXIF/`CMT1` orientation → `32bppBGRA` DIB) **without loading `libraw.dll` or `vcomp140.dll`** into Explorer worker processes.
  - Added calibrated in-place `CLog2`, `CLog3`, `PQ` (`ST.2084`), and `HLG` (`BT.2100` `0x27` inverse OETF + Rec.2020→Rec.709 gamut transform) → sRGB viewing LUTs applied directly to the scaled DIB pixels (removing the washed-out greenish cast on HDR HLG previews and matching `CLog2`/`CLog3` black floor & contrast to `Normal`; `ThumbnailMode = 1` retains the forced `LibRaw` CRX RAW path).
  - Updated `src/CrmProbe.h` and `tools/InstallCore.h` user-facing descriptions for `CLog2`/`CLog3`/`PQ`/`HLG` support, and added isolated Zero-LibRaw (`CRMThumbnailProvider.dll` without `libraw.dll`) multi-threaded `256 KB` low-stack regression coverage, synthetic `CMT1` rotation (`orientation=6` axis swap) + `CLog2` & `HLG` Viewing-LUT checks, and a `--strip-preview` `/DELAYLOAD:libraw.dll` fallback test in `tools/test_thumb.cpp` and `tests/run_tests.ps1`.

## v0.1.1

- **Fix `CRM LightRaw` (`Quality == 130`) Magenta Color Cast in RAW Decoding**:
  - Updated `src/CrmProbe.cpp` (`ProbeAndDecodeCrmStream`) to avoid double-applying camera white balance multipliers (`cam_mul`) in `LibRaw::dcraw_process()` on `CRM LightRaw` (`canon.Quality == 130`) clips when `LIBRAW_ASWB_APPLIED` is unset (`use_camera_wb = 0`, `use_auto_wb = 0`, `user_mul = {1.0f, 1.0f, 1.0f, 1.0f}`), resolving the purple/magenta cast on `LightRaw` + `CLog2`/`CLog3`/`PQ` thumbnails while keeping `Cam Mul` diagnostic reporting intact.
  - Added an automated `LightRaw` channel-balance regression check to `tests/run_tests.ps1`.
- **Add Per-User / All-Users Scope Dialog to Portable `Install.exe`**:
  - Extracted shared install-scope `TaskDialogIndirect` and automatic UAC elevation logic (`ResolveInstallScope` / `PromptInstallScope`) into `tools/InstallCore.h`, linking `comctl32` for both `Install.exe` and `Setup.exe` (`CMakeLists.txt`).
  - Portable ZIP `Install.exe` now presents the exact same **Install for me only** vs. **Install for all users** prompt and command-line flags (`--allusers` / `--currentuser` / `/quiet`) as standalone `Setup.exe`.

## v0.1.0

- **Native Installers (`Setup.exe` / `Install.exe` / `Uninstall.exe`), Icon & E2E Packaging**:
  - Added multi-resolution `assets/CRMCodec.ico` (`16x16`–`256x256`, dark navy cinema clapperboard + play ring + `.CRM` pill badge) and `tools/Tools.rc` version/icon resources for all CLI and installer binaries (with static `/MT` CRT linkage via `CRM_STATIC_CRT_TOOLS`).
  - Added `tools/SetupCommon.h`, `tools/InstallCore.h`, `tools/install_app.cpp`, `tools/uninstall_app.cpp`, `tools/setup_app.cpp`, and `tools/SetupPayload.rc.in` supporting both non-admin per-user installs (`%LocalAppData%\Programs\CRMCodec` / `HKCU`) and UAC-elevated system-wide installs (`%ProgramFiles%\CRMCodec` / `HKLM`, AppContainer ACL, shadowing `HKCU` cleanup, lock-safe DLL swapping with `*.old.*` + `MOVEFILE_DELAY_UNTIL_REBOOT`, VC++ Redistributable check/download, and `SHChangeNotify`).
  - Added LZMS payload packing (`scripts/pack_payload.ps1`), PowerShell management scripts (`scripts/install.ps1`, `scripts/uninstall.ps1`, `scripts/update.ps1`), and full `-Package` artifact creation in `scripts/build.ps1` (`CRMCodec-<arch>-portable.zip`, `CRMCodec-Setup-<arch>-v<ver>.exe`, `SHA256SUMS.txt`).
  - Extended `tests/run_tests.ps1` (`-IncludeInstallTests`) and `tools/test_thumb.cpp` (`--contract`) with stack-frame audits across all 6 binaries (`Install.exe`, `Uninstall.exe`, `Setup.exe`, `test_thumb.exe`, `crm_probe.exe`, `CRMThumbnailProvider.dll`), 4×256 KB low-stack corrupt-stream/COM-contract tests, 4×256 KB concurrent forced RAW decode stress tests, ZIP/checksum checks, and live Setup → Shell/COM → Registry Tuning → Locked-DLL In-Place Upgrade → Uninstall E2E verification.
- **Container Metadata Hardening, Visual Verification & CI Docs-Skip**:
  - Hardened `ReadCmt3GammaFromMoovStream` with explicit TIFF byte-order/magic (`II*\0` / `MM\0*`) validation and extracted `TryDecodeAnyEmbeddedThumb` so auto mode (`ThumbnailMode = 0`) gracefully falls back to embedded `PRVW`/`THMB` JPEGs if `unpack()`/`dcraw_process()` fails on an unsupported Cinema EOS body.
  - Updated `crm_probe.exe` usage string (`[--half|--full|--thumb]`), cleaned up stale placeholder messaging from `scripts/build.ps1`, and verified live Windows Shell `IShellItemImageFactory` plus all 29 EOS R6 Mark III clips.
  - Added docs-only change detection (`fetch-depth: 0`) in `.github/workflows/build-release.yml` so pure docs/image commits run `Checks` without redundant x64/ARM64 LibRaw builds.
- **Auto-Detection of `CLog2` / `CLog3` / `PQ` Flat Previews (`CMT3` `0x4032` & `0x4041`)**:
  - Verified all 29 EOS R6 Mark III `.CRM` test clips across `Normal`, `Canon 709`, `CLog2`, `CLog3`, `PQ`, `HLG`, and `BT.709 Standard` (`24p`/`25p`, `StandardRaw`/`LightRaw`, Open Gate ON & OFF).
  - Discovered that EOS R6 Mark III stores the active Custom Picture / Log / HDR profile in `CMT3` tags `0x4032` (`0x19`=CLog2, `0x24`=CLog3, `0x26`=PQ, `0x27`=HLG, `0x2E`=Canon 709, `0x10`=BT.709) and `0x4041` (`0x8002`=CLog, `2`=HDR, `1`=SDR), while `imCanon.CanonLog` (`0x4026`) remains `0`.
  - Reads `CMT3` directly from the `moov` stream (avoiding a LibRaw `parseCR3_CTMD` `exif_cb` double-rewind bug that broke `cam_mul` and crop extraction) and automatically switches `CRMThumbnailProvider.dll` (`ThumbnailMode = 0`) to `LibRaw` half-size RAW whenever a flat `CLog2`/`CLog3`/`PQ` `PRVW` JPEG is detected (`ThumbnailMode = 2` forces embedded JPEG).
  - Updated `tests/run_tests.ps1` to pick up local `.CRM` samples in `.local/test_videos/`.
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
