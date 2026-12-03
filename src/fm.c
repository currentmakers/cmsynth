/*----------------------------------------------------------------------------
 | @file           : fm.c
 | @brief          : DX7 style FM engine: 6 sine operators, 32 algorithms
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
 | Written from the published DX7 behaviour, no code from other emulations:
 |
 | - Levels are logarithmic. Output level and EG levels go through the DX7
 |   level table (0-19 nonlinear, then level + 28) to 0-127 steps of 0.75 dB.
 |   An operator's EG works in octaves (6 dB) of amplitude: falling segments
 |   are linear in dB, rising segments approach the top exponentially and
 |   start from about -50 dB, as on the DX7.
 | - EG rates: rate * 41 / 64 gives 0-63, plus rate scaling (key / 3 - 7
 |   times the sensitivity / 8). The speed doubles every 4 steps.
 | - Keyboard level scaling: depth per 3 semitone group away from the break
 |   point, linear or exponential, both sides.
 | - Operator outputs modulate the phase of the next operator; a full level
 |   modulator gives a peak deviation of FM_MOD_CYCLES cycles. Feedback is the
 |   average of the operator's last two outputs.
 |
 | Operators are rendered one control step (SYNTH_CONTROL_RATE samples) at a
 | time, highest number first, so each modulator's step is ready before its
 | carrier. Algorithms 4 and 6 feed a lower operator back into OP6; the
 | operators of that loop are rendered sample by sample.
 |
 | The scaling constants and curves were calibrated (DX7 plan step 8) by
 | measuring Dexed's "Mark I" engine from the outside with tools/fmprobe.py
 | --dexed: the knot tables below are our own measurements, interpolated,
 | not taken from Dexed's source.
 |----------------------------------------------------------------------------*/

#pragma GCC optimize ("O3", "fast-math")

#include <math.h>
#include <string.h>

#include "synth.h"
#include "fm.h"

#define N SYNTH_CONTROL_RATE
#define STEPS (SYNTH_BLOCK_SIZE / SYNTH_CONTROL_RATE)
#define CONTROL_FREQ ((float) SAMPLE_FREQ / SYNTH_CONTROL_RATE)

#define FM_MOD_CYCLES 2.0f      // Peak phase deviation of a full level modulator (4 pi, as Dexed)
#define FM_OUT_GAIN 0.25f       // One full level carrier into the mix
#define EG_MAX 15.0f            // EG level (octaves) of a full level operator
#define EG_MIN 0.0625f
#define EG_OFFSET 16.625f       // Envelope part + output part - this = EG level
#define EG_JUMP 6.703f          // Rising segments start at least here (about -50 dB)
#define EG_REF_RATE 44100.0f    // Sample rate the rate formula is defined at
#define EG_SILENT 2.0f          // Below this a released carrier is done (-78 dB)
#define AM_DEPTH (1.08f / 6.02f)  // AM attenuation = AM_DEPTH * (2^(ams * amd * lfo) - 1) octaves
#define SIN_BITS 10
#define SIN_SIZE (1 << SIN_BITS)

// sin(2 pi i / SIN_SIZE) and the slope to the next entry, interleaved (RAM, not flash)
static float sintab[SIN_SIZE * 2];
// EG level change per control step for rates 0-63 (octaves), falling and rising segments
static float rate_tab[64];
static float attack_tab[64];

// DX7 output level table for 0-19, above that level + 28
static const uint8_t level_low[20] = { 0, 5, 9, 13, 17, 20, 23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 42, 43, 45, 46 };
// Exponential keyboard level scaling per 3 semitone group (DX7 curve)
static const uint8_t exp_scale[33] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 14, 16, 19, 23, 27, 33, 39, 47, 56, 66,
        80, 94, 110, 126, 142, 158, 174, 190, 206, 222, 238, 250 };
static const float ams_tab[4] = { 0.0f, 1.0f, 1.64f, 3.85f };

// Velocity: 0.75 dB steps per unit of sensitivity at velocity 1, 7, 13 .. 127
static const float vel_tab[22] = { -14.33f, -8.89f, -7.38f, -6.31f, -5.45f, -4.73f, -4.09f, -3.58f, -3.08f,
        -2.65f, -2.29f, -1.86f, -1.43f, -1.0f, -0.72f, -0.43f, -0.07f, 0.14f, 0.36f, 0.57f, 0.79f, 1.0f };
