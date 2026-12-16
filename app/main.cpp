// VRAC Studio - main window: file queue, settings, batch runner
#include "app.h"
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <objidl.h>
using std::min; using std::max;
#include <gdiplus.h>
using std::wstring; using std::vector;
extern "C" int vracMain(int argc, char** argv);

HINSTANCE gInst;
enum { IdAdd = 100, IdRemove, IdClear, IdListen, IdMode0, IdMode1, IdMode2, IdMode3, IdSlider, IdValue, IdBrowse, IdSame, IdStart, IdList, IdShow, IdRetry };
enum { WmProgress = WM_APP + 1, WmDone, WmProbed };
enum Mode { Ratio, BitRate, Quality, Lossless };
enum State { Waiting, Running, Done, Failed, Cancelled, Probing };

struct Item { int id; wstring path, out; AudioInfo info; State st = Waiting; double frac = 0; EngineResult res; };
struct Settings { int mode = Ratio; double val[3] = { 11, 128, -6 }; wstring folder; };

static struct App {
    HWND h = 0, list = 0, mode[4]{}, slider = 0, value = 0, start = 0, add = 0, remove = 0, clear = 0, listen = 0, browse = 0, same = 0;
    Ui u; vector<std::unique_ptr<Item>> items; int nextId = 1; Settings s, runS; bool running = false, setting = false, valueOk = true; int active = 0; wstring notice;
    HANDLE cancel = 0; ITaskbarList3* bar = 0; RECT setCard{}, listCard{}, valueBox{}, outText{}, foot{}, desc{}, unit{}, modeLabel{};
} A;

// ---------------------------------------------------------------- helpers
wstring baseName(const wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == wstring::npos ? p : p.substr(i + 1); }
static wstring dirName(const wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == wstring::npos ? L"." : p.substr(0, i); }
static wstring stem(const wstring& p) { wstring b = baseName(p); size_t i = b.find_last_of(L'.'); return i == wstring::npos || i == 0 ? b : b.substr(0, i); }
static wstring ext(const wstring& p) { wstring b = baseName(p); size_t i = b.find_last_of(L'.'); if (i == wstring::npos) return L""; b = b.substr(i); for (auto& c : b) c = (wchar_t)towlower(c); return b; }
static wstring fmt(const wchar_t* f, ...) { wchar_t b[1024]; va_list a; va_start(a, f); _vsnwprintf(b, 1023, f, a); b[1023] = 0; va_end(a); return b; }
static wstring num(double v) { wstring s = fmt(L"%.2f", v); while (s.back() == L'0') s.pop_back(); if (s.back() == L'.') s.pop_back(); return s; }
static wstring sizeText(double b) { return b < 1e6 ? fmt(L"%.0f KB", max(b / 1e3, b > 0 ? 1.0 : 0.0)) : b < 1e9 ? fmt(L"%.1f MB", b / 1e6) : fmt(L"%.2f GB", b / 1e9); }
wstring timeText(double s) { int t = (int)(s + .5); return t >= 3600 ? fmt(L"%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60) : fmt(L"%d:%02d", t / 60, t % 60); }
static bool exists(const wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static wstring utf16(const std::string& s) { int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), 0, 0); wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n); return w; }

AudioInfo readInfo(const wstring& path) {
    AudioInfo a; FILE* f = _wfopen(path.c_str(), L"rb"); if (!f) return a;
    auto u = [](const uint8_t* p, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v |= (uint64_t)p[i] << (8 * i); return v; };
    _fseeki64(f, 0, SEEK_END); uint64_t len = (uint64_t)_ftelli64(f); _fseeki64(f, 0, SEEK_SET); a.fileBytes = len; uint8_t b[40];
    if (fread(b, 1, 12, f) == 12) {
        if (!memcmp(b, "VRAC", 4) && fread(b + 12, 1, 28, f) == 28) {
            a.isVrac = true; a.lossless = b[5] == 1; a.ch = b[6] & 15; a.flt = (b[6] >> 4) != 0; a.bits = b[7]; a.rate = (int)u(b + 8, 4); a.frames = u(b + 12, 8);
            a.pcmBytes = a.frames * a.ch * a.bits / 8; a.ok = b[4] == 1 && a.ch >= 1 && a.ch <= 2 && a.rate > 0;
        } else if (!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) {
            uint64_t p = 12; int tag = 0;
            while (p + 8 <= len) { uint8_t c[8]; _fseeki64(f, (int64_t)p, SEEK_SET); if (fread(c, 1, 8, f) != 8) break; uint64_t sz = u(c + 4, 4);
                if (!memcmp(c, "fmt ", 4) && sz >= 16) { uint8_t d[26]{}; size_t got = fread(d, 1, (size_t)min<uint64_t>(sz, 26), f); if (got >= 16) { tag = (int)u(d, 2); a.ch = (int)u(d + 2, 2); a.rate = (int)u(d + 4, 4); a.bits = (int)u(d + 14, 2); if (tag == 0xFFFE && got == 26) tag = (int)u(d + 24, 2); } }
                if (!memcmp(c, "data", 4)) { a.dataOff = p + 8; uint64_t n = min(sz, len - a.dataOff); a.flt = tag == 3; bool sup = (tag == 1 && (a.bits == 8 || a.bits == 16 || a.bits == 24 || a.bits == 32)) || (tag == 3 && a.bits == 32);
                    if (sup && a.ch >= 1 && a.ch <= 2 && a.rate >= 8000 && a.rate <= 768000) { a.frames = n / (a.ch * a.bits / 8); a.pcmBytes = a.frames * a.ch * a.bits / 8; a.ok = a.frames > 0; } break; }
                p += 8 + sz + (sz & 1); }
        }
    }
    fclose(f); return a;
}

