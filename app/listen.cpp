// VRAC Studio - listen window: gapless switching between original and compressed, and a blind ABX test
#include "app.h"
#include <mmsystem.h>
#include <mmreg.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>
using std::min; using std::max; using std::wstring; using std::vector;

enum { IdPlay = 200, IdSeek, IdA, IdB, IdX, IdBlind, IdSayA, IdSayB };
enum { WmReady = WM_APP + 20, WmStopped, WmPrep };

struct Reader {                                             // streams any supported WAV as stereo float
    FILE* f = 0; AudioInfo a; vector<uint8_t> raw;
    bool open(const wstring& p) { a = readInfo(p); return a.ok && !a.isVrac && (f = _wfopen(p.c_str(), L"rb")) != 0; }
    ~Reader() { if (f) fclose(f); }
    void read(uint64_t pos, int n, float* out) {
        int B = a.bits / 8, fs = B * a.ch; raw.assign((size_t)n * fs, a.bits == 8 ? 128 : 0);
        if (pos < a.frames) { _fseeki64(f, (int64_t)(a.dataOff + pos * fs), SEEK_SET); size_t got = fread(raw.data(), fs, (size_t)min<uint64_t>(n, a.frames - pos), f); (void)got; }
        for (int i = 0; i < n; i++) for (int c = 0; c < 2; c++) { const uint8_t* p = &raw[(size_t)(i * a.ch + min(c, a.ch - 1)) * B]; float v;
            if (a.flt) memcpy(&v, p, 4); else if (B == 1) v = (p[0] - 128) / 128.f; else { uint32_t u = 0; for (int k = 0; k < B; k++) u |= (uint32_t)p[k] << (8 * (4 - B + k)); v = (float)((int32_t)u / 2147483648.0); }
            out[i * 2 + c] = v; }
    }
};
struct Player {                                             // both sources are read in step, so switching never moves the position
    std::unique_ptr<Reader> src[2]; HWND notify = 0; std::atomic<int> want{ 1 }; std::atomic<bool> playing{ false }, quit{ false }; std::atomic<int64_t> pos{ 0 }, seek{ -1 }; std::thread th; HANDLE ev = 0; std::atomic<bool> failed{ false };
    void run() {
        const int BUF = 4; int rate = src[1]->a.rate, N = rate / 25; WAVEFORMATEX w{}; w.wFormatTag = WAVE_FORMAT_IEEE_FLOAT; w.nChannels = 2; w.nSamplesPerSec = (DWORD)rate; w.wBitsPerSample = 32; w.nBlockAlign = 8; w.nAvgBytesPerSec = (DWORD)rate * 8;
        HWAVEOUT o = 0; HANDLE done = CreateEventW(0, FALSE, FALSE, 0); if (waveOutOpen(&o, WAVE_MAPPER, &w, (DWORD_PTR)done, 0, CALLBACK_EVENT)) { failed = true; playing = false; CloseHandle(done); PostMessageW(notify, WmStopped, 0, 0); return; }
        vector<float> b[BUF], t(N * 2); WAVEHDR h[BUF]{}; for (int i = 0; i < BUF; i++) { b[i].resize(N * 2); h[i].lpData = (LPSTR)b[i].data(); h[i].dwBufferLength = (DWORD)N * 8; waveOutPrepareHeader(o, &h[i], sizeof h[i]); h[i].dwFlags |= WHDR_DONE; }
        int cur = want; int64_t p = pos; const int64_t len = (int64_t)src[1]->a.frames;
        while (!quit && playing && p < len) {
            int64_t sk = seek.exchange(-1); if (sk >= 0) p = sk;
            for (int i = 0; i < BUF && p < len; i++) if (h[i].dwFlags & WHDR_DONE) { int w2 = want; src[cur]->read((uint64_t)p, N, b[i].data());
                if (w2 != cur) { src[w2]->read((uint64_t)p, N, t.data()); int X = min(N, rate / 100); for (int k = 0; k < N; k++) { float g = k < X ? (float)k / X : 1.f; for (int c = 0; c < 2; c++) b[i][k * 2 + c] = b[i][k * 2 + c] * (1 - g) + t[k * 2 + c] * g; } cur = w2; }
                h[i].dwFlags &= ~WHDR_DONE; waveOutWrite(o, &h[i], sizeof h[i]); p += N; pos = min(p, len); }
            WaitForSingleObject(done, 100); }
        bool end = p >= len; if (end) { for (int t2 = 0; t2 < 30 && !quit; t2++) { bool all = true; for (auto& x : h) all &= (x.dwFlags & WHDR_DONE) != 0; if (all) break; Sleep(20); } pos = 0; }
        waveOutReset(o); for (auto& x : h) waveOutUnprepareHeader(o, &x, sizeof x); waveOutClose(o); CloseHandle(done); playing = false; PostMessageW(notify, WmStopped, 0, 0);
    }
    void stop() { playing = false; quit = true; if (th.joinable()) th.join(); quit = false; }
    void play() { stop(); failed = false; playing = true; th = std::thread([this] { run(); }); }
};

