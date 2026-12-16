// VRAC Studio - reads other audio formats and writes them as WAV for the codec.
// Runs in a child process, so a damaged or hostile file cannot take the window down.
//   --probe FILE            prints  "@s kind lossy rate channels bits frames"
//   --import FILE OUT.wav   decodes, printing "@p fraction" lines
// FLAC, MP3, Opus, Vorbis, AIFF and unusual WAVs use built-in decoders; AAC, Apple Lossless,
// WMA and anything else go through Windows' own decoders (Media Foundation).
#include "app.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <algorithm>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#define DR_FLAC_IMPLEMENTATION
#include "../third_party/dr_libs/dr_flac.h"
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_FLOAT_OUTPUT
#include "../third_party/dr_libs/dr_mp3.h"
#define DR_WAV_IMPLEMENTATION
#include "../third_party/dr_libs/dr_wav.h"
#define STB_VORBIS_HEADER_ONLY
#include "../third_party/stb/stb_vorbis.c"
#include <opusfile.h>
using std::wstring; using std::vector; using std::min; using std::max;

struct Source {                              // delivers 32-bit left-justified integers, or floats for lossy formats
    const char* kind = "Audio"; bool lossy = false, flt = false; int rate = 0, ch = 0, bits = 16; uint64_t frames = 0; bool exact = true; unsigned long tag = 0;   // frames is only an estimate if !exact
    virtual ~Source() {}
    virtual int64_t read(int32_t* i, float* f, int n) = 0;                                    // frames read, 0 at the end, <0 on error
};
static int outBits(int b) { return b <= 16 ? 16 : b <= 24 ? 24 : 32; }

struct Flac : Source { drflac* d = 0; ~Flac() { if (d) drflac_close(d); }
    bool open(const wstring& p) { d = drflac_open_file_w(p.c_str(), 0); if (!d) return false; kind = "FLAC"; rate = (int)d->sampleRate; ch = d->channels; bits = outBits(d->bitsPerSample); frames = d->totalPCMFrameCount;
        if (!frames) { vector<int32_t> t(8192 * (size_t)ch); drflac_uint64 k; while ((k = drflac_read_pcm_frames_s32(d, 8192, t.data())) > 0) frames += k; drflac_close(d); d = drflac_open_file_w(p.c_str(), 0); }   // streamed FLAC does not state its length
        return d && frames; }
    int64_t read(int32_t* i, float*, int n) override { return (int64_t)drflac_read_pcm_frames_s32(d, (drflac_uint64)n, i); } };
struct Mp3 : Source { drmp3 d{}; bool on = false; ~Mp3() { if (on) drmp3_uninit(&d); }
    bool open(const wstring& p) { on = drmp3_init_file_w(&d, p.c_str(), 0); if (!on) return false; kind = "MP3"; lossy = flt = true; rate = (int)d.sampleRate; ch = (int)d.channels; frames = drmp3_get_pcm_frame_count(&d); return frames > 0; }
    int64_t read(int32_t*, float* f, int n) override { return (int64_t)drmp3_read_pcm_frames_f32(&d, (drmp3_uint64)n, f); } };
struct Wave : Source { drwav d{}; bool on = false; ~Wave() { if (on) drwav_uninit(&d); }
    bool open(const wstring& p) { on = drwav_init_file_w(&d, p.c_str(), 0); if (!on) return false; kind = d.container == drwav_container_aiff ? "AIFF" : "WAV"; rate = (int)d.sampleRate; ch = d.channels;
        bool pcm = d.translatedFormatTag == DR_WAVE_FORMAT_PCM; bits = pcm ? outBits(d.bitsPerSample) : d.translatedFormatTag == DR_WAVE_FORMAT_IEEE_FLOAT ? 24 : 16; frames = d.totalPCMFrameCount; return frames > 0; }
    int64_t read(int32_t* i, float*, int n) override { return (int64_t)drwav_read_pcm_frames_s32(&d, (drwav_uint64)n, i); } };