// ---------------------------------------------------------------- engine process
static wstring quote(const wstring& a) {            // Windows command-line quoting rules
    wstring r = L"\""; int bs = 0;
    for (wchar_t c : a) { if (c == L'\\') { bs++; continue; } if (c == L'"') r.append(bs * 2 + 1, L'\\'); else r.append(bs, L'\\'); bs = 0; r += c; }
    r.append(bs * 2, L'\\'); return r + L"\"";
}
static EngineResult runChild(const wchar_t* mode, const vector<wstring>& args, ProgressFn fn, void* ctx, HANDLE cancelEvent) {
    static std::mutex lock; static HANDLE job = [] { HANDLE j = CreateJobObjectW(0, 0); JOBOBJECT_EXTENDED_LIMIT_INFORMATION l{}; l.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(j, JobObjectExtendedLimitInformation, &l, sizeof l); return j; }();
    EngineResult r; wchar_t self[4096]; GetModuleFileNameW(0, self, 4096); wstring cmd = quote(self) + L" " + mode; for (auto& a : args) cmd += L" " + quote(a);
    HANDLE rd = 0, wr = 0; PROCESS_INFORMATION pi{}; 
    {   // one at a time, so no other child inherits this pipe's write end
        std::lock_guard<std::mutex> g(lock); SECURITY_ATTRIBUTES sa{ sizeof sa, 0, TRUE };
        if (!CreatePipe(&rd, &wr, &sa, 0)) { r.error = L"Could not start the codec"; return r; } SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{}; si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = si.hStdError = wr;
        BOOL ok = CreateProcessW(self, &cmd[0], 0, 0, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED, 0, 0, &si, &pi); CloseHandle(wr);
        if (!ok) { CloseHandle(rd); r.error = L"Could not start the codec"; return r; }
        AssignProcessToJobObject(job, pi.hProcess); ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    }
    // a second thread watches for cancel, so reading the pipe can simply block
    HANDLE finished = CreateEventW(0, TRUE, 0, 0);
    std::thread watch([&] { HANDLE w[2] = { finished, cancelEvent }; if (WaitForMultipleObjects(cancelEvent ? 2 : 1, w, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) TerminateProcess(pi.hProcess, 99); });
    std::string buf, err; char tmp[512]; DWORD n;
    while (ReadFile(rd, tmp, sizeof tmp, &n, 0) && n) { buf.append(tmp, n); size_t e;
        while ((e = buf.find('\n')) != std::string::npos) { std::string ln = buf.substr(0, e); buf.erase(0, e + 1); if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            if (ln.compare(0, 3, "@p ") == 0) { if (fn) fn(ctx, atof(ln.c_str() + 3)); }
            else if (ln.compare(0, 3, "@r ") == 0) { char m[16]{}; sscanf(ln.c_str() + 3, "%15s %lf %lf %lf", m, &r.in, &r.out, &r.noise); r.lossless = !strcmp(m, "lossless"); }
            else if (ln.compare(0, 3, "@s ") == 0) { char k[16]{}; int lossy = 0; double fr = 0; AudioInfo& a = r.info; if (sscanf(ln.c_str() + 3, "%15s %d %d %d %d %lf", k, &lossy, &a.rate, &a.ch, &a.bits, &fr) == 6) { a.kind = utf16(k); a.lossy = lossy != 0; a.foreign = a.ok = true; a.frames = (uint64_t)fr; a.pcmBytes = a.frames * a.ch * a.bits / 8; } }
            else if (ln.compare(0, 6, "vrac: ") == 0) err = ln.substr(6); } }
    WaitForSingleObject(pi.hProcess, INFINITE); DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); SetEvent(finished); watch.join();
    CloseHandle(finished); CloseHandle(pi.hProcess); CloseHandle(rd); r.ok = code == 0;
    if (!r.ok) { r.error = err.empty() ? L"The codec stopped unexpectedly" : utf16(err); r.error[0] = (wchar_t)towupper(r.error[0]); }
    return r;
}

EngineResult runEngine(const vector<wstring>& a, ProgressFn fn, void* ctx, HANDLE c) { return runChild(L"--engine --progress", a, fn, ctx, c); }
EngineResult runImport(const wstring& src, const wstring& wav, ProgressFn fn, void* ctx, HANDLE c) { return runChild(L"--import", { src, wav }, fn, ctx, c); }
wstring tempFile() { wchar_t d[MAX_PATH + 1], f[MAX_PATH + 1]; GetTempPathW(MAX_PATH, d); return GetTempFileNameW(d, L"vra", 0, f) ? f : L""; }

// ---------------------------------------------------------------- settings
static const double LO[3] = { 1.5, 16, -20 }, HI[3] = { 100, 500, 10 };
static int toSlider(int m, double v) { v = min(max(v, LO[m]), HI[m]); return (int)(1000 * (m == Quality ? (v - LO[m]) / (HI[m] - LO[m]) : log(v / LO[m]) / log(HI[m] / LO[m])) + .5); }
static double fromSlider(int m, int p) { double t = p / 1000.0; if (m == Quality) return floor(LO[m] + t * (HI[m] - LO[m]) + .5);
    double v = LO[m] * pow(HI[m] / LO[m], t); return m == BitRate ? floor(v + .5) : v < 10 ? floor(v * 10 + .5) / 10 : floor(v + .5); }
static const wchar_t* KEY = L"Software\\VRAC Studio";
static void loadSettings() {
    DWORD m = 0, n = sizeof m; if (!RegGetValueW(HKEY_CURRENT_USER, KEY, L"Mode", RRF_RT_REG_DWORD, 0, &m, &n) && m < 4) A.s.mode = (int)m;
    for (int i = 0; i < 3; i++) { wchar_t b[64]; n = sizeof b; if (!RegGetValueW(HKEY_CURRENT_USER, KEY, fmt(L"Value%d", i).c_str(), RRF_RT_REG_SZ, 0, b, &n)) { double v = _wtof(b); if (v >= LO[i] && v <= HI[i]) A.s.val[i] = v; } }
    wchar_t f[4096]; n = sizeof f; if (!RegGetValueW(HKEY_CURRENT_USER, KEY, L"Folder", RRF_RT_REG_SZ, 0, f, &n) && (!*f || exists(f))) A.s.folder = f;
}
static void saveSettings() {
    HKEY k; if (RegCreateKeyExW(HKEY_CURRENT_USER, KEY, 0, 0, 0, KEY_WRITE, 0, &k, 0)) return; DWORD m = (DWORD)A.s.mode; RegSetValueExW(k, L"Mode", 0, REG_DWORD, (BYTE*)&m, sizeof m);
    for (int i = 0; i < 3; i++) { wstring v = num(A.s.val[i]); RegSetValueExW(k, fmt(L"Value%d", i).c_str(), 0, REG_SZ, (const BYTE*)v.c_str(), DWORD(v.size() + 1) * 2); }
    RegSetValueExW(k, L"Folder", 0, REG_SZ, (const BYTE*)A.s.folder.c_str(), DWORD(A.s.folder.size() + 1) * 2); RegCloseKey(k);
}

