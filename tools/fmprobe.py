#!/usr/bin/env python3
"""
fmprobe.py - DX7 probe tests for the cmsynth FM engine (src/fm.c)

Writes single-parameter DX7 probe voices (single voice .syx) and short MIDI
files, renders them with tools/render and measures modulation index, level,
envelope, scaling, velocity, feedback, detune, fixed frequency, LFO, pitch EG
and PMS/AMS. Prints measured values against:

  model     - what the engine's own formulas in fm.c say (catches bugs)
  published - published DX7 figures, where there are any (see REFS)

Copyright (c) 2026 CurrentMakers, MIT License.

Usage: tools/fmprobe.py [-k] [probe ...]     (-k keeps the work files)
Work files go to a temporary directory, never into the repo.
Needs numpy and scipy, and tools/render built (make -C tools/render).
"""

import math
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np
from scipy.signal import hilbert

HERE = os.path.dirname(os.path.abspath(__file__))
RENDER = os.path.join(HERE, "render", "render")
FS = 48000

REFS = """Published references used:
  [Y] mod index = pi * 2^(33/16 - TL/8) rad, TL 0 at output level 99 (13.1 rad);
      Yamaha FM index formula as quoted on yamahamusicians.com / yalaorg FM pages
  [M] DX7 owner's manual: fixed frequency 1/10/100/1000 Hz x 10^(fine/100)
  [L] LFO 0.06 Hz at speed 0 .. ~50 Hz at speed 99 (DX21 manual, same LFO family)
No Dexed or other DX7 renderer is available here; everything else is model only."""

# ---------------------------------------------------------------- DX7 data

LEVEL_LOW = [0, 5, 9, 13, 17, 20, 23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 42, 43, 45, 46]


def scale_level(l):
    return LEVEL_LOW[l] if l < 20 else (127 if l > 99 else l + 28)


def op(**kw):
    o = dict(r=[99, 99, 99, 99], l=[99, 99, 99, 0], bp=39, ld=0, rd=0, lc=0, rc=0, rs=0, ams=0, kvs=0,
             ol=0, mode=0, coarse=1, fine=0, det=7)
    o.update(kw)
    return o


def voice(ops=None, alg=32, fb=0, pr=(99, 99, 99, 99), pl=(50, 50, 50, 50), lfs=35, lfd=0, pmd=0, amd=0,
          lfks=1, wave=0, pms=0, name="PROBE"):
    """ops: dict {1..6: op(...)}; missing operators are silent."""
    ops = ops or {}
    b = []
    for n in range(6, 0, -1):
        o = ops.get(n, op())
        b += o["r"] + o["l"] + [o["bp"], o["ld"], o["rd"], o["lc"], o["rc"], o["rs"], o["ams"], o["kvs"],
                                o["ol"], o["mode"], o["coarse"], o["fine"], o["det"]]
    b += list(pr) + list(pl) + [alg - 1, fb, 1, lfs, lfd, pmd, amd, lfks, wave, pms, 24]
    b += list(name.ljust(10)[:10].encode())
    assert len(b) == 155
    cs = (-sum(b)) & 0x7F
    return bytes([0xF0, 0x43, 0x00, 0x00, 0x01, 0x1B] + b + [cs, 0xF7])


def smf(events):
    """events: (ms, bytes). 1 tick = 1 ms (division 1000, 1 s per quarter)."""
    trk = b"\x00\xFF\x51\x03\x0F\x42\x40"
    t = 0
    for ms, data in sorted(events, key=lambda e: e[0]):
        d = int(ms) - t
        t = int(ms)
        v = [d & 0x7F]
        d >>= 7
        while d:
            v.insert(0, 0x80 | (d & 0x7F))
            d >>= 7
        trk += bytes(v) + bytes(data)
    trk += b"\x00\xFF\x2F\x00"
    return b"MThd" + struct.pack(">IHHH", 6, 0, 1, 1000) + b"MTrk" + struct.pack(">I", len(trk)) + trk


WORK = None
COUNT = [0]