// Pitch EG level to semitones: linear 3/8 semitone per step between 17 and 83, steeper at the ends
static const uint8_t pl_x[24] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 17, 83, 86, 88, 90, 92, 94, 95, 96, 97, 98,
        99 };
static const float pl_y[24] = { -48.0f, -43.5f, -39.0f, -35.63f, -31.87f, -28.5f, -25.5f, -22.88f, -21.0f,
        -18.38f, -16.13f, -14.63f, -12.375f, 12.375f, 14.25f, 16.12f, 18.37f, 21.75f, 27.37f, 30.75f, 34.5f,
        38.62f, 43.12f, 47.62f };
// LFO delay: seconds before the fade in starts, at delay 0, 10, 20 .. 90, 99
static const uint8_t ld_x[9] = { 0, 10, 20, 30, 45, 60, 75, 90, 99 };
static const float ld_y[9] = { 0.0f, 0.045f, 0.07f, 0.095f, 0.24f, 0.545f, 0.95f, 1.75f, 2.73f };
// Pitch EG rate in semitones per second at rate 0, 1, 5, 10 .. 95, 97, 99 (log interpolated)
static const uint8_t pr_x[23] = { 0, 1, 5, 10, 15, 20, 25, 30, 35, 40, 45, 50, 55, 60, 65, 70, 75, 80, 85, 90, 95,
        97, 99 };
static const float pr_y[23] = { 0.429f, 0.863f, 2.25f, 3.94f, 5.06f, 6.75f, 7.88f, 10.13f, 12.39f, 15.19f, 19.14f,
        23.08f, 27.6f, 32.65f, 38.3f, 44.51f, 52.93f, 64.85f, 79.36f, 96.42f, 118.52f, 137.1f, 143.7f };
static const float pms_tab[8] = { 0.0f, 0.47f, 0.94f, 1.55f, 2.6f, 4.3f, 7.2f, 12.0f };

/*----------------------------------------------------------------------------
 | The 32 algorithms. mod[i]: operators modulating OP(i+1), as a bit mask
 | (bit 0 = OP1). Carriers never modulate. fb_op gets the feedback, taken
 | from fb_src (the same operator except in algorithms 4 and 6).
 ----------------------------------------------------------------------------*/

#define M(n) (1u << ((n) - 1))

typedef struct {
    uint8_t car;
    uint8_t fb_op;
    uint8_t fb_src;
    uint8_t mod[DX7_OPS];
} fm_alg_t;

#define ALG(car, fb, src, m1, m2, m3, m4, m5, m6) { car, (fb) - 1, (src) - 1, { m1, m2, m3, m4, m5, m6 } }