static struct Listen {
    HWND h = 0, owner = 0, play = 0, seek = 0, a = 0, b = 0, x = 0, blind = 0, sayA = 0, sayB = 0; Ui u; Player p; wstring orig, comp, temp, origWav, origTemp, error, prepError; HANDLE cancel = 0; std::thread prep; bool ready = false, pair = false, test = false;
    int source = 1, hidden = 0, right = 0, total = 0, prepPct = 0; std::wstring last; RECT name{}, time{}, cardR{}, headR{}, bodyR{}; std::mt19937 rng{ std::random_device{}() };
} L;

static double guessChance(int k, int n) { double s = 0; for (int i = k; i <= n; i++) s += exp(lgamma(n + 1.0) - lgamma(i + 1.0) - lgamma(n - i + 1.0) - n * log(2.0)); return min(s, 1.0); }
static void choose(int s) { if (s == 2 && !L.test) return; if (!L.pair) return; L.source = s; L.p.want = s == 2 ? L.hidden : s; selectButton(L.a, s == 0); selectButton(L.b, s == 1); selectButton(L.x, s == 2); }
static void playText() { SetWindowTextW(L.play, L.p.playing ? L"Pause" : L"Play"); InvalidateRect(L.play, 0, FALSE); }
static void toggle() { if (!L.ready) return; if (L.p.playing) L.p.stop(); else L.p.play(); playText(); }
static void arrange() {
    const Ui& u = L.u; RECT c; GetClientRect(L.h, &c); int M = u.px(20), W = c.right, bh = u.px(34), y = u.px(14); auto put = [](HWND h, int x, int y, int w, int hh) { SetWindowPos(h, 0, x, y, w, hh, SWP_NOZORDER | SWP_NOACTIVATE); };
    L.name = { M, y, W - M, y + u.px(24) }; y += u.px(34); put(L.play, M, y, u.px(88), bh); L.time = { W - M - u.px(104), y, W - M, y + bh }; put(L.seek, M + u.px(96), y + (bh - u.px(26)) / 2, W - 2 * M - u.px(96) - u.px(108), u.px(26)); y += bh + u.px(12);
    int bw = u.px(150); put(L.a, M, y, bw, bh); put(L.b, M + bw + u.px(8), y, bw, bh); put(L.x, M + 2 * (bw + u.px(8)), y, bw, bh); y += bh + u.px(16);
    L.cardR = { M, y, W - M, c.bottom - M }; int x = M + u.px(16); L.headR = { x, y + u.px(12), W - M - u.px(16), y + u.px(34) }; L.bodyR = { x, y + u.px(36), W - M - u.px(16), y + u.px(78) }; int by = c.bottom - M - u.px(14) - bh;
    put(L.sayA, x, by, u.px(140), bh); put(L.sayB, x + u.px(148), by, u.px(160), bh); if (L.test) put(L.blind, W - M - u.px(16) - u.px(110), by, u.px(110), bh); else put(L.blind, x, by, u.px(140), bh);
}
static void sync() {
    bool r = L.ready; EnableWindow(L.play, r); EnableWindow(L.seek, r); for (HWND b : { L.a, L.b, L.blind }) { EnableWindow(b, r); ShowWindow(b, L.pair ? SW_SHOWNA : SW_HIDE); }
    for (HWND b : { L.x, L.sayA, L.sayB }) ShowWindow(b, L.pair && L.test ? SW_SHOWNA : SW_HIDE); SetWindowTextW(L.blind, L.test ? L"End test" : L"Start blind test"); arrange(); InvalidateRect(L.h, 0, FALSE);
}
static void newTrial() { L.hidden = (int)(L.rng() & 1); if (L.source == 2) L.p.want = L.hidden; }
static void answer(int s) { if (!L.test) return; bool ok = s == L.hidden; L.total++; L.right += ok; L.last = ok ? L"Correct. " : L"Wrong. "; newTrial(); choose(2); InvalidateRect(L.h, 0, FALSE); }
static void startTest() { L.test = !L.test; if (L.test) { L.right = L.total = 0; L.last.clear(); newTrial(); choose(2); } else if (L.source == 2) choose(1); sync(); if (L.test) SetFocus(L.x); }
static void paintL(HDC out) {
    RECT c; GetClientRect(L.h, &c); HDC dc = CreateCompatibleDC(out); HBITMAP bm = CreateCompatibleBitmap(out, c.right, c.bottom); HGDIOBJ ob = SelectObject(dc, bm); FillRect(dc, &c, T.bgBrush); const Ui& u = L.u; const UINT S = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    text(dc, u.bold, T.text, L.name, baseName(L.pair ? L.orig : L.comp), S);
    if (L.ready) { double r = L.p.src[1]->a.rate; text(dc, u.body, T.dim, L.time, timeText((double)L.p.pos / r) + L" / " + timeText(L.p.src[1]->a.seconds()), DT_SINGLELINE | DT_VCENTER | DT_RIGHT); }
    roundRect(dc, L.cardR, u.px(7), T.card, T.line); wstring h, b;
    if (!L.error.empty()) { h = L"This file cannot be played"; b = L.error; } else if (!L.ready) { h = L"Getting ready"; wchar_t t[64]; swprintf(t, 64, L"Decompressing: %d%%", L.prepPct); b = t; }
    else if (!L.pair) { h = L"Playing the compressed file"; b = L"To compare with the original, compress an audio file in the main window, then choose Listen and compare."; }
    else if (!L.test) { h = L"Can you hear the difference?"; b = L"In a blind test, X is secretly the original or the compressed version. Listen to all three, then say which one X is."; }
    else { wchar_t t[200]; h = L"Which one is X?"; if (!L.total) b = L"Switch between the three buttons as often as you like, then answer. Try at least 10 rounds."; else { swprintf(t, 200, L"%d of %d correct. Someone guessing would do this well %.0f%% of the time.", L.right, L.total, guessChance(L.right, L.total) * 100); b = L.last + t; } }
    text(dc, u.bold, L.error.empty() ? T.text : T.bad, L.headR, h, S); text(dc, u.body, T.dim, L.bodyR, b, DT_WORDBREAK);
    BitBlt(out, 0, 0, c.right, c.bottom, dc, 0, 0, SRCCOPY); SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc);
}
static LRESULT CALLBACK procL(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: L.h = h; L.u.set(GetDpiForWindow(h)); L.play = makeButton(h, IdPlay, L"Play", BtnPrimary); L.seek = makeSlider(h, IdSeek, 10000, L"Position", false); L.a = makeButton(h, IdA, L"Original", BtnSegment); L.b = makeButton(h, IdB, L"Compressed", BtnSegment); L.x = makeButton(h, IdX, L"X (mystery)", BtnSegment);
        L.sayA = makeButton(h, IdSayA, L"X is the original", BtnNormal); L.sayB = makeButton(h, IdSayB, L"X is compressed", BtnNormal); L.blind = makeButton(h, IdBlind, L"Start blind test", BtnNormal); themeWindow(h); return 0;
    case WM_DPICHANGED: { L.u.set(HIWORD(w)); auto* r = (RECT*)l; SetWindowPos(h, 0, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE); arrange(); InvalidateRect(h, 0, FALSE); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT p; BeginPaint(h, &p); paintL(p.hdc); EndPaint(h, &p); return 0; }
    case WM_DRAWITEM: { auto* d = (DRAWITEMSTRUCT*)l; drawButton(d, L.u, d->CtlID >= IdBlind ? T.card : T.bg); return TRUE; }
    case WM_CTLCOLORSTATIC: return (LRESULT)T.bgBrush;
    case WM_SETTINGCHANGE: themeWindow(h); return 0;
    case WM_HSCROLL: if (L.ready) { int64_t q = (int64_t)(SendMessageW(L.seek, TBM_GETPOS, 0, 0) / 10000.0 * (double)L.p.src[1]->a.frames); if (L.p.playing) L.p.seek = q; L.p.pos = q; InvalidateRect(h, &L.time, FALSE); } return 0;
    case WM_TIMER: if (L.ready && L.p.playing && GetCapture() != L.seek) { SendMessageW(L.seek, TBM_SETPOS, TRUE, (LPARAM)((double)L.p.pos / (double)L.p.src[1]->a.frames * 10000)); InvalidateRect(h, &L.time, FALSE); } return 0;
    case WmPrep: L.prepPct = (int)w; InvalidateRect(h, &L.cardR, FALSE); return 0;
    case WmReady: { if (L.prep.joinable()) L.prep.join(); L.error = L.prepError; if (L.error.empty()) { for (auto& s : L.p.src) s = std::make_unique<Reader>(); bool ok = L.p.src[1]->open(L.temp) && (!L.pair || L.p.src[0]->open(L.origWav)); if (ok && L.pair && L.p.src[0]->a.rate != L.p.src[1]->a.rate) ok = false; if (ok) L.ready = true; else L.error = L"The file could not be opened. It may have been moved or changed."; }
        sync(); if (L.ready) { choose(1); SetTimer(h, 1, 100, 0); SetFocus(L.play); } return 0; }
    case WmStopped: if (!L.p.playing) { playText(); if (L.p.failed) { L.error = L"Windows could not open a sound output device."; InvalidateRect(h, 0, FALSE); } else if (L.ready && L.p.pos == 0) { SendMessageW(L.seek, TBM_SETPOS, TRUE, 0); InvalidateRect(h, &L.time, FALSE); } } return 0;
    case WM_COMMAND: if (HIWORD(w) == BN_CLICKED) switch (LOWORD(w)) { case IdPlay: toggle(); break; case IdA: choose(0); break; case IdB: choose(1); break; case IdX: choose(2); break; case IdBlind: startTest(); break; case IdSayA: answer(0); break; case IdSayB: answer(1); break; } return 0;
    case WM_CLOSE: EnableWindow(L.owner, TRUE); DestroyWindow(h); return 0;
    case WM_DESTROY: L.p.stop(); if (L.cancel) SetEvent(L.cancel); if (L.prep.joinable()) L.prep.join(); for (auto& s : L.p.src) s.reset(); for (wstring* t : { &L.temp, &L.origTemp }) if (!t->empty()) { DeleteFileW(t->c_str()); t->clear(); } if (L.cancel) CloseHandle(L.cancel); L.cancel = 0; L.h = 0; L.u.free(); return 0; }
    return DefWindowProcW(h, m, w, l);
}
void closeListen() { if (L.h) DestroyWindow(L.h); }
bool listenKey(MSG* m) {
    if (!L.h || (m->hwnd != L.h && !IsChild(L.h, m->hwnd))) return false;
    if (m->message == WM_KEYDOWN && !(m->lParam & (1 << 30))) switch (m->wParam) { case VK_SPACE: if (GetFocus() == L.sayA || GetFocus() == L.sayB || GetFocus() == L.blind) break; toggle(); return true; case '1': choose(0); return true; case '2': choose(1); return true; case '3': choose(2); return true; case VK_ESCAPE: SendMessageW(L.h, WM_CLOSE, 0, 0); return true; }
    return IsDialogMessageW(L.h, m) != 0;
}
void openListen(HWND owner, const wstring& original, const wstring& compressed) {
    closeListen(); static bool reg = false; if (!reg) { WNDCLASSEXW c{}; c.cbSize = sizeof c; c.lpfnWndProc = procL; c.hInstance = gInst; c.hCursor = LoadCursor(0, IDC_ARROW); c.lpszClassName = L"VracListen"; c.hIcon = LoadIconW(gInst, MAKEINTRESOURCEW(1)); RegisterClassExW(&c); reg = true; }
    L.owner = owner; L.orig = original; L.comp = compressed; L.pair = !original.empty(); L.ready = L.test = false; L.error.clear(); L.prepError.clear(); L.prepPct = 0; L.source = 1; L.p.pos = 0; L.p.seek = -1; L.p.want = 1; L.cancel = CreateEventW(0, TRUE, 0, 0);
    L.temp = tempFile(); L.origWav = original; if (L.pair && !readInfo(original).ok) L.origWav = L.origTemp = tempFile();
    int d = GetDpiForWindow(owner); RECT r{ 0, 0, MulDiv(560, d, 96), MulDiv(330, d, 96) }; DWORD st = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN; AdjustWindowRectExForDpi(&r, st, FALSE, 0, d); RECT o; GetWindowRect(owner, &o); int W = r.right - r.left, H = r.bottom - r.top;
    HWND h = CreateWindowExW(0, L"VracListen", L"Listen and compare", st, (o.left + o.right - W) / 2, (o.top + o.bottom - H) / 2, W, H, owner, 0, gInst, 0); sync(); ShowWindow(h, SW_SHOW);
    L.prep = std::thread([h] {
        struct C { HWND h; double base, span; } c{ h, 0, 1 }; auto tell = [](void* p, double f) { auto* q = (C*)p; PostMessageW(q->h, WmPrep, (WPARAM)((q->base + q->span * f) * 100), 0); }; EngineResult e; e.ok = true;
        if (!L.origTemp.empty()) { c.span = .2; e = runImport(L.orig, L.origTemp, tell, &c, L.cancel); c = { h, .2, .8 }; }
        if (e.ok) e = runEngine({ L"-d", L.comp, L.temp }, tell, &c, L.cancel); if (!e.ok) L.prepError = e.error; PostMessageW(h, WmReady, 0, 0); });
}
