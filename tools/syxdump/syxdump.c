/*----------------------------------------------------------------------------
 | @file           : syxdump.c
 | @brief          : List or dump the voices in a DX7 .syx file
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
#include <stdlib.h>
#include <math.h>
#include "dx7.h"

static const char *curve[] = {"-LIN", "-EXP", "+EXP", "+LIN"};
static const char *wave[] = {"TRI", "SAW DN", "SAW UP", "SQUARE", "SINE", "S/HOLD"};
static const char *notes[] = {"A", "A#", "B", "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#"};

// Break point 0 = A-1, 39 = C3 (DX7 octave numbering).
static void bp_name(int bp, char *buf) {
    int oct = (bp + 9) / 12 - 1;
    sprintf(buf, "%s%d", notes[bp % 12], oct);
}

static void dump(const dx7_voice_t *v) {
    printf("Name      \"%s\"\n", v->name);
    printf("Algorithm %d  feedback %d  osc key sync %s  transpose %+d\n",
           v->algorithm + 1, v->feedback, v->osc_key_sync ? "on" : "off",
           v->transpose - 24);
    printf("LFO       %s speed %d delay %d pmd %d amd %d sync %s pms %d\n",
           wave[v->lfo_wave], v->lfo_speed, v->lfo_delay, v->lfo_pmd,
           v->lfo_amd, v->lfo_key_sync ? "on" : "off", v->lfo_pms);
    printf("Pitch EG  R %2d %2d %2d %2d  L %2d %2d %2d %2d\n\n",
           v->pitch_rate[0], v->pitch_rate[1], v->pitch_rate[2], v->pitch_rate[3],
           v->pitch_level[0], v->pitch_level[1], v->pitch_level[2], v->pitch_level[3]);
    printf("OP  mode  freq    det  out  EG rates     EG levels    "
           "BP   LD RD LC   RC   RS AMS KVS\n");
    for (int i = 0; i < DX7_OPS; i++) {
        const dx7_op_t *o = &v->op[i];
        char f[16], bp[8];
        if (o->osc_mode)
            sprintf(f, "%.4gHz", 1.0 * (double[]) {1, 10, 100, 1000}[o->coarse & 3]
                    * pow(10, o->fine / 100.0));
        else
            sprintf(f, "%.2f", (o->coarse ? o->coarse : 0.5) * (1 + o->fine / 100.0));
        bp_name(o->break_point, bp);
        printf("%d   %-5s %-7s %+2d  %2d   %2d %2d %2d %2d  %2d %2d %2d %2d  "
               "%-4s %2d %2d %-4s %-4s %d  %d   %d\n",
               i + 1, o->osc_mode ? "fixed" : "ratio", f, o->detune - 7,
               o->output_level, o->rate[0], o->rate[1], o->rate[2], o->rate[3],
               o->level[0], o->level[1], o->level[2], o->level[3], bp,
               o->left_depth, o->right_depth, curve[o->left_curve],
               curve[o->right_curve], o->rate_scaling, o->amp_mod_sens, o->vel_sens);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s file.syx [voice 1-32]\n", argv[0]);
        return 2;
    }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) {
        perror(argv[1]);
        return 1;
    }
    static uint8_t buf[DX7_BANK_SYX_LEN + 16];
    size_t len = fread(buf, 1, sizeof buf, fp);
    fclose(fp);

    static dx7_voice_t v[DX7_BANK_VOICES];
    int count;
    dx7_status_t st = dx7_parse_syx(buf, len, v, DX7_BANK_VOICES, &count);
    if (st == DX7_ERR_FORMAT || st == DX7_ERR_LENGTH) {
        fprintf(stderr, "%s: not a DX7 %s\n", argv[1],
                st == DX7_ERR_FORMAT ? "voice or bank dump" : "dump (length)");
        return 1;
    }
    printf("%s: %d voice%s, checksum %s\n", argv[1], count, count == 1 ? "" : "s",
           st == DX7_OK ? "OK" : "BAD");

    if (argc > 2) {
        int n = atoi(argv[2]);
        if (n < 1 || n > count) {
            fprintf(stderr, "voice %d out of range\n", n);
            return 1;
        }
        dump(&v[n - 1]);
    } else {
        for (int i = 0; i < count; i++)
            printf("%2d %s%s", i + 1, v[i].name, i % 4 == 3 ? "\n" : "   ");
        if (count % 4)
            printf("\n");
    }
    return st == DX7_OK ? 0 : 1;
}
