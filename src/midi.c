/*----------------------------------------------------------------------------
 | @file           : midi.c
 | @brief          : USB MIDI input handling
 |----------------------------------------------------------------------------
 | @attention
 |
 | Copyright (c) 2026 CurrentMakers
 |
 | Released under the MIT License, see the LICENSE file in the root of
 | the cmsynth repository.
 |
 |----------------------------------------------------------------------------*/

#include <stdio.h>
#include <string.h>

#include "tusb.h"
#include "synth.h"
#include "params.h"
#include "midi.h"
#include "dx7.h"
#include "store.h"

// Log received MIDI messages on the UART (blocking printf, can cause audio dropouts)
#ifndef MIDI_LOG
#define MIDI_LOG 1
#endif

#if MIDI_LOG
#define LOG(...) printf(__VA_ARGS__)
#else
#define LOG(...) do { } while (0)
#endif

#define MIDI_NOTE_OFF       0x80
#define MIDI_NOTE_ON        0x90
#define MIDI_CONTROL_CHANGE 0xB0
#define MIDI_PROGRAM_CHANGE 0xC0
#define MIDI_PITCH_BEND     0xE0

#define CC_MOD_WHEEL        1
#define CC_MOD_WHEEL_LSB    33
#define CC_SUSTAIN          64
#define CC_ALL_SOUND_OFF    120
#define CC_RESET_ALL        121
#define CC_ALL_NOTES_OFF    123

static uint8_t mod_wheel_msb[SYNTH_CHANNELS];

// DX7 SysEx receive. A message is collected here (the largest we take is a
// 32 voice bulk dump) and parsed when F7 arrives, from tud_task() in the
// main loop, so never in the middle of rendering a block. Rules:
//  - single voice dump (F0 43 0n 00 01 1B ...): loaded into channel n+1,
//    which switches to the FM engine
//  - 32 voice bulk dump (F0 43 0n 09 20 00 ...): kept as the voice bank
//    (packed, 4 KB) and voice 1 is loaded into channel n+1
//  - parameter change (F0 43 1n 0g pp vv F7): DX7 voice parameter
//    g * 128 + pp of channel n+1 set to vv (DX7 units)
//  - program change p on a channel with the FM engine loads bank voice
//    p % 32 once a bank has arrived, otherwise patch slot p (store.h)
// Messages with a wrong checksum are dropped, longer ones are ignored.
static uint8_t sysex_buf[DX7_BANK_SYX_LEN];
static size_t sysex_len;
static uint8_t sysex_active, sysex_overflow;
static uint8_t dx7_bank[DX7_BANK_VOICES * DX7_PACKED_BYTES];
static uint8_t dx7_bank_valid;

static void midi_load_bank_voice(uint8_t channel, uint8_t program) {
    dx7_voice_t v;
    dx7_unpack_packed(dx7_bank + (program % DX7_BANK_VOICES) * DX7_PACKED_BYTES, &v);
    synth_load_dx7(channel, &v);
    LOG("Ch %2d DX7 voice %d \"%s\"\n", channel + 1, program % DX7_BANK_VOICES + 1, v.name);
}

static void midi_sysex_done(void) {
    const uint8_t *s = sysex_buf;
    // cmsynth patch store (non-commercial ID 7D): F0 7D 01|02 <channel> <slot> F7
    if (sysex_len == 6 && s[1] == 0x7D && (s[2] == 1 || s[2] == 2)) {
        int r = s[2] == 1 ? store_save(s[3], s[4]) : store_load(s[3], s[4]);
        LOG("Ch %2d %s slot %d: %s\n", s[3] + 1, s[2] == 1 ? "save to" : "load from", s[4] + 1,
            r == 0 ? "ok" : "failed");
        (void) r;
        return;
    }
    if (sysex_len == 7 && s[1] == 0x43 && (s[2] & 0xF0) == 0x10 && (s[3] & 0x7C) == 0) {
        uint8_t channel = s[2] & 0x0F;
        int num = (s[3] << 7) | s[4];
        int v = param_set_dx7(channel, num, s[5]);
        LOG("Ch %2d DX7 param %d = %d\n", channel + 1, num, v);
        (void) v;
        return;
    }
    dx7_voice_t v;
    int count;
    // Only the header and the checksum: a bank is unpacked one voice at a time
    dx7_status_t st = dx7_parse_syx(s, sysex_len, &v, 1, &count);
    if (st != DX7_OK) {
        LOG("SysEx %u bytes ignored (%s)\n", (unsigned) sysex_len,
            st == DX7_ERR_CHECKSUM ? "checksum" : "not a DX7 voice");
        return;
    }
    uint8_t channel = s[2] & 0x0F;
    if (s[3] == 9) {
        memcpy(dx7_bank, s + 6, sizeof(dx7_bank));
        dx7_bank_valid = 1;
        LOG("DX7 bank received\n");
        midi_load_bank_voice(channel, 0);
    } else {
        synth_load_dx7(channel, &v);
        LOG("Ch %2d DX7 voice \"%s\"\n", channel + 1, v.name);
    }
}

