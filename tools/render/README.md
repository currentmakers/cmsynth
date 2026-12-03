# render - cmsynth on the PC

Builds the synth engine in `src/` (the same `synth.c`, `params.c` and
`midi.c` as the firmware) for the PC and renders a Standard MIDI File to a
48 kHz 16-bit stereo WAV file. What comes out is what the line out gives,
without the DAC. MIDI events are handled between blocks of 64 frames
(1.33 ms), as on the boards.

It is the test bench for engine work: render, listen, analyse, compare with
a reference, without flashing a board.

    cd tools/render
    make                         # 32 voices, as the RP2354 and the STM32H723
    make clean all MAX_VOICES=8  # 8 voices, as the STM32F407
    ./render ../../midi/popcorn2.mid popcorn2.wav

Options:

- `-t seconds` - longest time notes may ring out after the last event
  (default 10, it stops earlier when all voices are silent)
- `-v volume` - master volume 0.0-1.0 (default 0.5, as the firmware)
- `-q` - no summary line
- `-x bank.syx` - a DX7 voice for the FM engine: a 32 voice bank or a
  single voice dump
- `-p N` - voice number in the bank, 1-32 (default 1)
- `-c ch` - MIDI channel 1-16 that gets the voice and the FM engine
  (default 1)

For example ROM1A E.PIANO 1. The banks are Yamaha's and `syx/` is not in
git; ROM1A is at yamahablackboxes.com/patches/dx7/factory/rom1a.syx.

    ./render -x ../../syx/rom1a.syx -p 11 song.mid epiano.wav

The summary gives the length, the peak number of voices in use, the peak
level and the number of clipped samples:

    popcorn2.wav: 155.61 s, 7324 events, peak 21 voices (of 32), peak level 9.3%, 0 clipped samples

SysEx in the MIDI file goes through `midi_sysex_bytes()` like USB MIDI, so a
DX7 voice or bank dump in the file loads an FM voice (see `src/midi.c`).
`host/tusb.h` is a stand-in for
TinyUSB so `midi.c` builds unchanged.
