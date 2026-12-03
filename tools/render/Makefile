# Build the cmsynth engine (src/) on the PC as a MIDI to WAV renderer.
#
#   make                    32 voices, as the RP2354 and the STM32H723
#   make MAX_VOICES=8       as the STM32F407

MAX_VOICES ?= 32
SRC = ../../src

CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra
CFLAGS += -std=gnu11 -DMAX_VOICES=$(MAX_VOICES) -DMIDI_LOG=0 -I$(SRC) -Ihost
LDLIBS = -lm

OBJS = render.o synth.o params.o midi.o fm.o dx7.o

render: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: $(SRC)/%.c $(SRC)/synth.h $(SRC)/params.h $(SRC)/midi.h $(SRC)/fm.h $(SRC)/dx7.h
	$(CC) $(CFLAGS) -c -o $@ $<

render.o: render.c $(SRC)/synth.h $(SRC)/midi.h $(SRC)/fm.h $(SRC)/dx7.h

clean:
	rm -f render $(OBJS)

.PHONY: clean
