# VRAC Studio and the VRAC codec

Compresses audio to any ratio you choose, or losslessly, and turns it back into WAV.
**VRAC Studio** is a native Windows 11 app that takes WAV, FLAC, MP3, AAC, Apple Lossless, Opus, Ogg Vorbis,
AIFF and WMA files. **vrac** is the same codec for the command line, for WAV and raw PCM.

## Download

- **[Download VRAC Studio for Windows 11](https://github.com/willpaulsmith-maker/Audio-Compression-Codec/raw/main/bin/VracStudio.exe)** (VracStudio.exe, 1.7 MB, no installer)
- **[Download the user guide](https://github.com/willpaulsmith-maker/Audio-Compression-Codec/raw/main/docs/VRAC-User-Guide.pdf)** (PDF, 5 pages)
- [Download the command-line version](https://github.com/willpaulsmith-maker/Audio-Compression-Codec/raw/main/bin/vrac.exe) (vrac.exe)

Windows may say "Windows protected your PC" the first time, because the app is not signed. Choose **More info**, then **Run anyway**.
You can also [read the guide online](docs/USER_GUIDE.md).

![VRAC Studio](docs/images/finished.png)

## What is here

| Path | Contents |
|---|---|
| `engine/vrac.c` | The whole codec in one C99 file with no dependencies |
| `app/` | The Windows app: C++17, Win32 and GDI+, no frameworks |
| `third_party/` | Decoders for other formats, unmodified. Licences are in `THIRD-PARTY-NOTICES.txt` |
| `tests/` | Codec and format tests, with reference files that every build must decode identically |
| `docs/` | User guide. After editing `USER_GUIDE.md`, run `docs/make_pdf.py` to rebuild the PDF |
| `bin/` | Ready-built 64-bit Windows programs |

## Build

Visual Studio 2022 with the C++ workload: open the folder, pick **x64-Release** and build. Or:

    cmake -S . -B out -A x64
    cmake --build out --config Release
    python tests/test_codec.py out/Release/vrac.exe
    python tests/test_formats.py out/Release/VracStudio.exe

The programs in `bin/` were cross-compiled from Linux with `./build-mingw.sh`.

**Never build with `/fp:fast`, `-ffast-math` or fused multiply-add.** The decoder must repeat the
encoder's floating-point arithmetic exactly, or files will not decode.

The app starts itself as a hidden child process for each file. That makes cancelling instant and
keeps a codec failure from taking the window down. Other formats are decoded the same way, to a temporary WAV.
FLAC, MP3, Opus, Vorbis and AIFF use the bundled decoders. AAC, Apple Lossless and WMA use Windows' own.

## How it works

Lossy
- MDCT with block length 2048…128 (at 44.1/48 kHz), chosen by a best-basis search
- Psychoacoustic model: tonality, spreading, forward/backward masking, hearing threshold
- Per-band stereo rotation to the principal axis (generalises L/R and mid/side)
- Rate-distortion optimised quantisation, noise substitution, fitted reconstruction points
- Context-mixing arithmetic coder: 7 adaptive models blended by online-trained mixers
- A search on one global noise level lands on the requested size

Lossless
- 32-tap stereo recursive least squares, variance weighted
- Cascade of 1024/256/32/16-tap NLMS filters, then the same context-mixing coder
- Common factors in the samples (unused low bits, fixed gain) are removed first

## Measured results

Ten 48 kHz stereo recordings, 7–16 s each (castanets, contrabassoon, glockenspiel, guitar,
harpsichord, piano, orchestra x2, soprano, pop). VRAC was set to each competitor's actual
bit rate, file by file. Encoders: LAME, FFmpeg AAC, libvorbis and libopus through FFmpeg.

NMR is the mean noise-to-mask ratio (lower is better). "Disturbed" is the share of frames
with noise more than 1.5 dB over the mask.

| Against (actual kbit/s) | NMR, theirs | NMR, VRAC | Disturbed, theirs | Disturbed, VRAC |
|---|---|---|---|---|
| MP3 64     | -4.0  | -9.6  | 90%   | 16%   |
| MP3 129    | -10.5 | -15.4 | 15%   | 0.1%  |
| AAC 131    | -8.9  | -15.6 | 50%   | 0.1%  |
| Vorbis 131 | -11.6 | -15.6 | 14%   | 0.1%  |
| Opus 78    | -7.7  | -10.9 | 55%   | 10%   |
| Opus 116   | -11.1 | -14.3 | 14%   | 0.8%  |
| Opus 152   | -13.9 | -17.2 | 1.2%  | 0.1%  |

Lossless: 15% smaller than FFmpeg's FLAC at level 12 in total, and smaller on all ten files.

Speed on one server core: lossy encode about 17x real time, lossy decode about 75x,
lossless about 6x in each direction.

### Read these numbers with care
- They come from an ear model written for this project after ITU-R BS.1387, not from
  listening tests. NMR favours codecs that, like this one, minimise NMR directly.
- The codec was tuned on the same ten recordings.
- FFmpeg's AAC encoder is not the best AAC encoder. xHE-AAC was not tested.

## Limits
- Not a streaming format: there is no seeking, and a damaged file will not decode.
- Above roughly 25:1 it relies on noise substitution and has no parametric stereo or
  spectral band replication, so codecs designed for very low rates may sound better there.