// ---------------------------------------------------------------- texts derived from state
static Item* byId(int id) { for (auto& i : A.items) if (i->id == id) return i.get(); return 0; }
static int indexOf(const Item* it) { for (size_t i = 0; i < A.items.size(); i++) if (A.items[i].get() == it) return (int)i; return -1; }
static Item* focused() { int i = ListView_GetNextItem(A.list, -1, LVNI_SELECTED); return i < 0 ? 0 : A.items[i].get(); }
static int count(State s) { int n = 0; for (auto& i : A.items) n += i->st == s; return n; }
static int sourceRate(const AudioInfo& a) { return (int)(a.fileBytes * 8 / max(a.seconds(), .01) / 1000 + .5); }
static wstring formatText(const AudioInfo& a) { if (!a.ok) return L""; if (a.lossy) return a.kind + fmt(L", %d kbit/s", sourceRate(a)); if (a.foreign) return a.kind + fmt(L", %s kHz, %d-bit", num(a.rate / 1000.0).c_str(), a.bits); return fmt(L"%s kHz, %d-bit%s%s", num(a.rate / 1000.0).c_str(), a.bits, a.flt ? L" float" : L"", a.ch == 1 ? L", mono" : L""); }
static wstring statusText(const Item& i) {
    switch (i.st) { case Waiting: return i.info.isVrac ? L"Ready to decompress" : L"Ready to compress"; case Probing: return L"Reading file"; case Running: return fmt(L"%.0f%%", i.frac * 100); case Cancelled: return L"Cancelled"; case Failed: return i.res.error;
    default: return i.info.isVrac ? L"Decompressed" : i.res.lossless ? L"Done, lossless" : L"Done"; } }
static double resultBytes(const Item& i) { return i.st != Done ? 0 : i.info.isVrac ? (double)i.info.pcmBytes : i.res.out; }
static double ratioOf(const Item& i) { return i.info.isVrac ? (double)i.info.pcmBytes / max<double>(1, (double)i.info.fileBytes) : i.st == Done && i.res.out > 0 ? i.res.in / i.res.out : 0; }
static wstring cell(const Item& i, int c) {
    switch (c) { case 0: return baseName(i.path); case 1: return formatText(i.info); case 2: return i.info.ok ? timeText(i.info.seconds()) : L""; case 3: return sizeText((double)i.info.fileBytes);
    case 4: return i.st == Done ? sizeText(resultBytes(i)) : L""; case 5: { double r = ratioOf(i); return r > 0 ? fmt(L"%.1f:1", r) : L""; } default: return statusText(i); } }
static wstring descText() {
    const AudioInfo* a = 0; for (auto& i : A.items) if (!i->info.isVrac && i->info.ok) { a = &i->info; if (i->st == Waiting) break; }
    if (Item* f = focused()) if (!f->info.isVrac && f->info.ok) a = &f->info;
    double pcm = a ? (double)a->rate * a->ch * a->bits / 1000 : 1411.2; wstring what = !a ? L"CD audio" : a->lossy ? a->kind + L" audio" : formatText(*a); double v = A.s.mode < 3 ? A.s.val[A.s.mode] : 0;
    auto hint = [&](double k) -> const wchar_t* { if (a && a->lossy) return L"The source is already compressed, so this loses a little more quality."; return k >= 160 ? L"Noise should stay well below audibility on most music." : k >= 96 ? L"A good everyday setting." : k >= 48 ? L"Careful listeners may notice a difference on some music." : L"Very small files. Expect an audible loss of quality."; };
    if (A.s.mode < 3 && !A.valueOk) return fmt(L"Enter a number from %s to %s.", num(LO[A.s.mode]).c_str(), num(HI[A.s.mode]).c_str());
    if (A.s.mode == Lossless && a && a->lossy) return L"Keeps the " + a->kind + L" sound exactly, but the result will be much larger than the " + a->kind + L" file.";
    if (A.s.mode == Ratio) { double k = pcm / v, eq = k * 2 / (a ? a->ch : 2); wstring s = fmt(L"About %.0f kbit/s for %s. ", k, what.c_str()); return v <= 4 ? s + L"If lossless coding reaches this ratio, you get a lossless file." : s + hint(eq); }
    if (A.s.mode == BitRate) return fmt(L"About %.1f:1 for %s. ", pcm / v, what.c_str()) + hint(v * 2 / (a ? a->ch : 2));
    if (A.s.mode == Quality) return fmt(v < 0 ? L"Keeps coding noise %.0f dB below the level the ear model expects you to hear." : v > 0 ? L"Lets coding noise rise %.0f dB above the level the ear model expects you to hear." : L"Keeps coding noise right at the level the ear model expects you to hear.", fabs(v)) + L" File size varies with the music.";
    return L"Every sample comes back exactly. In tests on 16-bit music, files were about 20 to 60% of their original size.";
}
static wstring footText() {
    if (!A.notice.empty()) return A.notice;
    if (A.running) return fmt(L"%d of %d finished", (int)A.items.size() - count(Waiting) - count(Running) - count(Probing), (int)A.items.size());
    Item* f = focused();
    if (f && f->st == Done && !f->info.isVrac) { wstring s = fmt(L"%s: %.0f kbit/s", baseName(f->out).c_str(), f->res.out * 8 / max(f->info.seconds(), 1e-3) / 1000);
        if (!f->res.lossless) s += fmt(L", noise %.0f dB %s the estimated audible level", fabs(f->res.noise), f->res.noise <= 0 ? L"below" : L"above"); return s; }
    if (f && f->st == Done) return L"Saved as " + f->out;
    if (f && f->st == Failed) return f->res.error;
    double in = 0, est = 0; int n = 0; for (auto& i : A.items) if (i->st == Waiting && !i->info.isVrac) { n++; in += (double)i->info.fileBytes; est += A.s.mode == Ratio ? i->info.pcmBytes / A.s.val[0] : i->info.seconds() * A.s.val[1] * 125; }
    if (n && A.s.mode <= BitRate && A.valueOk) return fmt(L"%s will become about %s", sizeText(in).c_str(), sizeText(est).c_str());
    return L"";
}