struct Vorbis : Source { stb_vorbis* d = 0; ~Vorbis() { if (d) stb_vorbis_close(d); }
    bool open(const wstring& p) { FILE* f = _wfopen(p.c_str(), L"rb"); if (!f) return false; int e = 0; d = stb_vorbis_open_file(f, 1, &e, 0); if (!d) { fclose(f); return false; } stb_vorbis_info i = stb_vorbis_get_info(d);
        kind = "Vorbis"; lossy = flt = true; rate = (int)i.sample_rate; ch = i.channels; frames = stb_vorbis_stream_length_in_samples(d); exact = false; return true; }
    int64_t read(int32_t*, float* f, int n) override { return stb_vorbis_get_samples_float_interleaved(d, ch, f, n * ch); } };
struct Opus : Source { OggOpusFile* d = 0; FILE* f = 0; ~Opus() { if (d) op_free(d); if (f) fclose(f); }
    bool open(const wstring& p) { f = _wfopen(p.c_str(), L"rb"); if (!f) return false;
        static const OpusFileCallbacks cb = { [](void* s, unsigned char* b, int n) -> int { FILE* q = (FILE*)s; size_t k = fread(b, 1, (size_t)n, q); return k || !ferror(q) ? (int)k : OP_EREAD; },
            [](void* s, opus_int64 o, int w) -> int { return _fseeki64((FILE*)s, o, w); }, [](void* s) -> opus_int64 { return _ftelli64((FILE*)s); }, 0 };
        int e = 0; d = op_open_callbacks(f, &cb, 0, 0, &e); if (!d) return false; kind = "Opus"; lossy = flt = true; rate = 48000; ch = 1; for (int l = 0; l < op_link_count(d); l++) if (op_channel_count(d, l) > 1) ch = 2; frames = (uint64_t)max<opus_int64>(op_pcm_total(d, -1), 0); return frames > 0; }
    int64_t read(int32_t*, float* o, int n) override { int r; do r = ch == 1 ? op_read_float(d, o, n, 0) : op_read_float_stereo(d, o, n * 2); while (r == OP_HOLE); return r; } };