def render(syx, notes, length_ms, tail=0.3, cc=()):
    """notes: (note, vel, on_ms, off_ms). Returns the left channel as float, full scale 1."""
    COUNT[0] += 1
    base = os.path.join(WORK, "p%03d" % COUNT[0])
    with open(base + ".syx", "wb") as f:
        f.write(syx)
    ev = [(on, (0x90, n, v)) for n, v, on, off in notes] + [(off, (0x80, n, 0)) for n, v, on, off in notes]
    ev += [(ms, (0xB0, c, v)) for ms, c, v in cc]
    ev.append((length_ms, (0xB0, 120, 0)))     # all sound off at the end
    with open(base + ".mid", "wb") as f:
        f.write(smf(ev))
    subprocess.run([RENDER, "-q", "-v", "1.0", "-t", str(tail), "-x", base + ".syx", base + ".mid", base + ".wav"], check=True)
    with open(base + ".wav", "rb") as f:
        raw = f.read()[44:]
    return np.frombuffer(raw, dtype="<i2")[0::2].astype(np.float64) / 32768.0


# ---------------------------------------------------------------- measurements

def seg(x, t0, t1):
    return x[int(t0 * FS):int(t1 * FS)]


def rms_db(x):
    return 20 * math.log10(math.sqrt(np.mean(x * x)) + 1e-12)


def freq(x):
    """Frequency from interpolated rising zero crossings."""
    s = np.signbit(x)
    i = np.nonzero(s[:-1] & ~s[1:])[0]
    t = i + x[i] / (x[i] - x[i + 1])
    return (len(t) - 1) * FS / (t[-1] - t[0])


def harmonics(x, f0, n):
    w = np.hanning(len(x))
    X = np.abs(np.fft.rfft(x * w))
    df = FS / len(x)
    return np.array([X[int(round(k * f0 / df)) - 2:int(round(k * f0 / df)) + 3].max() for k in range(1, n + 1)])


def env_db(x, smooth_ms=2.0):
    e = np.abs(hilbert(x))
    k = max(1, int(smooth_ms * FS / 1000))
    e = np.convolve(e, np.ones(k) / k, mode="same")
    return 20 * np.log10(e + 1e-9)


def decay_slope(x):
    """dB/s of a falling envelope: 20 ms RMS, straight line fit between -6 and -40 dB of the top."""
    k = int(0.02 * FS)
    n = len(x) // k
    e = 10 * np.log10(np.mean(x[:n * k].reshape(n, k) ** 2, axis=1) + 1e-20)
    top = e[:5].max()
    i = np.nonzero((e < top - 6) & (e > top - 40))[0]
    i = i[:np.argmax(np.diff(i) > 1)] if np.any(np.diff(i) > 1) else i
    if len(i) < 3:
        k = int(0.002 * FS)     # fast decay: finer steps
        n = len(x) // k
        e = 10 * np.log10(np.mean(x[:n * k].reshape(n, k) ** 2, axis=1) + 1e-20)
        top = e[:5].max()
        i = np.nonzero((e < top - 6) & (e > top - 40))[0]
    return -np.polyfit(i * k / FS, e[i], 1)[0]


def cents_track(x, f, smooth_ms):
    """Pitch in cents re f, smoothed, from the instantaneous frequency."""
    fi = inst_freq(x)
    k = max(1, int(smooth_ms * FS / 1000))
    fi = np.convolve(fi, np.ones(k) / k, mode="same")
    return 1200 * np.log2(np.maximum(fi, 1.0) / f)


def inst_freq(x):
    ph = np.unwrap(np.angle(hilbert(x)))
    return np.diff(ph) * FS / (2 * math.pi)


def note_hz(n):
    return 440.0 * 2 ** ((n - 69) / 12)


ROWS = []


def row(probe, setting, measured, model, published="", unit=""):
    ROWS.append((probe, setting, measured, model, published, unit))


def fmt(v):
    if v is None or v == "":
        return "-"
    if isinstance(v, str):
        return v
    return "%.3g" % v


# ---------------------------------------------------------------- probes

