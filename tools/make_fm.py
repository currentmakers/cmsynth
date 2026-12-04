#!/usr/bin/env python3
"""FM versions of the demo songs: DX7 voices on the melodic channels.

Usage: make_fm.py [song ...]          (default: all songs in SONGS)
       make_fm.py --solo CH song      (only channel CH's notes, for level checks)
       make_fm.py --list              (the voices of the bank)

Reads a demo MIDI file from midi/, keeps it as it is and adds a track that
sends a DX7 single voice dump to each FM channel (from a 32 voice bank,
syx/rom1a.syx by default) plus CC 3 to put the channel on the FM engine.
The mix is set per channel: a gain on the song's own CC 7 (volume) events
and a velocity offset. Drum channels stay on their subtractive patches.

The banks are Yamaha's: syx/ is not in git. ROM1A is at
yamahablackboxes.com/patches/dx7/factory/rom1a.syx.
"""
import os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
BANK = os.path.join(ROOT, 'syx', 'rom1a.syx')

# song: source, channels {ch (1-16): (voice 1-32 or None, CC 7 gain, velocity offset)}
# None keeps the channel's subtractive patch and only changes its level.
# Optional: gain (all channels' CC 7), transpose {ch: semitones}; layers [(from ch, to ch, semitones,
# CC 7, CC 10)] copy a channel's notes to a free channel (listed in ch too).
SONGS = {
    # Levels set by rendering each channel on its own (tools/render) and
    # comparing loudness: the FM voices came out up to 28 dB over the drums
    'popcorn2-fm': dict(src='popcorn2', ch={
        5: (14, 1.0, 0),     # lead: SYN-LEAD 1
        1: (15, 1.55, 0),    # bass: BASS 1
        2: (11, 0.75, 0),    # E.PIANO 1
        3: (4, 1.0, 0),      # STRINGS 1
        6: (4, 0.8, 0),      # STRINGS 1
        7: (22, 0.6, 0),     # MARIMBA
        4: (21, 1.7, 0),     # VIBE 1
        8: (21, 0.75, 0),    # VIBE 1
        10: (None, 3.4, 0),  # kick
        11: (None, 4.0, 0),  # snare
        12: (None, 6.3, 0),  # hi-hats
        13: (None, 2.2, 0),  # cymbals
        14: (None, 2.0, 0),  # toms
    }, gain=1.6),
    # Axe From The 80s by Thomasso (LMMS demo, Artistic 2.0) with the DX7's
    # own 80s sounds: the slap bass sample becomes BASS 1 two octaves down,
    # the lead is doubled an octave lower on BRASS 1
    'thomasso-axefromthe80s-fm': dict(src='thomasso-axefromthe80s', ch={
        1: (4, 1.15, 0),      # pad: STRINGS 1
        2: (14, 0.66, 0),     # lead: SYN-LEAD 1
        4: (1, 1.0, 0),      # lead an octave down: BRASS 1
        3: (15, 2.85, 0),     # bass: BASS 1
        10: (None, 2.4, 0),  # kick
        11: (None, 3.35, 0),  # snare
        12: (None, 5.5, 0),  # hi-hats
        14: (None, 1.25, 0),  # toms
    }, gain=1.6, transpose={3: -24}, layers=[(2, 4, -12, 10, 40)]),
}


# ---------------------------------------------------------------------------
# DX7 voices

def bank_voices(path=BANK):
    """32 packed voices (128 bytes each) of a 4104 byte bank dump."""
    d = open(path, 'rb').read()
    if len(d) != 4104 or d[:6] != bytes([0xF0, 0x43, 0x00, 0x09, 0x20, 0x00]):
        sys.exit('%s: not a DX7 32 voice bank' % path)
    return [d[6 + 128 * i:6 + 128 * (i + 1)] for i in range(32)]


def unpack(p):
    """Packed bank voice (128 bytes) -> single voice parameters (155 bytes)."""
    v = []
    for o in range(6):          # OP6 first, as in both formats
        q = p[17 * o:17 * (o + 1)]
        v += list(q[0:11])      # R1-4, L1-4, break point, left/right depth
        v += [q[11] & 3, q[11] >> 2 & 3, q[12] & 7, q[13] & 3, q[13] >> 2 & 7, q[14], q[15] & 1, q[15] >> 1 & 31,
              q[16], q[12] >> 3 & 15]
    v += list(p[102:110])       # pitch EG rates and levels
    v += [p[110] & 31, p[111] & 7, p[111] >> 3 & 1, p[112], p[113], p[114], p[115],
          p[116] & 1, p[116] >> 1 & 7, p[116] >> 4 & 7, p[117]]
    v += list(p[118:128])       # name
    return v


def name(p):
    return bytes(p[118:128]).decode('ascii', 'replace').strip()


def single_dump(p, ch):
    """SysEx data (without the F0) of a single voice dump to channel ch (1-16)."""
    v = unpack(p)
    return bytes([0x43, ch - 1, 0x00, 0x01, 0x1B] + v + [-sum(v) & 0x7F, 0xF7])


# ---------------------------------------------------------------------------
# Standard MIDI Files, events kept as raw bytes

def varlen(d, i):
    v = 0
    while True:
        b = d[i]
        i += 1
        v = (v << 7) | (b & 0x7F)
        if not b & 0x80:
            return v, i


def wvarlen(v):
    out = [v & 0x7F]
    v >>= 7
    while v:
        out.insert(0, v & 0x7F | 0x80)
        v >>= 7
    return bytes(out)


