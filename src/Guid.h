#pragma once

#include <guiddef.h>

// {8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}
inline constexpr GUID CLSID_CRMThumbnailProvider = {
    0x8b7c4e12, 0x9f3a, 0x4d65, {0xa8, 0x2c, 0x19, 0xe4, 0xb0, 0x7d, 0x3f, 0x21}};

// {A2C4E891-5D73-4F02-9B14-6E8A0D3C7519}
inline constexpr GUID CLSID_CRMPropertyHandler = {
    0xa2c4e891, 0x5d73, 0x4f02, {0x9b, 0x14, 0x6e, 0x8a, 0x0d, 0x3c, 0x75, 0x19}};

// {D4E91F0A-6C2B-4B8E-9D1A-3F58C207E4A1}
inline constexpr GUID CLSID_CRMMediaByteStreamHandler = {
    0xd4e91f0a, 0x6c2b, 0x4b8e, {0x9d, 0x1a, 0x3f, 0x58, 0xc2, 0x07, 0xe4, 0xa1}};

// {E7A3C519-2B48-4D91-A0E2-8C31F954B217}
inline constexpr GUID CLSID_CRMVideoDecoderMFT = {
    0xe7a3c519, 0x2b48, 0x4d91, {0xa0, 0xe2, 0x8c, 0x31, 0xf9, 0x54, 0xb2, 0x17}};

// Canon CRX compressed RAW video media subtype: FOURCC('C','C','R','X') = 0x58524343
// {58524343-0000-0010-8000-00AA00389B71}
inline constexpr GUID MFVideoFormat_CCRX = {
    0x58524343, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

// Custom MFMediaType attributes attached by CRMMediaSource for the CRX decoder MFT
// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C301}
inline constexpr GUID CRM_MT_CMP1_BOX = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x01}};

// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C302}
inline constexpr GUID CRM_MT_IAD1_BOX = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x02}};

// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C303}
inline constexpr GUID CRM_MT_GAMMA_ID = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x03}};

// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C304}
inline constexpr GUID CRM_MT_GAMMA_FLAGS = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x04}};

// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C305}
inline constexpr GUID CRM_MT_RAW_SIZE = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x05}};

// Single-frame CRX template (ftyp + moov(video-only, 1 sample) + mdat header) & patch offsets
// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C306}
inline constexpr GUID CRM_MT_CRX_TEMPLATE = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x06}};

// Packed UINT64: (uint64_t(stszSampleSizeOffset) << 32) | uint64_t(mdatSize64Offset)
// {7E2B81C1-4B3D-4F2A-9D08-1A4E5B88C307}
inline constexpr GUID CRM_MT_CRX_PATCH_OFFSETS = {
    0x7e2b81c1, 0x4b3d, 0x4f2a, {0x9d, 0x08, 0x1a, 0x4e, 0x5b, 0x88, 0xc3, 0x07}};

inline constexpr wchar_t kClsidCRMThumbnailProviderStr[] = L"{8B7C4E12-9F3A-4D65-A82C-19E4B07D3F21}";
inline constexpr wchar_t kClsidCRMPropertyHandlerStr[] = L"{A2C4E891-5D73-4F02-9B14-6E8A0D3C7519}";
inline constexpr wchar_t kThumbnailProviderShellExGuidStr[] = L"{E357FCCD-A995-4576-B01F-234630154E96}";
inline constexpr wchar_t kClsidCrmByteStreamHandlerStr[] = L"{D4E91F0A-6C2B-4B8E-9D1A-3F58C207E4A1}";
inline constexpr wchar_t kClsidCrmVideoDecoderMftStr[] = L"{E7A3C519-2B48-4D91-A0E2-8C31F954B217}";
