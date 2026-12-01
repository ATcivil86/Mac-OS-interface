// rede_ui.inc — Folhas macOS (Conectar ao Servidor, Autenticação, Confirmação de Exclusão FTP)
// e faixa de progresso de transferência em Direct2D/DirectWrite, adaptadas aos 4 temas do WacOS
// (Golden Gate, Tahoe Liquid Glass, Sequoia e Mac OS X Leopard).

// Forward declarations usadas pelas folhas (definidas em main.cpp)
static void StartNetworkConnect(const std::wstring& target, bool fromAuth, bool guest,
                                const std::wstring& user, const std::wstring& pass, bool remember);
static void ExecuteFtpDelete(const std::wstring& parentUrl, const std::vector<std::wstring>& urls);

// ---------------------------------------------------------------------------
// Estado das folhas e controles compartilhados

enum MacBtnStyle { BTN_SECONDARY, BTN_PRIMARY, BTN_DESTRUCTIVE };

static void DrawMacSheetFrame(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br,
                              D2D1_RECT_F r, float& outRadius) {
    auto s = ClientDip();
    const bool leo = !g_tahoe && tahoe::Leopard();
    outRadius = g_tahoe ? tahoe::WindowR() : leo ? 10.f : 12.f;

    br->SetColor(D2D1::ColorF(0, 0, 0, g_dark ? 0.30f : 0.16f));
    dc->FillRectangle(D2D1::RectF(0, 0, s.width, s.height), br);

    for (int k = 8; k >= 1; k--) {
        br->SetColor(D2D1::ColorF(0, 0, 0, g_dark ? 0.045f : 0.028f));
        dc->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(r.left - k * 1.8f, r.top - k * 0.9f + 6, r.right + k * 1.8f, r.bottom + k * 2.4f + 6),
                              outRadius + k * 1.6f, outRadius + k * 1.6f),
            br);
    }

    D2D1_COLOR_F bg = leo ? D2D1::ColorF(0.935f, 0.935f, 0.94f, 1.f)
                    : Golden() ? (g_dark ? D2D1::ColorF(0.16f, 0.16f, 0.17f, 0.99f) : D2D1::ColorF(0.975f, 0.975f, 0.978f, 0.99f))
                    : g_tahoe ? (g_dark ? D2D1::ColorF(0.145f, 0.145f, 0.165f, 0.96f) : D2D1::ColorF(0.965f, 0.97f, 0.985f, 0.96f))
                    : (g_dark ? D2D1::ColorF(0.17f, 0.17f, 0.185f, 1.f) : D2D1::ColorF(0.965f, 0.965f, 0.97f, 1.f));
    br->SetColor(bg);
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, outRadius, outRadius), br);

    if (g_tahoe && !Golden()) {
        vidro::Borda(dc, r, outRadius, 1, g_dark, 0.85f, true);
    } else {
        br->SetColor(leo ? D2D1::ColorF(0, 0, 0, 0.34f)
                         : (g_dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.12f)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f),
                                                   outRadius - 0.5f, outRadius - 0.5f), br, 1);
    }
}

static void DrawMacButton(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br,
                          D2D1_RECT_F r, const std::wstring& label, MacBtnStyle style,
                          bool hover = false, bool disabled = false) {
    const bool leo = !g_tahoe && tahoe::Leopard();
    float h = r.bottom - r.top;
    float rad = (g_tahoe || leo) ? h / 2.f : 6.f;

    if (leo) {
        if (style != BTN_SECONDARY && !disabled) {
            D2D1_COLOR_F c0 = style == BTN_DESTRUCTIVE ? D2D1::ColorF(0.95f, 0.42f, 0.40f) : D2D1::ColorF(0.47f, 0.74f, 0.99f);
            D2D1_COLOR_F c1 = style == BTN_DESTRUCTIVE ? D2D1::ColorF(0.76f, 0.14f, 0.14f) : D2D1::ColorF(0.18f, 0.47f, 0.90f);
            D2D1_COLOR_F c2 = style == BTN_DESTRUCTIVE ? D2D1::ColorF(0.88f, 0.32f, 0.30f) : D2D1::ColorF(0.35f, 0.64f, 0.96f);
            D2D1_GRADIENT_STOP st[3] = { { 0.f, c0 }, { 0.52f, c1 }, { 1.f, c2 } };
            ID2D1GradientStopCollection* gs = nullptr; ID2D1LinearGradientBrush* lb = nullptr;
            if (SUCCEEDED(dc->CreateGradientStopCollection(st, 3, &gs)) &&
                SUCCEEDED(dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ 0, r.top }, { 0, r.bottom }), gs, &lb))) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), lb);
            }
            if (lb) lb->Release();
            if (gs) gs->Release();
            br->SetColor(D2D1::ColorF(1, 1, 1, hover ? 0.55f : 0.45f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 3, r.top + 1.5f, r.right - 3, (r.top + r.bottom) * 0.52f), rad * 0.6f, rad * 0.6f), br);
            br->SetColor(style == BTN_DESTRUCTIVE ? D2D1::ColorF(0.55f, 0.10f, 0.10f) : D2D1::ColorF(0.13f, 0.31f, 0.64f));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad - 0.5f, rad - 0.5f), br, 1);
            br->SetColor(D2D1::ColorF(1, 1, 1, 1));
        } else {
            D2D1_GRADIENT_STOP st[2] = { { 0.f, D2D1::ColorF(1, 1, 1) }, { 1.f, D2D1::ColorF(hover ? 0.84f : 0.88f, hover ? 0.84f : 0.88f, hover ? 0.85f : 0.89f) } };
            ID2D1GradientStopCollection* gs = nullptr; ID2D1LinearGradientBrush* lb = nullptr;
            if (SUCCEEDED(dc->CreateGradientStopCollection(st, 2, &gs)) &&
                SUCCEEDED(dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ 0, r.top }, { 0, r.bottom }), gs, &lb))) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), lb);
            }
            if (lb) lb->Release();
            if (gs) gs->Release();
            br->SetColor(D2D1::ColorF(0, 0, 0, disabled ? 0.18f : 0.38f));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad - 0.5f, rad - 0.5f), br, 1);
            br->SetColor(disabled ? D2D1::ColorF(0, 0, 0, 0.35f) : D2D1::ColorF(0.08f, 0.08f, 0.09f));
        }
        dc->DrawTextW(label.c_str(), (UINT32)label.size(), g_tfQlButton, r, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }

    D2D1_COLOR_F accent = style == BTN_DESTRUCTIVE ? D2D1::ColorF(0.88f, 0.22f, 0.24f) : pal.accent;
    if (style != BTN_SECONDARY) {
        D2D1_COLOR_F fill = accent;
        if (disabled) fill.a = 0.42f;
        else if (hover) { fill.r = std::min(1.f, fill.r * 1.07f); fill.g = std::min(1.f, fill.g * 1.07f); fill.b = std::min(1.f, fill.b * 1.07f); }
        if (g_tahoe && !disabled) {
            br->SetColor(D2D1::ColorF(0, 0, 0, g_dark ? 0.25f : 0.10f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left, r.top + 1, r.right, r.bottom + 1.2f), rad, rad), br);
        }
        br->SetColor(fill);
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br);
        if (g_tahoe && !disabled) {
            D2D1_GRADIENT_STOP st[2] = { { 0, D2D1::ColorF(1, 1, 1, 0.22f) }, { 1, D2D1::ColorF(1, 1, 1, 0) } };
            ID2D1GradientStopCollection* gs = nullptr; ID2D1LinearGradientBrush* lb = nullptr;
            if (SUCCEEDED(dc->CreateGradientStopCollection(st, 2, &gs)) &&
                SUCCEEDED(dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ 0, r.top }, { 0, (r.top + r.bottom) / 2 }), gs, &lb))) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), lb);
            }
            if (lb) lb->Release();
            if (gs) gs->Release();
            br->SetColor(D2D1::ColorF(1, 1, 1, 0.28f));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad - 0.5f, rad - 0.5f), br, 0.7f);
        }
        br->SetColor(D2D1::ColorF(1, 1, 1, disabled ? 0.75f : 1.f));
    } else {
        if (g_tahoe) {
            tahoe::Capsule(dc, br, r, -1, g_dark, 0.7f);
            if (g_dark || hover) {
                br->SetColor(D2D1::ColorF(1, 1, 1, hover ? 0.14f : 0.07f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br);
            }
        } else {
            br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, hover ? 0.19f : 0.13f) : D2D1::ColorF(0, 0, 0, hover ? 0.11f : 0.065f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br);
            br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.10f) : D2D1::ColorF(0, 0, 0, 0.08f));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad - 0.5f, rad - 0.5f), br, 1);
        }
        br->SetColor(disabled ? pal.text2 : pal.text);
    }
    dc->DrawTextW(label.c_str(), (UINT32)label.size(), g_tfQlButton, r, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void DrawMacField(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br,
                         D2D1_RECT_F r, const TextField& tf, const std::wstring& placeholder,
                         bool focused, bool password, bool capsule = false, float rightReserve = 8.f) {
    const bool leo = !g_tahoe && tahoe::Leopard();
    float rad = (capsule && g_tahoe) ? (r.bottom - r.top) / 2.f : leo ? 4.f : 7.f;

    br->SetColor(leo ? D2D1::ColorF(1, 1, 1, 1) : (g_dark ? D2D1::ColorF(1, 1, 1, 0.075f) : D2D1::ColorF(1, 1, 1, 0.96f)));
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br);
    if (leo) {
        br->SetColor(D2D1::ColorF(0, 0, 0, 0.08f));
        dc->FillRectangle(D2D1::RectF(r.left + 2, r.top + 1, r.right - 2, r.top + 2.5f), br);
    }
    br->SetColor(leo ? D2D1::ColorF(0, 0, 0, 0.35f)
                     : (g_dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.15f)));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad - 0.5f, rad - 0.5f), br, 1);

    if (focused) {
        D2D1_COLOR_F ring = leo ? D2D1::ColorF(0.36f, 0.60f, 0.95f, 0.70f)
                                : D2D1::ColorF(pal.accent.r, pal.accent.g, pal.accent.b, 0.55f);
        br->SetColor(ring);
        dc->DrawRoundedRectangle(D2D1::RoundedRect(Inflate(r, 1.3f), rad + 1.3f, rad + 1.3f), br, 2.8f);
    }

    float padL = (capsule && g_tahoe) ? 12.f : 9.f;
    D2D1_RECT_F tr{ r.left + padL, r.top, r.right - rightReserve, r.bottom };
    if (tf.text.empty() && !placeholder.empty()) {
        br->SetColor(pal.text2);
        dc->DrawTextW(placeholder.c_str(), (UINT32)placeholder.size(), g_tfSearch, tr, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    TextField shown = tf;
    if (password && !tf.text.empty()) shown.text = std::wstring(tf.text.size(), L'•');
    ID2D1SolidColorBrush *sel = nullptr, *txt = nullptr;
    dc->CreateSolidColorBrush(D2D1::ColorF(pal.accent.r, pal.accent.g, pal.accent.b, 0.30f), &sel);
    dc->CreateSolidColorBrush(leo ? D2D1::ColorF(0.08f, 0.08f, 0.09f) : pal.text, &txt);
    if (txt && sel) shown.Draw(dc, g_tfSearch, tr, txt, sel, txt, focused && g_caretOn, false);
    if (sel) sel->Release();
    if (txt) txt->Release();
}

// ---------------------------------------------------------------------------
// Sheet 1: Conectar ao Servidor (Ctrl+K)

struct ConnectSheet {
    struct SuggItem {
        std::wstring addr;
        bool fromRecent = false;
    };
    bool open = false;
    bool busy = false;
    TextField addr;
    std::vector<std::wstring> favs;
    std::vector<SuggItem> sugg;
    bool suggOpen = false;
    bool hasRecents = false;
    int selSugg = -1;
    int hoverSugg = -1;
    int selFav = -1;
    float favScroll = 0;
    int focusPart = 0;  // 0 = campo de endereço, 1 = lista de favoritos
    std::wstring error;
};
static ConnectSheet g_connSheet;

static std::wstring ConnLower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)std::towlower(c);
    return s;
}

