/*----------------------------------------------------------------------------
 | @file           : dx7.c
 | @brief          : DX7 SysEx patch parsing (see dx7.h)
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

#include "dx7.h"

// Clamp a value to max, counting the clamps.
static uint8_t lim(uint8_t x, uint8_t max, int *bad) {
    if (x > max) {
        (*bad)++;
        return max;
    }
    return x;
}

static void copy_name(char *dst, const uint8_t *src) {
    for (int i = 0; i < DX7_NAME_LEN; i++) {
        uint8_t c = src[i] & 0x7f;
        dst[i] = (c >= 32 && c < 127) ? (char) c : ' ';
    }
    dst[DX7_NAME_LEN] = 0;
}

// Both formats store the operators OP6 first.
int dx7_unpack_voice(const uint8_t *d, dx7_voice_t *v) {
    int bad = 0;
    for (int n = 0; n < DX7_OPS; n++) {
        const uint8_t *p = d + 21 * n;
        dx7_op_t *o = &v->op[DX7_OPS - 1 - n];
        for (int i = 0; i < 4; i++) {
            o->rate[i] = lim(p[i], 99, &bad);
            o->level[i] = lim(p[4 + i], 99, &bad);
        }
        o->break_point = lim(p[8], 99, &bad);
        o->left_depth = lim(p[9], 99, &bad);
        o->right_depth = lim(p[10], 99, &bad);
        o->left_curve = lim(p[11], 3, &bad);
        o->right_curve = lim(p[12], 3, &bad);
        o->rate_scaling = lim(p[13], 7, &bad);
        o->amp_mod_sens = lim(p[14], 3, &bad);
        o->vel_sens = lim(p[15], 7, &bad);
        o->output_level = lim(p[16], 99, &bad);
        o->osc_mode = lim(p[17], 1, &bad);
        o->coarse = lim(p[18], 31, &bad);
        o->fine = lim(p[19], 99, &bad);
        o->detune = lim(p[20], 14, &bad);
    }
    for (int i = 0; i < 4; i++) {
        v->pitch_rate[i] = lim(d[126 + i], 99, &bad);
        v->pitch_level[i] = lim(d[130 + i], 99, &bad);
    }
    v->algorithm = lim(d[134], 31, &bad);
    v->feedback = lim(d[135], 7, &bad);
    v->osc_key_sync = lim(d[136], 1, &bad);
    v->lfo_speed = lim(d[137], 99, &bad);
    v->lfo_delay = lim(d[138], 99, &bad);
    v->lfo_pmd = lim(d[139], 99, &bad);
    v->lfo_amd = lim(d[140], 99, &bad);
    v->lfo_key_sync = lim(d[141], 1, &bad);
    v->lfo_wave = lim(d[142], 5, &bad);
    v->lfo_pms = lim(d[143], 7, &bad);
    v->transpose = lim(d[144], 48, &bad);
    copy_name(v->name, d + 145);
    return bad;
}

// The packed format squeezes some fields into shared bytes. Unused bits
// are masked off (some banks carry junk there), then values are clamped.
int dx7_unpack_packed(const uint8_t *d, dx7_voice_t *v) {
    int bad = 0;
    for (int n = 0; n < DX7_OPS; n++) {
        const uint8_t *p = d + 17 * n;
        dx7_op_t *o = &v->op[DX7_OPS - 1 - n];
        for (int i = 0; i < 4; i++) {
            o->rate[i] = lim(p[i] & 0x7f, 99, &bad);
            o->level[i] = lim(p[4 + i] & 0x7f, 99, &bad);
        }
        o->break_point = lim(p[8] & 0x7f, 99, &bad);
        o->left_depth = lim(p[9] & 0x7f, 99, &bad);
        o->right_depth = lim(p[10] & 0x7f, 99, &bad);
        o->left_curve = p[11] & 3;
        o->right_curve = (p[11] >> 2) & 3;
        o->rate_scaling = p[12] & 7;
        o->detune = lim((p[12] >> 3) & 15, 14, &bad);
        o->amp_mod_sens = p[13] & 3;
        o->vel_sens = (p[13] >> 2) & 7;
        o->output_level = lim(p[14] & 0x7f, 99, &bad);
        o->osc_mode = p[15] & 1;
        o->coarse = (p[15] >> 1) & 31;
        o->fine = lim(p[16] & 0x7f, 99, &bad);
    }
    for (int i = 0; i < 4; i++) {
        v->pitch_rate[i] = lim(d[102 + i] & 0x7f, 99, &bad);
        v->pitch_level[i] = lim(d[106 + i] & 0x7f, 99, &bad);
    }
    v->algorithm = d[110] & 31;
    v->feedback = d[111] & 7;
    v->osc_key_sync = (d[111] >> 3) & 1;
    v->lfo_speed = lim(d[112] & 0x7f, 99, &bad);
    v->lfo_delay = lim(d[113] & 0x7f, 99, &bad);
    v->lfo_pmd = lim(d[114] & 0x7f, 99, &bad);
    v->lfo_amd = lim(d[115] & 0x7f, 99, &bad);
    v->lfo_key_sync = d[116] & 1;
    v->lfo_wave = lim((d[116] >> 1) & 7, 5, &bad);
    v->lfo_pms = (d[116] >> 4) & 7;
    v->transpose = lim(d[117] & 0x7f, 48, &bad);
    copy_name(v->name, d + 118);
    return bad;
}

uint8_t dx7_checksum(const uint8_t *d, size_t len) {
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++)
        sum += d[i];
    return (uint8_t) (-sum) & 0x7f;
}

dx7_status_t dx7_parse_syx(const uint8_t *s, size_t len,
                           dx7_voice_t *voices, int max, int *count) {
    *count = 0;
    // F0 43 0n (n = MIDI channel, sub-status 0 = dump) format hi lo
    if (len < 8 || s[0] != 0xf0 || s[1] != 0x43 || (s[2] & 0x70) != 0)
        return DX7_ERR_FORMAT;
    size_t n;
    if (s[3] == 9 && s[4] == 0x20 && s[5] == 0x00)
        n = DX7_BANK_VOICES * DX7_PACKED_BYTES;
    else if (s[3] == 0 && s[4] == 0x01 && s[5] == 0x1b)
        n = DX7_VOICE_BYTES;
    else
        return DX7_ERR_FORMAT;
    if (len < n + 8 || s[n + 7] != 0xf7)
        return DX7_ERR_LENGTH;

    const uint8_t *d = s + 6;
    if (n == DX7_VOICE_BYTES) {
        if (max > 0) {
            dx7_unpack_voice(d, &voices[0]);
            *count = 1;
        }
    } else {
        for (int i = 0; i < DX7_BANK_VOICES && i < max; i++) {
            dx7_unpack_packed(d + i * DX7_PACKED_BYTES, &voices[i]);
            (*count)++;
        }
    }
    return dx7_checksum(d, n) == (s[n + 6] & 0x7f) ? DX7_OK : DX7_ERR_CHECKSUM;
}

// Parameter numbers as in the DX7 parameter change SysEx: 0-125 are the
// operators (21 each, OP6 first, in dx7_op_t field order), 126-144 the
// voice fields from pitch_rate[0] to transpose, 145-154 the name.
static const uint8_t op_max[DX7_OP_PARAMS] = {
        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 3, 3, 7, 3, 7, 99, 1, 31, 99, 14
};
static const uint8_t voice_max[19] = {
        99, 99, 99, 99, 99, 99, 99, 99, 31, 7, 1, 99, 99, 99, 99, 1, 5, 7, 48
};

static uint8_t* param_ptr(dx7_voice_t *v, int num, uint8_t *max) {
    if (num < 0 || num >= DX7_PARAMS)
        return NULL;
    if (num < DX7_OPS * DX7_OP_PARAMS) {
        *max = op_max[num % DX7_OP_PARAMS];
        return (uint8_t*) &v->op[DX7_OPS - 1 - num / DX7_OP_PARAMS] + num % DX7_OP_PARAMS;
    }
    num -= DX7_OPS * DX7_OP_PARAMS;
    if (num < 19) {
        *max = voice_max[num];
        return &v->pitch_rate[0] + num;
    }
    *max = 127;
    return (uint8_t*) &v->name[num - 19];
}

uint8_t dx7_param_max(int num) {
    dx7_voice_t v;
    uint8_t max = 0;
    param_ptr(&v, num, &max);
    return max;
}

int dx7_param_set(dx7_voice_t *v, int num, uint8_t value) {
    uint8_t max;
    uint8_t *p = param_ptr(v, num, &max);
    if (p == NULL)
        return -1;
    if (num >= DX7_PARAMS - DX7_NAME_LEN && value < 32)
        value = ' ';
    *p = value > max ? max : value;
    return *p;
}

int dx7_param_get(const dx7_voice_t *v, int num) {
    uint8_t max;
    const uint8_t *p = param_ptr((dx7_voice_t*) v, num, &max);
    return p ? *p : -1;
}
