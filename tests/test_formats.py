"""Checks that VRAC Studio reads other audio formats. Usage: python tests/test_formats.py path/to/VracStudio.exe
Windows only. AAC, Apple Lossless and WMA need Windows' media components; without them they are reported, not failed."""
import array, os, subprocess, sys, tempfile, wave

here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "formats")
exe = os.path.abspath(sys.argv[1]); fails = 0; report = []

def run(*a):
    r = subprocess.run([exe, *a], capture_output=True); return r.returncode, (r.stdout + r.stderr).decode("utf-8", "replace")

def load(path):
    with wave.open(path) as w:
        raw = w.readframes(w.getnframes()); return w.getframerate(), w.getnchannels(), w.getsampwidth(), raw

def left(raw, ch): return array.array("h", raw)[::ch]

def snr(ref, out):
    """signal-to-error ratio in dB at the best alignment within 3000 samples"""
    seg = ref[29000:31000]; best = None        # includes a drum hit, so the alignment is unambiguous
    for lag in range(-3000, 3001):
        e = sum(abs(a - b) for a, b in zip(seg[::8], out[29000 + lag:31000 + lag:8]))
        if best is None or e < best[0]: best = (e, lag)
    lag = best[1]; a = ref[10000:50000]; b = out[10000 + lag:50000 + lag]
    import math
    return 10 * math.log10(sum(x * x for x in a) / (sum((x - y) ** 2 for x, y in zip(a, b)) + 1e-9)), lag

ref = load(os.path.join(here, "reference.wav")); ref24 = load(os.path.join(here, "reference24.wav"))
#        file           kind     lossy  needs Windows decoders
cases = [("a.flac", "FLAC", 0, 0), ("a24.flac", "FLAC", 0, 0), ("a24.aiff", "AIFF", 0, 0), ("a.mp3", "MP3", 1, 0), ("a.opus", "Opus", 1, 0), ("a.ogg", "Vorbis", 1, 0),
         ("a.m4a", "AAC", 1, 1), ("a.aac", "AAC", 1, 1), ("alac.m4a", "ALAC", 0, 1), ("alac24.m4a", "ALAC", 0, 1), ("a.wma", "WMA", 1, 1)]
with tempfile.TemporaryDirectory() as d:
    for name, kind, lossy, win in cases:
        src, dst = os.path.join(here, name), os.path.join(d, name + " é.wav")
        c1, probe = run("--probe", src); c2, msg = run("--import", src, dst); ok = c1 == 0 and c2 == 0; note = ""
        if not ok and win and "media components" in msg: report.append(f"SKIP {name}: no Windows media components here"); continue
        if ok:
            got = load(dst); want = ref24 if "24" in name else ref; f = probe.split("@s ")[1].split()
            ok = f[0] == kind and int(f[1]) == lossy
            if lossy:
                if got[0] == want[0]: s, lag = snr(left(want[3], want[1]), left(got[3], got[1])); ok &= s > 12 and got[1:3] == (2, 2); note = f"{s:.1f} dB, offset {lag}"
                else: ok &= name == "a.opus" and got[0] == 48000; note = f"{got[0]} Hz"
            else: n = min(len(want[3]), len(got[3])); ok &= got[:3] == want[:3] and n >= len(want[3]) and got[3][:n] == want[3][:n]; note = "exact" if ok else f"{got[:3]} {len(got[3])} vs {want[:3]} {len(want[3])}"
            note += f" [{' '.join(f)}]"
        else: note = (probe + msg).strip().replace("\r\n", " ")
        fails += not ok; report.append(f"{'ok' if ok else 'FAIL'} {name}: {note}")
    for name, expect in (("surround.flac", "Surround"), ("fake.mp3", "not audio")):
        c, m = run("--probe", os.path.join(here, name)); ok = c == 1 and expect in m; fails += not ok; report.append(f"{'ok' if ok else 'FAIL'} {name} is refused")
print("\n".join(report))
if os.environ.get("GITHUB_ACTIONS"): print("::notice title=Audio formats::" + "%0A".join(report))
sys.exit(bool(fails))