static const fm_alg_t algs[32] = {
    ALG(M(1) | M(3), 6, 6, M(2), 0, M(4), M(5), M(6), 0),                       // 1
    ALG(M(1) | M(3), 2, 2, M(2), 0, M(4), M(5), M(6), 0),                       // 2
    ALG(M(1) | M(4), 6, 6, M(2), M(3), 0, M(5), M(6), 0),                       // 3
    ALG(M(1) | M(4), 6, 4, M(2), M(3), 0, M(5), M(6), 0),                       // 4: loop 4 -> 6
    ALG(M(1) | M(3) | M(5), 6, 6, M(2), 0, M(4), 0, M(6), 0),                   // 5
    ALG(M(1) | M(3) | M(5), 6, 5, M(2), 0, M(4), 0, M(6), 0),                   // 6: loop 5 -> 6
    ALG(M(1) | M(3), 6, 6, M(2), 0, M(4) | M(5), 0, M(6), 0),                   // 7
    ALG(M(1) | M(3), 4, 4, M(2), 0, M(4) | M(5), 0, M(6), 0),                   // 8
    ALG(M(1) | M(3), 2, 2, M(2), 0, M(4) | M(5), 0, M(6), 0),                   // 9
    ALG(M(1) | M(4), 3, 3, M(2), M(3), 0, M(5) | M(6), 0, 0),                   // 10
    ALG(M(1) | M(4), 6, 6, M(2), M(3), 0, M(5) | M(6), 0, 0),                   // 11
    ALG(M(1) | M(3), 2, 2, M(2), 0, M(4) | M(5) | M(6), 0, 0, 0),               // 12
    ALG(M(1) | M(3), 6, 6, M(2), 0, M(4) | M(5) | M(6), 0, 0, 0),               // 13
    ALG(M(1) | M(3), 6, 6, M(2), 0, M(4), M(5) | M(6), 0, 0),                   // 14
    ALG(M(1) | M(3), 2, 2, M(2), 0, M(4), M(5) | M(6), 0, 0),                   // 15
    ALG(M(1), 6, 6, M(2) | M(3) | M(5), 0, M(4), 0, M(6), 0),                   // 16
    ALG(M(1), 2, 2, M(2) | M(3) | M(5), 0, M(4), 0, M(6), 0),                   // 17
    ALG(M(1), 3, 3, M(2) | M(3) | M(4), 0, 0, M(5), M(6), 0),                   // 18
    ALG(M(1) | M(4) | M(5), 6, 6, M(2), M(3), 0, M(6), M(6), 0),                // 19
    ALG(M(1) | M(2) | M(4), 3, 3, M(3), M(3), 0, M(5) | M(6), 0, 0),            // 20
    ALG(M(1) | M(2) | M(4) | M(5), 3, 3, M(3), M(3), 0, M(6), M(6), 0),         // 21
    ALG(M(1) | M(3) | M(4) | M(5), 6, 6, M(2), 0, M(6), M(6), M(6), 0),         // 22
    ALG(M(1) | M(2) | M(4) | M(5), 6, 6, 0, M(3), 0, M(6), M(6), 0),            // 23
    ALG(M(1) | M(2) | M(3) | M(4) | M(5), 6, 6, 0, 0, M(6), M(6), M(6), 0),     // 24
    ALG(M(1) | M(2) | M(3) | M(4) | M(5), 6, 6, 0, 0, 0, M(6), M(6), 0),        // 25
    ALG(M(1) | M(2) | M(4), 6, 6, 0, M(3), 0, M(5) | M(6), 0, 0),               // 26
    ALG(M(1) | M(2) | M(4), 3, 3, 0, M(3), 0, M(5) | M(6), 0, 0),               // 27
    ALG(M(1) | M(3) | M(6), 5, 5, M(2), 0, M(4), M(5), 0, 0),                   // 28
    ALG(M(1) | M(2) | M(3) | M(5), 6, 6, 0, 0, M(4), 0, M(6), 0),               // 29
    ALG(M(1) | M(2) | M(3) | M(6), 5, 5, 0, 0, M(4), M(5), 0, 0),               // 30
    ALG(M(1) | M(2) | M(3) | M(4) | M(5), 6, 6, 0, 0, 0, 0, M(6), 0),           // 31
    ALG(0x3F, 6, 6, 0, 0, 0, 0, 0, 0),                                          // 32
};

/*----------------------------------------------------------------------------
 | Helpers
 ----------------------------------------------------------------------------*/

// 2^x, as in synth.c
static inline float exp2_fast(float x) {
    float r = x + 0.5f;
    int32_t i = (int32_t) r;
    if ((float) i > r)
        i--;
    float f = x - (float) i;
    float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
    union {
        float f;
        int32_t i;
    } u = { p };
    u.i += i << 23;
    return u.f;
}

static inline float fm_sin(uint32_t phase) {
    const float *t = &sintab[(phase >> (32 - SIN_BITS)) * 2];
    const float f = (float) (phase & ((1u << (32 - SIN_BITS)) - 1)) * (1.0f / (1u << (32 - SIN_BITS)));
    return t[0] + f * t[1];
}

// Phase offset in 1/2^32 cycles from x * k, k in 1/2^24 cycles: no 64-bit conversion needed
static inline uint32_t phase_offset(float x) {
    return (uint32_t) (int32_t) x << 8;
}

static uint8_t scale_level(uint8_t l) {
    return l < 20 ? level_low[l] : (l > 99 ? 127 : l + 28);
}

/*----------------------------------------------------------------------------
 | Patch
 ----------------------------------------------------------------------------*/

