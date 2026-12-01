#include "SetupUi.h"
#include "SetupCommon.h"

#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace crmsetup
{
namespace
{
constexpr UINT kMsgProgress = WM_APP + 101;
constexpr UINT kMsgWorkerDone = WM_APP + 102;
constexpr float kBaseClientW = 620.0f;
constexpr float kBaseClientH = 576.0f;
constexpr float kFooterTop = kBaseClientH - 66.0f;
constexpr float kFooterBtnTop = kFooterTop + 16.0f;
constexpr float kFooterBtnBottom = kFooterBtnTop + 34.0f;
constexpr float kFooterNoteTop = kFooterTop + 22.0f;
constexpr float kFooterNoteBottom = kFooterTop + 46.0f;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

struct ProgressPayload
{
    int percent = 0;
    std::wstring text;
};

struct WorkerDonePayload
{
    bool success = false;
    std::wstring title;
    std::wstring body;
};

template <typename T>
void SafeRelease(T*& ptr)
{
    if (ptr)
    {
        ptr->Release();
        ptr = nullptr;
    }
}

D2D1_COLOR_F Rgb(uint32_t hex, float a = 1.0f)
{
    const float r = static_cast<float>((hex >> 16) & 0xFF) / 255.0f;
    const float g = static_cast<float>((hex >> 8) & 0xFF) / 255.0f;
    const float b = static_cast<float>(hex & 0xFF) / 255.0f;
    return D2D1::ColorF(r, g, b, a);
}

enum class WizardPage
{
    Options,
    Progress,
    Result
};

enum class HitId
{
    None,
    CardPerUser,
    CardAllUsers,
    CheckThumbLut,
    CheckVideoLut,
    CheckThumbnailsOnly,
    BtnPrimary,
    BtnSecondary,
    BtnSwitchToUninstall,
    BtnOpenCleanMgr
};

struct HitBox
{
    HitId id = HitId::None;
    D2D1_RECT_F rect{};
};

bool PtInRectF(const D2D1_RECT_F& r, float x, float y)
{
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

class CinemaWizardWindow
{
public:
    bool isUninstall = false;
    HINSTANCE hInstance = nullptr;
    HWND hwnd = nullptr;

    bool currentlyElevated = false;
    bool allUsers = false;
    bool savedSetupAllUsers = false;
    bool uninstallHasBothScopes = false;
    bool canSwitchToUninstall = false;
    bool canBackToSetup = false;
    bool setupHasUserInstall = false;
    bool setupHasSystemInstall = false;
    bool applyThumbLut = false;
    bool applyVideoLut = false;
    bool thumbnailsOnly = false;
    bool autoStart = false;
    bool finishRequiresElevation = false;

    std::wstring installedBadgeText;
    std::wstring userDir;
    std::wstring adminDir;
    std::wstring uninstallScopeSummary;
    std::wstring versionStr;
    std::wstring archStr;

    std::function<bool(bool)> needsElevSetup;
    std::function<void(bool, bool, bool, bool, const ProgressReporter&, bool&, std::wstring&, std::wstring&)> setupWorker;

    std::function<bool(bool)> needsElevUninstall;
    std::function<void(bool, const ProgressReporter&, bool&, std::wstring&, std::wstring&)> uninstallWorker;

    WizardPage page = WizardPage::Options;
    HitId hoverId = HitId::None;
    int progressPct = 0;
    std::wstring statusText;
    bool workerSuccess = false;
    std::wstring resultTitle;
    std::wstring resultBody;
    int exitCode = 0;

    std::vector<HitBox> hitBoxes;
    std::thread workerThread;

    // D2D / DWrite / WIC resources (heap-owned via COM)
    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwriteFactory = nullptr;
    ID2D1DCRenderTarget* rt = nullptr;
    ID2D1Bitmap* logoBitmap = nullptr;
    ID2D1Bitmap* shieldBitmap = nullptr;
    HDC backDc = nullptr;
    HBITMAP backBmp = nullptr;
    HGDIOBJ backOldBmp = nullptr;
    int backW = 0;
    int backH = 0;

    IDWriteTextFormat* fmtTitle = nullptr;
    IDWriteTextFormat* fmtSub = nullptr;
    IDWriteTextFormat* fmtHeading = nullptr;
    IDWriteTextFormat* fmtBody = nullptr;
    IDWriteTextFormat* fmtSmall = nullptr;
    IDWriteTextFormat* fmtMetaRight = nullptr;
    IDWriteTextFormat* fmtBtn = nullptr;
    IDWriteTextFormat* fmtBadge = nullptr;

    UINT dpi = 96;

    ~CinemaWizardWindow()
    {
        if (workerThread.joinable())
            workerThread.join();
        ReleaseDeviceResources();
        SafeRelease(fmtBadge);
        SafeRelease(fmtBtn);
        SafeRelease(fmtMetaRight);
        SafeRelease(fmtSmall);
        SafeRelease(fmtBody);
        SafeRelease(fmtHeading);
        SafeRelease(fmtSub);
        SafeRelease(fmtTitle);
        SafeRelease(dwriteFactory);
        SafeRelease(d2dFactory);
    }

    bool InitFactories()
    {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory)))
            return false;
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(&dwriteFactory))))
        {
            return false;
        }
        auto makeFmt = [&](float sizePt, DWRITE_FONT_WEIGHT weight, IDWriteTextFormat** out) {
            return SUCCEEDED(dwriteFactory->CreateTextFormat(
                L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                sizePt, L"", out));
        };
        if (!makeFmt(15.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtTitle) ||
            !makeFmt(11.3f, DWRITE_FONT_WEIGHT_NORMAL, &fmtSub) ||
            !makeFmt(12.6f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtHeading) ||
            !makeFmt(11.8f, DWRITE_FONT_WEIGHT_NORMAL, &fmtBody) ||
            !makeFmt(10.6f, DWRITE_FONT_WEIGHT_NORMAL, &fmtSmall) ||
            !makeFmt(10.6f, DWRITE_FONT_WEIGHT_NORMAL, &fmtMetaRight) ||
            !makeFmt(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtBtn) ||
            !makeFmt(10.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtBadge))
        {
            return false;
        }
        fmtMetaRight->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        fmtBtn->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fmtBtn->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmtBadge->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fmtBadge->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        return true;
    }

    void ReleaseBackBuffer()
    {
        if (backDc)
        {
            if (backOldBmp)
            {
                SelectObject(backDc, backOldBmp);
                backOldBmp = nullptr;
            }
            if (backBmp)
            {
                DeleteObject(backBmp);
                backBmp = nullptr;
            }
            DeleteDC(backDc);
            backDc = nullptr;
        }
        backW = 0;
        backH = 0;
    }

    void ReleaseDeviceResources()
    {
        SafeRelease(shieldBitmap);
        SafeRelease(logoBitmap);
        SafeRelease(rt);
        ReleaseBackBuffer();
    }

    ID2D1Bitmap* CreateBitmapFromHicon(IWICImagingFactory* wic, HICON hIcon)
    {
        if (!wic || !hIcon || !rt)
            return nullptr;
        ID2D1Bitmap* bmp = nullptr;
        IWICBitmap* wicBmp = nullptr;
        IWICFormatConverter* conv = nullptr;
        if (SUCCEEDED(wic->CreateBitmapFromHICON(hIcon, &wicBmp)) &&
            SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(wicBmp, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        {
            rt->CreateBitmapFromWicBitmap(conv, nullptr, &bmp);
        }
        SafeRelease(conv);
        SafeRelease(wicBmp);
        return bmp;
    }

    void LoadLogoBitmap()
    {
        if ((logoBitmap && shieldBitmap) || !rt)
            return;

        IWICImagingFactory* wic = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
            return;

        if (!logoBitmap)
        {
            if (HICON hIcon = static_cast<HICON>(LoadImageW(
                    hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 96, 96, LR_DEFAULTCOLOR)))
            {
                logoBitmap = CreateBitmapFromHicon(wic, hIcon);
                DestroyIcon(hIcon);
            }
        }

        if (!shieldBitmap)
        {
            SHSTOCKICONINFO sii{};
            sii.cbSize = sizeof(sii);
            if (SUCCEEDED(SHGetStockIconInfo(SIID_SHIELD, SHGSI_ICON | SHGSI_LARGEICON, &sii)) && sii.hIcon)
            {
                shieldBitmap = CreateBitmapFromHicon(wic, sii.hIcon);
                DestroyIcon(sii.hIcon);
            }
        }

        SafeRelease(wic);
    }

    bool EnsureBackBuffer(int w, int h)
    {
        if (backDc && backBmp && backW == w && backH == h)
            return true;
        ReleaseBackBuffer();

        HDC screenDc = GetDC(hwnd);
        backDc = CreateCompatibleDC(screenDc);
        if (screenDc)
            ReleaseDC(hwnd, screenDc);
        if (!backDc)
            return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        backBmp = CreateDIBSection(backDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!backBmp)
        {
            ReleaseBackBuffer();
            return false;
        }
        backOldBmp = SelectObject(backDc, backBmp);
        backW = w;
        backH = h;
        return true;
    }

    bool EnsureRenderTarget()
    {
        if (rt)
            return true;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            static_cast<float>(dpi),
            static_cast<float>(dpi));
        if (FAILED(d2dFactory->CreateDCRenderTarget(&props, &rt)))
            return false;
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        LoadLogoBitmap();
        return true;
    }

    void DrawRoundedCard(
        const D2D1_RECT_F& rect,
        float radius,
        uint32_t fillHex,
        uint32_t borderHex,
        float borderW = 1.0f)
    {
        ID2D1SolidColorBrush* br = nullptr;
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(fillHex), &br)))
        {
            rt->FillRoundedRectangle(rr, br);
            br->Release();
        }
        if (borderW > 0.0f && SUCCEEDED(rt->CreateSolidColorBrush(Rgb(borderHex), &br)))
        {
            rt->DrawRoundedRectangle(rr, br, borderW);
            br->Release();
        }
    }

    void DrawTextBlock(
        const wchar_t* txt,
        IDWriteTextFormat* fmt,
        const D2D1_RECT_F& rect,
        uint32_t colorHex)
    {
        ID2D1SolidColorBrush* br = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(colorHex), &br)))
        {
            rt->DrawTextW(txt, static_cast<UINT32>(wcslen(txt)), fmt, rect, br);
            br->Release();
        }
    }

    void DrawCheckMark(float cx, float cy, bool checked, bool hovered)
    {
        const D2D1_RECT_F box{cx - 8.5f, cy - 8.5f, cx + 8.5f, cy + 8.5f};
        DrawRoundedCard(
            box, 4.0f,
            checked ? 0x0078D4u : (hovered ? 0x2F2F2Fu : 0x222222u),
            checked ? 0x2B95E5u : (hovered ? 0x7A7A7Au : 0x5A5A5Au),
            1.2f);
        if (checked)
        {
            ID2D1SolidColorBrush* br = nullptr;
            if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0xFFFFFFu), &br)))
            {
                rt->DrawLine(D2D1::Point2F(cx - 4.2f, cy + 0.3f), D2D1::Point2F(cx - 1.0f, cy + 3.6f), br, 1.8f);
                rt->DrawLine(D2D1::Point2F(cx - 1.0f, cy + 3.6f), D2D1::Point2F(cx + 4.8f, cy - 3.3f), br, 1.8f);
                br->Release();
            }
        }
    }

    void DrawRadioDot(float cx, float cy, bool selected)
    {
        ID2D1SolidColorBrush* br = nullptr;
        const D2D1_ELLIPSE outer = D2D1::Ellipse(D2D1::Point2F(cx, cy), 8.5f, 8.5f);
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(selected ? 0x4CC2FFu : 0x6A6A6Au), &br)))
        {
            rt->DrawEllipse(outer, br, 1.5f);
            br->Release();
        }
        if (selected && SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x4CC2FFu), &br)))
        {
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 4.0f, 4.0f), br);
            br->Release();
        }
    }

    void DrawButton(
        HitId id,
        const D2D1_RECT_F& rect,
        const wchar_t* label,
        bool primary,
        bool showShield = false)
    {
        hitBoxes.push_back({id, rect});
        const bool hov = (hoverId == id);
        uint32_t fill = primary ? (hov ? 0x106EBEu : 0x0078D4u) : (hov ? 0x353535u : 0x2C2C2Cu);
        uint32_t border = primary ? 0x2B88D8u : 0x454545u;
        if (isUninstall && primary && page == WizardPage::Options)
        {
            fill = hov ? 0xA82316u : 0xC42B1Cu;
            border = 0xE04334u;
        }
        else if (id == HitId::BtnSwitchToUninstall)
        {
            fill = hov ? 0x3D2121u : 0x2B1B1Bu;
            border = 0x7A3434u;
        }
        DrawRoundedCard(rect, 5.0f, fill, border, 1.0f);

        D2D1_RECT_F txtRc = rect;
        if (showShield)
        {
            const float sy = (rect.top + rect.bottom) * 0.5f;
            if (shieldBitmap)
            {
                const float iconX = rect.left + 11.0f;
                rt->DrawBitmap(
                    shieldBitmap,
                    D2D1::RectF(iconX, sy - 8.0f, iconX + 16.0f, sy + 8.0f),
                    1.0f,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                txtRc.left += 18.0f;
            }
            else
            {
                const float sx = rect.left + 16.0f;
                ID2D1SolidColorBrush* br = nullptr;
                if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0xFDE047u), &br)))
                {
                    rt->DrawLine(D2D1::Point2F(sx - 4.5f, sy - 4.5f), D2D1::Point2F(sx + 4.5f, sy - 4.5f), br, 1.5f);
                    rt->DrawLine(D2D1::Point2F(sx - 4.5f, sy - 4.5f), D2D1::Point2F(sx - 4.5f, sy + 1.0f), br, 1.5f);
                    rt->DrawLine(D2D1::Point2F(sx + 4.5f, sy - 4.5f), D2D1::Point2F(sx + 4.5f, sy + 1.0f), br, 1.5f);
                    rt->DrawLine(D2D1::Point2F(sx - 4.5f, sy + 1.0f), D2D1::Point2F(sx, sy + 5.5f), br, 1.5f);
                    rt->DrawLine(D2D1::Point2F(sx + 4.5f, sy + 1.0f), D2D1::Point2F(sx, sy + 5.5f), br, 1.5f);
                    br->Release();
                }
                txtRc.left += 12.0f;
            }
        }
        const uint32_t btnTxtColor =
            primary ? 0xFFFFFFu : ((id == HitId::BtnSwitchToUninstall) ? 0xF4A59Eu : 0xE8E8E8u);
        DrawTextBlock(label, fmtBtn, txtRc, btnTxtColor);
    }

    void DrawFooterBar(const wchar_t* footerNote)
    {
        ID2D1SolidColorBrush* br = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x232323u), &br)))
        {
            rt->FillRectangle(D2D1::RectF(0.0f, kFooterTop, kBaseClientW, kBaseClientH), br);
            br->Release();
        }
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x323232u), &br)))
        {
            rt->DrawLine(D2D1::Point2F(0.0f, kFooterTop), D2D1::Point2F(kBaseClientW, kFooterTop), br, 1.0f);
            br->Release();
        }
        if (footerNote)
            DrawTextBlock(footerNote, fmtSmall, D2D1::RectF(24.0f, kFooterNoteTop, 310.0f, kFooterNoteBottom), 0x858585u);
    }

    void RenderHeader()
    {
        ID2D1SolidColorBrush* br = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x232323u), &br)))
        {
            rt->FillRectangle(D2D1::RectF(0.0f, 0.0f, kBaseClientW, 84.0f), br);
            br->Release();
        }
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x323232u), &br)))
        {
            rt->DrawLine(D2D1::Point2F(0.0f, 84.0f), D2D1::Point2F(kBaseClientW, 84.0f), br, 1.0f);
            br->Release();
        }
        if (logoBitmap)
            rt->DrawBitmap(logoBitmap, D2D1::RectF(24.0f, 18.0f, 70.0f, 64.0f));

        DrawTextBlock(kAppTitle, fmtTitle, D2D1::RectF(84.0f, 18.0f, 596.0f, 42.0f), 0xF3F3F3u);

        const std::wstring sub = std::wstring(L"Version ") + versionStr + L"  ·  " + archStr;
        DrawTextBlock(sub.c_str(), fmtSub, D2D1::RectF(84.0f, 43.0f, 596.0f, 65.0f), 0x9E9E9Eu);
    }

    void DrawScopeRow(
        HitId id,
        float yTop,
        bool selected,
        const wchar_t* title,
        const std::wstring& path,
        const wchar_t* meta)
    {
        const D2D1_RECT_F rc{24.0f, yTop, 596.0f, yTop + 60.0f};
        hitBoxes.push_back({id, rc});
        const bool hov = (hoverId == id);
        DrawRoundedCard(
            rc, 5.0f,
            selected ? 0x2A2D32u : (hov ? 0x292929u : 0x242424u),
            selected ? 0x4CC2FFu : 0x353535u,
            selected ? 1.4f : 1.0f);
        DrawRadioDot(46.0f, yTop + 30.0f, selected);
        DrawTextBlock(title, fmtHeading, D2D1::RectF(68.0f, yTop + 10.0f, 380.0f, yTop + 31.0f), 0xF3F3F3u);
        if (meta)
            DrawTextBlock(meta, fmtMetaRight, D2D1::RectF(360.0f, yTop + 12.0f, 582.0f, yTop + 30.0f), selected ? 0xD0D0D0u : 0x8E8E8Eu);
        DrawTextBlock(path.c_str(), fmtSmall, D2D1::RectF(68.0f, yTop + 33.0f, 582.0f, yTop + 52.0f), 0x9A9A9Au);
    }

    void DrawCheckboxRow(
        HitId id,
        float yTop,
        bool checked,
        const wchar_t* label,
        const wchar_t* subLabel)
    {
        const D2D1_RECT_F chkRow{24.0f, yTop, 596.0f, yTop + 56.0f};
        hitBoxes.push_back({id, chkRow});
        const bool hov = (hoverId == id);
        if (hov)
            DrawRoundedCard(chkRow, 5.0f, 0x242424u, 0x242424u, 0.0f);

        DrawCheckMark(38.0f, yTop + 14.0f, checked, hov);
        DrawTextBlock(label, fmtBody, D2D1::RectF(58.0f, yTop + 4.0f, 588.0f, yTop + 25.0f), 0xEFEFEFu);
        DrawTextBlock(subLabel, fmtSmall, D2D1::RectF(58.0f, yTop + 28.0f, 588.0f, yTop + 50.0f), 0x909090u);
    }

    void RenderSetupOptionsPage()
    {
        DrawTextBlock(
            L(L"Installation location", L"Installationsort"),
            fmtHeading, D2D1::RectF(24.0f, 102.0f, 320.0f, 123.0f), 0xE6E6E6u);
        if (!installedBadgeText.empty())
        {
            DrawTextBlock(
                installedBadgeText.c_str(),
                fmtMetaRight,
                D2D1::RectF(290.0f, 104.0f, 596.0f, 123.0f),
                0x4CC2FFu);
        }

        DrawScopeRow(
            HitId::CardPerUser, 130.0f, !allUsers,
            L(L"Install for me only", L"Nur für mich installieren"),
            userDir,
            L(L"No administrator rights required", L"Ohne Administratorrechte"));

        DrawScopeRow(
            HitId::CardAllUsers, 198.0f, allUsers,
            L(L"Install for all users", L"Für alle Benutzer installieren"),
            adminDir,
            L(L"Administrator rights required", L"Erfordert Administratorrechte"));

        // Clear horizontal separator separating required location choice from options & toggles
        ID2D1SolidColorBrush* br = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x2E2E2Eu), &br)))
        {
            rt->DrawLine(D2D1::Point2F(24.0f, 270.0f), D2D1::Point2F(596.0f, 270.0f), br, 1.0f);
            br->Release();
        }

        DrawTextBlock(
            L(L"Options & Log/HDR Viewing-LUTs", L"Optionen & Log/HDR Viewing-LUTs"),
            fmtHeading, D2D1::RectF(24.0f, 282.0f, 596.0f, 303.0f), 0xE6E6E6u);

        DrawCheckboxRow(
            HitId::CheckThumbLut,
            306.0f,
            applyThumbLut,
            L(L"Apply automatic Viewing-LUT to Log/HDR Explorer thumbnails", L"Log/HDR in Explorer-Vorschaubildern per Viewing-LUT korrigieren"),
            L(L"Leave unchecked to keep CLog2, CLog3, PQ and HLG previews authentic as shot.", L"Deaktiviert lassen, damit CLog2-, CLog3-, PQ- & HLG-Thumbnails originalgetreu bleiben."));

        DrawCheckboxRow(
            HitId::CheckVideoLut,
            364.0f,
            applyVideoLut,
            L(L"Apply automatic Viewing-LUT during video playback", L"Log/HDR bei der Video-Wiedergabe per Viewing-LUT korrigieren"),
            thumbnailsOnly
                ? L(L"Inactive while Explorer thumbnails-only mode is selected below.", L"Inaktiv, solange unten der reine Thumbnail-Modus gewählt ist.")
                : L(L"Leave unchecked to play back CLog2, CLog3, PQ and HLG videos authentic as shot.", L"Deaktiviert lassen, um CLog2-, CLog3-, PQ- & HLG-Videos originalgetreu abzuspielen."));

        ID2D1SolidColorBrush* subBr = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(Rgb(0x2A2A2Au), &subBr)))
        {
            rt->DrawLine(D2D1::Point2F(24.0f, 424.0f), D2D1::Point2F(596.0f, 424.0f), subBr, 1.0f);
            subBr->Release();
        }

        DrawCheckboxRow(
            HitId::CheckThumbnailsOnly,
            430.0f,
            thumbnailsOnly,
            L(L"Explorer thumbnails & properties only (skip video/audio codec)", L"Nur Explorer-Thumbnails & Metadaten (ohne Video-/Audio-Codec)"),
            L(L"Leave unchecked for full .CRM video/audio playback in Windows media apps.", L"Deaktiviert lassen für vollständige .CRM-Video-/Audio-Wiedergabe unter Windows."));

        DrawFooterBar(
            canSwitchToUninstall
                ? nullptr
                : (thumbnailsOnly
                       ? L(L"Explorer .CRM thumbnails & properties", L"Explorer .CRM-Thumbnails & Metadaten")
                       : L(L"Explorer .CRM thumbnails, properties & playback", L"Explorer .CRM-Thumbnails, Metadaten & Playback")));
        if (canSwitchToUninstall)
        {
            DrawButton(
                HitId::BtnSwitchToUninstall,
                D2D1::RectF(24.0f, kFooterBtnTop, 152.0f, kFooterBtnBottom),
                L(L"Uninstall", L"Deinstallieren"),
                false);
        }

        const bool targetAlreadyInstalled =
            (allUsers && setupHasSystemInstall) || (!allUsers && setupHasUserInstall);
        const bool needUac = (allUsers && !currentlyElevated);
        const float primLeft = targetAlreadyInstalled ? 418.0f : 468.0f;
        const float secRight = primLeft - 12.0f;
        const float secLeft = secRight - 108.0f;
        DrawButton(HitId::BtnSecondary, D2D1::RectF(secLeft, kFooterBtnTop, secRight, kFooterBtnBottom), L(L"Cancel", L"Abbrechen"), false);
        DrawButton(
            HitId::BtnPrimary,
            D2D1::RectF(primLeft, kFooterBtnTop, 596.0f, kFooterBtnBottom),
            targetAlreadyInstalled
                ? L(L"Repair / Update", L"Reparieren / Update")
                : L(L"Install", L"Installieren"),
            true,
            needUac);
    }

    void RenderUninstallOptionsPage()
    {
        DrawTextBlock(
            L(L"Uninstall Canon CRM Codec", L"Canon CRM Codec deinstallieren"),
            fmtTitle, D2D1::RectF(24.0f, 106.0f, 596.0f, 134.0f), 0xF3F3F3u);

        if (uninstallHasBothScopes)
        {
            DrawTextBlock(
                L(L"Both a per-user and a system-wide installation were found. Choose which scope to remove:", L"Es wurden eine Benutzer- und eine systemweite Installation gefunden. Bereich zum Entfernen wählen:"),
                fmtBody, D2D1::RectF(24.0f, 140.0f, 596.0f, 182.0f), 0xBDBDBDu);

            DrawScopeRow(
                HitId::CardPerUser, 194.0f, !allUsers,
                L(L"Remove for me only", L"Nur für mich entfernen"),
                userDir,
                L(L"No administrator rights required", L"Ohne Administratorrechte"));

            DrawScopeRow(
                HitId::CardAllUsers, 264.0f, allUsers,
                L(L"Remove for all users", L"Für alle Benutzer entfernen"),
                adminDir,
                L(L"Administrator rights required", L"Erfordert Administratorrechte"));

            DrawTextBlock(
                L(L"Unregisters the Windows Explorer .crm thumbnail handler and removes files for the selected scope.", L"Deregistriert den Explorer-.crm-Thumbnail-Handler und entfernt die Dateien für den gewählten Bereich."),
                fmtSmall, D2D1::RectF(24.0f, 342.0f, 596.0f, 380.0f), 0x909090u);
        }
        else
        {
            DrawTextBlock(
                L(L"This unregisters the Windows Explorer .crm thumbnail handler, removes installed codec files, and cleans up Windows Apps entries.", L"Hiermit wird der Windows Explorer .crm-Thumbnail-Handler deregistriert, alle installierten Codec-Dateien entfernt und der Windows-Apps-Eintrag gelöscht."),
                fmtBody, D2D1::RectF(24.0f, 144.0f, 596.0f, 198.0f), 0xBDBDBDu);

            if (!uninstallScopeSummary.empty())
            {
                DrawRoundedCard(D2D1::RectF(24.0f, 214.0f, 596.0f, 344.0f), 5.0f, 0x242424u, 0x343434u, 1.0f);
                DrawTextBlock(uninstallScopeSummary.c_str(), fmtSmall, D2D1::RectF(40.0f, 228.0f, 580.0f, 332.0f), 0xA6A6A6u);
            }
        }

        DrawFooterBar(nullptr);
        DrawButton(
            HitId::BtnSecondary,
            D2D1::RectF(338.0f, kFooterBtnTop, 456.0f, kFooterBtnBottom),
            canBackToSetup ? L(L"Back", L"Zurück") : L(L"Cancel", L"Abbrechen"),
            false);
        const bool needUac = (needsElevUninstall && needsElevUninstall(allUsers));
        DrawButton(HitId::BtnPrimary, D2D1::RectF(468.0f, kFooterBtnTop, 596.0f, kFooterBtnBottom), L(L"Uninstall", L"Deinstallieren"), true, needUac);
    }

    void RenderProgressPage()
    {
        const wchar_t* heading = isUninstall
            ? L(L"Removing CRM Codec...", L"CRM Codec wird entfernt...")
            : L(L"Installing CRM Codec...", L"CRM Codec wird installiert...");
        DrawTextBlock(heading, fmtTitle, D2D1::RectF(24.0f, 118.0f, 596.0f, 148.0f), 0xF3F3F3u);
        DrawTextBlock(statusText.c_str(), fmtBody, D2D1::RectF(24.0f, 160.0f, 596.0f, 204.0f), 0xC8C8C8u);

        const D2D1_RECT_F track{24.0f, 224.0f, 596.0f, 234.0f};
        DrawRoundedCard(track, 5.0f, 0x262626u, 0x383838u, 1.0f);
        const float frac = (std::max)(0.04f, (std::min)(1.0f, static_cast<float>(progressPct) / 100.0f));
        const D2D1_RECT_F fill{25.0f, 225.0f, 25.0f + (595.0f - 25.0f) * frac, 233.0f};
        DrawRoundedCard(fill, 4.0f, 0x0078D4u, 0x2B95E5u, 0.0f);

        const std::wstring pctStr = std::to_wstring((std::max)(0, (std::min)(100, progressPct))) + L" %";
        DrawTextBlock(pctStr.c_str(), fmtSmall, D2D1::RectF(24.0f, 246.0f, 596.0f, 268.0f), 0xA0A0A0u);
        DrawTextBlock(
            L(L"Please wait a moment while files and Windows Explorer integration are updated.", L"Bitte einen Moment warten, während Dateien und Explorer-Integration aktualisiert werden."),
            fmtSmall, D2D1::RectF(24.0f, 286.0f, 596.0f, 320.0f), 0x7A7A7Au);

        DrawFooterBar(L(L"Operation in progress...", L"Vorgang läuft..."));
    }

    void RenderResultPage()
    {
        const uint32_t accentBorder = workerSuccess ? 0x2EA043u : 0xD13438u;
        const uint32_t badgeBg = workerSuccess ? 0x163320u : 0x3A1A1Au;
        const D2D1_RECT_F iconRc{24.0f, 114.0f, 56.0f, 146.0f};
        DrawRoundedCard(iconRc, 16.0f, badgeBg, accentBorder, 1.3f);
        DrawTextBlock(workerSuccess ? L"OK" : L"!", fmtBadge, iconRc, workerSuccess ? 0x7EE787u : 0xFCA5A5u);

        DrawTextBlock(resultTitle.c_str(), fmtTitle, D2D1::RectF(68.0f, 116.0f, 596.0f, 146.0f), 0xF3F3F3u);
        DrawRoundedCard(D2D1::RectF(24.0f, 162.0f, 596.0f, kFooterTop - 24.0f), 5.0f, 0x242424u, 0x343434u, 1.0f);
        DrawTextBlock(resultBody.c_str(), fmtBody, D2D1::RectF(40.0f, 176.0f, 580.0f, kFooterTop - 36.0f), 0xCFCFCFu);

        DrawFooterBar(nullptr);
        if (!isUninstall && workerSuccess)
        {
            DrawButton(
                HitId::BtnOpenCleanMgr,
                D2D1::RectF(24.0f, kFooterBtnTop, 236.0f, kFooterBtnBottom),
                L(L"Open Disk Cleanup", L"Thumbnails-Cache leeren"),
                false);
        }
        DrawButton(HitId::BtnPrimary, D2D1::RectF(468.0f, kFooterBtnTop, 596.0f, kFooterBtnBottom), L(L"Finish", L"Fertigstellen"), true);
    }

    void RenderToDc(HDC targetDc)
    {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int w = (std::max)(1L, rc.right - rc.left);
        const int h = (std::max)(1L, rc.bottom - rc.top);
        if (!EnsureRenderTarget() || !EnsureBackBuffer(w, h))
            return;

        RECT bindRc{0, 0, w, h};
        if (FAILED(rt->BindDC(backDc, &bindRc)))
            return;
        rt->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));

        hitBoxes.clear();
        rt->BeginDraw();
        rt->Clear(Rgb(0x1C1C1Cu));

        RenderHeader();
        if (page == WizardPage::Options)
        {
            if (isUninstall)
                RenderUninstallOptionsPage();
            else
                RenderSetupOptionsPage();
        }
        else if (page == WizardPage::Progress)
        {
            RenderProgressPage();
        }
        else
        {
            RenderResultPage();
        }

        const HRESULT hr = rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET)
        {
            ReleaseDeviceResources();
            return;
        }
        BitBlt(targetDc, 0, 0, w, h, backDc, 0, 0, SRCCOPY);
    }

    void OnPaint()
    {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        RenderToDc(ps.hdc);
        EndPaint(hwnd, &ps);
    }

    HitId HitTestClient(int px, int py) const
    {
        const float scale = 96.0f / static_cast<float>(dpi);
        const float fx = static_cast<float>(px) * scale;
        const float fy = static_cast<float>(py) * scale;
        for (auto it = hitBoxes.rbegin(); it != hitBoxes.rend(); ++it)
        {
            if (PtInRectF(it->rect, fx, fy))
                return it->id;
        }
        return HitId::None;
    }

    void BeginBackgroundWork()
    {
        if (!isUninstall && needsElevSetup && needsElevSetup(allUsers))
        {
            finishRequiresElevation = true;
            exitCode = 0;
            DestroyWindow(hwnd);
            return;
        }
        if (isUninstall && needsElevUninstall && needsElevUninstall(allUsers))
        {
            finishRequiresElevation = true;
            exitCode = 0;
            DestroyWindow(hwnd);
            return;
        }

        page = WizardPage::Progress;
        progressPct = 8;
        statusText = isUninstall
            ? L(L"Unregistering shell integration...", L"Shell-Integration wird entfernt...")
            : L(L"Preparing installation...", L"Installation wird vorbereitet...");
        InvalidateRect(hwnd, nullptr, FALSE);

        ProgressReporter reporter{hwnd, kMsgProgress};
        if (workerThread.joinable())
            workerThread.join();

        if (isUninstall)
        {
            const bool targetAll = allUsers;
            workerThread = std::thread([this, targetAll, reporter]() {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                auto* done = new WorkerDonePayload{};
                uninstallWorker(targetAll, reporter, done->success, done->title, done->body);
                CoUninitialize();
                PostMessageW(hwnd, kMsgWorkerDone, 0, reinterpret_cast<LPARAM>(done));
            });
        }
        else
        {
            const bool targetAll = allUsers;
            const bool targetThumbLut = applyThumbLut;
            const bool targetVideoLut = applyVideoLut;
            const bool targetThumbsOnly = thumbnailsOnly;
            workerThread = std::thread([this, targetAll, targetThumbLut, targetVideoLut, targetThumbsOnly, reporter]() {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                auto* done = new WorkerDonePayload{};
                setupWorker(targetAll, targetThumbLut, targetVideoLut, targetThumbsOnly, reporter, done->success, done->title, done->body);
                CoUninitialize();
                PostMessageW(hwnd, kMsgWorkerDone, 0, reinterpret_cast<LPARAM>(done));
            });
        }
    }

    void OnClick(HitId id)
    {
        if (page == WizardPage::Options)
        {
            if (!isUninstall || uninstallHasBothScopes)
            {
                if (id == HitId::CardPerUser)
                {
                    allUsers = false;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                else if (id == HitId::CardAllUsers)
                {
                    allUsers = true;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            if (!isUninstall && id == HitId::CheckThumbLut)
            {
                applyThumbLut = !applyThumbLut;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (!isUninstall && id == HitId::CheckVideoLut)
            {
                applyVideoLut = !applyVideoLut;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (!isUninstall && id == HitId::CheckThumbnailsOnly)
            {
                thumbnailsOnly = !thumbnailsOnly;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (!isUninstall && id == HitId::BtnSwitchToUninstall)
            {
                savedSetupAllUsers = allUsers;
                isUninstall = true;
                canBackToSetup = true;
                allUsers = uninstallHasBothScopes
                    ? currentlyElevated
                    : setupHasSystemInstall;
                hoverId = HitId::None;
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            if (id == HitId::BtnSecondary)
            {
                if (isUninstall && canBackToSetup)
                {
                    isUninstall = false;
                    canBackToSetup = false;
                    allUsers = savedSetupAllUsers;
                    hoverId = HitId::None;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                else
                {
                    exitCode = 0;
                    finishRequiresElevation = false;
                    DestroyWindow(hwnd);
                }
            }
            else if (id == HitId::BtnPrimary)
            {
                BeginBackgroundWork();
            }
        }
        else if (page == WizardPage::Result)
        {
            if (id == HitId::BtnOpenCleanMgr)
            {
                ShellExecuteW(hwnd, L"open", L"cleanmgr.exe", nullptr, nullptr, SW_SHOWNORMAL);
            }
            else if (id == HitId::BtnPrimary)
            {
                exitCode = workerSuccess ? 0 : 1;
                DestroyWindow(hwnd);
            }
        }
    }

    static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        auto* self = reinterpret_cast<CinemaWizardWindow*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE)
        {
            const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<CinemaWizardWindow*>(cs->lpCreateParams);
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self)
                self->hwnd = hWnd;
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }
        if (!self)
            return DefWindowProcW(hWnd, msg, wParam, lParam);

        switch (msg)
        {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            self->OnPaint();
            return 0;
        case WM_PRINTCLIENT:
            self->RenderToDc(reinterpret_cast<HDC>(wParam));
            return 0;
        case WM_MOUSEMOVE:
        {
            const HitId hid = self->HitTestClient(
                static_cast<short>(LOWORD(lParam)),
                static_cast<short>(HIWORD(lParam)));
            if (hid != self->hoverId)
            {
                self->hoverId = hid;
                SetCursor(LoadCursorW(nullptr, (hid != HitId::None) ? IDC_HAND : IDC_ARROW));
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT)
            {
                SetCursor(LoadCursorW(nullptr, (self->hoverId != HitId::None) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONUP:
        {
            const HitId hid = self->HitTestClient(
                static_cast<short>(LOWORD(lParam)),
                static_cast<short>(HIWORD(lParam)));
            if (hid != HitId::None)
                self->OnClick(hid);
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE && self->page != WizardPage::Progress)
                self->OnClick(self->page == WizardPage::Result ? HitId::BtnPrimary : HitId::BtnSecondary);
            else if (wParam == VK_RETURN && self->page != WizardPage::Progress)
                self->OnClick(HitId::BtnPrimary);
            return 0;
        case kMsgProgress:
        {
            auto* p = reinterpret_cast<ProgressPayload*>(lParam);
            if (p)
            {
                self->progressPct = p->percent;
                self->statusText = p->text;
                delete p;
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            return 0;
        }
        case kMsgWorkerDone:
        {
            auto* d = reinterpret_cast<WorkerDonePayload*>(lParam);
            if (d)
            {
                if (self->workerThread.joinable())
                    self->workerThread.join();
                self->workerSuccess = d->success;
                self->resultTitle = d->title;
                self->resultBody = d->body;
                self->exitCode = d->success ? 0 : 1;
                self->page = WizardPage::Result;
                delete d;
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_DPICHANGED:
        {
            self->dpi = HIWORD(wParam);
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(
                hWnd, nullptr, suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            self->ReleaseDeviceResources();
            InvalidateRect(hWnd, nullptr, FALSE);
            return 0;
        }
        case WM_CLOSE:
            if (self->page == WizardPage::Progress)
                return 0; // Block closing mid-write
            self->exitCode = (self->page == WizardPage::Result && !self->workerSuccess) ? 1 : 0;
            DestroyWindow(hWnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    void RunMessageLoop(const std::wstring& windowTitle)
    {
        if (auto pSetDpi = reinterpret_cast<BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT)>(
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")))
        {
            pSetDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }

        if (!InitFactories())
            return;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &CinemaWizardWindow::WndProc;
        wc.hInstance = hInstance;
        wc.hIcon = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        wc.hIconSm = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"CRMCodecCinemaSetupWnd";
        RegisterClassExW(&wc);

        HDC screenDc = GetDC(nullptr);
        dpi = screenDc ? static_cast<UINT>(GetDeviceCaps(screenDc, LOGPIXELSX)) : 96u;
        if (screenDc)
            ReleaseDC(nullptr, screenDc);
        if (dpi == 0)
            dpi = 96;

        const float scale = static_cast<float>(dpi) / 96.0f;
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT wr{0, 0, static_cast<LONG>(kBaseClientW * scale), static_cast<LONG>(kBaseClientH * scale)};
        AdjustWindowRectEx(&wr, style, FALSE, 0);

        const int winW = wr.right - wr.left;
        const int winH = wr.bottom - wr.top;
        const int posX = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
        const int posY = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

        hwnd = CreateWindowExW(
            0, wc.lpszClassName, windowTitle.c_str(), style,
            posX, posY, winW, winH, nullptr, nullptr, hInstance, this);
        if (!hwnd)
            return;

        const BOOL darkTitle = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkTitle, sizeof(darkTitle));
        const DWORD roundPref = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &roundPref, sizeof(roundPref));

        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);

        if (autoStart)
            BeginBackgroundWork();

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
};
} // namespace

void ProgressReporter::Report(int percent, const std::wstring& statusText) const
{
    if (!hwnd || msgId == 0)
        return;
    auto* payload = new ProgressPayload{percent, statusText};
    if (!PostMessageW(hwnd, msgId, 0, reinterpret_cast<LPARAM>(payload)))
        delete payload;
}

int RunSetupWizardWindow(const SetupWizardParams& params, SetupUiResult& outChoice)
{
    auto win = std::make_unique<CinemaWizardWindow>();
    win->isUninstall = params.startInUninstallMode;
    win->hInstance = params.hInstance;
    win->currentlyElevated = params.currentlyElevated;
    win->allUsers = params.initialAllUsers;
    win->savedSetupAllUsers = params.initialAllUsers;
    win->applyThumbLut = params.initialThumbLut;
    win->applyVideoLut = params.initialVideoLut;
    win->thumbnailsOnly = params.initialThumbnailsOnly;
    win->autoStart = params.autoStart;
    win->setupHasUserInstall = params.hasUserInstall;
    win->setupHasSystemInstall = params.hasSystemInstall;
    win->uninstallHasBothScopes = (params.hasUserInstall && params.hasSystemInstall);
    win->canSwitchToUninstall = (params.hasUserInstall || params.hasSystemInstall) && static_cast<bool>(params.uninstallWorkerFn);
    win->canBackToSetup = false;
    win->installedBadgeText = params.installedBadgeText;
    win->userDir = params.userDir;
    win->adminDir = params.adminDir;
    win->uninstallScopeSummary = params.uninstallScopeSummary;
    win->versionStr = params.versionStr;
    win->archStr = params.archStr;
    win->needsElevSetup = params.installNeedsElevationFn;
    win->setupWorker = params.installWorkerFn;
    win->needsElevUninstall = params.uninstallNeedsElevationFn;
    win->uninstallWorker = params.uninstallWorkerFn;

    const std::wstring title = std::wstring(kAppTitle) + L" v" + params.versionStr + L" — Setup";
    win->RunMessageLoop(title);

    outChoice.accepted = win->finishRequiresElevation;
    outChoice.allUsers = win->allUsers;
    outChoice.applyThumbLut = win->applyThumbLut;
    outChoice.applyVideoLut = win->applyVideoLut;
    outChoice.thumbnailsOnly = win->thumbnailsOnly;
    outChoice.forUninstall = win->isUninstall;
    return win->exitCode;
}

int RunUninstallWizardWindow(
    HINSTANCE hInstance,
    bool currentlyElevated,
    bool hasUserInstall,
    bool hasSystemInstall,
    bool initialAllUsers,
    bool autoStartUninstall,
    const std::wstring& userDir,
    const std::wstring& adminDir,
    const std::wstring& scopeSummary,
    const std::wstring& versionStr,
    const std::wstring& archStr,
    const std::function<bool(bool removeAllUsers)>& needsElevationFn,
    const std::function<void(
        bool removeAllUsers,
        const ProgressReporter& progress,
        bool& outSuccess,
        std::wstring& outSummaryTitle,
        std::wstring& outSummaryBody)>& uninstallWorkerFn,
    bool& outConfirmedElevationNeeded,
    bool& outRemoveAllUsers)
{
    auto win = std::make_unique<CinemaWizardWindow>();
    win->isUninstall = true;
    win->hInstance = hInstance;
    win->currentlyElevated = currentlyElevated;
    win->uninstallHasBothScopes = (hasUserInstall && hasSystemInstall);
    win->allUsers = initialAllUsers;
    win->autoStart = autoStartUninstall;
    win->userDir = userDir;
    win->adminDir = adminDir;
    win->uninstallScopeSummary = scopeSummary;
    win->versionStr = versionStr;
    win->archStr = archStr;
    win->needsElevUninstall = needsElevationFn;
    win->uninstallWorker = uninstallWorkerFn;

    const std::wstring title = std::wstring(kAppTitle) + L" v" + versionStr + L" — Uninstall";
    win->RunMessageLoop(title);

    outConfirmedElevationNeeded = win->finishRequiresElevation;
    outRemoveAllUsers = win->allUsers;
    return win->exitCode;
}
} // namespace crmsetup
