/*----------------------------------------------------------------------------
 | @file           : store.h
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

#ifndef STORE_H_
#define STORE_H_

#include <stdint.h>
#include <stddef.h>

// STORE_SLOTS patch slots of STORE_SLOT_SIZE bytes. A slot holds the user
// fields of one synth_patch_t (panel settings and DX7 voice). At power-on
// channel n loads slot n (if it has been saved), Program Change n loads
// slot n into the channel and the cmsynth SysEx saves or loads a slot:
//   F0 7D 01 <channel 0-15> <slot 0-15> F7   save the channel's patch
//   F0 7D 02 <channel 0-15> <slot 0-15> F7   load a slot into the channel
#define STORE_SLOTS     16
#define STORE_SLOT_SIZE 512
#define STORE_SIZE      (STORE_SLOTS * STORE_SLOT_SIZE)

// Provided by the target: the memory mapped flash area (STORE_SIZE bytes)
// and a function that erases it and programs size bytes (a multiple of 256)
// from data into it. Audio may stop while it runs. Returns 0 when it worked.
const uint8_t* store_flash_area(void);
int store_flash_write(const uint8_t *data, size_t size);

// Load slot n into channel n for every saved slot. Call after synth_init().
void store_init(void);

// Return 0 when it worked, -1 for a bad slot or channel, an empty slot or a
// flash error
int store_save(uint8_t channel, uint8_t slot);
int store_load(uint8_t channel, uint8_t slot);
int store_slot_valid(uint8_t slot);

#endif /* STORE_H_ */