// ---------------------------------------------------------------- layout and painting
static void layout() {
    RECT c; GetClientRect(A.h, &c); const Ui& u = A.u; int W = c.right, H = c.bottom, M = u.px(20), bh = u.px(34), g = u.px(8);
    auto put = [](HWND h, int x, int y, int w, int hh) { SetWindowPos(h, 0, x, y, w, hh, SWP_NOZORDER | SWP_NOACTIVATE); };
    int y = u.px(14); put(A.add, M, y, u.px(110), bh); put(A.remove, M + u.px(118), y, u.px(90), bh); put(A.clear, M + u.px(216), y, u.px(90), bh); put(A.listen, W - M - u.px(170), y, u.px(170), bh);
    int fy = H - u.px(14) - bh; put(A.start, W - M - u.px(190), fy, u.px(190), bh); A.foot = { M, fy, W - M - u.px(200), fy + bh };
    int sh = u.px(182), sy = fy - u.px(14) - sh; A.setCard = { M, sy, W - M, sy + sh }; A.listCard = { M, y + bh + u.px(12), W - M, sy - u.px(12) };
    int p = u.px(1) + 2; put(A.list, A.listCard.left + p, A.listCard.top + p, A.listCard.right - A.listCard.left - 2 * p, A.listCard.bottom - A.listCard.top - 2 * p);
    int x = M + u.px(16), cy = sy + u.px(14), sw = u.px(104); A.modeLabel = { x, cy, x + u.px(110), cy + bh };
    for (int i = 0; i < 4; i++) put(A.mode[i], x + u.px(112) + i * (sw + u.px(6)), cy, sw, bh);
    cy += bh + u.px(12); int right = W - M - u.px(16), uw = u.px(64), vw = u.px(72); bool lin = A.s.mode != Lossless;
    put(A.slider, x - u.px(4), cy + (bh - u.px(26)) / 2, right - uw - vw - u.px(14) - x, u.px(26)); A.valueBox = { right - uw - vw, cy, right - uw, cy + bh }; A.unit = { right - uw + g, cy, right, cy + bh };
    int eh = u.px(20); put(A.value, A.valueBox.left + u.px(8), cy + (bh - eh) / 2, vw - u.px(16), eh);
    for (HWND h : { A.slider, A.value }) ShowWindow(h, lin ? SW_SHOWNA : SW_HIDE);
    A.desc = lin ? RECT{ x, cy + bh + u.px(4), right, cy + bh + u.px(26) } : RECT{ x, cy + u.px(6), right, cy + bh };
    cy += bh + u.px(40); int bw = u.px(110), bs = u.px(150); put(A.same, right - bs, cy, bs, bh); put(A.browse, right - bs - g - bw, cy, bw, bh); A.outText = { x, cy, right - bs - bw - 2 * g, cy + bh };
    RECT lr; GetClientRect(A.list, &lr); int w[7] = { 0, u.px(172), u.px(64), u.px(78), u.px(78), u.px(66), u.px(164) }; int rest = lr.right; for (int i = 1; i < 7; i++) rest -= w[i]; w[0] = max(rest, u.px(140));
    for (int i = 0; i < 7; i++) ListView_SetColumnWidth(A.list, i, w[i]);
    InvalidateRect(A.h, 0, FALSE);
}
static void paint(HDC out) {
    RECT c; GetClientRect(A.h, &c); HDC dc = CreateCompatibleDC(out); HBITMAP bm = CreateCompatibleBitmap(out, c.right, c.bottom); HGDIOBJ ob = SelectObject(dc, bm); FillRect(dc, &c, T.bgBrush); const Ui& u = A.u;
    const UINT L1 = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    roundRect(dc, A.listCard, u.px(7), T.card, T.line); roundRect(dc, A.setCard, u.px(7), T.card, T.line);
    if (A.items.empty()) { RECT r = A.listCard; int m = (r.top + r.bottom) / 2; RECT a{ r.left, m - u.px(30), r.right, m }, b{ r.left, m + u.px(4), r.right, m + u.px(28) };
        text(dc, u.title, T.text, a, L"Drop audio files here", DT_CENTER | L1); text(dc, u.body, T.dim, b, L"WAV, FLAC, MP3, AAC, Opus and more are compressed. VRAC files are turned back into WAV.", DT_CENTER | L1); }
    text(dc, u.bold, T.text, A.modeLabel, L"Compress by", L1);
    if (A.s.mode != Lossless) { static const wchar_t* un[] = { L": 1", L"kbit/s", L"dB" }; bool foc = GetFocus() == A.value; roundRect(dc, A.valueBox, u.px(4), T.ctl, !A.valueOk ? T.bad : foc ? T.accent : T.ctlLine); text(dc, u.body, T.text, A.unit, un[A.s.mode], L1); }
    text(dc, u.body, A.valueOk || A.s.mode == Lossless ? T.dim : T.bad, A.desc, descText(), L1);
    wstring o = A.s.folder.empty() ? L"same folder as each file" : A.s.folder; RECT r = A.outText, s = r; s.right = s.left + u.px(64); text(dc, u.bold, T.text, s, L"Save to", L1); r.left = s.right; text(dc, u.body, T.text, r, o, DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS);
    text(dc, u.body, T.dim, A.foot, footText(), L1);
    BitBlt(out, 0, 0, c.right, c.bottom, dc, 0, 0, SRCCOPY); SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc);
}
static void drawRow(NMLVCUSTOMDRAW* cd) {
    int i = (int)cd->nmcd.dwItemSpec; if (i >= (int)A.items.size()) return; const Item& it = *A.items[i]; HDC dc = cd->nmcd.hdc; const Ui& u = A.u; RECT r; ListView_GetItemRect(A.list, i, &r, LVIR_BOUNDS);
    bool sel = ListView_GetItemState(A.list, i, LVIS_SELECTED) != 0; FillRect(dc, &r, T.cardBrush);
    if (sel) { RECT b{ r.left + u.px(4), r.top + u.px(2), r.right - u.px(4), r.bottom - u.px(2) }; roundRect(dc, b, u.px(4), T.sel, T.contrast ? T.accent : T.sel); RECT k{ b.left, b.top + u.px(9), b.left + u.px(3), b.bottom - u.px(9) }; roundRect(dc, k, u.px(1), T.accent, T.accent); }
    int x = r.left;
    for (int c = 0; c < 7; c++) { int w = ListView_GetColumnWidth(A.list, c); RECT q{ x + u.px(12), r.top, x + w - u.px(6), r.bottom }; x += w; COLORREF col = c == 0 || c == 4 || c == 5 ? T.text : T.dim;
        if (c == 6) { if (it.st == Running) { int y = (r.top + r.bottom) / 2; RECT t{ q.left, y - u.px(2), q.right - u.px(44), y + u.px(2) }; roundRect(dc, t, u.px(2), T.line, T.line); t.right = t.left + max<int>(u.px(4), int((t.right - t.left) * it.frac)); roundRect(dc, t, u.px(2), T.accent, T.accent);
                q.left = q.right - u.px(38); } else if (it.st == Done) col = T.ok; else if (it.st == Failed) col = T.bad; }
        text(dc, u.body, col, q, cell(it, c), DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | (c >= 2 && c <= 5 ? DT_RIGHT : 0)); }
}
static LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NOTIFY && ((NMHDR*)l)->code == NM_CUSTOMDRAW && ((NMHDR*)l)->hwndFrom == ListView_GetHeader(h)) {
        auto* cd = (NMCUSTOMDRAW*)l; if (cd->dwDrawStage == CDDS_PREPAINT) { FillRect(cd->hdc, &cd->rc, T.cardBrush); return CDRF_NOTIFYITEMDRAW; }
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) { static const wchar_t* n[] = { L"File", L"Format", L"Length", L"Size", L"Result", L"Ratio", L"Status" }; int c = (int)cd->dwItemSpec; FillRect(cd->hdc, &cd->rc, T.cardBrush);
            RECT r = cd->rc, ln{ r.left, r.bottom - 1, r.right, r.bottom }; HBRUSH b = CreateSolidBrush(T.line); FillRect(cd->hdc, &ln, b); DeleteObject(b); r.left += A.u.px(12); r.right -= A.u.px(6);
            if (c < 7) text(cd->hdc, A.u.small_, T.dim, r, n[c], DT_SINGLELINE | DT_VCENTER | (c >= 2 && c <= 5 ? DT_RIGHT : 0)); return CDRF_SKIPDEFAULT; } }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, listProc, 1);
    return DefSubclassProc(h, m, w, l);
}

