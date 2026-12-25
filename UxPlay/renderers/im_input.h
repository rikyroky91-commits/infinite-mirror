/*
 * Infinite Mirror - mouse and keyboard of the PC, on their way from the video window to the mirrored device.
 *
 * The video window produces events, the current source consumes them: Android through the scrcpy control
 * channel (absolute pointer), the iPhone through a Bluetooth HID mouse and keyboard (relative pointer).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef IM_INPUT_H
#define IM_INPUT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    IM_INPUT_MOVE,             /* pointer moved: x, y (absolute targets) or dx, dy (relative ones) */
    IM_INPUT_BUTTON,           /* button pressed / released at x, y */
    IM_INPUT_WHEEL,            /* wheel_x, wheel_y in notches: up and right are positive */
    IM_INPUT_KEY,              /* key pressed / released */
    IM_INPUT_TEXT              /* a character typed that no plain key press can describe (è, @, €...) */
} im_input_type_t;

enum { IM_BUTTON_LEFT = 1, IM_BUTTON_RIGHT = 2, IM_BUTTON_MIDDLE = 4, IM_BUTTON_BACK = 8, IM_BUTTON_FORWARD = 16 };
enum { IM_MOD_SHIFT = 1, IM_MOD_CTRL = 2, IM_MOD_ALT = 4, IM_MOD_WIN = 8, IM_MOD_CAPS = 16, IM_MOD_NUM = 32,
       IM_MOD_ALTGR = 64 };

typedef struct {
    im_input_type_t type;
    float x, y;                /* place in the picture, 0..1 from its top left corner */
    int dx, dy;                /* mouse counts */
    unsigned button;           /* the button that changed (IM_BUTTON_*) */
    unsigned buttons;          /* all buttons held after this event */
    bool down, repeat;
    bool composing;            /* part of a composition (dead accent + letter): only the text counts */
    float wheel_x, wheel_y;
    unsigned vk;               /* Windows virtual key: what the key means in the PC's layout */
    unsigned scan;             /* scan code (set 1), + 0x100 for extended keys: where the key is */
    unsigned mods;             /* IM_MOD_* held */
    uint32_t ch;               /* Unicode character of IM_INPUT_TEXT */
} im_input_event_t;

typedef struct {
    void (*event)(const im_input_event_t *event, void *user);   /* must not block: called by the window */
    void *user;
    bool relative;             /* wants dx, dy: the window captures the mouse */
} im_input_target_t;

/* the device that receives the input; NULL = none. When this returns the old target is no longer called. */
void im_input_set_target(const im_input_target_t *target);

/* the user's switch (F5 in Infinite Mirror) */
void im_input_enable(bool on);

/* switched on and there is a device to control */
bool im_input_active(void);
bool im_input_wants_relative(void);

void im_input_send(const im_input_event_t *event);

#ifdef __cplusplus
}
#endif

#endif