static void ConnRefreshSugg(bool openPopup) {
    std::wstring raw = g_connSheet.addr.text;
    while (!raw.empty() && iswspace(raw.back())) raw.pop_back();
    while (!raw.empty() && iswspace(raw.front())) raw.erase(0, 1);

    auto rec = rede::Recents();
    g_connSheet.hasRecents = !rec.empty();
    g_connSheet.sugg.clear();
    g_connSheet.selSugg = -1;
    g_connSheet.hoverSugg = -1;

    if (raw.empty()) {
        g_connSheet.suggOpen = false;
        return;
    }

    std::wstring q = ConnLower(raw);
    auto stripProto = [](const std::wstring& l) -> std::wstring {
        if (l.rfind(L"smb://", 0) == 0) return l.substr(6);
        if (l.rfind(L"ftp://", 0) == 0) return l.substr(6);
        if (l.rfind(L"\\\\", 0) == 0) return l.substr(2);
        return l;
    };

    struct Ranked { ConnectSheet::SuggItem item; int tier; };
    std::vector<Ranked> matches;
    auto consider = [&](const std::wstring& addr, bool isRec) {
        if (addr.empty()) return;
        for (const auto& m : matches) if (rede::SameRemotePath(m.item.addr, addr)) return;
        std::wstring low = ConnLower(addr);
        std::wstring hostLow = stripProto(low);
        int tier = -1;
        if (low.rfind(q, 0) == 0 || hostLow.rfind(q, 0) == 0) tier = 0;
        else if (low.find(q) != std::wstring::npos) tier = 1;
        if (tier >= 0) matches.push_back({ { addr, isRec }, tier });
    };

    for (const auto& a : rec) consider(a, true);
    for (const auto& a : g_connSheet.favs) consider(a, false);
    std::stable_sort(matches.begin(), matches.end(), [](const Ranked& a, const Ranked& b) {
        return a.tier < b.tier;
    });

    for (size_t i = 0; i < matches.size() && i < 5; i++)
        g_connSheet.sugg.push_back(std::move(matches[i].item));

    bool exactOnly = g_connSheet.sugg.size() == 1 && !_wcsicmp(g_connSheet.sugg[0].addr.c_str(), raw.c_str());
    g_connSheet.suggOpen = openPopup && !g_connSheet.sugg.empty() && !exactOnly;
}

static void ConnectSyncFavs() {
    g_connSheet.favs = rede::Favorites();
    if (g_connSheet.selFav >= (int)g_connSheet.favs.size())
        g_connSheet.selFav = (int)g_connSheet.favs.size() - 1;
}

