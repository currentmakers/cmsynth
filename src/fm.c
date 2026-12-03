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
 | operators of that loop are rendered sample by sample. The exact scaling constants are matched against
 | Dexed in later steps.
 |----------------------------------------------------------------------------*/

#pragma GCC optimize ("O3", "fast-math")

#include <math.h>
#include <string.h>

#include "synth.h"
#include "fm.h"

#define N SYNTH_CONTROL_RATE
#define STEPS (SYNTH_BLOCK_SIZE / SYNTH_CONTROL_RATE)
#define CONTROL_FREQ ((float) SAMPLE_FREQ / SYNTH_CONTROL_RATE)

#define FM_MOD_CYCLES 2.0f      // Peak phase deviation of a full level modulator (4 pi)
#define FM_OUT_GAIN 0.25f       // One full level carrier into the mix
#define EG_MAX 15.0f            // EG level (octaves) of a full level operator
#define EG_MIN 0.0625f
#define EG_OFFSET 16.625f       // Envelope part + output part - this = EG level
#define EG_JUMP 6.703f          // Rising segments start at least here (about -50 dB)
#define EG_REF_RATE 44100.0f    // Sample rate the rate formula is defined at
#define EG_SILENT 2.0f          // Below this a released carrier is done (-78 dB)
#define VEL_K 1.5f              // Velocity sensitivity, 0.75 dB steps per octave of velocity per unit
#define DETUNE_CENTS 1.5f       // Per detune step
#define AM_RANGE 4.0f           // Octaves of attenuation at full AMD and AMS 3
#define SIN_BITS 10
#define SIN_SIZE (1 << SIN_BITS)

// sin(2 pi i / SIN_SIZE) and the slope to the next entry, interleaved (RAM, not flash)
static float sintab[SIN_SIZE * 2];
// EG level change per control step for rates 0-63 (octaves)
static float rate_tab[64];

// DX7 output level table for 0-19, above that level + 28
static const uint8_t level_low[20] = { 0, 5, 9, 13, 17, 20, 23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 42, 43, 45, 46 };
// Exponential keyboard level scaling per 3 semitone group (DX7 curve)
static const uint8_t exp_scale[33] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 14, 16, 19, 23, 27, 33, 39, 47, 56, 66,
        80, 94, 110, 126, 142, 158, 174, 190, 206, 222, 238, 250 };
static const float ams_tab[4] = { 0.0f, 0.259f, 0.427f, 1.0f };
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
    for (int q = 0; q < 64; q++)
        rate_tab[q] = (float) ((4 + (q & 3)) << (2 + (q >> 2))) * (EG_REF_RATE / 16777216.0f) / CONTROL_FREQ;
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

// Pitch EG level 0-99 (50 = none) to semitones, about +/- 4 octaves at the ends
static float pitch_level(uint8_t l) {
    float x = ((float) l - 50.0f) * (1.0f / 50.0f);
    return 48.0f * x * (0.15f + 0.85f * x * x);
}

