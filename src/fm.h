/*----------------------------------------------------------------------------
 | @file           : fm.h
 | @brief          : DX7 style FM engine: 6 sine operators, 32 algorithms
 |----------------------------------------------------------------------------
 | @attention
 |
 | Copyright (c) 2026 CurrentMakers
 |
 | Released under the MIT License, see the LICENSE file in the root of
 | the cmsynth repository.
 |
 | Written from the published DX7 behaviour (manuals, the SysEx format and
 | public analyses of the envelope, level and rate scaling). No code from
 | other DX7 emulations is used.
 |
 |----------------------------------------------------------------------------*/

#ifndef FM_H_
#define FM_H_

#include <stdint.h>

#include "dx7.h"

// Derived per operator data, calculated from a dx7_voice_t by fm_patch_update()
typedef struct {
    float ratio;        // Frequency ratio (ratio mode) or Hz (fixed mode)
    float det;          // Detune -7..7
    float lev[4];       // EG levels as octaves of the envelope part
    uint8_t ams;        // Amplitude modulation sensitivity 0-3
    uint8_t q[4];       // EG rates 0-63 before rate scaling
    uint8_t fixed;
    uint8_t out;        // Output level scaled to 0-127 (0.75 dB steps)
    uint8_t rs;         // Rate scaling 0-7
    uint8_t vel;        // Velocity sensitivity 0-7
    uint8_t bp;         // Break point as a MIDI note
    uint8_t ld, rd, lc, rc;
} fm_op_patch_t;

typedef struct {
    fm_op_patch_t op[DX7_OPS];
    uint8_t alg;            // 0-31
    uint8_t osc_sync;
    uint8_t lfo_wave;
    uint8_t lfo_sync;
    float fb;               // Feedback gain, 0 = off
    float pe_lev[4];        // Pitch EG levels, semitones
    float pe_rate[4];       // Pitch EG rates, semitones per control step
    float lfo_inc;          // LFO cycles per block
    float lfo_delay;        // Control steps before the LFO fades in
    float lfo_fade;         // 1 / fade in time in control steps
    float pmd;              // [0 - 1]
    float amd;              // AMD / 60 (AM exponent at full LFO and sensitivity 1)
    float pms;              // Semitones at full pitch modulation
    float transpose;        // Semitones
    uint16_t ver;           // Bumped by fm_patch_update when anything changed
} fm_patch_t;

// One LFO per channel, as the DX7 has one per instrument
typedef struct {
    float phase;
    float value;            // [-1, 1]
    float sh;
    uint32_t rng;
} fm_lfo_t;

// Per voice state, about 150 bytes
typedef struct {
    uint32_t phase[DX7_OPS];
    uint32_t inc[DX7_OPS];
    float level[DX7_OPS];   // EG level in octaves, output level included
    float base[DX7_OPS];    // Output level + keyboard scaling + velocity, octaves
    float gain[DX7_OPS];    // Amplitude at the last control step
    float detmul[DX7_OPS];  // Detune factor for this note
    float am_in;            // AM input the attenuations below were computed for
    float am_att[4];        // AM attenuation in octaves for AMS 0-3
    uint8_t stage[DX7_OPS];
    uint8_t qd[DX7_OPS];    // Rate scaling for this note
    uint8_t released;
    uint8_t pstage;         // Pitch EG stage
    uint16_t lfo_steps;     // Control steps since note on (LFO delay)
    float pitch;            // Pitch EG, semitones
    float fb[2];            // The last two outputs of the feedback operator
    float note;             // Note with transpose
    float vel;              // Velocity curve value for this note
    uint16_t ver;           // fm_patch_t.ver the values above were derived from
} fm_voice_t;

void fm_init(void);
void fm_patch_update(fm_patch_t *fp, const dx7_voice_t *dv);
void fm_voice_default(dx7_voice_t *dv);    // The DX7 INIT VOICE: one sine
void fm_note_on(fm_voice_t *v, const fm_patch_t *fp, fm_lfo_t *lfo, uint8_t note, uint8_t velocity, int fresh);
void fm_lfo_step(fm_lfo_t *lfo, const fm_patch_t *fp);

// Render one block, added into mix_l / mix_r. released = the key is up.
// Returns 0 when the voice has finished.
int fm_render(fm_voice_t *v, const fm_patch_t *fp, const fm_lfo_t *lfo, float bend_semi, float mod_wheel,
        int released, float *restrict mix_l, float *restrict mix_r, float gain_l, float gain_r);

#endif /* FM_H_ */
