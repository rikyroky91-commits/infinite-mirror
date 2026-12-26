/*
 * Infinite Mirror - HID mouse and keyboard: descriptor, and reports made from the PC's input events.
 *
 * No Bluetooth and no Windows here, only bytes: ble_hid.cpp takes the reports out and sends them.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef HID_REPORT_H
#define HID_REPORT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "im_input.h"

enum { HID_KEYBOARD = 1, HID_MOUSE = 2, HID_CONSUMER = 3 };     /* report ids */
#define HID_KEYBOARD_SIZE 8     /* modifiers, 0, six keys */
#define HID_MOUSE_SIZE 7        /* buttons, x16, y16, wheel, horizontal wheel */
#define HID_CONSUMER_SIZE 2     /* one usage */

extern const uint8_t hid_report_map[];
extern const size_t hid_report_map_size;

typedef struct {
    uint8_t id, size;
    uint8_t data[8];            /* without the report id (Bluetooth LE has one characteristic per report) */
} hid_report_t;

/* Waiting reports, in order. Movements add up in the last one while the link is busy, so a slow connection makes
 * the pointer coarser, never late. Not thread-safe: the caller locks. */
#define HID_QUEUE 128
typedef struct {
    hid_report_t queue[HID_QUEUE];
    unsigned head, count;
    uint8_t mods, keys[6], buttons;
    uint16_t consumer;
    float wheel_x, wheel_y;     /* fractions of a notch */
} hid_state_t;

void hid_reset(hid_state_t *s);
void hid_event(hid_state_t *s, const im_input_event_t *event);
/* everything released: focus lost, input switched off, new connection */
void hid_release_all(hid_state_t *s);
bool hid_pop(hid_state_t *s, hid_report_t *out);

/* HID usage (keyboard page) of a set 1 scan code, + 0x100 for extended keys; 0 = none */
uint8_t hid_usage(unsigned scan);

#ifdef __cplusplus
}
#endif

#endif