static void ConnectOpen(bool on) {
    if (on) {
        if (g_goOpen) GoOpen(false);
        if (g_renameIdx >= 0) EndRename(true);
        if (g_ql) QlClose();
        g_viewOpts = false;
        FocusSearch(false);
        rede::LoadStore();
        ConnectSyncFavs();
        auto rec = rede::Recents();
        g_connSheet.hasRecents = !rec.empty();
        g_connSheet.sugg.clear();
        g_connSheet.suggOpen = false;
        g_connSheet.selSugg = -1;
        g_connSheet.hoverSugg = -1;
        if (g_connSheet.addr.text.empty()) {
            if (!rec.empty()) g_connSheet.addr.SetText(rec[0], true);
            else if (!g_connSheet.favs.empty()) g_connSheet.addr.SetText(g_connSheet.favs[0], true);
        } else {
            g_connSheet.addr.Select(0, (int)g_connSheet.addr.text.size());
        }
        g_connSheet.focusPart = 0;
        g_connSheet.error.clear();
        g_connSheet.busy = false;
        g_caretOn = true;
        SetTimer(g_hwnd, T_CARET, 530, nullptr);
    } else {
        g_connSheet.suggOpen = false;
        if (!g_searchFocus && g_renameIdx < 0) KillTimer(g_hwnd, T_CARET);
    }
    g_connSheet.open = on;
    Invalidate();
}

