# Canon CRM Cinema RAW Light Codec (Windows 10 / 11)

Native Windows 10 and 11 codec and thumbnail support for **Canon `.CRM` (Cinema RAW Light)** files across **4K to 8K** (including **Canon EOS R6 Mark III**, EOS C50, R5 / R5 C / R5 Mark II, R1, R3, C80, C400, C70, C200, C300 Mark III, and C500 Mark II), powered by **LibRaw**.

> **Status:** Early development (`pre-v1.0` — no public releases published yet).

---

## Architecture Notes

- **Container & Bitstream:** Canon `.CRM` uses an ISO-BMFF (`ftypcrx `) container with Canon's proprietary CRX RAW compression—closely related to `.CR3`, extended for multi-frame Cinema RAW Light tracks and large video files (> 2 GB).
- **Clean Coexistence with `.CR3`:** Registered exclusively on the `.crm` extension (`IThumbnailProvider`) rather than global `ftypcrx ` WIC pattern matching, avoiding conflicts with [windows-cr3-raw-codec](https://github.com/felix-henry/windows-cr3-raw-codec).
- **Color Pipeline:** Proper handling of Cinema Gamut / Canon Log (CLog2 / CLog3) metadata and conversion for accurate Windows previews.
- **Explorer Thread-Stack Safety:** All `LibRaw` instances are heap-allocated to stay safe inside Windows Explorer worker threads (e.g. 512 KB stacks).
- **Large-File Efficiency:** Header/offset parsing reads only container metadata (`moov`/frame offsets) rather than buffering multi-gigabyte video clips into memory.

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

- **[Release Notes](RELEASES.md)** — Short summaries of each version *(or full technical notes in [CHANGELOG.md](CHANGELOG.md))*

---

<div align="center">

[![Website](https://img.shields.io/badge/Website-felixhenry.de-111827?style=for-the-badge&labelColor=1f2937&color=0284c7)](https://felixhenry.de)
[![Latest Release](https://img.shields.io/badge/Download-Latest%20Release-16a34a?style=for-the-badge)](https://github.com/felix-henry/windows-crm-raw-codec/releases/latest)
[![Wiki](https://img.shields.io/badge/Docs-Wiki-6366f1?style=for-the-badge)](https://github.com/felix-henry/windows-crm-raw-codec/wiki)

**Built for Canon Cinema EOS creators on Windows 10 / 11** · **[felixhenry.de](https://felixhenry.de)**

[![Build and Release Windows (x64 & ARM64)](https://github.com/felix-henry/windows-crm-raw-codec/actions/workflows/build-release.yml/badge.svg)](https://github.com/felix-henry/windows-crm-raw-codec/actions/workflows/build-release.yml)

<sub>[MIT License](LICENSE) · Powered by [LibRaw](https://www.libraw.org/) (LGPL 2.1 / CDDL 1.0) · [Third-Party Notices](THIRD_PARTY_NOTICES.md)</sub>

</div>