// ---------------------------------------------------------------- state changes
static void refresh() {
    bool any = !A.items.empty(); Item* f = focused(); int wait = count(Waiting), again = 0; for (auto& i : A.items) again += i->info.ok && (i->st == Done || i->st == Failed || i->st == Cancelled);
    ShowWindow(A.list, any ? SW_SHOWNA : SW_HIDE); EnableWindow(A.remove, f != 0 && f->st != Running); EnableWindow(A.clear, any && !A.running); EnableWindow(A.listen, f && f->st == Done);
    for (HWND h : A.mode) EnableWindow(h, !A.running); for (HWND h : { A.slider, A.value, A.browse }) EnableWindow(h, !A.running); EnableWindow(A.same, !A.running && !A.s.folder.empty());
    for (int i = 0; i < 4; i++) selectButton(A.mode[i], i == A.s.mode);
    int nc = 0, nd = 0; for (auto& i : A.items) if (i->st == Waiting) (i->info.isVrac ? nd : nc)++;
    wstring s = A.running ? L"Cancel" : wait ? (nc && nd ? fmt(L"Process %d files", wait) : fmt(wait == 1 ? L"%s 1 file" : L"%s %d files", nd ? L"Decompress" : L"Compress", wait)) : again ? L"Run again" : L"Compress";
    wchar_t old[64]; GetWindowTextW(A.start, old, 64); if (s != old) SetWindowTextW(A.start, s.c_str());
    EnableWindow(A.start, A.running || (wait + again && (A.valueOk || A.s.mode == Lossless))); InvalidateRect(A.start, 0, FALSE); InvalidateRect(A.h, 0, FALSE);
}
static void updateRow(const Item* it) { int i = indexOf(it); if (i < 0) return; for (int c = 0; c < 7; c++) { wstring s = cell(*it, c); ListView_SetItemText(A.list, i, c, &s[0]); } ListView_RedrawItems(A.list, i, i); }
static void setMode(int m) { A.s.mode = m; A.valueOk = true; A.setting = true; if (m < 3) { SendMessageW(A.slider, TBM_SETPOS, TRUE, toSlider(m, A.s.val[m])); SetWindowTextW(A.value, num(A.s.val[m]).c_str()); } A.setting = false; layout(); refresh(); }