def probe_index():
    """OP2 (ratio 1) -> OP1 (ratio 1), alg 1. Fit the index to the harmonic spectrum."""
    f0 = note_hz(57)
    th = 2 * math.pi * np.arange(4096) / 4096
    grid = np.arange(0.0, 25.0, 0.005)
    ref = np.array([np.abs(np.fft.rfft(np.sin(th + i * np.sin(th))))[1:31] for i in grid])
    ref /= np.linalg.norm(ref, axis=1, keepdims=True) + 1e-12
    for ol in (99, 90, 80, 70, 60, 50):
        x = render(voice({1: op(ol=99), 2: op(ol=ol)}, alg=1), [(57, 100, 0, 1500)], 1600)
        h = harmonics(seg(x, 0.3, 1.3), f0, 30)
        h /= np.linalg.norm(h)
        i = grid[np.argmin(np.sum((ref - h) ** 2, axis=1))]
        tl = 127 - scale_level(ol)
        row("mod index", "OL %d" % ol, i, 4 * math.pi * 2 ** (-tl / 8), math.pi * 2 ** (33 / 16 - tl / 8), "rad [Y]")


def probe_level():
    ref = None
    for ol in (99, 90, 80, 60, 40, 30, 20):
        x = render(voice({1: op(ol=ol)}), [(69, 100, 0, 800)], 900)
        d = rms_db(seg(x, 0.2, 0.7))
        ref = d if ref is None else ref
        row("output level", "OL %d%s" % (ol, " (16-bit floor)" if ol < 40 else ""), d - ref, -0.75 * (127 - scale_level(ol)), "", "dB re OL 99")


def eg_model_octaves_per_s(rate, qd=0):
    q = min(63, (rate * 41 >> 6) + qd)
    return ((4 + (q & 3)) << (2 + (q >> 2))) * 44100 / 16777216


def probe_eg():
    # Decay: L1 99 at rate 99, then R2 to L2 0. Slope between -6 and -40 dB.
    for r in (20, 35, 50, 65, 80):
        x = render(voice({1: op(ol=99, r=[99, r, 99, 99], l=[99, 0, 0, 0])}), [(69, 100, 0, 30000)], 30000,
                   tail=0)
        row("EG decay", "R2 %d" % r, decay_slope(x), 6.02 * eg_model_octaves_per_s(r), "", "dB/s")
    # Attack: from L4 0 to L1 99, time to reach -6 dB of the top
    for r in (30, 45, 60, 75):
        x = render(voice({1: op(ol=99, r=[r, 99, 99, 99], l=[99, 99, 99, 0])}), [(69, 100, 0, 20000)], 20000,
                   tail=0)
        e = env_db(x, 2)
        top = e[-int(0.2 * FS):].max()
        t = np.argmax(e > top - 6) / FS
        # model: e starts at EG_JUMP (6.703 oct, 15 = full), e += inc * (17 - e) per 64 samples
        inc = eg_model_octaves_per_s(r) / (FS / 64)
        e_m, n = 6.703, 0
        while e_m < 14.0 and n < 10 ** 7:
            e_m += inc * (17 - e_m)
            n += 1
        row("EG attack", "R1 %d (to -6dB)" % r, t, n * 64 / FS, "", "s")


def probe_kls():
    for curve, name in ((0, "-LIN"), (1, "-EXP")):
        ref = None
        for n in (60, 72, 84, 96):
            x = render(voice({1: op(ol=99, rd=99, rc=curve)}), [(n, 100, 0, 600)], 700)
            d = rms_db(seg(x, 0.2, 0.5))
            ref = d if ref is None else ref
            g = (n - 60) // 3
            exp_scale = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 14, 16, 19, 23, 27, 33, 39, 47, 56, 66, 80, 94, 110,
                         126, 142, 158, 174, 190, 206, 222, 238, 250]
            u = g * 99 * 329 / 4096 if curve == 0 else exp_scale[min(g, 32)] * 99 * 329 / 32768
            row("key level scaling", "%s d99 note %d%s" % (name, n, " (floor)" if d - ref < -60 else ""), d - ref, -0.75 * min(u, 127), "", "dB re C3")


