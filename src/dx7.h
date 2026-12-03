/*----------------------------------------------------------------------------
 | @file           : dx7.h
 | @brief          : DX7 voice data and SysEx patch parsing
 |----------------------------------------------------------------------------
 | @attention
 |
 | Copyright (c) 2026 CurrentMakers
 |
 | Released under the MIT License, see the LICENSE file in the root of
 | the cmsynth repository.
 |
 | Written from the published DX7 SysEx format description only. Values
 | are kept in DX7 units (0-99 etc); the FM engine does the scaling.
 |
 |----------------------------------------------------------------------------*/

#ifndef DX7_H_
#define DX7_H_

#include <stdint.h>
#include <stddef.h>

#define DX7_OPS            6
#define DX7_NAME_LEN       10
#define DX7_VOICE_BYTES    155   // unpacked single voice
#define DX7_PACKED_BYTES   128   // packed voice in a 32 voice bulk dump
#define DX7_BANK_VOICES    32
#define DX7_BANK_SYX_LEN   4104  // F0 43 0n 09 20 00 + 4096 + sum + F7
#define DX7_VOICE_SYX_LEN  163   // F0 43 0n 00 01 1B + 155 + sum + F7
#define DX7_OP_PARAMS      21    // parameters per operator
#define DX7_PARAMS         155   // voice parameters 0-154 (155, op on/off, not kept)

typedef struct {
    uint8_t rate[4];      // EG rate 1-4, 0-99
    uint8_t level[4];     // EG level 1-4, 0-99
    uint8_t break_point;  // keyboard level scaling break point, 0-99 (39 = C3)
    uint8_t left_depth;   // 0-99
    uint8_t right_depth;  // 0-99
    uint8_t left_curve;   // 0-3: -LIN, -EXP, +EXP, +LIN
    uint8_t right_curve;  // 0-3
    uint8_t rate_scaling; // 0-7
    uint8_t amp_mod_sens; // 0-3
    uint8_t vel_sens;     // key velocity sensitivity, 0-7
    uint8_t output_level; // 0-99
    uint8_t osc_mode;     // 0 = ratio, 1 = fixed
    uint8_t coarse;       // 0-31
    uint8_t fine;         // 0-99
    uint8_t detune;       // 0-14, 7 = centre
} dx7_op_t;

typedef struct {
    dx7_op_t op[DX7_OPS];     // op[0] = OP1 ... op[5] = OP6
    uint8_t pitch_rate[4];    // pitch EG rate 1-4, 0-99
    uint8_t pitch_level[4];   // pitch EG level 1-4, 0-99 (50 = no shift)
    uint8_t algorithm;        // 0-31 (shown as 1-32)
    uint8_t feedback;         // 0-7
    uint8_t osc_key_sync;     // 0-1
    uint8_t lfo_speed;        // 0-99
    uint8_t lfo_delay;        // 0-99
    uint8_t lfo_pmd;          // pitch mod depth, 0-99
    uint8_t lfo_amd;          // amp mod depth, 0-99
    uint8_t lfo_key_sync;     // 0-1
    uint8_t lfo_wave;         // 0-5: TRI, SAW DN, SAW UP, SQUARE, SINE, S/HOLD
    uint8_t lfo_pms;          // pitch mod sensitivity, 0-7
    uint8_t transpose;        // 0-48, 24 = C3 (no transpose)
    char name[DX7_NAME_LEN + 1];
} dx7_voice_t;

typedef enum {
    DX7_OK = 0,
    DX7_ERR_FORMAT,     // not a DX7 voice / bank dump
    DX7_ERR_LENGTH,     // truncated or wrong length
    DX7_ERR_CHECKSUM,   // data parsed but the checksum is wrong
} dx7_status_t;

// Unpack one 155 byte single voice / one 128 byte packed bank voice.
// Out of range values are clamped; the return value is how many were.
int dx7_unpack_voice(const uint8_t *data, dx7_voice_t *v);
int dx7_unpack_packed(const uint8_t *data, dx7_voice_t *v);

// DX7 checksum of a data block: the low 7 bits of minus the sum.
uint8_t dx7_checksum(const uint8_t *data, size_t len);

// Parse a SysEx message (F0 ... F7): a 32 voice bulk dump or a single
// voice dump. Fills up to max voices, *count gets the number parsed.
// The voices are filled even on DX7_ERR_CHECKSUM.
dx7_status_t dx7_parse_syx(const uint8_t *syx, size_t len,
                           dx7_voice_t *voices, int max, int *count);

// Single parameter access by DX7 parameter number (as in the parameter
// change SysEx F0 43 1n 0g pp vv F7: number = g * 128 + pp). 0-125 are the
// operators, 21 each with OP6 first, 126-144 pitch EG to transpose,
// 145-154 the name. Set clamps to the range and returns the stored value,
// both return -1 for an unknown number.
int dx7_param_set(dx7_voice_t *v, int num, uint8_t value);
int dx7_param_get(const dx7_voice_t *v, int num);
uint8_t dx7_param_max(int num);

#endif /* DX7_H_ */
