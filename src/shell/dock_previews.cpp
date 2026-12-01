// Window preview popup when hovering open app icons in the Dock (optional: dock_miniaturas_hover=1).
// Live DWM thumbnails are registered only while the popup is visible, clipped to rounded slots,
// with a title + icon fallback when a window thumbnail is unavailable.
#include "dock_previews.h"
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace {

const UINT_PTR TIMER_DWELL = 7201;
const UINT_PTR TIMER_TRACK = 7202;
const UINT WM_PV_FRAME = WM_APP + 46;

const DWORD DWELL_MS = 200;
const DWORD LEAVE_GRACE_MS = 140;
const double FADE_IN_MS = 100.0;

const float PANEL_PAD = 10.f;
const float CARD_GAP = 8.f;
const float CARD_PAD = 8.f;
const float HEADER_H = 22.f;
const float THUMB_GAP = 6.f;
const float BASE_THUMB_W = 196.f;
const float BASE_THUMB_H = 114.f;
const float MIN_THUMB_W = 144.f;
const float THUMB_RADIUS = 7.f;
const float CARD_RADIUS = 10.f;

struct Card {
    HWND hwnd = nullptr;
    std::wstring title;
    bool minimized = false;
    HTHUMBNAIL thumb = nullptr;
    bool hasThumb = false;
    SIZE srcSize{};
    D2D1_RECT_F cardRect{};
    D2D1_RECT_F thumbSlot{};
    D2D1_RECT_F thumbDest{};
};

HWND g_wnd = nullptr;
HWND g_thumbs = nullptr;
HWND g_back = nullptr;
ui::GpuSurface g_surface{};
bool g_glass = false;
std::atomic<bool> g_open{ false };
bool g_pendingValid = false;
dock_previews::Anchor g_pendingAnchor{};
dock_previews::Anchor g_anchor{};
std::vector<Card> g_cards;
int g_hoverCard = -1;
int g_cols = 1;
int g_rows = 1;
float g_cardW = BASE_THUMB_W + 2 * CARD_PAD;
float g_cardH = HEADER_H + THUMB_GAP + BASE_THUMB_H + 2 * CARD_PAD;
float g_panelW = 0;
float g_panelH = 0;
RECT g_popupRect{};
DWORD g_leaveAt = 0;
double g_openAt = 0;
BYTE g_lastFade = 255;

IDWriteTextFormat* g_tfTitle = nullptr;
ID2D1Bitmap* g_iconBmp = nullptr;
ID2D1RenderTarget* g_iconRt = nullptr;
std::wstring g_iconKey;

float Scale() {
    if (g_anchor.monitor) {
        UINT x = 0, y = 0;
        if (SUCCEEDED(GetDpiForMonitor(g_anchor.monitor, MDT_EFFECTIVE_DPI, &x, &y)) && x) return x / 96.f;
    }
    return g_wnd ? ui::Scale(g_wnd) : 1.f;
}

float PanelRadius() {
    if (liquid::Leopard()) return 12.f;
    return liquid::On() ? 16.f : 12.f;
}

void ClearIconCache() {
    if (g_iconBmp) { g_iconBmp->Release(); g_iconBmp = nullptr; }
    g_iconRt = nullptr;
    g_iconKey.clear();
}

void ClearCards() {
    for (auto& c : g_cards) {
        if (c.thumb) DwmUnregisterThumbnail(c.thumb);
    }
    g_cards.clear();
    g_hoverCard = -1;
}

void StopTimers() {
    if (g_wnd) {
        KillTimer(g_wnd, TIMER_DWELL);
        KillTimer(g_wnd, TIMER_TRACK);
        ui::FrameClock(g_wnd, WM_PV_FRAME, false);
    }
}

void CloseNow() {
    StopTimers();
    g_open = false;
    g_leaveAt = 0;
    g_popupRect = {};
    ClearCards();
    if (g_thumbs) {
        SetWindowRgn(g_thumbs, nullptr, FALSE);
        ShowWindow(g_thumbs, SW_HIDE);
    }
    if (g_wnd) ShowWindow(g_wnd, SW_HIDE);
    if (g_back) ShowWindow(g_back, SW_HIDE);
}

void ApplyFade(float alpha01) {
    float a = std::clamp(alpha01, 0.f, 1.f);
    if (g_glass && g_back) backdrop::Fade(g_back, a, 1.f, 0.f, 0.f);
    if (g_wnd) ui::GpuMotion(g_surface, 1.f, 0.f, 0.f, a);
    BYTE b = (BYTE)std::lround(a * 255.f);
    if (b != g_lastFade) {
        g_lastFade = b;
        for (auto& c : g_cards) {
            if (!c.thumb || !c.hasThumb) continue;
            DWM_THUMBNAIL_PROPERTIES tp{};
            tp.dwFlags = DWM_TNP_OPACITY;
            tp.opacity = b;
            DwmUpdateThumbnailProperties(c.thumb, &tp);
        }
    }
}

float CurrentFade() {
    if (anim::reduceMotion) return 1.f;
    return anim::EaseOut(std::clamp((float)((anim::Now() - g_openAt) / FADE_IN_MS), 0.f, 1.f));
}

RECT WorkAreaFor(const dock_previews::Anchor& anchor) {
    MONITORINFO mi{ sizeof(mi) };
    HMONITOR hm = anchor.monitor ? anchor.monitor : MonitorFromRect(&anchor.iconScreen, MONITOR_DEFAULTTOPRIMARY);
    if (GetMonitorInfoW(hm, &mi)) return mi.rcWork;
    return { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
}

void ComputeLayout(const dock_previews::Anchor& anchor, int count, float sc) {
    RECT work = WorkAreaFor(anchor);
    float availW = std::max(240.f, (work.right - work.left) / sc - 16.f);
    float availH = std::max(200.f, (work.bottom - work.top) / sc - 16.f);

    float thumbW = BASE_THUMB_W;
    float thumbH = BASE_THUMB_H;
    int maxColsFit = std::max(1, (int)std::floor((availW - 2 * PANEL_PAD + CARD_GAP) / (thumbW + 2 * CARD_PAD + CARD_GAP)));

    if (anchor.dockPos == 0) {
        // Bottom Dock: prefer a single horizontal row, shrinking card width down to MIN_THUMB_W before wrapping.
        int oneRowMinCols = std::max(1, (int)std::floor((availW - 2 * PANEL_PAD + CARD_GAP) / (MIN_THUMB_W + 2 * CARD_PAD + CARD_GAP)));
        if (count <= oneRowMinCols) {
            g_cols = std::max(1, count);
            float maxThumbForRow = (availW - 2 * PANEL_PAD - (g_cols - 1) * CARD_GAP) / g_cols - 2 * CARD_PAD;
            thumbW = std::clamp(maxThumbForRow, MIN_THUMB_W, BASE_THUMB_W);
            thumbH = std::round(thumbW * (BASE_THUMB_H / BASE_THUMB_W));
        } else {
            g_cols = std::max(1, std::min(count, maxColsFit));
        }
        g_rows = std::max(1, (count + g_cols - 1) / g_cols);
    } else {
        // Side Dock: prefer a vertical stack, expanding to multiple columns if height is constrained.
        float baseCardH = HEADER_H + THUMB_GAP + thumbH + 2 * CARD_PAD;
        int maxRowsFit = std::max(1, (int)std::floor((availH - 2 * PANEL_PAD + CARD_GAP) / (baseCardH + CARD_GAP)));
        g_rows = std::min(count, maxRowsFit);
        g_cols = std::max(1, std::min(maxColsFit, (count + g_rows - 1) / g_rows));
        g_rows = std::max(1, (count + g_cols - 1) / g_cols);
    }

    g_cardW = thumbW + 2 * CARD_PAD;
    g_cardH = HEADER_H + THUMB_GAP + thumbH + 2 * CARD_PAD;

    // Shrink uniformly if multiple rows exceed available height.
    float neededH = 2 * PANEL_PAD + g_rows * g_cardH + std::max(0, g_rows - 1) * CARD_GAP;
    if (neededH > availH) {
        float ratio = std::max(0.55f, (availH - 2 * PANEL_PAD - std::max(0, g_rows - 1) * CARD_GAP) / (g_rows * (HEADER_H + THUMB_GAP + 2 * CARD_PAD + thumbH)));
        thumbW = std::max(120.f, std::floor(thumbW * ratio));
        thumbH = std::max(72.f, std::floor(thumbH * ratio));
        g_cardW = thumbW + 2 * CARD_PAD;
        g_cardH = HEADER_H + THUMB_GAP + thumbH + 2 * CARD_PAD;
    }

    g_panelW = 2 * PANEL_PAD + g_cols * g_cardW + std::max(0, g_cols - 1) * CARD_GAP;
    g_panelH = 2 * PANEL_PAD + g_rows * g_cardH + std::max(0, g_rows - 1) * CARD_GAP;

    for (int i = 0; i < count; i++) {
        int col = i % g_cols;
        int row = i / g_cols;
        // Center the last row if partially filled on bottom Dock.
        int rowCount = (row == g_rows - 1) ? (count - row * g_cols) : g_cols;
        float rowOffset = (anchor.dockPos == 0 && rowCount < g_cols)
                              ? ((g_cols - rowCount) * (g_cardW + CARD_GAP)) / 2.f
                              : 0.f;
        float cx = PANEL_PAD + rowOffset + col * (g_cardW + CARD_GAP);
        float cy = PANEL_PAD + row * (g_cardH + CARD_GAP);
        g_cards[i].cardRect = { cx, cy, cx + g_cardW, cy + g_cardH };
        g_cards[i].thumbSlot = { cx + CARD_PAD, cy + CARD_PAD + HEADER_H + THUMB_GAP, cx + g_cardW - CARD_PAD, cy + g_cardH - CARD_PAD };
    }
}

void PositionPopup(const dock_previews::Anchor& anchor, float sc) {
    RECT work = WorkAreaFor(anchor);
    int wpx = (int)std::lround(g_panelW * sc);
    int hpx = (int)std::lround(g_panelH * sc);
    int gap = (int)std::lround(8.f * sc);
    int margin = (int)std::lround(8.f * sc);

    int x = 0;
    int y = 0;
    if (anchor.dockPos == 1) {
        int dockRight = std::max(anchor.iconScreen.right, anchor.dockGlassScreen.right);
        x = dockRight + gap;
        x = std::min(x, (int)work.right - wpx - margin);
        int cy = (anchor.iconScreen.top + anchor.iconScreen.bottom) / 2;
        y = std::clamp(cy - hpx / 2, (int)work.top + margin, std::max((int)work.top + margin, (int)work.bottom - hpx - margin));
    } else if (anchor.dockPos == 2) {
        int dockLeft = std::min(anchor.iconScreen.left, anchor.dockGlassScreen.left);
        x = dockLeft - wpx - gap;
        x = std::max(x, (int)work.left + margin);
        int cy = (anchor.iconScreen.top + anchor.iconScreen.bottom) / 2;
        y = std::clamp(cy - hpx / 2, (int)work.top + margin, std::max((int)work.top + margin, (int)work.bottom - hpx - margin));
    } else {
        int cx = (anchor.iconScreen.left + anchor.iconScreen.right) / 2;
        x = std::clamp(cx - wpx / 2, (int)work.left + margin, std::max((int)work.left + margin, (int)work.right - wpx - margin));
        int dockTop = std::min(anchor.iconScreen.top, anchor.dockGlassScreen.top);
        y = std::max((int)work.top + margin, dockTop - hpx - gap);
    }

    g_popupRect = { x, y, x + wpx, y + hpx };
}

void UpdateThumbnailWindows(float sc) {
    if (!g_thumbs || !g_wnd) return;
    int wpx = g_popupRect.right - g_popupRect.left;
    int hpx = g_popupRect.bottom - g_popupRect.top;
    if (wpx <= 0 || hpx <= 0) return;

    BYTE fade = (BYTE)std::lround(CurrentFade() * 255.f);
    g_lastFade = fade;

    HRGN region = CreateRectRgn(0, 0, 0, 0);
    HRGN part = nullptr;
    int radPx = std::max(2, (int)std::lround(THUMB_RADIUS * sc));
    bool anyThumb = false;

    for (auto& c : g_cards) {
        if (!c.thumb) continue;
        SIZE sz{};
        if (FAILED(DwmQueryThumbnailSourceSize(c.thumb, &sz)) || sz.cx <= 0 || sz.cy <= 0) {
            c.hasThumb = false;
            DWM_THUMBNAIL_PROPERTIES hide{};
            hide.dwFlags = DWM_TNP_VISIBLE;
            hide.fVisible = FALSE;
            DwmUpdateThumbnailProperties(c.thumb, &hide);
            continue;
        }
        c.hasThumb = true;
        c.srcSize = sz;

        float sw = c.thumbSlot.right - c.thumbSlot.left;
        float sh = c.thumbSlot.bottom - c.thumbSlot.top;
        float k = std::min(sw / (float)sz.cx, sh / (float)sz.cy);
        float dw = (float)sz.cx * k;
        float dh = (float)sz.cy * k;
        float cx = (c.thumbSlot.left + c.thumbSlot.right) / 2.f;
        float cy = (c.thumbSlot.top + c.thumbSlot.bottom) / 2.f;
        c.thumbDest = { cx - dw / 2.f, cy - dh / 2.f, cx + dw / 2.f, cy + dh / 2.f };

        RECT destPx{
            (LONG)std::lround(c.thumbDest.left * sc),
            (LONG)std::lround(c.thumbDest.top * sc),
            (LONG)std::lround(c.thumbDest.right * sc),
            (LONG)std::lround(c.thumbDest.bottom * sc)
        };
        if (destPx.right <= destPx.left || destPx.bottom <= destPx.top) continue;

        DWM_THUMBNAIL_PROPERTIES tp{};
        tp.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
        tp.rcDestination = destPx;
        tp.fVisible = TRUE;
        tp.opacity = fade;
        tp.fSourceClientAreaOnly = FALSE;
        DwmUpdateThumbnailProperties(c.thumb, &tp);

        part = CreateRoundRectRgn(destPx.left, destPx.top, destPx.right + 1, destPx.bottom + 1, radPx * 2, radPx * 2);
        if (region && part) {
            CombineRgn(region, region, part, RGN_OR);
            anyThumb = true;
        }
        if (part) { DeleteObject(part); part = nullptr; }
    }

    if (anyThumb && region) {
        if (SetWindowRgn(g_thumbs, region, TRUE)) region = nullptr;
        SetWindowPos(g_thumbs, g_wnd, g_popupRect.left, g_popupRect.top, wpx, hpx, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        if (region) DeleteObject(region);
        SetWindowRgn(g_thumbs, nullptr, FALSE);
        ShowWindow(g_thumbs, SW_HIDE);
    }
    if (region) DeleteObject(region);
}

ID2D1Bitmap* GetAppIconBitmap(ID2D1DeviceContext* dc, float sc) {
    App* a = apps::FindById(g_anchor.appId);
    if (!a) return nullptr;
    std::wstring key = a->id + L"|" + ui::IconStyleKey();
    if (g_iconRt == dc && g_iconKey == key && g_iconBmp) return g_iconBmp;
    ClearIconCache();
    apps::EnsureIcon(*a, (int)std::lround(48.f * sc));
    if (a->icon.empty()) return nullptr;
    std::vector<BYTE> px = a->icon;
    std::wstring st = ui::IconStyle();
    if (st != L"padrao") ui::StyleIcon(a->iw, a->ih, px, st);
    g_iconBmp = ui::Bitmap(dc, a->iw, a->ih, px);
    g_iconRt = dc;
    g_iconKey = key;
    return g_iconBmp;
}

void Paint() {
    if (!g_open || !g_wnd || g_cards.empty()) return;
    float sc = Scale();
    int wpx = g_popupRect.right - g_popupRect.left;
    int hpx = g_popupRect.bottom - g_popupRect.top;
    if (wpx <= 0 || hpx <= 0) return;

    UpdateThumbnailWindows(sc);

    bool dark = ui::Dark();
    bool leo = liquid::Leopard();
    float rad = PanelRadius();

    if (g_glass && g_back && !leo) {
        SetWindowPos(g_back, g_thumbs && IsWindowVisible(g_thumbs) ? g_thumbs : g_wnd,
                     g_popupRect.left, g_popupRect.top, wpx, hpx, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        D2D1_COLOR_F tint = dark ? D2D1::ColorF(0.13f, 0.13f, 0.14f, 0.56f) : D2D1::ColorF(0.96f, 0.96f, 0.97f, 0.52f);
        backdrop::Set(g_back, (float)wpx, (float)hpx, rad * sc, tint);
    } else if (g_back) {
        ShowWindow(g_back, SW_HIDE);
    }

    ID2D1DeviceContext* dc = ui::GpuBegin(g_surface, wpx, hpx, sc);
    if (!dc) return;

    ID2D1SolidColorBrush* br = nullptr;
    dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &br);
    if (!br) { ui::GpuEnd(g_surface); return; }

    D2D1_RECT_F panelRect{ 0, 0, g_panelW, g_panelH };
    if (leo) {
        br->SetColor(D2D1::ColorF(0.11f, 0.11f, 0.12f, 0.92f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(panelRect, rad, rad), br);
        br->SetColor(D2D1::ColorF(1, 1, 1, 0.28f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, g_panelW - 0.6f, g_panelH - 0.6f), rad, rad), br, 1.2f);
    } else {
        if (!g_glass) {
            br->SetColor(dark ? D2D1::ColorF(0.16f, 0.16f, 0.17f, 0.94f) : D2D1::ColorF(0.95f, 0.95f, 0.96f, 0.94f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(panelRect, rad, rad), br);
        }
        if (liquid::On()) {
            liquid::Rim(dc, panelRect, rad, dark);
        } else {
            br->SetColor(dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.12f));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, g_panelW - 0.5f, g_panelH - 0.5f), rad, rad), br, 1.f);
        }
    }

    ID2D1Bitmap* iconBmp = GetAppIconBitmap(dc, sc);
    D2D1_COLOR_F titleColor = (leo || dark) ? D2D1::ColorF(1, 1, 1, 0.93f) : D2D1::ColorF(0, 0, 0, 0.88f);
    D2D1_COLOR_F mutedColor = (leo || dark) ? D2D1::ColorF(1, 1, 1, 0.55f) : D2D1::ColorF(0, 0, 0, 0.50f);

    for (int i = 0; i < (int)g_cards.size(); i++) {
        const auto& c = g_cards[i];
        bool hot = (i == g_hoverCard);
        if (hot) {
            br->SetColor((leo || dark) ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.08f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(c.cardRect, CARD_RADIUS, CARD_RADIUS), br);
        }

        // Header: small app icon + window title.
        float headerTop = c.cardRect.top + CARD_PAD;
        float iconSide = 16.f;
        float textLeft = c.cardRect.left + CARD_PAD;
        if (iconBmp) {
            D2D1_RECT_F ir{ textLeft, headerTop + (HEADER_H - iconSide) / 2.f, textLeft + iconSide, headerTop + (HEADER_H + iconSide) / 2.f };
            dc->DrawBitmap(iconBmp, ir, 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            textLeft += iconSide + 6.f;
        }
        std::wstring title = c.title.empty() ? g_anchor.appName : c.title;
        br->SetColor(c.minimized && !hot ? mutedColor : titleColor);
        D2D1_RECT_F tr{ textLeft, headerTop, c.cardRect.right - CARD_PAD, headerTop + HEADER_H };
        dc->DrawTextW(title.c_str(), (UINT32)title.size(), g_tfTitle, tr, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

        if (c.hasThumb) {
            // Punch out the rounded thumbnail destination so g_thumbs shines cleanly even under card hover fill.
            dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
            br->SetColor(D2D1::ColorF(0, 0, 0, 0));
            dc->FillRoundedRectangle(D2D1::RoundedRect(c.thumbDest, THUMB_RADIUS, THUMB_RADIUS), br);
            dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);

            br->SetColor(hot ? D2D1::ColorF(0.25f, 0.56f, 1.f, 0.85f)
                             : ((leo || dark) ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.12f)));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(c.thumbDest, THUMB_RADIUS, THUMB_RADIUS), br, hot ? 1.5f : 1.f);
        } else {
            // Fallback card when live DWM thumbnail is unavailable.
            br->SetColor((leo || dark) ? D2D1::ColorF(1, 1, 1, 0.06f) : D2D1::ColorF(0, 0, 0, 0.05f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(c.thumbSlot, THUMB_RADIUS, THUMB_RADIUS), br);
            br->SetColor(hot ? D2D1::ColorF(0.25f, 0.56f, 1.f, 0.85f)
                             : ((leo || dark) ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.10f)));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(c.thumbSlot, THUMB_RADIUS, THUMB_RADIUS), br, hot ? 1.5f : 1.f);
            if (iconBmp) {
                float fallbackSide = std::min(44.f, (c.thumbSlot.bottom - c.thumbSlot.top) * 0.55f);
                float cx = (c.thumbSlot.left + c.thumbSlot.right) / 2.f;
                float cy = (c.thumbSlot.top + c.thumbSlot.bottom) / 2.f;
                dc->DrawBitmap(iconBmp, D2D1::RectF(cx - fallbackSide / 2.f, cy - fallbackSide / 2.f, cx + fallbackSide / 2.f, cy + fallbackSide / 2.f),
                               1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            }
        }
    }

    br->Release();
    ui::GpuEnd(g_surface);
    ApplyFade(CurrentFade());
}