void midi_sysex_bytes(const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (b == 0xF0) {
            sysex_active = 1;
            sysex_overflow = 0;
            sysex_len = 0;
        } else if (!sysex_active || (b >= 0xF8)) {
            continue;   // Not in a SysEx, or a real time byte inside one
        }
        if (sysex_len < sizeof(sysex_buf))
            sysex_buf[sysex_len++] = b;
        else
            sysex_overflow = 1;
        if (b == 0xF7) {
            sysex_active = 0;
            if (!sysex_overflow)
                midi_sysex_done();
            else
                LOG("SysEx too long, ignored\n");
        } else if (b & 0x80 && b != 0xF0) {
            sysex_active = 0;   // Another status byte ends it unfinished
        }
    }
}

static void midi_control_change(uint8_t channel, uint8_t cc, uint8_t value) {
    switch (cc) {
    case CC_MOD_WHEEL:
        mod_wheel_msb[channel] = value;
        synth_mod_wheel(channel, (float) value / 127.0f);
        LOG("Ch %2d Mod wheel %d\n", channel + 1, value);
        return;
    case CC_MOD_WHEEL_LSB:
        synth_mod_wheel(channel, (float) ((mod_wheel_msb[channel] << 7) | value) / 16383.0f);
        return;
    case CC_SUSTAIN:
        synth_sustain(channel, value >= 64);
        LOG("Ch %2d Sustain %s\n", channel + 1, value >= 64 ? "on" : "off");
        return;
    case CC_ALL_SOUND_OFF:
        synth_all_sound_off(channel);
        LOG("Ch %2d All sound off\n", channel + 1);
        return;
    case CC_RESET_ALL:
        synth_pitch_bend(channel, 0);
        synth_mod_wheel(channel, 0.0f);
        synth_sustain(channel, 0);
        LOG("Ch %2d Reset controllers\n", channel + 1);
        return;
    case CC_ALL_NOTES_OFF:
        synth_all_notes_off(channel);
        LOG("Ch %2d All notes off\n", channel + 1);
        return;
    }

    const param_def_t *param = param_set_cc(channel, cc, value);
    int op, v;
    (void) op; (void) v;
    const char *fm_name;
    if (param) {
        LOG("Ch %2d CC %3d = %3d -> %s\n", channel + 1, cc, value, param->name);
    } else if ((fm_name = param_set_fm_cc(channel, cc, value, &op, &v)) != NULL) {
        if (op)
            LOG("Ch %2d CC %3d = %3d -> OP%d %s %d\n", channel + 1, cc, value, op, fm_name, v);
        else
            LOG("Ch %2d CC %3d = %3d -> %s %d\n", channel + 1, cc, value, fm_name, v);
    } else {
        LOG("Ch %2d CC %3d = %3d (unmapped)\n", channel + 1, cc, value);
    }
}

void midi_handle_message(uint8_t status, uint8_t data1, uint8_t data2) {
    uint8_t channel = status & 0x0F;

    switch (status & 0xF0) {
    case MIDI_NOTE_ON:
        if (data2 > 0) {
            LOG("Ch %2d On : %d\n", channel + 1, data1);
            synth_note_on(channel, data1, data2);
            break;
        }
        // Note On with velocity 0 is Note Off
        /* fall through */

    case MIDI_NOTE_OFF:
        LOG("Ch %2d Off: %d\n", channel + 1, data1);
        synth_note_off(channel, data1);
        break;

    case MIDI_CONTROL_CHANGE:
        midi_control_change(channel, data1, data2);
        break;

    case MIDI_PROGRAM_CHANGE:
        // A bank voice on an FM channel once a DX7 bank has arrived, else a stored slot
        if (dx7_bank_valid && synth_get_patch(channel)->engine == ENGINE_FM)
            midi_load_bank_voice(channel, data1);
        else if (store_load(channel, data1) == 0)
            LOG("Ch %2d Program %d: slot loaded\n", channel + 1, data1);
        else
            LOG("Ch %2d Program %d (ignored)\n", channel + 1, data1);
        break;

    case MIDI_PITCH_BEND:
        synth_pitch_bend(channel, (int16_t) (((data2 << 7) | data1) - 8192));
        break;

    default:
        break;
    }
}

// TinyUSB callback: MIDI data received
void tud_midi_rx_cb(uint8_t itf) {
    (void) itf;
    uint8_t packet[4];

    while (tud_midi_packet_read(packet)) {
        // packet[0]: cable number (high nibble) + code index (low nibble)
        switch (packet[0] & 0x0F) {
        case 0x4:   // SysEx starts or continues, 3 bytes
        case 0x7:   // SysEx ends with 3 bytes
            midi_sysex_bytes(&packet[1], 3);
            break;
        case 0x5:   // SysEx ends with 1 byte (or a 1 byte system common)
            midi_sysex_bytes(&packet[1], 1);
            break;
        case 0x6:   // SysEx ends with 2 bytes
            midi_sysex_bytes(&packet[1], 2);
            break;
        default:
            midi_handle_message(packet[1], packet[2], packet[3]);
            break;
        }
    }
}