void fm_init(void) {
    for (int i = 0; i < SIN_SIZE; i++) {
        float a = sinf(2.0f * 3.14159265358979f * i / SIN_SIZE);
        float b = sinf(2.0f * 3.14159265358979f * (i + 1) / SIN_SIZE);
        sintab[i * 2] = a;
        sintab[i * 2 + 1] = b - a;
    }
    for (int q = 0; q < 64; q++) {
        rate_tab[q] = (float) ((4 + (q & 3)) << (2 + (q >> 2))) * (EG_REF_RATE / 16777216.0f) / CONTROL_FREQ;
        // Attacks run about 9 % slower than the decay rate, up to rate 40, then reach it at 48
        float k = q <= 40 ? 0.906f : (q >= 48 ? 1.0f : 0.906f + 0.094f * (float) (q - 40) / 8.0f);
        attack_tab[q] = rate_tab[q] * k;
    }
}

void fm_voice_default(dx7_voice_t *dv) {
    memset(dv, 0, sizeof(*dv));
    for (int i = 0; i < DX7_OPS; i++) {
        dx7_op_t *o = &dv->op[i];
        o->rate[0] = o->rate[1] = o->rate[2] = o->rate[3] = 99;
        o->level[0] = o->level[1] = o->level[2] = 99;
        o->break_point = 39;
        o->coarse = 1;
        o->detune = 7;
        o->output_level = i == 0 ? 99 : 0;
    }
    for (int k = 0; k < 4; k++) {
        dv->pitch_rate[k] = 99;
        dv->pitch_level[k] = 50;
    }
    dv->osc_key_sync = 1;
    dv->lfo_speed = 35;
    dv->transpose = 24;
    memcpy(dv->name, "INIT VOICE", 11);
}

// Interpolation in a knot table (x ascending, v within x[0] .. x[n - 1]), linear or in log
static float knots(const uint8_t *x, const float *y, int n, uint8_t v, int log) {
    int i = 1;
    while (i < n - 1 && v > x[i])
        i++;
    float t = (float) (v - x[i - 1]) / (float) (x[i] - x[i - 1]);
    return log ? y[i - 1] * powf(y[i] / y[i - 1], t) : y[i - 1] + (y[i] - y[i - 1]) * t;
}

// Pitch EG level 0-99 (50 = none) to semitones: -48 .. +47.6
static float pitch_level(uint8_t l) {
    return knots(pl_x, pl_y, 24, l > 99 ? 99 : l, 0);
}

// LFO speed 0-99 in Hz: 0.066 .. 50.9
static float lfo_hz(uint8_t s) {
    if (s <= 63) {
        float f = 0.1665f * s - 0.04f;
        return f < 0.066f ? 0.066f : f;
    }
    float u = (float) (s - 63);
    return 10.45f + u * (0.835f + 0.00801f * u);
}

static void patch_calc(fm_patch_t *fp, const dx7_voice_t *dv) {
    for (int i = 0; i < DX7_OPS; i++) {
        const dx7_op_t *d = &dv->op[i];
        fm_op_patch_t *o = &fp->op[i];
        o->det = (float) d->detune - 7.0f;
        o->fixed = d->osc_mode;
        if (d->osc_mode)
            o->ratio = powf(10.0f, (float) (d->coarse & 3) + (float) d->fine * 0.01f);
        else
            o->ratio = (d->coarse ? (float) d->coarse : 0.5f) * (1.0f + (float) d->fine * 0.01f);
        for (int k = 0; k < 4; k++) {
            o->lev[k] = (float) (scale_level(d->level[k]) >> 1) * 0.25f;
            o->q[k] = (uint8_t) ((d->rate[k] * 41) >> 6);
        }
        o->out = scale_level(d->output_level);
        o->ams = d->amp_mod_sens & 3;
        o->rs = d->rate_scaling;
        o->vel = d->vel_sens;
        o->bp = d->break_point + 21;    // 0 = A-1, 39 = C3 (MIDI 60)
        o->ld = d->left_depth;
        o->rd = d->right_depth;
        o->lc = d->left_curve;
        o->rc = d->right_curve;
    }
    fp->alg = dv->algorithm & 31;
    // Feedback 7 = pi / 2 peak deviation from the average of the last two outputs
    fp->fb = dv->feedback ? 0.125f * exp2f((float) dv->feedback - 7.0f) * 16777216.0f : 0.0f;
    for (int k = 0; k < 4; k++) {
        fp->pe_lev[k] = pitch_level(dv->pitch_level[k]);
        // The pitch EG moves linearly in semitones
        uint8_t r = dv->pitch_rate[k] > 99 ? 99 : dv->pitch_rate[k];
        fp->pe_rate[k] = knots(pr_x, pr_y, 23, r, 1) / CONTROL_FREQ;
    }
    fp->lfo_inc = lfo_hz(dv->lfo_speed) * SYNTH_BLOCK_SIZE / SAMPLE_FREQ;
    // Delay: silent for a while, then a fade in of up to 0.5 s
    float d = dv->lfo_delay;
    fp->lfo_delay = knots(ld_x, ld_y, 9, dv->lfo_delay > 99 ? 99 : dv->lfo_delay, 0) * CONTROL_FREQ;
    float fade = d > 0.0f ? 0.5f * (d < 70.0f ? d / 70.0f : 1.0f) * CONTROL_FREQ : 1.0f;
    fp->lfo_fade = 1.0f / fade;
    fp->pmd = dv->lfo_pmd * (1.0f / 99.0f);
    fp->amd = dv->lfo_amd * (1.0f / 60.0f);
    fp->pms = pms_tab[dv->lfo_pms & 7];
    fp->lfo_wave = dv->lfo_wave;
    fp->lfo_sync = dv->lfo_key_sync;
    fp->osc_sync = dv->osc_key_sync;
    fp->transpose = (float) dv->transpose - 24.0f;
}

