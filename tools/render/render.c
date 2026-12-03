/*----------------------------------------------------------------------------
 | @file           : render.c
 | @brief          : Render a MIDI file to a WAV file with the cmsynth engine
 |----------------------------------------------------------------------------
 | @attention
 |
 | Copyright (c) 2026 CurrentMakers
 |
 | Released under the MIT License, see the LICENSE file in the root of
 | the cmsynth repository.
 |
 |----------------------------------------------------------------------------
 |
 | Builds the portable engine in src/ (synth.c, params.c, midi.c) on the PC,
 | plays a Standard MIDI File through midi_handle_message() and writes the
 | output of synth_process() to a 48 kHz 16-bit stereo WAV file. This is the
 | same code as on the MCUs, so the WAV is what the line out would give,
 | without the DAC. MIDI events are handled between blocks of
 | SYNTH_BLOCK_SIZE frames (1.33 ms), as the firmware does.
 |
 | Usage: render [-t tail_s] [-v volume] [-q] [-x bank.syx -p N [-c ch]] in.mid out.wav
 |----------------------------------------------------------------------------*/

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "synth.h"
#include "midi.h"
#include "dx7.h"

typedef struct {
    uint64_t tick;
    uint32_t order;     // Keeps events with the same tick in file order
    uint8_t status;     // 0xFF: tempo change
    uint8_t data1;
    uint8_t data2;
    uint32_t tempo;     // Microseconds per quarter note
    uint8_t *sysex;     // 0xF0 / 0xF7: SysEx bytes for midi_sysex_bytes()
    uint32_t sysex_len;
} event_t;

static event_t *events;
static size_t event_count, event_cap;

static void die(const char *msg) {
    fprintf(stderr, "render: %s\n", msg);
    exit(1);
}

static void add_event(event_t e) {
    if (event_count == event_cap) {
        event_cap = event_cap ? event_cap * 2 : 4096;
        events = realloc(events, event_cap * sizeof(event_t));
        if (!events) die("out of memory");
    }
    e.order = (uint32_t) event_count;
    events[event_count++] = e;
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3];
}

static uint32_t read_vlq(const uint8_t **p, const uint8_t *end) {
    uint32_t v = 0;
    while (*p < end) {
        uint8_t b = *(*p)++;
        v = (v << 7) | (b & 0x7F);
        if (!(b & 0x80)) break;
    }
    return v;
}

static void parse_track(const uint8_t *p, const uint8_t *end) {
    uint64_t tick = 0;
    uint8_t running = 0;

    while (p < end) {
        tick += read_vlq(&p, end);
        if (p >= end) break;
        uint8_t status = *p;

        if (status == 0xFF) {                   // Meta event
            if (p + 2 > end) break;
            uint8_t type = p[1];
            p += 2;
            uint32_t len = read_vlq(&p, end);
            if (type == 0x51 && len == 3 && p + 3 <= end) {
                add_event((event_t) { .tick = tick, .status = 0xFF,
                        .tempo = ((uint32_t) p[0] << 16) | (p[1] << 8) | p[2] });
            }
            if (type == 0x2F) break;            // End of track
            p += len;
            continue;
        }
        if (status == 0xF0 || status == 0xF7) { // SysEx (F7: continuation)
            p++;
            uint32_t len = read_vlq(&p, end);
            if (len > (uint32_t) (end - p)) die("SysEx runs past the track end");
            uint32_t n = len + (status == 0xF0);
            uint8_t *data = malloc(n ? n : 1);
            if (!data) die("out of memory");
            if (status == 0xF0) data[0] = 0xF0;
            memcpy(data + (status == 0xF0), p, len);
            add_event((event_t) { .tick = tick, .status = status, .sysex = data, .sysex_len = n });
            p += len;
            continue;
        }

        if (status & 0x80) {
            running = status;
            p++;
        } else if (!running) {
            die("data byte without status in track");
        }
        uint8_t type = running & 0xF0;
        uint8_t d1 = p < end ? *p++ : 0;
        uint8_t d2 = 0;
        if (type != 0xC0 && type != 0xD0) {
            d2 = p < end ? *p++ : 0;
        }
        add_event((event_t) { .tick = tick, .status = running, .data1 = d1, .data2 = d2 });
    }
}

