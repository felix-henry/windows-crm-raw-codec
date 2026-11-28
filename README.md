# Canon CRM Cinema RAW Light Codec (Windows 10 / 11)

Native Windows 10 and 11 codec and thumbnail support for **Canon `.CRM` (Cinema RAW Light)** files (including 7K RAW from cameras such as the **Canon EOS C50**, C80, C400, R5 C, C70, C200, C300 Mark III, and C500 Mark II), powered by **LibRaw**.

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

Targets **Canon Cinema EOS `.CRM` (Cinema RAW Light)** cameras supported by LibRaw, including:
- **Compact & Full-Frame Cinema EOS:** **EOS C50**, C80, C400, C70, C200, C300 Mark III, C500 Mark II, EOS R5 C

---

## Docs & Release History

- **[Release Notes](RELEASES.md)** — Short summaries of each version *(or full technical notes in [CHANGELOG.md](CHANGELOG.md))*

---

<div align="center">

[![Website](https://img.shields.io/badge/Website-felixhenry.de-111827?style=for-the-badge&labelColor=1f2937&color=0284c7)](https://felixhenry.de)

**Built for Canon Cinema EOS creators on Windows 10 / 11** · **[felixhenry.de](https://felixhenry.de)**

[![Build and Release Windows (x64 & ARM64)](https://github.com/felix-henry/windows-crm-raw-codec/actions/workflows/build-release.yml/badge.svg)](https://github.com/felix-henry/windows-crm-raw-codec/actions/workflows/build-release.yml)

<sub>[MIT License](LICENSE) · Powered by [LibRaw](https://www.libraw.org/) (LGPL 2.1 / CDDL 1.0) · [Third-Party Notices](THIRD_PARTY_NOTICES.md)</sub>

</div>