// Only a real change bumps ver, which makes the playing voices re-derive
// their note dependent values (CC edits on held notes)
void fm_patch_update(fm_patch_t *fp, const dx7_voice_t *dv) {
    fm_patch_t n;
    memset(&n, 0, sizeof(n));
    patch_calc(&n, dv);
    n.ver = fp->ver;
    if (memcmp(&n, fp, sizeof(n)) != 0) {
        n.ver++;
        *fp = n;
    }
}

/*----------------------------------------------------------------------------
 | LFO (one per channel, stepped once per block)
 ----------------------------------------------------------------------------*/

void fm_lfo_step(fm_lfo_t *lfo, const fm_patch_t *fp) {
    float t = lfo->phase + fp->lfo_inc;
    if (t >= 1.0f) {
        t -= floorf(t);
        uint32_t x = lfo->rng ? lfo->rng : 0x2545F491u;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        lfo->rng = x;
        lfo->sh = (float) (int32_t) x * (1.0f / 2147483648.0f);
    }
    lfo->phase = t;

    float v;
    switch (fp->lfo_wave) {
    case 0: v = t < 0.25f ? 4.0f * t : (t < 0.75f ? 2.0f - 4.0f * t : 4.0f * t - 4.0f); break;   // Triangle
    case 1: v = 1.0f - 2.0f * t; break;                                                         // Saw down
    case 2: v = 2.0f * t - 1.0f; break;                                                         // Saw up
    case 3: v = t < 0.5f ? 1.0f : -1.0f; break;                                                 // Square
    case 4: v = fm_sin((uint32_t) (t * 4294967040.0f)); break;                                  // Sine
    default: v = lfo->sh; break;                                                                // Sample and hold
    }
    lfo->value = v;
}

/*----------------------------------------------------------------------------
 | Note on
 ----------------------------------------------------------------------------*/

// Keyboard level scaling in 0.75 dB steps (negative = quieter)
static float level_scaling(const fm_op_patch_t *o, int note) {
    int d = note - o->bp;
    uint8_t depth, curve;
    if (d >= 0) {
        depth = o->rd;
        curve = o->rc;
    } else {
        d = -d;
        depth = o->ld;
        curve = o->lc;
    }
    int group = d / 3;
    float u;
    if (curve == 0 || curve == 3)
        u = (float) (group * depth) * (329.0f / 4096.0f);
    else    // The exponential curve is one group ahead and rounds down
        u = (float) ((exp_scale[group > 31 ? 32 : group + 1] * depth * 329) >> 15);
    return curve < 2 ? -u : u;
}

static float eg_target(const fm_op_patch_t *o, float base, int seg) {
    float t = o->lev[seg] + base - EG_OFFSET;
    return t < EG_MIN ? EG_MIN : t;
}

