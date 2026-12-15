// VRAC Studio - theme, fonts and the few custom-drawn controls
#include "app.h"
#include <dwmapi.h>
#include <uxtheme.h>
#include <objidl.h>
#include <algorithm>
using std::min; using std::max;
#include <gdiplus.h>

Theme T{};

static bool lightApps() {
    DWORD v = 1, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, 0, &v, &n);
    return v != 0;
}
void themeLoad() {
    HIGHCONTRASTW hc{ sizeof hc }; SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0);
    T.contrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0; T.dark = !T.contrast && !lightApps();
    if (T.contrast) {
        COLORREF w = GetSysColor(COLOR_WINDOW), t = GetSysColor(COLOR_WINDOWTEXT), h = GetSysColor(COLOR_HIGHLIGHT), ht = GetSysColor(COLOR_HIGHLIGHTTEXT);
        T.bg = T.card = T.ctl = T.ctlHot = w; T.line = T.text = T.dim = T.ctlLine = T.track = T.ok = T.bad = t; T.accent = h; T.onAccent = ht; T.sel = w;
    } else if (T.dark) {
        T.bg = RGB(32,32,32); T.card = RGB(43,43,43); T.line = RGB(58,58,58); T.text = RGB(255,255,255); T.dim = RGB(200,200,200);
        T.accent = RGB(96,205,255); T.onAccent = RGB(0,0,0); T.ctl = RGB(55,55,55); T.ctlHot = RGB(65,65,65); T.ctlLine = RGB(76,76,76);
        T.track = RGB(150,150,150); T.sel = RGB(58,64,70); T.ok = RGB(108,203,95); T.bad = RGB(255,153,164);
    } else {
        T.bg = RGB(243,243,243); T.card = RGB(255,255,255); T.line = RGB(229,229,229); T.text = RGB(27,27,27); T.dim = RGB(93,93,93);
        T.accent = RGB(0,95,184); T.onAccent = RGB(255,255,255); T.ctl = RGB(251,251,251); T.ctlHot = RGB(242,242,242); T.ctlLine = RGB(204,204,204);
        T.track = RGB(134,134,134); T.sel = RGB(232,240,249); T.ok = RGB(15,123,15); T.bad = RGB(196,43,28);
    }
    for (HBRUSH* b : { &T.bgBrush, &T.cardBrush, &T.ctlBrush }) if (*b) DeleteObject(*b);
    T.bgBrush = CreateSolidBrush(T.bg); T.cardBrush = CreateSolidBrush(T.card); T.ctlBrush = CreateSolidBrush(T.ctl);
    // let context menus follow the dark setting (undocumented but stable since 1903; harmless if absent)
    if (HMODULE ux = LoadLibraryW(L"uxtheme.dll")) {
        typedef int (WINAPI* Pref)(int); typedef void (WINAPI* Flush)();
        if (auto p = (Pref)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135))) p(T.dark ? 2 : 3);
        if (auto f = (Flush)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(136))) f();
    }
}
void themeWindow(HWND h) {
    BOOL d = T.dark; DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &d, sizeof d);
    COLORREF cap = T.contrast ? 0xFFFFFFFF : T.bg; DwmSetWindowAttribute(h, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof cap);
    EnumChildWindows(h, [](HWND c, LPARAM) -> BOOL {
        wchar_t cls[32]; GetClassNameW(c, cls, 32);
        if (!lstrcmpiW(cls, WC_LISTVIEWW)) { SetWindowTheme(c, T.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr); ListView_SetBkColor(c, T.card); }
        return TRUE; }, 0);
    RedrawWindow(h, 0, 0, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

static int CALLBACK found(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) { *(bool*)p = true; return 0; }
void Ui::set(int d) {
    free(); dpi = d;
    static const wchar_t* face = [] { HDC dc = GetDC(0); bool ok = false; LOGFONTW f{}; f.lfCharSet = DEFAULT_CHARSET; lstrcpyW(f.lfFaceName, L"Segoe UI Variable Text");
        EnumFontFamiliesExW(dc, &f, found, (LPARAM)&ok, 0); ReleaseDC(0, dc); return ok ? L"Segoe UI Variable Text" : L"Segoe UI"; }();
    auto mk = [&](int size, int weight) { return CreateFontW(-px(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face); };
    body = mk(14, FW_NORMAL); bold = mk(14, FW_SEMIBOLD); small_ = mk(12, FW_NORMAL); title = mk(20, FW_SEMIBOLD);
}
void Ui::free() { for (HFONT* f : { &body, &bold, &small_, &title }) if (*f) { DeleteObject(*f); *f = 0; } }

static Gdiplus::Color gc(COLORREF c) { return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }
void roundRect(HDC dc, const RECT& r, int rad, COLORREF fill, COLORREF line) {
    using namespace Gdiplus; Graphics g(dc); g.SetSmoothingMode(SmoothingModeAntiAlias);
    float x = r.left + .5f, y = r.top + .5f, w = float(r.right - r.left - 1), h = float(r.bottom - r.top - 1), d = min(float(rad * 2), min(w, h));
    if (w <= 0 || h <= 0) return;
    GraphicsPath p; if (d < 1) p.AddRectangle(RectF(x, y, w, h)); else {
        p.AddArc(x, y, d, d, 180, 90); p.AddArc(x + w - d, y, d, d, 270, 90); p.AddArc(x + w - d, y + h - d, d, d, 0, 90); p.AddArc(x, y + h - d, d, d, 90, 90); p.CloseFigure(); }
    SolidBrush b(gc(fill)); g.FillPath(&b, &p); Pen pen(gc(line)); g.DrawPath(&pen, &p);
}
void text(HDC dc, HFONT f, COLORREF c, RECT r, const std::wstring& s, UINT flags) {
    HGDIOBJ o = SelectObject(dc, f); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags | DT_NOPREFIX); SelectObject(dc, o);
}

// ---- buttons: real BUTTON windows (keyboard and screen readers work), drawn by us
static LRESULT CALLBACK hoverProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_MOUSEMOVE && !GetPropW(h, L"hot")) { SetPropW(h, L"hot", (HANDLE)1); TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, h, 0 }; TrackMouseEvent(&t); InvalidateRect(h, 0, FALSE); }
    if (m == WM_MOUSELEAVE) { RemovePropW(h, L"hot"); InvalidateRect(h, 0, FALSE); }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_NCDESTROY) { RemovePropW(h, L"hot"); RemovePropW(h, L"on"); RemovePropW(h, L"kind"); RemoveWindowSubclass(h, hoverProc, 1); }
    return DefSubclassProc(h, m, w, l);
}
HWND makeButton(HWND p, int id, const wchar_t* s, BtnKind k) {
    HWND b = CreateWindowExW(0, L"BUTTON", s, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 10, 10, p, (HMENU)(INT_PTR)id, gInst, 0);
    SetPropW(b, L"kind", (HANDLE)(INT_PTR)(k + 1)); SetWindowSubclass(b, hoverProc, 1, 0); return b;
}
void selectButton(HWND b, bool on) { if (on) SetPropW(b, L"on", (HANDLE)1); else RemovePropW(b, L"on"); InvalidateRect(b, 0, FALSE); }
void drawButton(const DRAWITEMSTRUCT* d, const Ui& u, COLORREF under) {
    int kind = (int)(INT_PTR)GetPropW(d->hwndItem, L"kind") - 1; bool on = GetPropW(d->hwndItem, L"on") != 0, hot = GetPropW(d->hwndItem, L"hot") != 0;
    bool off = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0; RECT r = d->rcItem; int W = r.right, H = r.bottom;
    HDC m = CreateCompatibleDC(d->hDC); HBITMAP bm = CreateCompatibleBitmap(d->hDC, W, H); HGDIOBJ ob = SelectObject(m, bm);
    HBRUSH ub = CreateSolidBrush(under); FillRect(m, &r, ub); DeleteObject(ub);
    COLORREF fill = hot && !off ? T.ctlHot : T.ctl, line = T.ctlLine, fg = off ? T.track : T.text;
    if ((kind == BtnPrimary || on) && !off) { fill = line = T.accent; fg = T.onAccent; }
    if (on && off) { fill = T.sel; fg = T.dim; }
    if (down && !off) fg = kind == BtnPrimary || on ? T.onAccent : T.dim;
    roundRect(m, r, u.px(4), fill, line);
    if ((d->itemState & ODS_FOCUS) && !(SendMessageW(d->hwndItem, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        using namespace Gdiplus; Graphics g(m); Pen p(gc(kind == BtnPrimary || on ? T.onAccent : T.text), (float)u.px(1)); int i = u.px(3); g.DrawRectangle(&p, i, i, W - 2 * i - 1, H - 2 * i - 1); }
    wchar_t s[128]; GetWindowTextW(d->hwndItem, s, 128);
    text(m, kind == BtnPrimary ? u.bold : u.body, fg, r, s, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    BitBlt(d->hDC, 0, 0, W, H, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(bm); DeleteDC(m);
}

// ---- slider: a standard trackbar (keyboard, screen readers) that jumps to the click; painted by us in one pass
static void paintSlider(HWND h, COLORREF under) {
    Ui u; u.dpi = GetDpiForWindow(h); PAINTSTRUCT ps; BeginPaint(h, &ps); RECT r, c, t; GetClientRect(h, &r);
    SendMessageW(h, TBM_GETCHANNELRECT, 0, (LPARAM)&c); SendMessageW(h, TBM_GETTHUMBRECT, 0, (LPARAM)&t);
    HDC m = CreateCompatibleDC(ps.hdc); HBITMAP bm = CreateCompatibleBitmap(ps.hdc, r.right, r.bottom); HGDIOBJ ob = SelectObject(m, bm);
    HBRUSH b = CreateSolidBrush(under); FillRect(m, &r, b); DeleteObject(b);
    bool off = !IsWindowEnabled(h), foc = GetFocus() == h; COLORREF ac = off ? T.track : T.accent;
    int cx = (t.left + t.right) / 2, cy = r.bottom / 2, th = u.px(2), R = min(u.px(9), cy - 1), q = u.px(5);
    RECT line{ c.left, cy - th, c.right, cy + th }, fill{ c.left, cy - th, cx, cy + th }, o{ cx - R, cy - R, cx + R + 1, cy + R + 1 }, i{ cx - q, cy - q, cx + q + 1, cy + q + 1 };
    roundRect(m, line, th, T.track, T.track); if (fill.right > fill.left + 2) roundRect(m, fill, th, ac, ac);
    roundRect(m, o, R, T.dark ? RGB(69,69,69) : T.card, foc ? T.text : T.ctlLine); roundRect(m, i, q, ac, ac);
    BitBlt(ps.hdc, 0, 0, r.right, r.bottom, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(bm); DeleteDC(m); EndPaint(h, &ps);
}
static LRESULT CALLBACK sliderProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR onCard) {
    if (m == WM_PAINT) { paintSlider(h, onCard ? T.card : T.bg); return 0; }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_LBUTTONDOWN) {
        RECT c, t; SendMessageW(h, TBM_GETCHANNELRECT, 0, (LPARAM)&c); SendMessageW(h, TBM_GETTHUMBRECT, 0, (LPARAM)&t); int x = GET_X_LPARAM(l);
        if (x < t.left || x >= t.right) { int half = (t.right - t.left) / 2, span = max(1, int(c.right - c.left) - 2 * half), mx = (int)SendMessageW(h, TBM_GETRANGEMAX, 0, 0);
            int p = MulDiv(min(max(x - (int)c.left - half, 0), span), mx, span); SendMessageW(h, TBM_SETPOS, TRUE, p);
            SendMessageW(GetParent(h), WM_HSCROLL, MAKEWPARAM(TB_THUMBTRACK, p), (LPARAM)h); }
    }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, sliderProc, 1);
    LRESULT r = DefSubclassProc(h, m, w, l);
    if (m == TBM_SETPOS || m == WM_LBUTTONDOWN || m == WM_LBUTTONUP || (m == WM_MOUSEMOVE && GetCapture() == h) || m == WM_KEYDOWN || m == WM_MOUSEWHEEL || m == WM_SETFOCUS || m == WM_KILLFOCUS || m == WM_ENABLE) InvalidateRect(h, 0, FALSE);
    return r;
}
HWND makeSlider(HWND p, int id, int mx, const wchar_t* name, bool onCard) {
    HWND s = CreateWindowExW(0, TRACKBAR_CLASSW, name, WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS, 0, 0, 10, 10, p, (HMENU)(INT_PTR)id, gInst, 0);
    SendMessageW(s, TBM_SETRANGE, TRUE, MAKELPARAM(0, mx)); SendMessageW(s, TBM_SETPAGESIZE, 0, mx / 20); SetWindowSubclass(s, sliderProc, 1, onCard); return s;
}