// Media Foundation is loaded on demand: Windows "N" editions may not have it, and the app must still start there.
struct Mf : Source {
    IMFSourceReader* r = 0; vector<uint8_t> buf; size_t at = 0; int B = 2; bool end = false, isFlt = false; bool missing = false;
    ~Mf() { if (r) r->Release(); }
    bool current() { IMFMediaType* t = 0; if (FAILED(r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &t))) return false; UINT32 a = 0, b = 0, c = 0; GUID g{}; t->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &a); t->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &b); t->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &c); t->GetGUID(MF_MT_SUBTYPE, &g); t->Release();
        rate = (int)a; ch = (int)b; isFlt = g == MFAudioFormat_Float; B = (int)c / 8; return a && b && (isFlt ? c == 32 : c == 16 || c == 24 || c == 32); }
    bool open(const wstring& p) {
        HMODULE a = LoadLibraryW(L"mfplat.dll"), b = LoadLibraryW(L"mfreadwrite.dll"); if (!a || !b) { missing = true; return false; }
        auto start = (HRESULT(WINAPI*)(ULONG, DWORD))(void*)GetProcAddress(a, "MFStartup"); auto type = (HRESULT(WINAPI*)(IMFMediaType**))(void*)GetProcAddress(a, "MFCreateMediaType"); auto make = (HRESULT(WINAPI*)(LPCWSTR, IMFAttributes*, IMFSourceReader**))(void*)GetProcAddress(b, "MFCreateSourceReaderFromURL");
        if (!start || !type || !make || FAILED(start(MF_VERSION, MFSTARTUP_LITE))) { missing = true; return false; } if (FAILED(make(p.c_str(), 0, &r))) return false;
        const DWORD S = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM; r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE); if (FAILED(r->SetStreamSelection(S, TRUE))) return false;
        IMFMediaType* n = 0; GUID g{}; UINT32 nb = 0; if (FAILED(r->GetNativeMediaType(S, 0, &n))) return false; n->GetGUID(MF_MT_SUBTYPE, &g); n->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &nb); n->Release();
        auto is = [&](DWORD tag) { return g.Data1 == tag; }; lossy = true; tag = g.Data1;
        if (is(0x1610) || is(0xFF) || is(0x1600)) kind = "AAC"; else if (is(0x6C61) || is(0x63616C61) || is(0x616C6163)) { kind = "ALAC"; lossy = false; } else if (is(0xF1AC)) { kind = "FLAC"; lossy = false; } else if (is(0x161) || is(0x162)) kind = "WMA"; else if (is(0x163)) { kind = "WMA"; lossy = false; } else if (is(0x55)) kind = "MP3"; else if (is(0x704F)) kind = "Opus"; else if (is(1) || is(3)) { kind = "PCM"; lossy = false; }
        bool ok = false; for (int k = 0; k < 2 && !ok; k++) { IMFMediaType* t = 0; if (FAILED(type(&t))) return false; t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); t->SetGUID(MF_MT_SUBTYPE, (k == 0) == lossy ? MFAudioFormat_Float : MFAudioFormat_PCM); ok = SUCCEEDED(r->SetCurrentMediaType(S, 0, t)) && current(); t->Release(); }
        if (!ok) return false; flt = isFlt; bits = lossy ? 16 : isFlt ? 24 : outBits(nb > 16 ? (int)nb : B * 8);
        PROPVARIANT v; PropVariantInit(&v); if (SUCCEEDED(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v)) && v.vt == VT_UI8) frames = (uint64_t)((double)v.uhVal.QuadPart * rate / 1e7 + .5); exact = false; return true; }
    int64_t read(int32_t* i, float* f, int n) override {
        while (at >= buf.size() && !end) { DWORD fl = 0; IMFSample* s = 0; int r0 = rate, c0 = ch; if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, 0, &fl, 0, &s))) return -1; if (fl & MF_SOURCE_READERF_ERROR) { if (s) s->Release(); return -1; }
            if ((fl & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && (!current() || rate != r0 || ch != c0 || isFlt != flt)) { if (s) s->Release(); return -1; } if (fl & MF_SOURCE_READERF_ENDOFSTREAM) end = true;
            if (s) { IMFMediaBuffer* b = 0; BYTE* p; DWORD len; if (SUCCEEDED(s->ConvertToContiguousBuffer(&b))) { if (SUCCEEDED(b->Lock(&p, 0, &len))) { buf.assign(p, p + len); at = 0; b->Unlock(); } b->Release(); } s->Release(); } }
        if (at >= buf.size()) return 0; int k = (int)min<size_t>((size_t)n, (buf.size() - at) / ((size_t)B * ch)); if (k <= 0) { at = buf.size(); return read(i, f, n); } const uint8_t* p = &buf[at];
        for (int q = 0; q < k * ch; q++, p += B) if (isFlt) memcpy(f + q, p, 4); else { uint32_t u = 0; for (int z = 0; z < B; z++) u |= (uint32_t)p[z] << (8 * (4 - B + z)); i[q] = (int32_t)u; }
        at += (size_t)k * B * ch; return k; }
};

