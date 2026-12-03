/*----------------------------------------------------------------------------
 | @file           : midi.h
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

#ifndef MIDI_H_
#define MIDI_H_

#include <stdint.h>
#include <stddef.h>

// Handle one MIDI channel message (status byte includes the channel)
void midi_handle_message(uint8_t status, uint8_t data1, uint8_t data2);

// Feed SysEx bytes (F0 ... F7, may come in pieces); a complete DX7 voice or
// bank dump is loaded (see midi.c). Call outside the audio rendering.
void midi_sysex_bytes(const uint8_t *data, size_t len);

#endif /* MIDI_H_ */