int HitCard(LPARAM l) {
    float sc = Scale();
    float x = (short)LOWORD(l) / sc;
    float y = (short)HIWORD(l) / sc;
    for (int i = 0; i < (int)g_cards.size(); i++) {
        const auto& r = g_cards[i].cardRect;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
    }
    return -1;
}

bool PointInKeepZone(POINT pt) {
    if (PtInRect(&g_popupRect, pt)) return true;

    RECT iconKeep = g_anchor.iconScreen;
    InflateRect(&iconKeep, 4, 4);
    if (PtInRect(&iconKeep, pt)) return true;

    // Small bridge between the hovered icon and popup so moving diagonally into the popup stays open.
    RECT bridge{};
    if (g_anchor.dockPos == 1) {
        bridge = { iconKeep.right - 2, std::min(iconKeep.top, g_popupRect.top),
                   g_popupRect.left + 2, std::max(iconKeep.bottom, g_popupRect.bottom) };
        bridge.top = std::max(bridge.top, iconKeep.top - 12);
        bridge.bottom = std::min(bridge.bottom, iconKeep.bottom + 12);
    } else if (g_anchor.dockPos == 2) {
        bridge = { g_popupRect.right - 2, std::min(iconKeep.top, g_popupRect.top),
                   iconKeep.left + 2, std::max(iconKeep.bottom, g_popupRect.bottom) };
        bridge.top = std::max(bridge.top, iconKeep.top - 12);
        bridge.bottom = std::min(bridge.bottom, iconKeep.bottom + 12);
    } else {
        bridge = { iconKeep.left - 8, g_popupRect.bottom - 2,
                   iconKeep.right + 8, std::max(iconKeep.bottom, g_anchor.dockGlassScreen.bottom) };
    }
    return PtInRect(&bridge, pt) != FALSE;
}

