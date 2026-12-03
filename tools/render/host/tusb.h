/*----------------------------------------------------------------------------
 | @file           : tusb.h
 | @brief          : Stand-in for TinyUSB when src/ is built on the PC
 |----------------------------------------------------------------------------
 | @attention
 |
 | Copyright (c) 2026 CurrentMakers
 |
 | Released under the MIT License, see the LICENSE file in the root of
 | the cmsynth repository.
 |
 |----------------------------------------------------------------------------*/

#ifndef TUSB_H_
#define TUSB_H_

#include <stdbool.h>
#include <stdint.h>

// midi.c's tud_midi_rx_cb() is never called on the PC, it only has to link
static inline bool tud_midi_packet_read(uint8_t packet[4]) {
    (void) packet;
    return false;
}

#endif /* TUSB_H_ */