void fm_patch_update(fm_patch_t *fp, const dx7_voice_t *dv) {
    for (int i = 0; i < DX7_OPS; i++) {
        const dx7_op_t *d = &dv->op[i];
        fm_op_patch_t *o = &fp->op[i];
        float det = exp2f(((float) d->detune - 7.0f) * DETUNE_CENTS / 1200.0f);
        o->fixed = d->osc_mode;
        if (d->osc_mode)
            o->ratio = powf(10.0f, (float) (d->coarse & 3) + (float) d->fine * 0.01f) * det;
        else
            o->ratio = (d->coarse ? (float) d->coarse : 0.5f) * (1.0f + (float) d->fine * 0.01f) * det;
        for (int k = 0; k < 4; k++) {
            o->lev[k] = (float) (scale_level(d->level[k]) >> 1) * 0.25f;
            o->q[k] = (uint8_t) ((d->rate[k] * 41) >> 6);
        }
        o->out = scale_level(d->output_level);
        o->ams = ams_tab[d->amp_mod_sens & 3];
        o->rs = d->rate_scaling;
        o->vel = d->vel_sens;
        o->bp = d->break_point + 21;    // 0 = A-1, 39 = C3 (MIDI 60)
        o->ld = d->left_depth;
        o->rd = d->right_depth;
        o->lc = d->left_curve;
        o->rc = d->right_curve;
    }
    fp->alg = dv->algorithm & 31;
    fp->fb = dv->feedback ? 0.5f * exp2f((float) dv->feedback - 7.0f) * 16777216.0f : 0.0f;
    for (int k = 0; k < 4; k++) {
        fp->pe_lev[k] = pitch_level(dv->pitch_level[k]);
        // Octaves per second: 0.1 at rate 0, doubling every 9 steps
        fp->pe_rate[k] = 12.0f * 0.1f * exp2f((float) dv->pitch_rate[k] / 9.0f) / CONTROL_FREQ;
    }
    float s = dv->lfo_speed;
    fp->lfo_inc = (0.062f + 0.0047f * s * s) * SYNTH_BLOCK_SIZE / SAMPLE_FREQ;
    float delay_s = 0.0007f * dv->lfo_delay * dv->lfo_delay;
    fp->lfo_delay = delay_s * CONTROL_FREQ;
    float fade = dv->lfo_delay ? (0.05f + 0.5f * delay_s) * CONTROL_FREQ : 1.0f;
    fp->lfo_fade = 1.0f / fade;
    fp->pmd = dv->lfo_pmd * (1.0f / 99.0f);
    fp->amd = dv->lfo_amd * (1.0f / 99.0f);
    fp->pms = pms_tab[dv->lfo_pms & 7];
    fp->lfo_wave = dv->lfo_wave;
    fp->lfo_sync = dv->lfo_key_sync;
    fp->osc_sync = dv->osc_key_sync;
    fp->transpose = (float) dv->transpose - 24.0f;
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
    else
        u = (float) (exp_scale[group > 32 ? 32 : group] * depth) * (329.0f / 32768.0f);
    return curve < 2 ? -u : u;
}

static float eg_target(const fm_op_patch_t *o, float base, int seg) {
    float t = o->lev[seg] + base - EG_OFFSET;
    return t < EG_MIN ? EG_MIN : t;
}

void fm_note_on(fm_voice_t *v, const fm_patch_t *fp, fm_lfo_t *lfo, uint8_t note, uint8_t velocity, int fresh) {
    v->note = (float) note + fp->transpose;
    int key = (int) v->note;
    float vel = log2f((float) (velocity ? velocity : 1) * (1.0f / 100.0f));
    int kr = key / 3 - 7;
    kr = kr < 0 ? 0 : (kr > 31 ? 31 : kr);

    for (int i = 0; i < DX7_OPS; i++) {
        const fm_op_patch_t *o = &fp->op[i];
        float u = (float) o->out + level_scaling(o, key) + (float) o->vel * VEL_K * vel;
        u = u < 0.0f ? 0.0f : (u > 127.0f ? 127.0f : u);
        v->base[i] = u * 0.125f;
        v->qd[i] = (uint8_t) ((o->rs * kr) >> 3);
        v->stage[i] = 0;
        if (fresh) {
            v->level[i] = eg_target(o, v->base[i], 3);
            v->gain[i] = 0.0f;
        }
        if (fresh || fp->osc_sync)
            v->phase[i] = 0;
    }
    if (fresh) {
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
    const float am = fp->amd * (lfo->value + 1.0f) * 0.5f * ramp * AM_RANGE;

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
        float r = o->fixed ? o->ratio * (1.0f / SAMPLE_FREQ) : f * o->ratio;
        r = r > 0.49f ? 0.49f : r;
        v->inc[i] = (uint32_t) (r * 4294967296.0f);

        uint8_t st = v->stage[i];
        float e = v->level[i];
        if (st != 3 && st != 5) {
            int seg = st == 4 ? 3 : st;
            float target = eg_target(o, v->base[i], seg);
            int q = o->q[seg] + v->qd[i];
            float inc = rate_tab[q > 63 ? 63 : q];
            if (e < target) {
                if (e < EG_JUMP)
                    e = EG_JUMP;
                e += inc * (17.0f - e);
                if (e >= target) {
                    e = target;
                    st++;
                }
            } else {
                e -= inc;
                if (e <= target) {
                    e = target;
                    st++;
                }
            }
            v->level[i] = e;
            v->stage[i] = st;
        }
        e -= am * o->ams + EG_MAX;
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