def probe_rs():
    for rs in (0, 7):
        for n in (36, 60, 84):
            x = render(voice({1: op(ol=99, r=[99, 50, 99, 99], l=[99, 0, 0, 0], rs=rs)}), [(n, 100, 0, 8000)],
                       8000, tail=0)
            kr = min(31, max(0, n // 3 - 7))
            row("key rate scaling", "RS %d note %d R2 50" % (rs, n), decay_slope(x),
                6.02 * eg_model_octaves_per_s(50, (rs * kr) >> 3), "", "dB/s")


def probe_vel():
    for kvs in (0, 3, 7):
        ref = None
        for v in (127, 100, 64, 32, 16):
            x = render(voice({1: op(ol=99, kvs=kvs)}), [(69, v, 0, 600)], 700)
            d = rms_db(seg(x, 0.2, 0.5))
            if v == 127:
                ref127 = d
            # model: OL 99 = 127 steps, + KVS * VEL_K * log2(vel / 100) steps, clamped at 127
            row("velocity", "KVS %d vel %d" % (kvs, v), d - ref127,
                0.75 * min(0.0, kvs * 1.5 * math.log2(v / 100)), "", "dB re vel 127")


def probe_fb():
    f0 = note_hz(57)
    n = 9600
    t = np.arange(n)
    grid = np.arange(0.0, 7.0, 0.02)
    refs = []
    for beta in grid:
        w = 2 * math.pi * f0 / FS
        y = np.zeros(n)
        y1 = y2 = 0.0
        for j in range(n):
            v = math.sin(w * j + beta * (y1 + y2) * 0.5)
            y2, y1 = y1, v
            y[j] = v
        h = harmonics(y[2400:], f0, 12)
        refs.append(h / np.linalg.norm(h))
    refs = np.array(refs)
    for fb in range(0, 8):
        x = render(voice({6: op(ol=99)}, alg=32, fb=fb), [(57, 100, 0, 1200)], 1300)
        h = harmonics(seg(x, 0.3, 1.1), f0, 12)
        h /= np.linalg.norm(h)
        b = grid[np.argmin(np.sum((refs - h) ** 2, axis=1))]
        row("feedback", "FB %d (h2 %.1f dB)" % (fb, 20 * math.log10(h[1] / h[0] + 1e-9)), b,
            0 if fb == 0 else 2 * math.pi * 2 ** (fb - 7), "", "rad")


def probe_detune():
    f = note_hz(69)
    for det in (0, 3, 7, 11, 14):
        x = render(voice({1: op(ol=99, det=det)}), [(69, 100, 0, 3000)], 3100)
        c = 1200 * math.log2(freq(seg(x, 0.2, 2.9)) / f)
        row("detune", "DET %d (A4)" % (det - 7), c, (det - 7) * 1.5, "", "cents")


def probe_fixed():
    for coarse, fine in ((1, 0), (2, 0), (2, 50), (3, 0), (3, 30)):
        x = render(voice({1: op(ol=99, mode=1, coarse=coarse, fine=fine)}), [(69, 100, 0, 2000)], 2100)
        e = 10 ** (coarse + fine / 100)
        row("fixed freq", "coarse %d fine %d" % (coarse, fine), freq(seg(x, 0.2, 1.9)), e, e, "Hz [M]")


def lfo_rate(x, t0, t1):
    fi = inst_freq(seg(x, t0, t1))
    fi = fi[200:-200] - np.mean(fi[200:-200])
    k = len(fi) * 8
    F = np.abs(np.fft.rfft(fi * np.hanning(len(fi)), k))
    F[:3] = 0
    return np.argmax(F) * FS / k, fi


def probe_lfo():
    for s in (0, 20, 35, 50, 70, 99):
        dur = 40000 if s == 0 else 6000
        x = render(voice({1: op(ol=99)}, lfs=s, pmd=99, pms=3, wave=4), [(81, 100, 0, dur)], dur, tail=0)
        r, _ = lfo_rate(x, 0.1, dur / 1000 - 0.1)
        pub = {0: 0.06, 99: 50.0}.get(s, "")
        row("LFO speed", "speed %d" % s, r, 0.062 + 0.0047 * s * s, pub, "Hz [L]" if pub else "Hz")
    # Delay: time until the pitch deviation reaches half its final depth
    for d in (0, 30, 60, 99):
        dur = 12000
        x = render(voice({1: op(ol=99)}, lfs=70, lfd=d, pmd=99, pms=3, wave=4), [(81, 100, 0, dur)], dur, tail=0)
        c = cents_track(x, note_hz(81), 2)
        k = int(0.1 * FS)
        n = len(c) // k
        c = c[:n * k].reshape(n, k)
        dev = np.std(c - np.median(c[-10:]), axis=1)[1:]    # skip the first 0.1 s (Hilbert edge)
        final = np.median(dev[-20:])
        t = (np.argmax(dev > final / 2) + 1.5) * k / FS
        ds = 0.0007 * d * d
        fade = (0.05 + 0.5 * ds) if d else 64 / FS
        row("LFO delay", "delay %d (half depth, res 0.1s)" % d, t, ds + fade / 2, "", "s")


def probe_pmsams():
    for pms in (1, 3, 5, 7):
        x = render(voice({1: op(ol=99)}, lfs=35, pmd=99, pms=pms, wave=4), [(69, 100, 0, 4000)], 4000, tail=0)
        c = cents_track(seg(x, 0.2, 3.9), note_hz(69), 1)[1000:-1000]
        c = math.sqrt(2) * np.std(c)     # peak of a sine LFO
        pt = [0, 0.47, 0.94, 1.55, 2.6, 4.3, 7.2, 12.0][pms]
        row("PMS depth", "PMS %d PMD 99" % pms, c, 100 * pt, "", "cents peak")
    for ams in (1, 2, 3):
        x = render(voice({1: op(ol=99, ams=ams)}, lfs=35, amd=99, wave=4), [(69, 100, 0, 4000)], 4000, tail=0)
        e = env_db(seg(x, 0.2, 3.9), 5)[2000:-2000]
        a = [0, 0.259, 0.427, 1.0][ams]
        row("AMS depth", "AMS %d AMD 99" % ams, np.ptp(e), 6.02 * 4 * a, "", "dB p-p")


def probe_pitch_eg():
    for pl in (99, 75, 62, 38, 0):
        x = render(voice({1: op(ol=99)}, pl=(pl, pl, pl, 50)), [(57, 100, 0, 1500)], 1600)
        s = 12 * math.log2(freq(seg(x, 0.8, 1.4)) / note_hz(57))
        xx = (pl - 50) / 50
        row("pitch EG level", "PL %d" % pl, s, 48 * xx * (0.15 + 0.85 * xx * xx), "", "semitones")
    for pr in (30, 50, 70):
        x = render(voice({1: op(ol=99)}, pr=(pr, 99, 99, 99), pl=(62, 62, 62, 50)), [(57, 100, 0, 15000)], 15000,
                   tail=0)
        st = cents_track(x, note_hz(57), 1) / 100
        top = np.median(st[-FS:])
        t = np.argmax(st > top * 0.9) / FS
        xx = 12 / 50
        semis = 48 * xx * (0.15 + 0.85 * xx * xx)
        row("pitch EG rate", "PR1 %d 0 -> %.1f st (90%%)" % (pr, semis), t,
            0.9 * semis / (12 * 0.1 * 2 ** (pr / 9)), "", "s")


PROBES = {"index": probe_index, "level": probe_level, "eg": probe_eg, "kls": probe_kls, "rs": probe_rs,
          "vel": probe_vel, "fb": probe_fb, "detune": probe_detune, "fixed": probe_fixed, "lfo": probe_lfo,
          "pmsams": probe_pmsams, "pitcheg": probe_pitch_eg}


def main():
    global WORK
    args = sys.argv[1:]
    keep = "-k" in args
    args = [a for a in args if a != "-k"]
    if not os.path.exists(RENDER):
        sys.exit("build tools/render first: make -C tools/render")
    WORK = tempfile.mkdtemp(prefix="fmprobe-")
    for name in args or PROBES:
        PROBES[name]()
    print("%-18s %-28s %10s %10s %10s  %s" % ("probe", "setting", "measured", "model", "published", "unit"))
    for p, s, m, mo, pu, u in ROWS:
        dev = ""
        if isinstance(mo, (int, float)) and isinstance(m, (int, float)) and abs(m - mo) > 0.05 * max(abs(mo), 1):
            dev = "  <-- model"
        if isinstance(pu, (int, float)) and abs(m - pu) > 0.05 * max(abs(pu), 1):
            dev += "  <-- published"
        print("%-18s %-28s %10s %10s %10s  %s%s" % (p, s, fmt(m), fmt(mo), fmt(pu), u, dev))
    print()
    print(REFS)
    if keep:
        print("work files in", WORK)
    else:
        subprocess.run(["rm", "-rf", WORK])


if __name__ == "__main__":
    main()
