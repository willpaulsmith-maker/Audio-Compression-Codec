// VRAC Studio - shared declarations for the Windows front end
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <cstdint>

extern HINSTANCE gInst;

// ---- look and feel (ui.cpp) ------------------------------------------------
struct Theme {
    bool dark, contrast;
    COLORREF bg, card, line, text, dim, accent, onAccent, ctl, ctlHot, ctlLine, track, sel, ok, bad;
    HBRUSH bgBrush, cardBrush, ctlBrush;
};
extern Theme T;
void themeLoad();                       // follows the Windows light/dark/contrast setting
void themeWindow(HWND h);               // title bar and scroll bars

struct Ui {                             // per-window DPI and fonts
    int dpi = 96; HFONT body = 0, bold = 0, small_ = 0, title = 0;
    void set(int newDpi); void free();
    int px(int dip) const { return MulDiv(dip, dpi, 96); }
};
enum BtnKind { BtnNormal, BtnPrimary, BtnSegment };
HWND makeButton(HWND parent, int id, const wchar_t* text, BtnKind kind);
void selectButton(HWND b, bool on);     // for segments
HWND makeSlider(HWND parent, int id, int max, const wchar_t* name, bool onCard);
void drawButton(const DRAWITEMSTRUCT* d, const Ui& u, COLORREF under);
void roundRect(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF line);
void text(HDC dc, HFONT f, COLORREF c, RECT r, const std::wstring& s, UINT flags);

// ---- small helpers (main.cpp) ----------------------------------------------
struct AudioInfo { bool ok = false, isVrac = false, lossless = false; int rate = 0, ch = 0, bits = 0; bool flt = false, lossy = false, foreign = false; std::wstring kind;   // foreign: must be decoded to WAV first
    uint64_t frames = 0, pcmBytes = 0, dataOff = 0, fileBytes = 0; double seconds() const { return rate ? (double)frames / rate : 0; } };
AudioInfo readInfo(const std::wstring& path);
std::wstring baseName(const std::wstring& path);
std::wstring timeText(double s);
struct EngineResult { bool ok = false; bool lossless = false; double in = 0, out = 0, noise = 0; std::wstring error; AudioInfo info; };
typedef void (*ProgressFn)(void* ctx, double frac);
// runs the codec in a child process (so it can be cancelled, and a failure cannot take the window down)
EngineResult runEngine(const std::vector<std::wstring>& args, ProgressFn fn, void* ctx, HANDLE cancelEvent);
// decodes another format to a WAV file, also in a child process
EngineResult runImport(const std::wstring& src, const std::wstring& wav, ProgressFn fn, void* ctx, HANDLE cancelEvent);
std::wstring tempFile();
int importMain(int argc, wchar_t** argv);   // import.cpp, the child's side

// ---- listen window (listen.cpp) --------------------------------------------
// original may be empty (then only the compressed file is played)
void openListen(HWND owner, const std::wstring& original, const std::wstring& compressed);
bool listenKey(MSG* m);                 // keyboard shortcuts and Tab navigation
void closeListen();