static int cmp_event(const void *a, const void *b) {
    const event_t *x = a, *y = b;
    if (x->tick != y->tick) return x->tick < y->tick ? -1 : 1;
    return x->order < y->order ? -1 : (x->order > y->order);
}

static uint16_t parse_midi(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open the MIDI file");
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(size);
    if (!buf || fread(buf, 1, size, f) != (size_t) size) die("cannot read the MIDI file");
    fclose(f);

    if (size < 14 || memcmp(buf, "MThd", 4)) die("not a Standard MIDI File");
    uint32_t hlen = be32(buf + 4);
    uint16_t ntracks = (buf[10] << 8) | buf[11];
    uint16_t division = (buf[12] << 8) | buf[13];
    if (division & 0x8000) die("SMPTE time division is not supported");

    const uint8_t *p = buf + 8 + hlen;
    const uint8_t *end = buf + size;
    for (int t = 0; t < ntracks && p + 8 <= end; t++) {
        uint32_t len = be32(p + 4);
        const uint8_t *data = p + 8;
        const uint8_t *tend = data + len > end ? end : data + len;
        if (!memcmp(p, "MTrk", 4)) parse_track(data, tend);
        p = tend;
    }
    free(buf);

    qsort(events, event_count, sizeof(event_t), cmp_event);
    return division;
}

static void write_le16(FILE *f, uint16_t v) {
    fputc(v & 0xFF, f);
    fputc(v >> 8, f);
}

static void write_le32(FILE *f, uint32_t v) {
    write_le16(f, v & 0xFFFF);
    write_le16(f, v >> 16);
}

static void write_wav_header(FILE *f, uint32_t frames) {
    uint32_t data = frames * 4;
    fwrite("RIFF", 1, 4, f);
    write_le32(f, 36 + data);
    fwrite("WAVEfmt ", 1, 8, f);
    write_le32(f, 16);
    write_le16(f, 1);                   // PCM
    write_le16(f, 2);                   // Stereo
    write_le32(f, SAMPLE_FREQ);
    write_le32(f, SAMPLE_FREQ * 4);
    write_le16(f, 4);
    write_le16(f, 16);
    fwrite("data", 1, 4, f);
    write_le32(f, data);
}

// Load voice n (1-32) of a DX7 .syx file into a channel (1-16), FM engine
static void load_syx(const char *path, int n, int channel, int quiet) {
    static uint8_t buf[DX7_BANK_SYX_LEN + 16];
    static dx7_voice_t voices[DX7_BANK_VOICES];
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open the .syx file");
    size_t len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    int count = 0;
    dx7_status_t st = dx7_parse_syx(buf, len, voices, DX7_BANK_VOICES, &count);
    if (st != DX7_OK && st != DX7_ERR_CHECKSUM) die("not a DX7 voice or bank dump");
    if (st == DX7_ERR_CHECKSUM) fprintf(stderr, "render: warning, .syx checksum is wrong\n");
    if (n < 1 || n > count) die("no such voice in the .syx file");
    if (channel < 1 || channel > SYNTH_CHANNELS) die("channel must be 1-16");
    synth_load_dx7((uint8_t) (channel - 1), &voices[n - 1]);
    if (!quiet) printf("FM voice %d \"%s\" on channel %d\n", n, voices[n - 1].name, channel);
}