static std::unique_ptr<Source> openSource(const wstring& path, const char*& err) {
    err = "This file is not audio that VRAC Studio can read"; uint8_t h[64]{}; FILE* f = _wfopen(path.c_str(), L"rb"); if (!f) { err = "The file could not be opened"; return nullptr; } size_t n = fread(h, 1, 64, f); fclose(f); if (n < 12) return nullptr;
    size_t dot = path.find_last_of(L'.'); wstring x = dot == wstring::npos ? L"" : path.substr(dot); for (auto& c : x) c = (wchar_t)towlower(c);
    auto tag = [&](const char* t, size_t o = 0) { return !memcmp(h + o, t, strlen(t)); }; bool ogg = tag("OggS"), id3 = tag("ID3"); std::unique_ptr<Source> s;
    #define TRY(T) do { if (!s) { auto t = std::make_unique<T>(); if (t->open(path)) s = std::move(t); } } while (0)
    if (tag("fLaC") || (id3 && x == L".flac") || (ogg && tag("\x7f" "FLAC", 28))) TRY(Flac);
    if (ogg && tag("OpusHead", 28)) TRY(Opus); if (ogg && tag("vorbis", 29)) TRY(Vorbis);
    if (tag("FORM") || tag("RIFF") || tag("RF64") || tag("riff")) TRY(Wave);
    if (id3 || (x == L".mp3" && h[0] == 0xFF)) TRY(Mp3);
    if (!s) { auto t = std::make_unique<Mf>(); if (t->open(path)) s = std::move(t); else if (t->missing) err = "Windows media components are not installed, so this format cannot be read"; }
    if (!s && x == L".mp3") TRY(Mp3);
    if (!s) return nullptr; if (s->ch < 1 || s->ch > 2) { err = "Surround sound is not supported. Use a mono or stereo file"; return nullptr; } if (s->rate < 8000 || s->rate > 768000) { err = "This sample rate is not supported"; return nullptr; } return s;
}
static int fail(const char* m) { fprintf(stderr, "vrac: %s\n", m); return 1; }
static int convert(Source& s, const wchar_t* out) {
    FILE* o = _wfopen(out, L"wb"); if (!o) return fail("Could not create a temporary file"); const int N = 8192, B = s.bits / 8; vector<int32_t> iv((size_t)N * 2); vector<float> fv((size_t)N * 2); vector<uint8_t> b((size_t)N * 2 * B); uint8_t h[44]{}; bool bad = fwrite(h, 1, 44, o) != 44; uint64_t done = 0; double last = -1; int64_t n;
    while (!bad && (n = s.read(iv.data(), fv.data(), N)) > 0) {
        uint8_t* p = b.data(); for (int64_t q = 0; q < n * s.ch; q++) { int32_t v; if (s.flt) { double lim = (double)((int64_t)1 << (s.bits - 1)), z = fv[(size_t)q]; z = z == z ? floor(z * lim + .5) : 0; v = (int32_t)max(-lim, min(lim - 1, z)); }
            else { v = iv[(size_t)q]; if (s.bits < 32) { int sh = 32 - s.bits; int64_t w = s.lossy ? (int64_t)v + ((int64_t)1 << (sh - 1)) : v; v = (int32_t)(min<int64_t>(w, 0x7fffffff) >> sh); } }
            for (int k = 0; k < B; k++) *p++ = (uint8_t)((uint32_t)v >> (8 * k)); }
        size_t len = (size_t)(p - b.data()); bad = fwrite(b.data(), 1, len, o) != len; done += (uint64_t)n; double f = s.frames ? min(1.0, (double)done / (double)s.frames) : 0; if (f > last + .01) { last = f; printf("@p %.3f\n", f); fflush(stdout); } }
    uint64_t data = done * s.ch * B; auto put = [&](int at, int k, uint64_t v) { for (int i = 0; i < k; i++) h[at + i] = (uint8_t)(v >> (8 * i)); }; memcpy(h, "RIFF", 4); put(4, 4, min<uint64_t>(data + 36, 0xffffffff)); memcpy(h + 8, "WAVEfmt ", 8); put(16, 4, 16); put(20, 2, 1); put(22, 2, s.ch); put(24, 4, s.rate); put(28, 4, (uint64_t)s.rate * s.ch * B); put(32, 2, s.ch * B); put(34, 2, s.bits); memcpy(h + 36, "data", 4); put(40, 4, min<uint64_t>(data, 0xffffffff));
    bool full = bad; if (!bad) { rewind(o); bad = full = fwrite(h, 1, 44, o) != 44; } if (fclose(o)) full = true; if (full) return fail("Could not write a temporary file. The disk may be full"); if (n < 0) return fail("The file is damaged and could not be decoded"); if (!done) return fail("The file contains no audio");
    if (s.exact && s.frames && done < s.frames) return fail("The file is damaged or incomplete"); return 0;
}
int importMain(int argc, wchar_t** argv) {
    if (argc < 2) return 1; CoInitializeEx(0, COINIT_MULTITHREADED); const char* err; auto s = openSource(argv[1], err); if (!s) return fail(err); int r = 0;
    if (!lstrcmpW(argv[0], L"--probe")) printf("@s %s %d %d %d %d %.0f %lx\n", s->kind, (int)s->lossy, s->rate, s->ch, s->bits, (double)s->frames, s->tag); else if (argc > 2) r = convert(*s, argv[2]); fflush(stdout); fflush(stderr); return r;
}
