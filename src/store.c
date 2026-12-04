/*----------------------------------------------------------------------------
 | @file           : store.c
 | @brief          : Patch storage in flash
 |----------------------------------------------------------------------------
 | @attention
 |
 | Copyright (c) 2026 CurrentMakers
 |
 | Released under the MIT License, see the LICENSE file in the root of
 | the cmsynth repository.
 |
 |----------------------------------------------------------------------------*/

#include <string.h>
#include <stddef.h>

#include "synth.h"
#include "store.h"

#define STORE_MAGIC   0x504D4353u   // "SCMP"
// Bump when the user fields of synth_patch_t change meaning (the size is
// checked as well), so old slots are ignored rather than misread
#define STORE_VERSION 1

// The user fields: everything before the derived ones
#define PATCH_USER_SIZE offsetof(synth_patch_t, l_attack_coef)

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t crc;
} slot_header_t;

_Static_assert(sizeof(slot_header_t) + PATCH_USER_SIZE <= STORE_SLOT_SIZE, "patch too big for a slot");

static uint8_t buf[STORE_SIZE] __attribute__((aligned(32)));

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

static const uint8_t* slot_data(uint8_t slot) {
    if (slot >= STORE_SLOTS)
        return NULL;
    const uint8_t *s = store_flash_area() + slot * STORE_SLOT_SIZE;
    slot_header_t h;
    memcpy(&h, s, sizeof(h));
    if (h.magic != STORE_MAGIC || h.version != STORE_VERSION || h.size != PATCH_USER_SIZE)
        return NULL;
    const uint8_t *d = s + sizeof(h);
    return crc32(d, PATCH_USER_SIZE) == h.crc ? d : NULL;
}

int store_slot_valid(uint8_t slot) {
    return slot_data(slot) != NULL;
}

int store_load(uint8_t channel, uint8_t slot) {
    synth_patch_t *p = synth_get_patch(channel);
    const uint8_t *d = slot_data(slot);
    if (!p || !d)
        return -1;
    if (memcmp(p, d, sizeof(p->engine)) != 0)
        synth_all_sound_off(channel);    // Engine changes: no voices left in the old one
    memcpy(p, d, PATCH_USER_SIZE);
    p->dx7.name[sizeof(p->dx7.name) - 1] = 0;
    synth_patch_update(channel);
    return 0;
}

int store_save(uint8_t channel, uint8_t slot) {
    synth_patch_t *p = synth_get_patch(channel);
    if (!p || slot >= STORE_SLOTS)
        return -1;
    memcpy(buf, store_flash_area(), STORE_SIZE);
    uint8_t *s = buf + slot * STORE_SLOT_SIZE;
    memset(s, 0xFF, STORE_SLOT_SIZE);
    slot_header_t h = { STORE_MAGIC, STORE_VERSION, PATCH_USER_SIZE, crc32((const uint8_t*) p, PATCH_USER_SIZE) };
    memcpy(s, &h, sizeof(h));
    memcpy(s + sizeof(h), p, PATCH_USER_SIZE);
    for (int ch = 0; ch < SYNTH_CHANNELS; ch++)
        synth_all_sound_off(ch);
    if (store_flash_write(buf, STORE_SIZE) != 0)
        return -1;
    return memcmp(store_flash_area(), buf, STORE_SIZE) == 0 ? 0 : -1;
}

void store_init(void) {
    for (int ch = 0; ch < SYNTH_CHANNELS && ch < STORE_SLOTS; ch++)
        store_load(ch, ch);
}