// The per note values that depend on the patch: level, detune, rate scaling
static void voice_calc(fm_voice_t *v, const fm_patch_t *fp) {
    int key = (int) v->note;
    float vel = v->vel;
    // Detune depends on the key: 6.8 cents at A4 for detune 7, more below, less above
    float dk = (float) key - 69.0f;
    float det_cents = exp2f(-0.0383f + dk * (-0.03366f - 0.0000788f * dk));
    int kr = key / 3 - 7;
    kr = kr < 0 ? 0 : (kr > 31 ? 31 : kr);

    for (int i = 0; i < DX7_OPS; i++) {
        const fm_op_patch_t *o = &fp->op[i];
        // Velocity can lift a full level operator by up to 7 steps (5 dB)
        float u = (float) o->out + level_scaling(o, key);
        u = (u > 127.0f ? 127.0f : u) + (float) o->vel * vel;
        u = u < 0.0f ? 0.0f : u;
        v->detmul[i] = o->det != 0.0f ? exp2f(o->det * det_cents * (1.0f / 1200.0f)) : 1.0f;
        v->base[i] = u * 0.125f;
        v->qd[i] = (uint8_t) ((o->rs * kr) >> 3);
    }
    v->ver = fp->ver;
}

void fm_note_on(fm_voice_t *v, const fm_patch_t *fp, fm_lfo_t *lfo, uint8_t note, uint8_t velocity, int fresh) {
    v->note = (float) note + fp->transpose;
    float vel = (float) (velocity ? velocity : 1);
    int vi = (velocity ? velocity - 1 : 0) / 6;
    vi = vi > 20 ? 20 : vi;
    v->vel = vel_tab[vi] + (vel_tab[vi + 1] - vel_tab[vi]) * (vel - (float) (vi * 6 + 1)) * (1.0f / 6.0f);
    voice_calc(v, fp);

    for (int i = 0; i < DX7_OPS; i++) {
        const fm_op_patch_t *o = &fp->op[i];
        v->stage[i] = 0;
        if (fresh) {
            v->level[i] = eg_target(o, v->base[i], 3);
            v->gain[i] = 0.0f;
        }
        if (fresh || fp->osc_sync)
            v->phase[i] = 0;
    }
    if (fresh) {
        v->am_in = 0.0f;
        v->am_att[0] = v->am_att[1] = v->am_att[2] = v->am_att[3] = 0.0f;
        v->pitch = fp->pe_lev[3];
        v->fb[0] = v->fb[1] = 0.0f;
    }
    v->pstage = 0;
    v->released = 0;
    v->lfo_steps = 0;
    if (fp->lfo_sync)
        lfo->phase = 0.0f;
}

/*----------------------------------------------------------------------------
 | Rendering
 ----------------------------------------------------------------------------*/

// Envelopes, pitch and LFO for one control step; g1 gets the operator gains
static void fm_control(fm_voice_t *v, const fm_patch_t *fp, const fm_lfo_t *lfo, float bend, float mod, int released,
        float *g1) {
    // Stages: 0-2 segments to L1-L3, 3 sustain, 4 release to L4, 5 done
    if (released && !v->released) {
        v->released = 1;
        for (int i = 0; i < DX7_OPS; i++)
            v->stage[i] = 4;
        v->pstage = 4;
    }

    float ramp = 1.0f;
    float steps = (float) v->lfo_steps;
    if (steps < fp->lfo_delay)
        ramp = 0.0f;
    else if ((steps - fp->lfo_delay) * fp->lfo_fade < 1.0f)
        ramp = (steps - fp->lfo_delay) * fp->lfo_fade;
    if (v->lfo_steps < 65535)
        v->lfo_steps++;
    float pmd = fp->pmd + mod;
    pmd = pmd > 1.0f ? 1.0f : pmd;
    const float pm = fp->pms * pmd * lfo->value * ramp;
    // AM: the LFO moves once per block, so the attenuations are mostly reused
    const float am = fp->amd * (lfo->value + 1.0f) * 0.5f * ramp;
    if (am != v->am_in) {
        v->am_in = am;
        for (int k = 1; k < 4; k++)
            v->am_att[k] = AM_DEPTH * (exp2_fast(am * ams_tab[k]) - 1.0f);
    }

    if (v->pstage != 3 && v->pstage != 5) {
        int seg = v->pstage == 4 ? 3 : v->pstage;
        float target = fp->pe_lev[seg], rate = fp->pe_rate[seg];
        float p = v->pitch;
        if (p < target) {
            p += rate;
            if (p >= target) {
                p = target;
                v->pstage++;
            }
        } else {
            p -= rate;
            if (p <= target) {
                p = target;
                v->pstage++;
            }
        }
        v->pitch = p;
    }

    const float f = 440.0f * exp2_fast((v->note + bend + v->pitch + pm - 69.0f) * (1.0f / 12.0f)) * (1.0f / SAMPLE_FREQ);

    for (int i = 0; i < DX7_OPS; i++) {
        const fm_op_patch_t *o = &fp->op[i];
        float r = (o->fixed ? o->ratio * (1.0f / SAMPLE_FREQ) : f * o->ratio) * v->detmul[i];
        r = r > 0.49f ? 0.49f : r;
        v->inc[i] = (uint32_t) (r * 4294967296.0f);

        uint8_t st = v->stage[i];
        float e = v->level[i];
        if (st != 3 && st != 5) {
            int seg = st == 4 ? 3 : st;
            float target = eg_target(o, v->base[i], seg);
            int q = o->q[seg] + v->qd[i];
            q = q > 63 ? 63 : q;
            if (e < target) {
                if (e < EG_JUMP)
                    e = EG_JUMP;
                e += attack_tab[q] * (17.0f - e);
                if (e >= target) {
                    e = target;
                    st++;
                }
            } else {
                e -= rate_tab[q];
                if (e <= target) {
                    e = target;
                    st++;
                }
            }
            v->level[i] = e;
            v->stage[i] = st;
        }
        e -= v->am_att[o->ams] + EG_MAX;
        g1[i] = e < -14.5f ? 0.0f : exp2_fast(e);
    }
}