static IDWriteTextFormat* NetSheetErrFormat() {
    static IDWriteTextFormat* tf = Format(g_uiFamily.c_str(), 11.2f, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    return tf;
}

static D2D1_RECT_F ConnRect() {
    auto s = ClientDip();
    float w = std::min(460.f, s.width - 28.f);
    float h = 324.f + (g_connSheet.error.empty() ? 0.f : 18.f);
    float x = (s.width - w) / 2.f;
    float y = std::clamp((s.height - h) * 0.32f, Lay::TOOLBAR_H + 12.f, std::max(Lay::TOOLBAR_H + 12.f, s.height - h - 20.f));
    return { x, y, x + w, y + h };
}
static D2D1_RECT_F ConnAddrRect() { auto r = ConnRect(); return { r.left + 20, r.top + 68, r.right - 56, r.top + 98 }; }
static D2D1_RECT_F ConnClearRect() { auto a = ConnAddrRect(); return { a.right - 26, a.top + 3, a.right - 2, a.bottom - 3 }; }
static D2D1_RECT_F ConnPlusRect() { auto r = ConnRect(); return { r.right - 48, r.top + 68, r.right - 20, r.top + 98 }; }
static D2D1_RECT_F ConnListRect() { auto r = ConnRect(); float ex = g_connSheet.error.empty() ? 0.f : 18.f; return { r.left + 20, r.top + 148 + ex, r.right - 20, r.bottom - 58 }; }
static D2D1_RECT_F ConnMinusRect() { auto r = ConnRect(); return { r.left + 20, r.bottom - 44, r.left + 50, r.bottom - 16 }; }
static D2D1_RECT_F ConnRecentRect() { auto r = ConnRect(); return { r.left + 58, r.bottom - 44, r.left + 162, r.bottom - 16 }; }
static D2D1_RECT_F ConnOkRect() { auto r = ConnRect(); return { r.right - 118, r.bottom - 44, r.right - 20, r.bottom - 16 }; }
static D2D1_RECT_F ConnCancelRect() { auto o = ConnOkRect(); return { o.left - 102, o.top, o.left - 10, o.bottom }; }
static D2D1_RECT_F ConnDropRect() {
    auto r = ConnRect();
    auto ar = ConnAddrRect();
    int n = std::min((int)g_connSheet.sugg.size(), 5);
    float h = 8.f + n * 25.f + (g_connSheet.hasRecents ? 26.f : 0.f);
    return { ar.left, ar.bottom + 3.f, r.right - 20.f, ar.bottom + 3.f + h };
}
static D2D1_RECT_F ConnDropRowRect(int i) {
    auto dr = ConnDropRect();
    return { dr.left + 4.f, dr.top + 4.f + i * 25.f, dr.right - 4.f, dr.top + 4.f + (i + 1) * 25.f };
}
static D2D1_RECT_F ConnDropClearRect() {
    auto dr = ConnDropRect();
    return { dr.left + 4.f, dr.bottom - 26.f, dr.right - 4.f, dr.bottom - 2.f };
}

static void ConnSubmit() {
    g_connSheet.suggOpen = false;
    std::wstring raw = g_connSheet.addr.text;
    while (!raw.empty() && iswspace(raw.back())) raw.pop_back();
    while (!raw.empty() && iswspace(raw.front())) raw.erase(0, 1);
    if (raw.empty() || g_connSheet.busy) return;
    rede::ParsedTarget pt = rede::ParseTarget(raw);
    if (pt.kind == rede::TargetKind::Local || pt.host.empty()) {
        g_connSheet.error = Tr(L"Informe um endereço SMB (\\\\servidor ou smb://) ou FTP (ftp://)");
        Invalidate();
        return;
    }
    if (g_pick.on && pt.kind == rede::TargetKind::Ftp) {
        g_connSheet.error = Tr(L"Conexões FTP não estão disponíveis na janela Abrir/Salvar");
        Invalidate();
        return;
    }
    g_connSheet.error.clear();
    g_connSheet.busy = true;
    Invalidate();
    StartNetworkConnect(raw, false, true, L"", L"", false);
}

static void DrawConnectSheet(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br) {
    if (!g_connSheet.open) return;
    D2D1_RECT_F r = ConnRect();
    float winR = 12.f;
    DrawMacSheetFrame(dc, pal, br, r, winR);

    br->SetColor(pal.text);
    const wchar_t* title = Tr(L"Conectar ao Servidor");
    dc->DrawTextW(title, (UINT32)wcslen(title), Golden() ? g_tfTitle : g_tfQlTitle,
                  D2D1::RectF(r.left + 20, r.top + 14, r.right - 20, r.top + 38), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    br->SetColor(pal.text2);
    const wchar_t* lbl = Tr(L"Endereço do servidor:");
    dc->DrawTextW(lbl, (UINT32)wcslen(lbl), g_tfRow, D2D1::RectF(r.left + 20, r.top + 44, r.right - 20, r.top + 64), br);

    auto ar = ConnAddrRect();
    DrawMacField(dc, pal, br, ar, g_connSheet.addr, L"smb://192.168.1.100, \\\\192.168.1.100\\Shared, ftp://...",
                 g_connSheet.focusPart == 0, false, true, g_connSheet.addr.text.empty() ? 10.f : 28.f);
    if (!g_connSheet.addr.text.empty()) {
        auto cr = ConnClearRect();
        D2D1_POINT_2F xc{ (cr.left + cr.right) / 2, (cr.top + cr.bottom) / 2 };
        br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.35f) : D2D1::ColorF(0, 0, 0, 0.28f));
        dc->FillEllipse(D2D1::Ellipse(xc, 6.5f, 6.5f), br);
        br->SetColor(D2D1::ColorF(1, 1, 1, 0.95f));
        Line(dc, br, xc.x - 2.4f, xc.y - 2.4f, xc.x + 2.4f, xc.y + 2.4f, 1.4f);
        Line(dc, br, xc.x - 2.4f, xc.y + 2.4f, xc.x + 2.4f, xc.y - 2.4f, 1.4f);
    }

    auto pr = ConnPlusRect();
    bool favOn = !g_connSheet.addr.text.empty() && rede::IsFavorite(g_connSheet.addr.text);
    DrawMacButton(dc, pal, br, pr, L"+", favOn ? BTN_PRIMARY : BTN_SECONDARY, false, g_connSheet.addr.text.empty());

    if (!g_connSheet.error.empty()) {
        D2D1_RECT_F er{ r.left + 20, r.top + 104, r.right - 20, r.top + 142 };
        br->SetColor(D2D1::ColorF(0.88f, 0.22f, 0.24f, g_dark ? 0.22f : 0.12f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(er, 5, 5), br);
        br->SetColor(g_dark ? D2D1::ColorF(1.f, 0.55f, 0.55f) : D2D1::ColorF(0.75f, 0.12f, 0.14f));
        dc->DrawTextW(g_connSheet.error.c_str(), (UINT32)g_connSheet.error.size(), NetSheetErrFormat(),
                      D2D1::RectF(er.left + 8, er.top + 2, er.right - 8, er.bottom - 2), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else {
        br->SetColor(pal.text2);
        const wchar_t* hint = Tr(L"Ex.: \\\\192.168.1.100, \\\\192.168.1.100\\Shared, ftp://192.168.1.100:21");
        dc->DrawTextW(hint, (UINT32)wcslen(hint), g_tfStatus, D2D1::RectF(r.left + 20, r.top + 103, r.right - 20, r.top + 121), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    float favEx = g_connSheet.error.empty() ? 0.f : 18.f;
    br->SetColor(pal.text2);
    const wchar_t* fhdr = Tr(L"Servidores Favoritos");
    dc->DrawTextW(fhdr, (UINT32)wcslen(fhdr), g_tfSideHdr, D2D1::RectF(r.left + 20, r.top + 128 + favEx, r.right - 20, r.top + 145 + favEx), br);

    auto lr = ConnListRect();
    br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.045f) : D2D1::ColorF(1, 1, 1, 0.85f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(lr, 8, 8), br);
    br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.10f));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lr.left + 0.5f, lr.top + 0.5f, lr.right - 0.5f, lr.bottom - 0.5f), 7.5f, 7.5f), br, 1);

    dc->PushAxisAlignedClip(Inflate(lr, -1), D2D1_ANTIALIAS_MODE_ALIASED);
    if (g_connSheet.favs.empty()) {
        br->SetColor(pal.text2);
        const wchar_t* emp = Tr(L"Clique em + para salvar um servidor favorito");
        dc->DrawTextW(emp, (UINT32)wcslen(emp), g_tfStatus, lr, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else {
        const float rowH = 26.f;
        for (int i = 0; i < (int)g_connSheet.favs.size(); i++) {
            float y = lr.top + 4 + i * rowH - g_connSheet.favScroll;
            if (y + rowH < lr.top || y > lr.bottom) continue;
            D2D1_RECT_F rr{ lr.left + 4, y, lr.right - 4, y + rowH };
            bool sel = i == g_connSheet.selFav;
            if (sel) {
                br->SetColor(pal.accent);
                dc->FillRoundedRectangle(D2D1::RoundedRect(rr, 5, 5), br);
            }
            bool ftp = rede::IsFtpPath(g_connSheet.favs[i]);
            br->SetColor(sel ? D2D1::ColorF(1, 1, 1) : pal.accent);
            DrawGlyph(dc, ftp ? 0xE774 : 0xE968, D2D1::RectF(rr.left + 6, y, rr.left + 26, y + rowH), br);
            br->SetColor(sel ? D2D1::ColorF(1, 1, 1) : pal.text);
            dc->DrawTextW(g_connSheet.favs[i].c_str(), (UINT32)g_connSheet.favs[i].size(), g_tfRow,
                          D2D1::RectF(rr.left + 28, y, rr.right - 8, y + rowH), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
    dc->PopAxisAlignedClip();

    DrawMacButton(dc, pal, br, ConnMinusRect(), L"−", BTN_SECONDARY, false, g_connSheet.selFav < 0);
    DrawMacButton(dc, pal, br, ConnRecentRect(), std::wstring(Tr(L"Recentes")) + L" ▾", BTN_SECONDARY, false, false);
    DrawMacButton(dc, pal, br, ConnCancelRect(), Tr(L"Cancelar"), BTN_SECONDARY, false, false);
    DrawMacButton(dc, pal, br, ConnOkRect(), g_connSheet.busy ? Tr(L"Conectando…") : Tr(L"Conectar"),
                  BTN_PRIMARY, false, g_connSheet.addr.text.empty() || g_connSheet.busy);

    if (g_connSheet.suggOpen && !g_connSheet.sugg.empty()) {
        auto dr = ConnDropRect();
        D2D1_RECT_F sh{ dr.left + 1, dr.top + 4, dr.right - 1, dr.bottom + 8 };
        br->SetColor(D2D1::ColorF(0, 0, 0, g_dark ? 0.45f : 0.16f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(sh, 10, 10), br);
        br->SetColor(g_dark ? D2D1::ColorF(0.16f, 0.16f, 0.18f, 0.99f) : D2D1::ColorF(0.99f, 0.99f, 1.0f, 0.99f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(dr, 8, 8), br);
        br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.14f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(dr.left + 0.5f, dr.top + 0.5f, dr.right - 0.5f, dr.bottom - 0.5f), 7.5f, 7.5f), br, 1);

        int vis = std::min((int)g_connSheet.sugg.size(), 5);
        for (int i = 0; i < vis; i++) {
            auto rr = ConnDropRowRect(i);
            bool sel = i == g_connSheet.selSugg;
            bool hov = !sel && i == g_connSheet.hoverSugg;
            if (sel) {
                br->SetColor(pal.accent);
                dc->FillRoundedRectangle(D2D1::RoundedRect(rr, 5, 5), br);
            } else if (hov) {
                br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.09f) : D2D1::ColorF(0, 0, 0, 0.06f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(rr, 5, 5), br);
            }
            const auto& item = g_connSheet.sugg[i];
            bool ftp = rede::IsFtpPath(item.addr);
            br->SetColor(sel ? D2D1::ColorF(1, 1, 1) : pal.accent);
            DrawGlyph(dc, ftp ? 0xE774 : 0xE968, D2D1::RectF(rr.left + 6, rr.top, rr.left + 26, rr.bottom), br);
            br->SetColor(sel ? D2D1::ColorF(1, 1, 1) : pal.text);
            dc->DrawTextW(item.addr.c_str(), (UINT32)item.addr.size(), g_tfRow,
                          D2D1::RectF(rr.left + 28, rr.top, rr.right - 26, rr.bottom), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            br->SetColor(sel ? D2D1::ColorF(1, 1, 1, 0.85f) : pal.text2);
            DrawGlyph(dc, item.fromRecent ? 0xE823 : 0xE734, D2D1::RectF(rr.right - 22, rr.top, rr.right - 6, rr.bottom), br);
        }
        if (g_connSheet.hasRecents) {
            float ly = dr.bottom - 27.f;
            br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.10f) : D2D1::ColorF(0, 0, 0, 0.08f));
            Line(dc, br, dr.left + 8, ly, dr.right - 8, ly, 1);
            auto cr = ConnDropClearRect();
            if (g_connSheet.hoverSugg == -2) {
                br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.05f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(cr, 5, 5), br);
            }
            br->SetColor(pal.text2);
            DrawGlyph(dc, 0xE74D, D2D1::RectF(cr.left + 6, cr.top, cr.left + 24, cr.bottom), br);
            const wchar_t* clr = Tr(L"Limpar Recentes");
            dc->DrawTextW(clr, (UINT32)wcslen(clr), g_tfStatus, D2D1::RectF(cr.left + 26, cr.top, cr.right - 8, cr.bottom), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
}

// ---------------------------------------------------------------------------
// Sheet 2: Autenticação (Convidado / Usuário Registrado + DPAPI)

struct AuthSheet {
    bool open = false;
    bool busy = false;
    bool isFtp = false;
    bool guest = false;
    bool remember = true;
    bool showPass = false;
    int focusField = 0;  // 0 = usuário, 1 = senha
    std::wstring targetPath;
    std::wstring serverKey;
    std::wstring host;
    std::wstring error;
    TextField user, pass;
};
static AuthSheet g_authSheet;

static void AuthOpen(const std::wstring& targetPath, const std::wstring& serverKey,
                     const std::wstring& host, bool isFtp, const std::wstring& error,
                     bool forceRegistered) {
    bool wasOpen = g_authSheet.open && SamePath(g_authSheet.serverKey, serverKey);
    g_connSheet.busy = false;
    g_authSheet.open = true;
    g_authSheet.busy = false;
    g_authSheet.isFtp = isFtp;
    g_authSheet.targetPath = targetPath;
    g_authSheet.serverKey = serverKey;
    g_authSheet.host = host;
    g_authSheet.error = error;
    g_authSheet.showPass = false;

    if (!wasOpen) {
        bool sg = false;
        std::wstring su, sp;
        if (rede::HasSavedCred(serverKey, sg, su, sp)) {
            g_authSheet.guest = forceRegistered ? false : sg;
            g_authSheet.user.SetText(su, false);
            g_authSheet.pass.SetText(sp, false);
        } else {
            g_authSheet.guest = false;
            g_authSheet.user.SetText(L"", false);
            g_authSheet.pass.SetText(L"", false);
        }
        g_authSheet.focusField = g_authSheet.user.text.empty() ? 0 : 1;
    } else if (forceRegistered) {
        g_authSheet.guest = false;
        g_authSheet.focusField = g_authSheet.user.text.empty() ? 0 : 1;
    }
    g_caretOn = true;
    SetTimer(g_hwnd, T_CARET, 530, nullptr);
    Invalidate();
}

static void AuthClose() {
    g_authSheet.open = false;
    g_authSheet.busy = false;
    g_authSheet.pass.SetText(L"", false);
    if (!g_connSheet.open && !g_searchFocus && g_renameIdx < 0) KillTimer(g_hwnd, T_CARET);
    Invalidate();
}

static D2D1_RECT_F AuthRect() {
    auto s = ClientDip();
    float w = std::min(392.f, s.width - 28.f);
    bool hasErr = !g_authSheet.error.empty();
    float h = g_authSheet.guest ? (hasErr ? 268.f : 220.f) : (hasErr ? 338.f : 290.f);
    float x = (s.width - w) / 2.f;
    float y = std::clamp((s.height - h) * 0.34f, Lay::TOOLBAR_H + 12.f, std::max(Lay::TOOLBAR_H + 12.f, s.height - h - 20.f));
    return { x, y, x + w, y + h };
}
static D2D1_RECT_F AuthSegRect(int idx) {
    auto r = AuthRect();
    float w = (r.right - r.left - 40.f) / 2.f;
    return { r.left + 20 + idx * w, r.top + 78, r.left + 20 + (idx + 1) * w, r.top + 104 };
}
static D2D1_RECT_F AuthUserRect() { auto r = AuthRect(); return { r.left + 92, r.top + 118, r.right - 20, r.top + 146 }; }
static D2D1_RECT_F AuthPassRect() { auto r = AuthRect(); return { r.left + 92, r.top + 156, r.right - 20, r.top + 184 }; }
static D2D1_RECT_F AuthEyeRect() { auto p = AuthPassRect(); return { p.right - 28, p.top + 2, p.right - 4, p.bottom - 2 }; }
static D2D1_RECT_F AuthRemRect() { auto r = AuthRect(); return { r.left + 92, r.top + 194, r.right - 20, r.top + 216 }; }
static D2D1_RECT_F AuthOkRect() { auto r = AuthRect(); return { r.right - 118, r.bottom - 44, r.right - 20, r.bottom - 16 }; }
static D2D1_RECT_F AuthCancelRect() { auto o = AuthOkRect(); return { o.left - 102, o.top, o.left - 10, o.bottom }; }

static void AuthSubmit() {
    if (g_authSheet.busy) return;
    if (!g_authSheet.guest && g_authSheet.user.text.empty()) {
        g_authSheet.error = Tr(L"Informe o nome de usuário");
        Invalidate();
        return;
    }
    g_authSheet.error.clear();
    g_authSheet.busy = true;
    Invalidate();
    StartNetworkConnect(g_authSheet.targetPath, true, g_authSheet.guest,
                        g_authSheet.user.text, g_authSheet.pass.text, g_authSheet.remember);
}

static void DrawAuthSheet(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br) {
    if (!g_authSheet.open) return;
    D2D1_RECT_F r = AuthRect();
    float winR = 12.f;
    DrawMacSheetFrame(dc, pal, br, r, winR);

    // Ícone de servidor no topo esquerdo (como a folha de login do macOS Finder)
    D2D1_RECT_F ic{ r.left + 20, r.top + 18, r.left + 58, r.top + 56 };
    br->SetColor(D2D1::ColorF(pal.accent.r, pal.accent.g, pal.accent.b, 0.14f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(ic, 9, 9), br);
    br->SetColor(pal.accent);
    DrawGlyph(dc, g_authSheet.isFtp ? 0xE774 : 0xE968, ic, br);

    std::wstring ttl = Tr(L"Conectar ao servidor “") + g_authSheet.host + L"”";
    br->SetColor(pal.text);
    dc->DrawTextW(ttl.c_str(), (UINT32)ttl.size(), g_tfSide,
                  D2D1::RectF(ic.right + 12, r.top + 16, r.right - 20, r.top + 38), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    const wchar_t* sub = Tr(L"Digite seu nome e senha para acessar o servidor.");
    br->SetColor(pal.text2);
    dc->DrawTextW(sub, (UINT32)wcslen(sub), g_tfPath,
                  D2D1::RectF(ic.right + 12, r.top + 37, r.right - 20, r.top + 57), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    // Controle segmentado: Convidado | Usuário Registrado
    D2D1_RECT_F segTrack{ r.left + 20, r.top + 78, r.right - 20, r.top + 104 };
    float segR = g_tahoe ? 13.f : 6.f;
    br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(0, 0, 0, 0.07f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(segTrack, segR, segR), br);
    const wchar_t* segLabels[2] = { Tr(L"Convidado"), Tr(L"Usuário Registrado") };
    for (int i = 0; i < 2; i++) {
        auto sr = AuthSegRect(i);
        bool on = (i == 0) == g_authSheet.guest;
        if (on) {
            D2D1_RECT_F pill = Inflate(sr, -2);
            br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(1, 1, 1, 1));
            dc->FillRoundedRectangle(D2D1::RoundedRect(pill, std::max(4.f, segR - 2), std::max(4.f, segR - 2)), br);
        }
        br->SetColor(on ? pal.text : pal.text2);
        dc->DrawTextW(segLabels[i], (UINT32)wcslen(segLabels[i]), g_tfQlButton, sr, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    if (g_authSheet.guest) {
        const wchar_t* gmsg = g_authSheet.isFtp ? Tr(L"Conectar usando acesso FTP anônimo.") : Tr(L"Conectar como convidado sem usuário registrado.");
        br->SetColor(pal.text2);
        dc->DrawTextW(gmsg, (UINT32)wcslen(gmsg), g_tfRow,
                      D2D1::RectF(r.left + 20, r.top + 124, r.right - 20, r.top + 156), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else {
        br->SetColor(pal.text);
        auto ur = AuthUserRect(), pr = AuthPassRect();
        dc->DrawTextW(Tr(L"Nome:"), (UINT32)wcslen(Tr(L"Nome:")), g_tfRow,
                      D2D1::RectF(r.left + 20, ur.top, ur.left - 8, ur.bottom), br);
        dc->DrawTextW(Tr(L"Senha:"), (UINT32)wcslen(Tr(L"Senha:")), g_tfRow,
                      D2D1::RectF(r.left + 20, pr.top, pr.left - 8, pr.bottom), br);

        DrawMacField(dc, pal, br, ur, g_authSheet.user, L"", g_authSheet.focusField == 0, false, false, 8.f);
        DrawMacField(dc, pal, br, pr, g_authSheet.pass, L"", g_authSheet.focusField == 1, !g_authSheet.showPass, false, 30.f);
        br->SetColor(g_authSheet.showPass ? pal.accent : pal.text2);
        DrawGlyph(dc, 0xE7B3, AuthEyeRect(), br);

        auto rr = AuthRemRect();
        D2D1_RECT_F box{ rr.left, rr.top + 4, rr.left + 14, rr.top + 18 };
        br->SetColor(g_authSheet.remember ? pal.accent : pal.field);
        dc->FillRoundedRectangle(D2D1::RoundedRect(box, 3.5f, 3.5f), br);
        if (!g_authSheet.remember) {
            br->SetColor(pal.text2);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(box, 3.5f, 3.5f), br, 1);
        } else {
            br->SetColor(D2D1::ColorF(1, 1, 1));
            Line(dc, br, box.left + 3.5f, box.top + 7, box.left + 6, box.top + 10, 1.6f);
            Line(dc, br, box.left + 6, box.top + 10, box.left + 10.5f, box.top + 4, 1.6f);
        }
        br->SetColor(pal.text);
        dc->DrawTextW(Tr(L"Lembrar esta senha"), (UINT32)wcslen(Tr(L"Lembrar esta senha")), g_tfRow,
                      D2D1::RectF(box.right + 8, rr.top, rr.right, rr.bottom), br);
    }

    if (!g_authSheet.error.empty()) {
        float ey = g_authSheet.guest ? r.top + 160.f : r.top + 224.f;
        D2D1_RECT_F er{ r.left + 20, ey, r.right - 20, ey + 44.f };
        br->SetColor(D2D1::ColorF(0.88f, 0.22f, 0.24f, g_dark ? 0.22f : 0.12f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(er, 5, 5), br);
        br->SetColor(g_dark ? D2D1::ColorF(1.f, 0.55f, 0.55f) : D2D1::ColorF(0.75f, 0.12f, 0.14f));
        dc->DrawTextW(g_authSheet.error.c_str(), (UINT32)g_authSheet.error.size(), NetSheetErrFormat(),
                      D2D1::RectF(er.left + 8, er.top + 2, er.right - 8, er.bottom - 2), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    DrawMacButton(dc, pal, br, AuthCancelRect(), Tr(L"Cancelar"), BTN_SECONDARY, false, false);
    DrawMacButton(dc, pal, br, AuthOkRect(), g_authSheet.busy ? Tr(L"Conectando…") : Tr(L"Conectar"),
                  BTN_PRIMARY, false, g_authSheet.busy);
}

// ---------------------------------------------------------------------------
// Sheet 3: Confirmação de exclusão permanente no FTP

struct NetDeleteSheet {
    bool open = false;
    std::wstring parentUrl;
    std::vector<std::wstring> urls;
    std::wstring title, msg;
};
static NetDeleteSheet g_delSheet;

static void NetDeleteOpen(const std::wstring& parentUrl, const std::vector<std::wstring>& urls) {
    if (urls.empty()) return;
    g_delSheet.open = true;
    g_delSheet.parentUrl = parentUrl;
    g_delSheet.urls = urls;
    if (urls.size() == 1) {
        g_delSheet.title = Tr(L"Tem certeza de que deseja apagar “") + rede::RemoteLeaf(urls[0]) + Tr(L"” permanentemente?");
    } else {
        g_delSheet.title = Tr(L"Tem certeza de que deseja apagar ") + std::to_wstring(urls.size()) + Tr(L" itens permanentemente?");
    }
    g_delSheet.msg = Tr(L"Este item será apagado imediatamente do servidor FTP. Esta ação não pode ser desfeita.");
    Invalidate();
}

static D2D1_RECT_F DelRect() {
    auto s = ClientDip();
    float w = std::min(390.f, s.width - 28.f), h = 162.f;
    float x = (s.width - w) / 2.f;
    float y = std::clamp((s.height - h) * 0.36f, Lay::TOOLBAR_H + 12.f, std::max(Lay::TOOLBAR_H + 12.f, s.height - h - 20.f));
    return { x, y, x + w, y + h };
}
static D2D1_RECT_F DelOkRect() { auto r = DelRect(); return { r.right - 110, r.bottom - 44, r.right - 20, r.bottom - 16 }; }
static D2D1_RECT_F DelCancelRect() { auto o = DelOkRect(); return { o.left - 102, o.top, o.left - 10, o.bottom }; }

static void DrawNetDeleteSheet(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br) {
    if (!g_delSheet.open) return;
    D2D1_RECT_F r = DelRect();
    float winR = 12.f;
    DrawMacSheetFrame(dc, pal, br, r, winR);

    D2D1_RECT_F ic{ r.left + 20, r.top + 20, r.left + 58, r.top + 58 };
    br->SetColor(D2D1::ColorF(0.88f, 0.22f, 0.24f, 0.14f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(ic, 9, 9), br);
    br->SetColor(D2D1::ColorF(0.88f, 0.22f, 0.24f));
    DrawGlyph(dc, 0xE74D, ic, br);

    static IDWriteTextFormat* tfWrapB = Format(g_uiFamily.c_str(), 13, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    static IDWriteTextFormat* tfWrap = Format(g_uiFamily.c_str(), 12, DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    br->SetColor(pal.text);
    dc->DrawTextW(g_delSheet.title.c_str(), (UINT32)g_delSheet.title.size(), tfWrapB,
                  D2D1::RectF(ic.right + 12, r.top + 18, r.right - 20, r.top + 60), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    br->SetColor(pal.text2);
    dc->DrawTextW(g_delSheet.msg.c_str(), (UINT32)g_delSheet.msg.size(), tfWrap,
                  D2D1::RectF(ic.right + 12, r.top + 60, r.right - 20, r.bottom - 52), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    DrawMacButton(dc, pal, br, DelCancelRect(), Tr(L"Cancelar"), BTN_SECONDARY);
    DrawMacButton(dc, pal, br, DelOkRect(), Tr(L"Apagar"), BTN_DESTRUCTIVE);
}

// ---------------------------------------------------------------------------
// Barra de transferência FTP e linha de carregamento assíncrono

static D2D1_RECT_F XferCancelRect() {
    auto s = ClientDip();
    float y = Lay::TOOLBAR_H + TabBarH() + ScopeBarH() + TrashBarH();
    return { s.width - 34, y + 7, s.width - 12, y + 29 };
}

static void DrawTransferBar(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br) {
    if (!g_xfer.active) return;
    auto s = ClientDip();
    float y = Lay::TOOLBAR_H + TabBarH() + ScopeBarH() + TrashBarH();
    const float H = 36.f;
    br->SetColor(pal.bar);
    dc->FillRectangle(D2D1::RectF(Lay::SIDEBAR_W, y, s.width, y + H), br);
    br->SetColor(g_dark ? D2D1::ColorF(0, 0, 0, 0.6f) : D2D1::ColorF(0, 0, 0, 0.12f));
    dc->DrawLine({ Lay::SIDEBAR_W, y + H - 0.5f }, { s.width, y + H - 0.5f }, br, 1);

    br->SetColor(pal.accent);
    DrawGlyph(dc, g_xfer.upload ? 0xE898 : 0xE896, D2D1::RectF(Lay::SIDEBAR_W + 12, y, Lay::SIDEBAR_W + 34, y + H), br);

    std::wstring label = g_xfer.upload ? Tr(L"Enviando ") : Tr(L"Baixando ");
    if (!g_xfer.currentName.empty()) label += L"“" + g_xfer.currentName + L"”";
    else label += L"…";
    if (g_xfer.itemsTotal > 1)
        label += L" (" + std::to_wstring(g_xfer.itemsDone + 1) + Tr(L" de ") + std::to_wstring(g_xfer.itemsTotal) + L")";

    float barRight = XferCancelRect().left - 10;
    float trackW = std::clamp((barRight - Lay::SIDEBAR_W) * 0.34f, 110.f, 240.f);
    float trackL = barRight - trackW;
    br->SetColor(pal.text);
    dc->DrawTextW(label.c_str(), (UINT32)label.size(), g_tfRow,
                  D2D1::RectF(Lay::SIDEBAR_W + 38, y, trackL - 12, y + H), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);

    float cy = y + H / 2.f;
    D2D1_RECT_F tr{ trackL, cy - 3.f, barRight, cy + 3.f };
    br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.10f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(tr, 3, 3), br);
    float frac = g_xfer.bytesTotal > 0 ? std::clamp((float)g_xfer.bytesDone / (float)g_xfer.bytesTotal, 0.04f, 1.f) : 0.25f;
    br->SetColor(pal.accent);
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.left, tr.top, tr.left + (tr.right - tr.left) * frac, tr.bottom), 3, 3), br);

    auto cr = XferCancelRect();
    float cx = (cr.left + cr.right) / 2, ccy = (cr.top + cr.bottom) / 2;
    br->SetColor(g_dark ? D2D1::ColorF(1, 1, 1, 0.16f) : D2D1::ColorF(0, 0, 0, 0.10f));
    dc->FillEllipse(D2D1::Ellipse({ cx, ccy }, 8.f, 8.f), br);
    br->SetColor(pal.text2);
    Line(dc, br, cx - 2.6f, ccy - 2.6f, cx + 2.6f, ccy + 2.6f, 1.4f);
    Line(dc, br, cx - 2.6f, ccy + 2.6f, cx + 2.6f, ccy - 2.6f, 1.4f);
}

static void DrawNetLoadingLine(ID2D1DeviceContext* dc, const Palette& pal, ID2D1SolidColorBrush* br) {
    if (!g_netLoading) return;
    auto s = ClientDip();
    float y = Lay::TOOLBAR_H + TabBarH();
    float left = Lay::SIDEBAR_W, w = s.width - left;
    if (w <= 20) return;
    double phase = std::fmod((NowMs() - g_netLoadAt) / 1100.0, 1.0);
    float pillW = std::max(72.f, w * 0.24f);
    float x = left - pillW + (float)phase * (w + pillW);
    dc->PushAxisAlignedClip(D2D1::RectF(left, y, s.width, y + 3.f), D2D1_ANTIALIAS_MODE_ALIASED);
    br->SetColor(pal.accent);
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + pillW, y + 2.5f), 1.25f, 1.25f), br);
    dc->PopAxisAlignedClip();
}

// ---------------------------------------------------------------------------
// Entrada de teclado, mouse e cursor para as folhas

static void NetOverlayHover(D2D1_POINT_2F p) {
    if (!g_connSheet.open || !g_connSheet.suggOpen || g_connSheet.sugg.empty()) return;
    int nh = -1;
    if (In(ConnDropRect(), p)) {
        int vis = std::min((int)g_connSheet.sugg.size(), 5);
        for (int i = 0; i < vis; i++) if (In(ConnDropRowRect(i), p)) { nh = i; break; }
        if (nh < 0 && g_connSheet.hasRecents && In(ConnDropClearRect(), p)) nh = -2;
    }
    if (nh != g_connSheet.hoverSugg) {
        g_connSheet.hoverSugg = nh;
        Invalidate();
    }
}

static bool NetOverlayCursor(D2D1_POINT_2F p) {
    if (g_connSheet.open) return In(ConnAddrRect(), p);
    if (g_authSheet.open && !g_authSheet.guest) return In(AuthUserRect(), p) || (In(AuthPassRect(), p) && !In(AuthEyeRect(), p));
    return false;
}

static bool NetOverlayKey(UINT vk, bool shift, bool ctrl) {
    if (g_delSheet.open) {
        if (vk == VK_ESCAPE) { g_delSheet.open = false; Invalidate(); return true; }
        if (vk == VK_RETURN) {
            auto p = g_delSheet.parentUrl;
            auto u = g_delSheet.urls;
            g_delSheet.open = false;
            ExecuteFtpDelete(p, u);
            return true;
        }
        return true;
    }
    if (g_authSheet.open) {
        if (vk == VK_ESCAPE) { AuthClose(); return true; }
        if (vk == VK_RETURN) { AuthSubmit(); return true; }
        if (vk == VK_TAB && !g_authSheet.guest) {
            g_authSheet.focusField = 1 - g_authSheet.focusField;
            g_caretOn = true;
            Invalidate();
            return true;
        }
        if (!g_authSheet.guest) {
            TextField& fld = g_authSheet.focusField == 0 ? g_authSheet.user : g_authSheet.pass;
            if (fld.OnKey(vk, shift, ctrl)) { g_caretOn = true; Invalidate(); }
        }
        return true;
    }
    if (g_connSheet.open) {
        if (vk == VK_ESCAPE) {
            if (g_connSheet.suggOpen) { g_connSheet.suggOpen = false; g_connSheet.selSugg = -1; Invalidate(); return true; }
            ConnectOpen(false);
            return true;
        }
        if (vk == VK_RETURN) { ConnSubmit(); return true; }
        if (vk == VK_TAB) {
            if (g_connSheet.suggOpen && !g_connSheet.sugg.empty()) {
                int idx = g_connSheet.selSugg >= 0 ? g_connSheet.selSugg : 0;
                g_connSheet.addr.SetText(g_connSheet.sugg[idx].addr, false);
                g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                g_connSheet.suggOpen = false;
                g_connSheet.selSugg = -1;
                Invalidate();
                return true;
            }
            if (!g_connSheet.favs.empty()) {
                g_connSheet.focusPart = 1 - g_connSheet.focusPart;
                if (g_connSheet.focusPart == 1 && g_connSheet.selFav < 0) g_connSheet.selFav = 0;
            }
            Invalidate();
            return true;
        }
        if (vk == VK_DOWN || vk == VK_UP) {
            if (!g_connSheet.suggOpen && g_connSheet.focusPart == 0 && !g_connSheet.addr.text.empty()) {
                ConnRefreshSugg(true);
                if (g_connSheet.suggOpen && !g_connSheet.sugg.empty()) {
                    g_connSheet.selSugg = 0;
                    g_connSheet.addr.SetText(g_connSheet.sugg[0].addr, false);
                    g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                    Invalidate();
                    return true;
                }
            }
            if (g_connSheet.suggOpen && !g_connSheet.sugg.empty()) {
                int n = std::min((int)g_connSheet.sugg.size(), 5);
                if (g_connSheet.selSugg < 0) g_connSheet.selSugg = (vk == VK_DOWN) ? 0 : n - 1;
                else g_connSheet.selSugg = std::clamp(g_connSheet.selSugg + (vk == VK_DOWN ? 1 : -1), 0, n - 1);
                g_connSheet.addr.SetText(g_connSheet.sugg[g_connSheet.selSugg].addr, false);
                g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                Invalidate();
                return true;
            }
            if (!g_connSheet.favs.empty()) {
                int n = (int)g_connSheet.favs.size();
                if (g_connSheet.selFav < 0) g_connSheet.selFav = 0;
                else g_connSheet.selFav = std::clamp(g_connSheet.selFav + (vk == VK_DOWN ? 1 : -1), 0, n - 1);
                g_connSheet.addr.SetText(g_connSheet.favs[g_connSheet.selFav], false);
                g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                Invalidate();
                return true;
            }
        }
        if (g_connSheet.focusPart == 0 && g_connSheet.addr.OnKey(vk, shift, ctrl)) {
            g_connSheet.error.clear();
            g_caretOn = true;
            if (vk == VK_BACK || vk == VK_DELETE || (ctrl && (vk == 'V' || vk == 'X' || vk == 'Z' || vk == 'Y')))
                ConnRefreshSugg(true);
            Invalidate();
        }
        return true;
    }
    return false;
}

static bool NetOverlayChar(wchar_t ch) {
    if (g_delSheet.open) return true;
    if (g_authSheet.open) {
        if (!g_authSheet.guest) {
            TextField& fld = g_authSheet.focusField == 0 ? g_authSheet.user : g_authSheet.pass;
            fld.OnChar(ch);
            g_caretOn = true;
            Invalidate();
        }
        return true;
    }
    if (g_connSheet.open) {
        g_connSheet.focusPart = 0;
        g_connSheet.addr.OnChar(ch);
        g_connSheet.error.clear();
        g_caretOn = true;
        ConnRefreshSugg(true);
        Invalidate();
        return true;
    }
    return false;
}

static bool NetOverlayWheel(D2D1_POINT_2F p, int delta) {
    if (g_delSheet.open || g_authSheet.open) return true;
    if (g_connSheet.open) {
        if (In(ConnListRect(), p)) {
            auto lr = ConnListRect();
            float maxS = std::max(0.f, g_connSheet.favs.size() * 26.f + 8 - (lr.bottom - lr.top));
            g_connSheet.favScroll = std::clamp(g_connSheet.favScroll - delta / (float)WHEEL_DELTA * 52.f, 0.f, maxS);
            Invalidate();
        }
        return true;
    }
    return false;
}

static bool NetOverlayClick(D2D1_POINT_2F p, bool dblClick = false) {
    if (g_delSheet.open) {
        if (!In(DelRect(), p) || In(DelCancelRect(), p)) { g_delSheet.open = false; Invalidate(); return true; }
        if (In(DelOkRect(), p)) {
            auto parent = g_delSheet.parentUrl;
            auto urls = g_delSheet.urls;
            g_delSheet.open = false;
            ExecuteFtpDelete(parent, urls);
        }
        return true;
    }
    if (g_authSheet.open) {
        if (!In(AuthRect(), p) || In(AuthCancelRect(), p)) { AuthClose(); return true; }
        if (In(AuthOkRect(), p)) { AuthSubmit(); return true; }
        if (In(AuthSegRect(0), p)) { g_authSheet.guest = true; g_authSheet.error.clear(); Invalidate(); return true; }
        if (In(AuthSegRect(1), p)) { g_authSheet.guest = false; g_authSheet.error.clear(); Invalidate(); return true; }
        if (!g_authSheet.guest) {
            if (In(AuthEyeRect(), p)) { g_authSheet.showPass = !g_authSheet.showPass; Invalidate(); return true; }
            if (In(AuthUserRect(), p)) {
                g_authSheet.focusField = 0;
                g_authSheet.user.Click(g_tfSearch, p, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
                g_caretOn = true; Invalidate(); return true;
            }
            if (In(AuthPassRect(), p)) {
                g_authSheet.focusField = 1;
                g_authSheet.pass.Click(g_tfSearch, p, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
                g_caretOn = true; Invalidate(); return true;
            }
            if (In(AuthRemRect(), p)) { g_authSheet.remember = !g_authSheet.remember; Invalidate(); return true; }
        }
        return true;
    }
    if (g_connSheet.open) {
        if (!In(ConnRect(), p) || In(ConnCancelRect(), p)) { ConnectOpen(false); return true; }
        if (g_connSheet.suggOpen && !g_connSheet.sugg.empty() && In(ConnDropRect(), p)) {
            int vis = std::min((int)g_connSheet.sugg.size(), 5);
            for (int i = 0; i < vis; i++) {
                if (In(ConnDropRowRect(i), p)) {
                    g_connSheet.addr.SetText(g_connSheet.sugg[i].addr, false);
                    g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                    g_connSheet.suggOpen = false;
                    g_connSheet.selSugg = -1;
                    g_connSheet.focusPart = 0;
                    g_connSheet.error.clear();
                    g_caretOn = true;
                    Invalidate();
                    return true;
                }
            }
            if (g_connSheet.hasRecents && In(ConnDropClearRect(), p)) {
                rede::ClearRecents();
                ConnRefreshSugg(true);
                Invalidate();
                return true;
            }
            return true;
        }
        if (In(ConnOkRect(), p)) { ConnSubmit(); return true; }
        if (!g_connSheet.addr.text.empty() && In(ConnClearRect(), p)) {
            g_connSheet.addr.SetText(L"", false);
            g_connSheet.sugg.clear();
            g_connSheet.suggOpen = false;
            g_connSheet.focusPart = 0;
            g_connSheet.error.clear();
            Invalidate();
            return true;
        }
        if (In(ConnAddrRect(), p)) {
            g_connSheet.focusPart = 0;
            g_connSheet.addr.Click(g_tfSearch, p, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            ConnRefreshSugg(!g_connSheet.addr.text.empty());
            g_caretOn = true;
            Invalidate();
            return true;
        }
        g_connSheet.suggOpen = false;
        if (In(ConnPlusRect(), p) && !g_connSheet.addr.text.empty()) {
            if (rede::IsFavorite(g_connSheet.addr.text)) {
                for (int i = 0; i < (int)g_connSheet.favs.size(); i++) {
                    if (rede::SameRemotePath(g_connSheet.favs[i], rede::ParseTarget(g_connSheet.addr.text).canonical)) {
                        rede::RemoveFavorite(i);
                        break;
                    }
                }
            } else {
                rede::AddFavorite(g_connSheet.addr.text);
            }
            ConnectSyncFavs();
            Invalidate();
            return true;
        }
        if (In(ConnMinusRect(), p) && g_connSheet.selFav >= 0) {
            rede::RemoveFavorite(g_connSheet.selFav);
            ConnectSyncFavs();
            Invalidate();
            return true;
        }
        if (In(ConnRecentRect(), p)) {
            auto rec = rede::Recents();
            std::vector<ctxmenu::Item> items;
            for (int i = 0; i < (int)rec.size(); i++) {
                ctxmenu::Item it; it.label = rec[i]; it.id = 100 + i;
                it.icon = rede::IsFtpPath(rec[i]) ? 0xE774 : 0xE968;
                items.push_back(it);
            }
            if (items.empty()) {
                ctxmenu::Item none; none.label = Tr(L"Nenhum servidor recente"); none.disabled = true; items.push_back(none);
            } else {
                ctxmenu::Item sep; sep.separator = true; items.push_back(sep);
                ctxmenu::Item clr; clr.label = Tr(L"Limpar Recentes"); clr.id = 1; items.push_back(clr);
            }
            auto rr = ConnRecentRect();
            POINT pt{ (LONG)(rr.left * g_scale), (LONG)((rr.bottom + 4) * g_scale) };
            ClientToScreen(g_hwnd, &pt);
            int id = ctxmenu::ShowItems(g_hwnd, pt, items);
            if (id == 1) {
                rede::ClearRecents();
                g_connSheet.hasRecents = false;
            } else if (id >= 100 && id - 100 < (int)rec.size()) {
                g_connSheet.addr.SetText(rec[id - 100], false);
                g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                g_connSheet.focusPart = 0;
            }
            Invalidate();
            return true;
        }
        if (In(ConnListRect(), p)) {
            auto lr = ConnListRect();
            int i = (int)std::floor((p.y - lr.top - 4 + g_connSheet.favScroll) / 26.f);
            if (i >= 0 && i < (int)g_connSheet.favs.size()) {
                g_connSheet.selFav = i;
                g_connSheet.focusPart = 1;
                g_connSheet.addr.SetText(g_connSheet.favs[i], false);
                g_connSheet.addr.Select((int)g_connSheet.addr.text.size(), (int)g_connSheet.addr.text.size());
                g_connSheet.error.clear();
                Invalidate();
                if (dblClick) ConnSubmit();
            }
            return true;
        }
        return true;
    }
    if (g_xfer.active && In(XferCancelRect(), p)) {
        if (g_xferCtrl) g_xferCtrl->cancel = true;
        return true;
    }
    return false;
}