def read_smf(path):
    """(division, tracks), a track is [(tick, event bytes)] with running status expanded."""
    d = open(path, 'rb').read()
    _, ntracks, div = struct.unpack('>HHH', d[8:14])
    i = 8 + struct.unpack('>I', d[4:8])[0]
    tracks = []
    for _ in range(ntracks):
        length = struct.unpack('>I', d[i + 4:i + 8])[0]
        j, end, t, run, ev = i + 8, i + 8 + length, 0, 0, []
        i = end
        while j < end:
            dt, j = varlen(d, j)
            t += dt
            b = d[j]
            if b == 0xFF:
                n, k = varlen(d, j + 2)
                if d[j + 1] != 0x2F:        # end of track: write_smf adds it
                    ev.append((t, d[j:k + n]))
                j = k + n
            elif b in (0xF0, 0xF7):
                n, k = varlen(d, j + 1)
                ev.append((t, bytes([b]) + d[k:k + n]))
                j = k + n
            else:
                if b & 0x80:
                    run = b
                    j += 1
                size = 1 if run & 0xF0 in (0xC0, 0xD0) else 2
                ev.append((t, bytes([run]) + d[j:j + size]))
                j += size
        tracks.append(ev)
    return div, tracks


def write_smf(path, div, tracks):
    out = b'MThd' + struct.pack('>IHHH', 6, 1, len(tracks), div)
    for ev in tracks:
        data, last = b'', 0
        for t, e in ev:
            assert t >= last, 'events out of order'
            data += wvarlen(t - last)
            last = t
            if e[0] in (0xF0, 0xF7):    # SysEx: F0, length, data
                data += e[:1] + wvarlen(len(e) - 1) + e[1:]
            else:
                data += e
        data += b'\x00\xFF\x2F\x00'
        out += b'MTrk' + struct.pack('>I', len(data)) + data
    open(path, 'wb').write(out)


# ---------------------------------------------------------------------------

def make(song, solo=None):
    cfg = SONGS[song]
    voices = bank_voices(cfg.get('bank', BANK))
    div, tracks = read_smf(os.path.join(ROOT, 'midi', cfg['src'] + '.mid'))
    fm = {ch: c for ch, c in cfg['ch'].items()}
    transpose, clamped = cfg.get('transpose', {}), set()
    for src, dst, semis, vol, pan in cfg.get('layers', ()):
        for ev in tracks:
            ev += [(t, bytes([e[0] & 0xF0 | dst - 1, e[1] + semis, e[2]])) for t, e in ev
                   if e[0] & 0xF0 in (0x80, 0x90) and (e[0] & 0x0F) + 1 == src]
            ev.sort(key=lambda x: x[0])     # stable: end of track stays last
    for ev in tracks:
        for n, (t, e) in enumerate(ev):
            if e[0] >= 0xF0:
                if e[0] == 0xF0 and len(e) > 4 and e[1] == 0x43:
                    sys.exit('%s already has DX7 SysEx' % cfg['src'])
                continue
            kind, ch = e[0] & 0xF0, (e[0] & 0x0F) + 1
            if kind == 0xB0 and e[1] == 3:
                sys.exit('%s sets the engine (CC 3) itself' % cfg['src'])
            if ch not in fm:
                continue
            _, gain, vel = fm[ch]
            if kind == 0xB0 and e[1] == 7:
                v = round(e[2] * gain * cfg.get('gain', 1.0))
                clamped.add(ch) if v > 127 else None
                ev[n] = (t, bytes([e[0], 7, min(127, v)]))
            elif kind == 0x90 and e[2] > 0:
                ev[n] = (t, bytes([e[0], e[1] + transpose.get(ch, 0), max(1, min(127, e[2] + vel))]))
            elif kind in (0x80, 0x90):
                ev[n] = (t, bytes([e[0], e[1] + transpose.get(ch, 0), e[2]]))
    if clamped:
        print('%s: CC 7 clamped at 127 on channel %s' % (song, ', '.join(map(str, sorted(clamped)))))
    if solo:
        for ev in tracks:
            ev[:] = [(t, e) for t, e in ev
                     if not (e[0] & 0xF0 in (0x80, 0x90) and (e[0] & 0x0F) + 1 != solo)]
    # The voices go out at tick 1, after the song's patch CCs have started;
    # CC 3 at tick 2 puts the channel on the FM engine (the dump does too)
    init = []
    for ch, (voice, _, _) in sorted(fm.items()):
        if voice:
            init.append((1, b'\xF0' + single_dump(voices[voice - 1], ch)))
            init.append((2, bytes([0xB0 | ch - 1, 3, 64])))
    for src, dst, semis, vol, pan in cfg.get('layers', ()):
        init += [(2, bytes([0xB0 | dst - 1, 7, min(127, round(vol * cfg.get('gain', 1.0)))])), (2, bytes([0xB0 | dst - 1, 10, pan]))]
    tracks.append(sorted(init, key=lambda x: x[0]))
    out = os.path.join(ROOT, 'midi', song + '.mid')
    if solo:
        out = os.path.join(os.environ.get('SOLO_DIR', '.'), '%s-ch%d.mid' % (song, solo))
    write_smf(out, div, tracks)
    print('%s: %s' % (os.path.relpath(out), ', '.join(
        'ch%d %s' % (ch, name(voices[v - 1])) for ch, (v, _, _) in sorted(fm.items()) if v)))


def main():
    a = sys.argv[1:]
    if a[:1] == ['--list']:
        for i, p in enumerate(bank_voices()):
            print('%2d %s' % (i + 1, name(p)))
        return
    solo = None
    if a[:1] == ['--solo']:
        solo, a = int(a[1]), a[2:]
    for song in a or SONGS:
        make(song, solo)


if __name__ == '__main__':
    main()