void BuildCards(const App& app) {
    ClearCards();
    for (const auto& w : app.wins) {
        if (!w.hwnd || !IsWindow(w.hwnd)) continue;
        Card c;
        c.hwnd = w.hwnd;
        c.title = w.title;
        c.minimized = w.minimized || IsIconic(w.hwnd);
        if (g_thumbs && FAILED(DwmRegisterThumbnail(g_thumbs, w.hwnd, &c.thumb))) c.thumb = nullptr;
        g_cards.push_back(std::move(c));
    }
}

void ShowNow(const dock_previews::Anchor& anchor, const App& app) {
    if (app.wins.empty()) { CloseNow(); return; }
    if (!g_wnd) return;

    bool sameApp = g_open && g_anchor.dockId == anchor.dockId && g_anchor.appId == anchor.appId;
    g_anchor = anchor;
    g_leaveAt = 0;
    BuildCards(app);
    if (g_cards.empty()) { CloseNow(); return; }

    float sc = Scale();
    ComputeLayout(g_anchor, (int)g_cards.size(), sc);
    PositionPopup(g_anchor, sc);

    int wpx = g_popupRect.right - g_popupRect.left;
    int hpx = g_popupRect.bottom - g_popupRect.top;
    if (!sameApp) {
        g_openAt = anim::Now();
        g_lastFade = anim::reduceMotion ? 255 : 0;
    }
    g_open = true;

    SetWindowPos(g_wnd, HWND_TOPMOST, g_popupRect.left, g_popupRect.top, wpx, hpx, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    Paint();

    SetTimer(g_wnd, TIMER_TRACK, 45, nullptr);
    if (!sameApp && !anim::reduceMotion) ui::FrameClock(g_wnd, WM_PV_FRAME, true);
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        Paint();
        return 0;
    }
    case WM_PV_FRAME: {
        if (!g_open) { ui::FrameClock(h, WM_PV_FRAME, false); return 0; }
        float fade = CurrentFade();
        ApplyFade(fade);
        if (fade >= 1.f) ui::FrameClock(h, WM_PV_FRAME, false);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int hv = HitCard(l);
        if (hv != g_hoverCard) { g_hoverCard = hv; Paint(); }
        g_leaveAt = 0;
        TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hoverCard >= 0) { g_hoverCard = -1; Paint(); }
        return 0;
    case WM_LBUTTONUP: {
        int idx = HitCard(l);
        if (idx < 0 || idx >= (int)g_cards.size()) return 0;
        HWND target = g_cards[idx].hwnd;
        RECT restoreFrom = g_anchor.iconScreen;
        CloseNow();
        if (IsWindow(target)) {
            apps::FocusWindow(target, restoreFrom);
            apps::Refresh();
            dock::Update();
        }
        return 0;
    }
    case WM_TIMER:
        if (w == TIMER_DWELL) {
            KillTimer(h, TIMER_DWELL);
            if (!g_pendingValid) return 0;
            g_pendingValid = false;
            POINT pt;
            GetCursorPos(&pt);
            RECT hit = g_pendingAnchor.iconScreen;
            InflateRect(&hit, 4, 4);
            if (!PtInRect(&hit, pt)) return 0;
            App* app = apps::FindById(g_pendingAnchor.appId);
            if (!app || app->wins.empty()) return 0;
            ShowNow(g_pendingAnchor, *app);
            return 0;
        }
        if (w == TIMER_TRACK) {
            if (!g_open) { KillTimer(h, TIMER_TRACK); return 0; }
            if (GetAsyncKeyState(VK_ESCAPE) < 0) { CloseNow(); return 0; }
            for (const auto& c : g_cards) {
                if (!IsWindow(c.hwnd)) {
                    apps::Refresh();
                    dock_previews::Refresh();
                    if (!g_open) return 0;
                    break;
                }
            }
            POINT pt;
            GetCursorPos(&pt);
            if (PointInKeepZone(pt)) {
                g_leaveAt = 0;
            } else {
                DWORD now = GetTickCount();
                if (!g_leaveAt) g_leaveAt = now ? now : 1;
                else if (now - g_leaveAt >= LEAVE_GRACE_MS) CloseNow();
            }
            return 0;
        }
        break;
    case WM_DPICHANGED:
        if (g_open) {
            if (App* app = apps::FindById(g_anchor.appId)) ShowNow(g_anchor, *app);
            else CloseNow();
        }
        return 0;
    case WM_CLOSE:
        CloseNow();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

bool EnsureCreated() {
    if (g_wnd && IsWindow(g_wnd)) return true;
    HINSTANCE hi = shell::inst;
    if (!hi) return false;

    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.hInstance = hi;
        wc.lpszClassName = L"ShellDockPrevia";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&wc);

        WNDCLASSW tc{};
        tc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
            if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            if (m == WM_NCHITTEST) return HTTRANSPARENT;
            return DefWindowProcW(h, m, w, l);
        };
        tc.hInstance = hi;
        tc.lpszClassName = L"ShellDockPreviaMiniaturas";
        RegisterClassW(&tc);

        WNDCLASSW bc{};
        bc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
            if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            return DefWindowProcW(h, m, w, l);
        };
        bc.hInstance = hi;
        bc.lpszClassName = L"ShellDockPreviaFundo";
        RegisterClassW(&bc);
        registered = true;
    }

    g_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
                            L"ShellDockPrevia", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, hi, nullptr);
    g_thumbs = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT,
                               L"ShellDockPreviaMiniaturas", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, hi, nullptr);
    g_back = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
                             L"ShellDockPreviaFundo", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, hi, nullptr);
    if (!g_wnd || !g_thumbs || !g_back) {
        dock_previews::Destroy();
        return false;
    }

    g_glass = backdrop::Attach(g_back);
    if (!g_glass) {
        DestroyWindow(g_back);
        g_back = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 L"ShellDockPreviaFundo", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, hi, nullptr);
        if (!g_back) { dock_previews::Destroy(); return false; }
    }
    DWORD corner = 1;
    DwmSetWindowAttribute(g_back, 33, &corner, sizeof(corner));
    COLORREF none = 0xFFFFFFFE;
    DwmSetWindowAttribute(g_back, 34, &none, sizeof(none));

    apps::ours.push_back(g_wnd);
    apps::ours.push_back(g_thumbs);
    apps::ours.push_back(g_back);
    g_surface.hwnd = g_wnd;

    if (!g_tfTitle) {
        g_tfTitle = ui::Format(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        if (g_tfTitle) {
            g_tfTitle->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            g_tfTitle->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            g_tfTitle->SetTrimming(&trim, nullptr);
        }
    }
    return true;
}

}  // namespace

