"""Codec tests. Usage: python tests/test_codec.py path/to/vrac
Needs only the Python standard library."""
import array, math, os, random, subprocess, sys, tempfile, wave

here = os.path.dirname(os.path.abspath(__file__))
exe = os.path.abspath(sys.argv[1])
fails = 0

def check(name, ok, note=""):
    global fails
    fails += not ok
    print(("ok    " if ok else "FAIL  ") + name, note, flush=True)

def vrac(*a):
    return subprocess.run([exe, "--quiet", *map(str, a)], capture_output=True, text=True)

def synth(path, rate, ch, seconds, seed=1):
    r = random.Random(seed); n = int(rate * seconds); s = array.array("h")
    for i in range(n):
        t = i / rate; hit = math.exp(-((i % (rate // 3)) / rate) * 40) * r.gauss(0, 0.25)
        base = 0.3 * math.sin(2 * math.pi * 220 * t) + 0.1 * math.sin(2 * math.pi * 1760.5 * t)
        for c in range(ch):
            v = base * (1 - 0.3 * c) + hit + r.gauss(0, 0.002)
            s.append(int(max(-1, min(1, v)) * 32767))
    with wave.open(path, "wb") as w:
        w.setnchannels(ch); w.setsampwidth(2); w.setframerate(rate); w.writeframes(s.tobytes())

def data(path):
    with open(path, "rb") as f: return f.read()

def samples(path):
    with wave.open(path) as w: return array.array("h", w.readframes(w.getnframes()))

with tempfile.TemporaryDirectory() as d:
    p = lambda n: os.path.join(d, n)
    for rate, ch in ((44100, 2), (48000, 1), (96000, 2)):
        src = p(f"in{rate}.wav"); synth(src, rate, ch, 1.5); tag = f"{rate} Hz, {ch} ch"
        ok = vrac("-l", src, p("a.vrac")).returncode == 0 and vrac("-d", p("a.vrac"), p("a.wav")).returncode == 0
        check(f"lossless round trip, {tag}", ok and data(src) == data(p("a.wav")))
        for ratio in (6, 11, 25):
            ok = vrac("-r", ratio, src, p("b.vrac")).returncode == 0 and vrac("-d", p("b.vrac"), p("b.wav")).returncode == 0
            got = (os.path.getsize(src) - 44) / os.path.getsize(p("b.vrac"))
            check(f"ratio {ratio}:1, {tag}", ok and abs(got / ratio - 1) < 0.03 and len(samples(p("b.wav"))) == len(samples(src)), f"got {got:.2f}:1")
    uni = p("Béal Feirste 音楽.wav"); synth(uni, 44100, 2, 0.3)
    check("Unicode file names", vrac("-r", 8, uni, p("ó.vrac")).returncode == 0 and os.path.exists(p("ó.vrac")))

    # Files made by another compiler must decode the same here.
    ref = samples(os.path.join(here, "reference_lossy.wav"))
    ok = vrac("-d", os.path.join(here, "reference_lossy.vrac"), p("r.wav")).returncode == 0
    out = samples(p("r.wav")) if ok else []
    worst = max((abs(a - b) for a, b in zip(ref, out)), default=99)
    check("reference lossy file decodes the same", len(ref) == len(out) and worst <= 1, f"largest difference {worst}")
    ok = vrac("-d", os.path.join(here, "reference_lossless.vrac"), p("s.wav")).returncode == 0
    check("reference lossless file decodes exactly", ok)      # the codec verifies a checksum of the samples

    bad = bytearray(data(os.path.join(here, "reference_lossy.vrac"))); bad[len(bad) // 2] ^= 255
    open(p("bad.vrac"), "wb").write(bad); r = vrac("-d", p("bad.vrac"), p("x.wav"))
    check("damaged file is refused", r.returncode == 1 and "damaged" in r.stderr)
    open(p("cut.vrac"), "wb").write(bad[: len(bad) // 2]); check("truncated file is refused", vrac("-d", p("cut.vrac"), p("x.wav")).returncode == 1)

print("all passed" if not fails else f"{fails} failed")
sys.exit(bool(fails))
