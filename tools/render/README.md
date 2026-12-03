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

The summary gives the length, the peak number of voices in use, the peak
level and the number of clipped samples:

    popcorn2.wav: 155.61 s, 7324 events, peak 21 voices (of 32), peak level 9.3%, 0 clipped samples

SysEx in the MIDI file is skipped for now. `host/tusb.h` is a stand-in for
TinyUSB so `midi.c` builds unchanged.