static bool audioExt(const wstring& x) { static const wchar_t* e[] = { L".wav", L".wave", L".flac", L".mp3", L".m4a", L".aac", L".opus", L".ogg", L".oga", L".aif", L".aiff", L".aifc", L".wma" }; for (auto* k : e) if (x == k) return true; return false; }
static void probe(vector<std::pair<int, wstring>> v) {      // reads formats and lengths without holding up the window
    std::thread([v] { for (auto& p : v) { auto* r = new EngineResult(runChild(L"--probe", { p.second }, 0, 0, 0)); if (r->ok && !r->info.ok) { r->ok = false; r->error = L"This file could not be read"; } PostMessageW(A.h, WmProbed, p.first, (LPARAM)r); } }).detach();
}
static void addFiles(const vector<wstring>& in) {
    vector<std::pair<int, wstring>> later;
    vector<wstring> v; int skipped = 0, dup = 0, unsupported = 0; A.notice.clear();
    for (auto& p : in) { DWORD a = GetFileAttributesW(p.c_str()); if (a == INVALID_FILE_ATTRIBUTES) { skipped++; continue; }
        if (a & FILE_ATTRIBUTE_DIRECTORY) { std::error_code ec; vector<wstring> sub; for (std::filesystem::recursive_directory_iterator i(p, std::filesystem::directory_options::skip_permission_denied, ec), e; !ec && i != e; i.increment(ec)) { wstring q = i->path().wstring(), x = ext(q); std::error_code e2; if (i->is_regular_file(e2) && audioExt(x)) sub.push_back(q); } std::sort(sub.begin(), sub.end()); v.insert(v.end(), sub.begin(), sub.end()); }
        else v.push_back(p); }
    for (auto& p : v) { bool d = false; for (auto& i : A.items) d |= !lstrcmpiW(i->path.c_str(), p.c_str()); if (d) { dup++; continue; } AudioInfo a = readInfo(p); bool look = !a.ok && (audioExt(ext(p)) || ext(p) == L".mp4"); if (!a.ok && !look) { unsupported++; continue; }
        auto it = std::make_unique<Item>(); it->id = A.nextId++; it->path = p; it->info = a; if (look) { it->info = {}; it->info.fileBytes = a.fileBytes; it->st = Probing; later.push_back({ it->id, p }); } LVITEMW li{}; li.mask = LVIF_TEXT; li.iItem = (int)A.items.size(); li.pszText = (LPWSTR)L""; A.items.push_back(std::move(it)); ListView_InsertItem(A.list, &li); updateRow(A.items.back().get()); }
    if (!later.empty()) probe(later);
    if (!A.items.empty() && !focused()) ListView_SetItemState(A.list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    if (unsupported + skipped) A.notice = fmt(unsupported + skipped == 1 ? L"%d file was skipped. Add WAV, FLAC, MP3, AAC, Opus, Ogg, AIFF, WMA or VRAC files." : L"%d files were skipped. Add WAV, FLAC, MP3, AAC, Opus, Ogg, AIFF, WMA or VRAC files.", unsupported + skipped);
    else if (dup) A.notice = dup == 1 ? L"That file is already in the list." : fmt(L"%d files are already in the list.", dup);
    else if (v.empty()) A.notice = L"No audio files were found in that folder.";
    layout(); refresh();
}
static void removeSelected() { for (int i = (int)A.items.size() - 1; i >= 0; i--) if ((ListView_GetItemState(A.list, i, LVIS_SELECTED) & LVIS_SELECTED) && A.items[i]->st != Running) { A.items.erase(A.items.begin() + i); ListView_DeleteItem(A.list, i); } A.notice.clear(); refresh(); }

static wstring outputFor(const Item& it) {                 // never overwrites a file this item did not make itself
    wstring dir = A.runS.folder.empty() ? dirName(it.path) : A.runS.folder, b = dir + (dir.back() == L'\\' ? L"" : L"\\") + stem(it.path), x = it.info.isVrac ? L".wav" : L".vrac";
    auto taken = [&](const wstring& p) { if (!it.out.empty() && !lstrcmpiW(p.c_str(), it.out.c_str())) return false; if (exists(p)) return true; for (auto& o : A.items) if (o.get() != &it && !lstrcmpiW(o->out.c_str(), p.c_str())) return true; return false; };
    wstring p = b + x; for (int n = 2; taken(p); n++) p = b + fmt(L" (%d)", n) + x; return p;
}
struct Job { int id; vector<wstring> args; wstring src, part, out; bool foreign; HANDLE cancel; EngineResult res; };
static void startNext();
static void launch(Item& it) {
    it.out = outputFor(it); it.st = Running; it.frac = 0; A.active++; updateRow(&it); auto* j = new Job{ it.id, {}, it.path, it.out + L".part", it.out, it.info.foreign, A.cancel, {} };
    if (it.info.isVrac) j->args = { L"-d" }; else if (A.runS.mode == Lossless) j->args = { L"-l" }; else { static const wchar_t* o[] = { L"-r", L"-b", L"-q" }; j->args = { o[A.runS.mode], num(A.runS.val[A.runS.mode]) }; }
    std::thread([j] {
        struct C { int id; double base, span; } c{ j->id, 0, 1 }; auto tell = [](void* p, double f) { auto* q = (C*)p; PostMessageW(A.h, WmProgress, q->id, (LPARAM)((q->base + q->span * f) * 10000)); };
        wstring wav = j->src, temp; j->res.ok = true;
        if (j->foreign) { wav = temp = tempFile(); c.span = .1; j->res = runImport(j->src, temp, tell, &c, j->cancel); c = { j->id, .1, .9 }; }
        if (j->res.ok) { j->args.push_back(wav); j->args.push_back(j->part); j->res = runEngine(j->args, tell, &c, j->cancel); }
        if (!temp.empty()) DeleteFileW(temp.c_str());
        if (j->res.ok && !MoveFileExW(j->part.c_str(), j->out.c_str(), MOVEFILE_REPLACE_EXISTING)) { j->res.ok = false; j->res.error = L"Could not save the result"; }
        if (!j->res.ok) DeleteFileW(j->part.c_str());
        PostMessageW(A.h, WmDone, j->id, (LPARAM)j); }).detach();
}
static void startNext() {
    bool stop = WaitForSingleObject(A.cancel, 0) == WAIT_OBJECT_0; int lim = min(max((int)std::thread::hardware_concurrency() / 2, 1), 4);
    auto cost = [](const Item& i) { return i.info.pcmBytes / (i.info.bits / 8) * 16; };              // rough peak memory
    MEMORYSTATUSEX ms{}; ms.dwLength = sizeof ms; GlobalMemoryStatusEx(&ms); uint64_t used = 0; for (auto& i : A.items) if (i->st == Running) used += cost(*i);
    if (!stop) for (auto& i : A.items) if (i->st == Waiting && A.active < lim && (A.active == 0 || used + cost(*i) < ms.ullTotalPhys / 2)) { used += cost(*i); launch(*i); }
    if (A.active == 0) { A.running = false; if (A.bar) A.bar->SetProgressState(A.h, TBPF_NOPROGRESS); int bad = count(Failed); A.notice = stop ? L"Cancelled" : bad ? fmt(bad == 1 ? L"%d file failed. Select it to see why." : L"%d files failed. Select one to see why.", bad) : L"";
        if (GetForegroundWindow() != A.h) { FLASHWINFO f{ sizeof f, A.h, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0 }; FlashWindowEx(&f); } }
    refresh();
}
static void start() {
    if (A.running) { SetEvent(A.cancel); return; }
    if (!A.s.folder.empty() && !exists(A.s.folder)) { A.notice = L"The output folder no longer exists. Choose another one."; refresh(); return; }
    if (!count(Waiting)) for (auto& i : A.items) if (i->info.ok) { i->st = Waiting; i->res = {}; updateRow(i.get()); }
    A.runS = A.s; A.running = true; A.notice.clear(); ResetEvent(A.cancel); saveSettings(); closeListen(); startNext();
}
static void listen() { Item* f = focused(); if (!f || f->st != Done) return; if (f->info.isVrac) openListen(A.h, L"", f->path); else openListen(A.h, f->path, f->out); }
static void taskbar() { if (!A.bar || !A.running) return; double s = 0; for (auto& i : A.items) s += i->st == Running ? i->frac : i->st == Waiting ? 0 : 1; A.bar->SetProgressValue(A.h, (ULONGLONG)(s / A.items.size() * 1000), 1000); }

static void pick(bool folder) {
    IFileOpenDialog* d = 0; if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return; DWORD o; d->GetOptions(&o); vector<wstring> v;
    if (folder) { d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM); d->SetTitle(L"Save results to"); } else { static const COMDLG_FILTERSPEC f[] = { { L"Audio and VRAC files", L"*.wav;*.wave;*.flac;*.mp3;*.m4a;*.aac;*.mp4;*.opus;*.ogg;*.oga;*.aif;*.aiff;*.aifc;*.wma;*.vrac" }, { L"All files", L"*.*" } }; d->SetFileTypes(2, f); d->SetOptions(o | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM); d->SetTitle(L"Add files"); }
    if (SUCCEEDED(d->Show(A.h))) { IShellItemArray* a = 0; if (SUCCEEDED(d->GetResults(&a))) { DWORD n = 0; a->GetCount(&n); for (DWORD i = 0; i < n; i++) { IShellItem* s; if (SUCCEEDED(a->GetItemAt(i, &s))) { PWSTR p; if (SUCCEEDED(s->GetDisplayName(SIGDN_FILESYSPATH, &p))) { v.push_back(p); CoTaskMemFree(p); } s->Release(); } } a->Release(); } }
    d->Release(); if (v.empty()) return; if (folder) { A.s.folder = v[0]; A.notice.clear(); saveSettings(); refresh(); } else addFiles(v);
}
static void menu(POINT p) {
    Item* f = focused(); if (!f) return; if (p.x == -1) { RECT r; ListView_GetItemRect(A.list, indexOf(f), &r, LVIR_LABEL); p = { r.left + 20, r.bottom }; ClientToScreen(A.list, &p); }
    HMENU m = CreatePopupMenu(); UINT d = f->st == Done ? 0 : MF_GRAYED; AppendMenuW(m, d, IdListen, f->info.isVrac ? L"&Listen" : L"&Listen and compare"); AppendMenuW(m, d, IdShow, L"&Show in folder"); AppendMenuW(m, MF_SEPARATOR, 0, 0);
    AppendMenuW(m, A.running || f->st == Waiting || !f->info.ok ? MF_GRAYED : 0, IdRetry, L"Run this file &again"); AppendMenuW(m, f->st == Running ? MF_GRAYED : 0, IdRemove, L"&Remove from list\tDel"); TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, A.h, 0); DestroyMenu(m);
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static UINT taskbarMade = RegisterWindowMessageW(L"TaskbarButtonCreated");
    if (m == taskbarMade && !A.bar) { CoCreateInstance(CLSID_TaskbarList, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&A.bar)); return 0; }
    switch (m) {
    case WM_CREATE: {
        A.h = h; A.u.set(GetDpiForWindow(h)); A.cancel = CreateEventW(0, TRUE, 0, 0);
        A.add = makeButton(h, IdAdd, L"Add files", BtnNormal); A.remove = makeButton(h, IdRemove, L"Remove", BtnNormal); A.clear = makeButton(h, IdClear, L"Clear all", BtnNormal); A.listen = makeButton(h, IdListen, L"Listen and compare", BtnNormal);
        A.list = CreateWindowExW(0, WC_LISTVIEWW, L"Files", WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, 0, 0, 10, 10, h, (HMENU)IdList, gInst, 0); ListView_SetExtendedListViewStyle(A.list, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT); SetWindowSubclass(A.list, listProc, 1, 0);
        static const wchar_t* n[] = { L"File", L"Format", L"Length", L"Size", L"Result", L"Ratio", L"Status" }; for (int i = 0; i < 7; i++) { LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)n[i]; c.cx = 80; ListView_InsertColumn(A.list, i, &c); }
        static const wchar_t* t[] = { L"Ratio", L"Bit rate", L"Quality", L"Lossless" }; for (int i = 0; i < 4; i++) A.mode[i] = makeButton(h, IdMode0 + i, t[i], BtnSegment);
        A.slider = makeSlider(h, IdSlider, 1000, L"Amount", true); A.value = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_RIGHT | ES_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)IdValue, gInst, 0); SendMessageW(A.value, EM_LIMITTEXT, 8, 0);
        A.browse = makeButton(h, IdBrowse, L"Choose folder", BtnNormal); A.same = makeButton(h, IdSame, L"Use source folder", BtnNormal); A.start = makeButton(h, IdStart, L"Compress", BtnPrimary);
        SendMessageW(h, WM_APP + 9, 0, 0); DragAcceptFiles(h, TRUE); setMode(A.s.mode); themeWindow(h); return 0; }
    case WM_APP + 9: { SendMessageW(A.value, WM_SETFONT, (WPARAM)A.u.body, TRUE); SendMessageW(A.list, WM_SETFONT, (WPARAM)A.u.body, TRUE); HIMAGELIST il = ImageList_Create(1, A.u.px(38), ILC_COLOR, 1, 1), o = ListView_SetImageList(A.list, il, LVSIL_SMALL); if (o) ImageList_Destroy(o); return 0; }
    case WM_DPICHANGED: { A.u.set(HIWORD(w)); SendMessageW(h, WM_APP + 9, 0, 0); auto* r = (RECT*)l; SetWindowPos(h, 0, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE); layout(); return 0; }
    case WM_SIZE: if (A.start && w != SIZE_MINIMIZED) layout(); return 0;
    case WM_GETMINMAXINFO: { auto* q = (MINMAXINFO*)l; int d = A.u.dpi; q->ptMinTrackSize = { MulDiv(860, d, 96), MulDiv(560, d, 96) }; return 0; }
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: case WM_SYSCOLORCHANGE: { bool d = T.dark, c = T.contrast; themeLoad(); if (d != T.dark || c != T.contrast) themeWindow(h); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT p; BeginPaint(h, &p); paint(p.hdc); EndPaint(h, &p); return 0; }
    case WM_DRAWITEM: { auto* d = (DRAWITEMSTRUCT*)l; bool card = (d->CtlID >= IdMode0 && d->CtlID <= IdSame); drawButton(d, A.u, card ? T.card : T.bg); return TRUE; }
    case WM_CTLCOLORSTATIC: if ((HWND)l == A.value) { SetTextColor((HDC)w, T.dim); SetBkColor((HDC)w, T.ctl); return (LRESULT)T.ctlBrush; } return (LRESULT)T.cardBrush;
    case WM_CTLCOLOREDIT: SetTextColor((HDC)w, T.text); SetBkColor((HDC)w, T.ctl); return (LRESULT)T.ctlBrush;
    case WM_HSCROLL: if ((HWND)l == A.slider && A.s.mode < 3) { double v = fromSlider(A.s.mode, (int)SendMessageW(A.slider, TBM_GETPOS, 0, 0)); A.s.val[A.s.mode] = v; A.valueOk = true; A.setting = true; SetWindowTextW(A.value, num(v).c_str()); A.setting = false; A.notice.clear(); refresh(); } return 0;
    case WM_NOTIFY: { auto* n = (NMHDR*)l; if (n->hwndFrom == A.list) { if (n->code == NM_CUSTOMDRAW) { auto* c = (NMLVCUSTOMDRAW*)l; if (c->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW; if (c->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) { drawRow(c); return CDRF_SKIPDEFAULT; } }
            if (n->code == LVN_ITEMCHANGED && (((NMLISTVIEW*)l)->uChanged & LVIF_STATE) && (((NMLISTVIEW*)l)->uNewState ^ ((NMLISTVIEW*)l)->uOldState) & LVIS_SELECTED) { A.notice.clear(); refresh(); }
            if (n->code == NM_DBLCLK) listen(); if (n->code == LVN_KEYDOWN && ((NMLVKEYDOWN*)l)->wVKey == VK_DELETE) removeSelected(); if (n->code == LVN_KEYDOWN && ((NMLVKEYDOWN*)l)->wVKey == 'A' && GetKeyState(VK_CONTROL) < 0) ListView_SetItemState(A.list, -1, LVIS_SELECTED, LVIS_SELECTED); }
        break; }
    case WM_CONTEXTMENU: if ((HWND)w == A.list) menu({ GET_X_LPARAM(l), GET_Y_LPARAM(l) }); return 0;
    case WM_DROPFILES: { vector<wstring> v; HDROP d = (HDROP)w; UINT n = DragQueryFileW(d, ~0u, 0, 0); for (UINT i = 0; i < n; i++) { wstring p(DragQueryFileW(d, i, 0, 0) + 1, 0); DragQueryFileW(d, i, &p[0], (UINT)p.size()); p.pop_back(); v.push_back(p); } DragFinish(d); SetForegroundWindow(h); addFiles(v); return 0; }
    case WmProgress: if (Item* i = byId((int)w)) { double f = l / 10000.0; if (i->st == Running && f > i->frac) { i->frac = f; updateRow(i); taskbar(); } } return 0;
    case WmProbed: { std::unique_ptr<EngineResult> r((EngineResult*)l); if (Item* i = byId((int)w)) { if (r->ok) { uint64_t b = i->info.fileBytes; i->info = r->info; i->info.fileBytes = b; i->st = Waiting; } else { i->st = Failed; i->res = *r; } updateRow(i); if (A.running) startNext(); else refresh(); } return 0; }
    case WmDone: { std::unique_ptr<Job> j((Job*)l); A.active--; if (Item* i = byId((int)w)) { i->res = j->res; bool c = WaitForSingleObject(A.cancel, 0) == WAIT_OBJECT_0; i->st = j->res.ok ? Done : c ? Cancelled : Failed; if (!j->res.ok) i->out.clear(); updateRow(i); } taskbar(); startNext(); return 0; }
    case WM_COMMAND: { int id = LOWORD(w);
        if (id == IdValue) { if (HIWORD(w) == EN_CHANGE && !A.setting && A.s.mode < 3) { wchar_t b[32], *e; GetWindowTextW(A.value, b, 32); for (wchar_t* c = b; *c; c++) if (*c == L',') *c = L'.'; double v = wcstod(b, &e); while (*e == L' ') e++; A.valueOk = e != b && !*e && v >= LO[A.s.mode] && v <= HI[A.s.mode]; if (A.valueOk) { A.s.val[A.s.mode] = v; SendMessageW(A.slider, TBM_SETPOS, TRUE, toSlider(A.s.mode, v)); } A.notice.clear(); refresh(); } if (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS) InvalidateRect(h, &A.valueBox, FALSE); return 0; }
        if (HIWORD(w) != BN_CLICKED) return 0;
        switch (id) { case IdAdd: pick(false); break; case IdRemove: removeSelected(); break; case IdClear: A.items.clear(); ListView_DeleteAllItems(A.list); A.notice.clear(); refresh(); break; case IdListen: listen(); break; case IdBrowse: pick(true); break; case IdSame: A.s.folder.clear(); saveSettings(); refresh(); break; case IdStart: start(); break;
        case IdMode0: case IdMode1: case IdMode2: case IdMode3: A.notice.clear(); setMode(id - IdMode0); break;
        case IdRetry: if (Item* f = focused()) { if (!A.running) { f->st = Waiting; f->res = {}; updateRow(f); start(); } } break;
        case IdShow: if (Item* f = focused()) if (f->st == Done) { if (PIDLIST_ABSOLUTE p = ILCreateFromPathW(f->out.c_str())) { SHOpenFolderAndSelectItems(p, 0, 0, 0); ILFree(p); } } break; }
        return 0; }
    case WM_CLOSE: if (A.running && MessageBoxW(h, L"Files are still being processed. Stop and close?", L"VRAC Studio", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return 0; SetEvent(A.cancel); saveSettings(); closeListen();
        for (int t = 0; t < 40 && A.active; t++) { MSG q; while (PeekMessageW(&q, h, WmProgress, WmDone, PM_REMOVE)) DispatchMessageW(&q); Sleep(50); } DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int show) {
    int n; LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    if (n > 1 && !lstrcmpW(a[1], L"--engine")) {           // child process: be the command-line codec
        vector<std::string> s; for (int i = 1; i < n; i++) { std::string b(WideCharToMultiByte(CP_UTF8, 0, a[i], -1, 0, 0, 0, 0), 0); WideCharToMultiByte(CP_UTF8, 0, a[i], -1, &b[0], (int)b.size(), 0, 0); s.push_back(b); }
        vector<char*> v; for (auto& x : s) v.push_back(&x[0]); v.push_back(0); int r = vracMain((int)s.size(), v.data()); fflush(stdout); return r; }
    if (n > 2 && (!lstrcmpW(a[1], L"--probe") || !lstrcmpW(a[1], L"--import"))) return importMain(n - 1, a + 1);
    gInst = hi; CoInitializeEx(0, COINIT_APARTMENTTHREADED); Gdiplus::GdiplusStartupInput gi; ULONG_PTR tok; Gdiplus::GdiplusStartup(&tok, &gi, 0);
    INITCOMMONCONTROLSEX ic{ sizeof ic, ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES }; InitCommonControlsEx(&ic); themeLoad(); loadSettings();
    WNDCLASSEXW c{}; c.cbSize = sizeof c; c.lpfnWndProc = proc; c.hInstance = hi; c.hCursor = LoadCursor(0, IDC_ARROW); c.lpszClassName = L"VracStudio"; c.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1)); c.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0); RegisterClassExW(&c);
    int d = (int)GetDpiForSystem(); RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0); int W = min<int>(MulDiv(1020, d, 96), wa.right - wa.left), H = min<int>(MulDiv(700, d, 96), wa.bottom - wa.top);
    HWND h = CreateWindowExW(0, L"VracStudio", L"VRAC Studio", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, wa.left + (wa.right - wa.left - W) / 2, wa.top + (wa.bottom - wa.top - H) / 2, W, H, 0, 0, hi, 0); ShowWindow(h, show);
    if (n > 1) { vector<wstring> v; for (int i = 1; i < n; i++) { wchar_t f[4096]; if (GetFullPathNameW(a[i], 4096, f, 0)) v.push_back(f); } addFiles(v); }
    MSG m; while (GetMessageW(&m, 0, 0, 0) > 0) { if (listenKey(&m)) continue; if (IsDialogMessageW(h, &m)) continue; TranslateMessage(&m); DispatchMessageW(&m); }
    Gdiplus::GdiplusShutdown(tok); CoUninitialize(); return 0;
}