static void usage(void) {
    fprintf(stderr,
            "Usage: render [-t tail_s] [-v volume] [-q] [-x bank.syx -p N [-c ch]] in.mid out.wav\n"
            "  -t  longest time to let notes ring out after the last event (default 10 s)\n"
            "  -v  master volume 0.0-1.0 (default 0.5, as the firmware)\n"
            "  -q  quiet, no summary\n"
            "  -x  DX7 .syx file (32 voice bank or single voice) for the FM engine\n"
            "  -p  voice number in the bank, 1-32 (default 1)\n"
            "  -c  MIDI channel 1-16 that gets the voice (default 1)\n");
    exit(2);
}

int main(int argc, char **argv) {
    double tail_s = 10.0;
    float volume = 0.5f;
    int quiet = 0;
    const char *syx_path = NULL;
    int syx_voice = 1, syx_channel = 1;
    int opt;
    while ((opt = getopt(argc, argv, "t:v:qx:p:c:h")) != -1) {
        switch (opt) {
        case 't': tail_s = atof(optarg); break;
        case 'v': volume = (float) atof(optarg); break;
        case 'q': quiet = 1; break;
        case 'x': syx_path = optarg; break;
        case 'p': syx_voice = atoi(optarg); break;
        case 'c': syx_channel = atoi(optarg); break;
        default: usage();
        }
    }
    if (argc - optind != 2) usage();

    uint16_t division = parse_midi(argv[optind]);

    FILE *out = fopen(argv[optind + 1], "wb");
    if (!out) die("cannot create the WAV file");
    write_wav_header(out, 0);

    synth_init();
    synth_set_master_volume(volume);
    if (syx_path)
        load_syx(syx_path, syx_voice, syx_channel, quiet);

    int16_t block[SYNTH_BLOCK_SIZE * 2];
    uint64_t frames = 0;
    size_t next = 0;
    double tempo = 500000.0;            // 120 BPM until told otherwise
    uint64_t tempo_tick = 0;
    double tempo_time = 0.0;            // Seconds at tempo_tick
    int peak_voices = 0;
    int16_t peak = 0;
    uint64_t clipped = 0;

    // Seconds of an event's tick under the current tempo map
    #define TICK_TIME(t) (tempo_time + (double) ((t) - tempo_tick) * tempo / (1e6 * division))

    uint64_t tail_frames = 0;
    const uint64_t max_tail = (uint64_t) (tail_s * SAMPLE_FREQ);

    for (;;) {
        double now = (double) frames / SAMPLE_FREQ;
        while (next < event_count && TICK_TIME(events[next].tick) <= now) {
            event_t *e = &events[next++];
            if (e->status == 0xFF) {
                tempo_time = TICK_TIME(e->tick);
                tempo_tick = e->tick;
                tempo = e->tempo;
            } else if (e->status == 0xF0 || e->status == 0xF7) {
                midi_sysex_bytes(e->sysex, e->sysex_len);
            } else {
                midi_handle_message(e->status, e->data1, e->data2);
            }
        }

        int active = synth_active_voices();
        if (active > peak_voices) peak_voices = active;
        if (next >= event_count) {
            if (active == 0 || tail_frames >= max_tail) break;
            tail_frames += SYNTH_BLOCK_SIZE;
        }

        synth_process(block);
        for (int i = 0; i < SYNTH_BLOCK_SIZE * 2; i++) {
            int16_t s = block[i];
            int16_t a = s < 0 ? (s == INT16_MIN ? INT16_MAX : -s) : s;
            if (a > peak) peak = a;
            if (a >= 32767) clipped++;
            write_le16(out, (uint16_t) s);
        }
        frames += SYNTH_BLOCK_SIZE;
    }

    fseek(out, 0, SEEK_SET);
    write_wav_header(out, (uint32_t) frames);
    fclose(out);

    if (!quiet) {
        printf("%s: %.2f s, %zu events, peak %d voices (of %d), peak level %.1f%%, %llu clipped samples\n",
                argv[optind + 1], (double) frames / SAMPLE_FREQ, event_count, peak_voices, MAX_VOICES,
                peak * 100.0 / 32767.0, (unsigned long long) clipped);
    }
    return 0;
}