// One operator for one control step. The flags are constants at each call site.
static inline __attribute__((always_inline)) void op_run(float *restrict dst, const float *restrict in, const int add,
        const int fb, uint32_t *phase, uint32_t inc, float g, float dg, float kfb, float *hist) {
    uint32_t ph = *phase;
    float y1 = hist[0], y2 = hist[1];
    for (int j = 0; j < N; j++) {
        uint32_t p = ph;
        if (in)
            p += phase_offset(in[j] * (FM_MOD_CYCLES * 16777216.0f));
        if (fb)
            p += phase_offset((y1 + y2) * kfb);
        const float y = fm_sin(p) * g;
        if (fb) {
            y2 = y1;
            y1 = y;
        }
        g += dg;
        ph += inc;
        if (add)
            dst[j] += y;
        else
            dst[j] = y;
    }
    *phase = ph;
    if (fb) {
        hist[0] = y1;
        hist[1] = y2;
    }
}

static void render_ops(fm_voice_t *v, const fm_patch_t *fp, const fm_alg_t *a, const float *g1, float *car,
        float out[DX7_OPS][N], uint8_t live, uint8_t skip) {
    float sum[N];

    for (int i = DX7_OPS - 1; i >= 0; i--) {
        if ((skip >> i) & 1)
            continue;
        const float g0 = v->gain[i], g = g1[i];
        v->gain[i] = g;
        if (g0 == 0.0f && g == 0.0f) {
            v->phase[i] += v->inc[i] * N;
            if (i == a->fb_op)
                v->fb[0] = v->fb[1] = 0.0f;
            continue;
        }
        const float dg = (g - g0) * (1.0f / N);

        // Modulation input: none, one operator's output or a sum
        const float *in = NULL;
        uint8_t m = a->mod[i] & live;
        if (m) {
            int s = __builtin_ctz(m);
            in = out[s];
            m &= m - 1;
            if (m) {
                for (int j = 0; j < N; j++)
                    sum[j] = in[j];
                in = sum;
                while (m) {
                    s = __builtin_ctz(m);
                    m &= m - 1;
                    for (int j = 0; j < N; j++)
                        sum[j] += out[s][j];
                }
            }
        }

        const int carrier = (a->car >> i) & 1;
        float *dst = carrier ? car : out[i];
        const int fb = i == a->fb_op && fp->fb != 0.0f;  // Feedback operators have no other input

        if (carrier) {
            if (fb)
                op_run(dst, NULL, 1, 1, &v->phase[i], v->inc[i], g0, dg, fp->fb, v->fb);
            else if (in)
                op_run(dst, in, 1, 0, &v->phase[i], v->inc[i], g0, dg, 0.0f, v->fb);
            else
                op_run(dst, NULL, 1, 0, &v->phase[i], v->inc[i], g0, dg, 0.0f, v->fb);
        } else {
            if (fb)
                op_run(dst, NULL, 0, 1, &v->phase[i], v->inc[i], g0, dg, fp->fb, v->fb);
            else if (in)
                op_run(dst, in, 0, 0, &v->phase[i], v->inc[i], g0, dg, 0.0f, v->fb);
            else
                op_run(dst, NULL, 0, 0, &v->phase[i], v->inc[i], g0, dg, 0.0f, v->fb);
            live |= 1u << i;
        }
    }
}