void dock_previews::HoverItem(const Anchor* anchor, const App* app, bool enabled) {
    if (!enabled || !anchor || !app || app->wins.empty()) {
        g_pendingValid = false;
        if (g_wnd) KillTimer(g_wnd, TIMER_DWELL);
        if (g_open) CloseNow();
        return;
    }
    if (!EnsureCreated()) return;

    if (g_open && g_anchor.dockId == anchor->dockId && g_anchor.appId == anchor->appId) {
        g_anchor = *anchor;
        g_leaveAt = 0;
        return;
    }
    if (g_open) {
        g_pendingValid = false;
        KillTimer(g_wnd, TIMER_DWELL);
        ShowNow(*anchor, *app);
        return;
    }
    if (g_pendingValid && g_pendingAnchor.dockId == anchor->dockId && g_pendingAnchor.appId == anchor->appId) {
        g_pendingAnchor = *anchor;
        return;
    }
    g_pendingAnchor = *anchor;
    g_pendingValid = true;
    SetTimer(g_wnd, TIMER_DWELL, DWELL_MS, nullptr);
}

void dock_previews::HoverOutside() {
    g_pendingValid = false;
    if (g_wnd) KillTimer(g_wnd, TIMER_DWELL);
}

void dock_previews::Refresh() {
    if (!g_open) return;
    App* app = apps::FindById(g_anchor.appId);
    if (!app || app->wins.empty()) {
        CloseNow();
        return;
    }
    bool sameList = app->wins.size() == g_cards.size();
    if (sameList) {
        for (size_t i = 0; i < g_cards.size(); i++) {
            const auto& w = app->wins[i];
            if (g_cards[i].hwnd != w.hwnd || g_cards[i].title != w.title || g_cards[i].minimized != w.minimized) {
                sameList = false;
                break;
            }
        }
    }
    if (sameList) return;
    ShowNow(g_anchor, *app);
}

void dock_previews::Close() {
    g_pendingValid = false;
    if (g_open) CloseNow();
    else if (g_wnd) KillTimer(g_wnd, TIMER_DWELL);
}

bool dock_previews::IsOpen() { return g_open; }

bool dock_previews::IsOpenForDock(const void* dockId) { return g_open && g_anchor.dockId == dockId; }

bool dock_previews::IsOpenForApp(const void* dockId, const std::wstring& appId) {
    return g_open && g_anchor.dockId == dockId && g_anchor.appId == appId;
}

void dock_previews::Destroy() {
    CloseNow();
    ClearIconCache();
    ui::GpuFree(g_surface);
    if (g_glass && g_back) { backdrop::Detach(g_back); g_glass = false; }
    for (HWND w : { g_thumbs, g_back, g_wnd }) {
        if (!w) continue;
        auto& own = apps::ours;
        own.erase(std::remove(own.begin(), own.end(), w), own.end());
        DestroyWindow(w);
    }
    g_wnd = g_thumbs = g_back = nullptr;
    if (g_tfTitle) { g_tfTitle->Release(); g_tfTitle = nullptr; }
}