// Algorithms 4 and 6: the feedback comes from a lower operator, so the
// operators of the loop (fb_src to fb_op) go sample by sample. Returns the mask
// of loop operators; the modulators among them leave their output in out.
static uint8_t render_loop(fm_voice_t *v, const fm_patch_t *fp, const fm_alg_t *a, const float *g1, float *car,
        float out[DX7_OPS][N]) {
    const int lo = a->fb_src, hi = a->fb_op;
    float g[DX7_OPS], dg[DX7_OPS];
    for (int i = lo; i <= hi; i++) {
        g[i] = v->gain[i];
        dg[i] = (g1[i] - g[i]) * (1.0f / N);
        v->gain[i] = g1[i];
    }
    float y1 = v->fb[0], y2 = v->fb[1];
    const float kfb = fp->fb;
    const float km = FM_MOD_CYCLES * 16777216.0f;

    float o[DX7_OPS] = { 0 };
    for (int j = 0; j < N; j++) {
        for (int i = hi; i >= lo; i--) {
            float x = i == hi ? (y1 + y2) * kfb : 0.0f;
            uint8_t m = a->mod[i];
            while (m) {
                int s = __builtin_ctz(m);
                m &= m - 1;
                x += o[s] * km;
            }
            const float y = fm_sin(v->phase[i] + phase_offset(x)) * g[i];
            v->phase[i] += v->inc[i];
            g[i] += dg[i];
            o[i] = y;
            if ((a->car >> i) & 1)
                car[j] += y;
            else
                out[i][j] = y;
        }
        y2 = y1;
        y1 = o[lo];
    }
    v->fb[0] = y1;
    v->fb[1] = y2;
    return (uint8_t) (((1u << (hi + 1)) - 1) & ~((1u << lo) - 1));
}

int fm_render(fm_voice_t *v, const fm_patch_t *fp, const fm_lfo_t *lfo, float bend_semi, float mod_wheel,
        int released, float *restrict mix_l, float *restrict mix_r, float gain_l, float gain_r) {
    const fm_alg_t *a = &algs[fp->alg];
    const int loop = a->fb_src != a->fb_op;
    const float gl = gain_l * FM_OUT_GAIN, gr = gain_r * FM_OUT_GAIN;
    float car[N];
    float out[DX7_OPS][N];
    float g1[DX7_OPS];

    if (v->ver != fp->ver) {
        // The patch was edited while the note plays: a sustaining operator
        // moves to its new level at rate 3
        float base[DX7_OPS];
        memcpy(base, v->base, sizeof(base));
        voice_calc(v, fp);
        for (int i = 0; i < DX7_OPS; i++)
            if (v->stage[i] == 3 && v->base[i] != base[i])
                v->stage[i] = 2;
    }

    for (int c = 0; c < STEPS; c++) {
        fm_control(v, fp, lfo, bend_semi, mod_wheel, released, g1);
        for (int j = 0; j < N; j++)
            car[j] = 0.0f;
        uint8_t skip = 0;
        if (loop)
            skip = render_loop(v, fp, a, g1, car, out);
        render_ops(v, fp, a, g1, car, out, skip & ~a->car, skip);
        for (int j = 0; j < N; j++) {
            mix_l[c * N + j] += car[j] * gl;
            mix_r[c * N + j] += car[j] * gr;
        }
    }

    // A released voice is done when all its carriers are silent
    if (v->released) {
        for (int i = 0; i < DX7_OPS; i++)
            if (((a->car >> i) & 1) && v->level[i] > EG_SILENT)
                return 1;
        return 0;
    }
    return 1;
}
