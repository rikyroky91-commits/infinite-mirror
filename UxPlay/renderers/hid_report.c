/*
 * Infinite Mirror - HID mouse and keyboard: descriptor and reports (see hid_report.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "hid_report.h"

#include <string.h>

const uint8_t hid_report_map[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,         /* Generic Desktop, Keyboard, collection */
    0x85, HID_KEYBOARD,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,         /*   modifiers: 8 bits */
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x01,         /*   reserved byte */
    0x19, 0x00, 0x29, 0xDD, 0x15, 0x00, 0x26, 0xDD, 0x00,     /* six keys */
    0x75, 0x08, 0x95, 0x06, 0x81, 0x00,
    0xC0,
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,         /* Generic Desktop, Mouse, collection */
    0x85, HID_MOUSE,
    0x09, 0x01, 0xA1, 0x00,                     /*   Pointer, physical collection */
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05,         /*     five buttons + padding */
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x05, 0x81, 0x02,
    0x75, 0x03, 0x95, 0x01, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31,         /*     X, Y: 16 bits, relative */
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,     /* wheel */
    0x05, 0x0C, 0x0A, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06,                       /* AC Pan: horizontal wheel */
    0xC0, 0xC0,
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,         /* Consumer Control, collection */
    0x85, HID_CONSUMER,
    0x15, 0x00, 0x26, 0xFF, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03,
    0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
    0xC0
};
const size_t hid_report_map_size = sizeof hid_report_map;

void hid_reset(hid_state_t *s) { memset(s, 0, sizeof *s); }

static hid_report_t *add(hid_state_t *s, uint8_t id, uint8_t size) {
    if (s->count == HID_QUEUE) {
        /* nobody is reading: only the final state matters, and every report carries a whole one */
        s->count = 0;
        hid_report_t *k = add(s, HID_KEYBOARD, HID_KEYBOARD_SIZE);
        k->data[0] = s->mods;
        memcpy(k->data + 2, s->keys, 6);
        add(s, HID_MOUSE, HID_MOUSE_SIZE)->data[0] = s->buttons;
        add(s, HID_CONSUMER, HID_CONSUMER_SIZE);
    }
    hid_report_t *r = &s->queue[(s->head + s->count++) % HID_QUEUE];
    memset(r, 0, sizeof *r);
    r->id = id;
    r->size = size;
    return r;
}

bool hid_pop(hid_state_t *s, hid_report_t *out) {
    if (!s->count) return false;
    *out = s->queue[s->head];
    s->head = (s->head + 1) % HID_QUEUE;
    s->count--;
    return true;
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void mouse(hid_state_t *s, uint8_t buttons, int dx, int dy, int wheel, int pan) {
    hid_report_t *r = s->count ? &s->queue[(s->head + s->count - 1) % HID_QUEUE] : NULL;
    if (!r || r->id != HID_MOUSE || r->data[0] != buttons) {
        r = add(s, HID_MOUSE, HID_MOUSE_SIZE);
        r->data[0] = buttons;
    }
    int x = clamp((int16_t) (r->data[1] | (r->data[2] << 8)) + dx, -32767, 32767);
    int y = clamp((int16_t) (r->data[3] | (r->data[4] << 8)) + dy, -32767, 32767);
    r->data[1] = (uint8_t) x;
    r->data[2] = (uint8_t) (x >> 8);
    r->data[3] = (uint8_t) y;
    r->data[4] = (uint8_t) (y >> 8);
    r->data[5] = (uint8_t) clamp((int8_t) r->data[5] + wheel, -127, 127);
    r->data[6] = (uint8_t) clamp((int8_t) r->data[6] + pan, -127, 127);
    s->buttons = buttons;
}

static void keyboard(hid_state_t *s) {
    hid_report_t *r = add(s, HID_KEYBOARD, HID_KEYBOARD_SIZE);
    r->data[0] = s->mods;
    memcpy(r->data + 2, s->keys, 6);
}

static void consumer(hid_state_t *s, uint16_t usage) {
    if (s->consumer == usage) return;
    s->consumer = usage;
    hid_report_t *r = add(s, HID_CONSUMER, HID_CONSUMER_SIZE);
    r->data[0] = (uint8_t) usage;
    r->data[1] = (uint8_t) (usage >> 8);
}

void hid_release_all(hid_state_t *s) {
    if (s->mods || s->keys[0] || s->keys[1] || s->keys[2] || s->keys[3] || s->keys[4] || s->keys[5]) {
        s->mods = 0;
        memset(s->keys, 0, sizeof s->keys);
        keyboard(s);
    }
    if (s->buttons) mouse(s, 0, 0, 0, 0, 0);
    consumer(s, 0);
}

uint8_t hid_usage(unsigned scan) {
    static const uint8_t table[0x59] = {
        /* 00 */ 0, 0x29, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A, 0x2B,
        /* 10 */ 0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C, 0x12, 0x13, 0x2F, 0x30, 0x28, 0xE0, 0x04, 0x16,
        /* 20 */ 0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33, 0x34, 0x35, 0xE1, 0x31, 0x1D, 0x1B, 0x06, 0x19,
        /* 30 */ 0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xE5, 0x55, 0xE2, 0x2C, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E,
        /* 40 */ 0x3F, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5F, 0x60, 0x61, 0x56, 0x5C, 0x5D, 0x5E, 0x57, 0x59,
        /* 50 */ 0x5A, 0x5B, 0x62, 0x63, 0, 0, 0x64, 0x44, 0x45
    };
    if (scan < sizeof table) return table[scan];
    switch (scan) {
    case 0x11C: return 0x58;    /* keypad Enter */
    case 0x11D: return 0xE4;    /* right Ctrl */
    case 0x135: return 0x54;    /* keypad / */
    case 0x137: return 0x46;    /* Print Screen */
    case 0x138: return 0xE6;    /* right Alt */
    case 0x145: return 0x53;    /* Num Lock */
    case 0x146: return 0x48;    /* Pause */
    case 0x147: return 0x4A; case 0x148: return 0x52; case 0x149: return 0x4B;    /* Home, Up, Page Up */
    case 0x14B: return 0x50; case 0x14D: return 0x4F; case 0x14F: return 0x4D;    /* Left, Right, End */
    case 0x150: return 0x51; case 0x151: return 0x4E;                             /* Down, Page Down */
    case 0x152: return 0x49; case 0x153: return 0x4C;                             /* Insert, Delete */
    case 0x15B: return 0xE3; case 0x15C: return 0xE7; case 0x15D: return 0x65;    /* Windows, menu key */
    }
    return 0;
}

/* The iPhone's shortcuts use Cmd where the PC's use Ctrl: the two are swapped, so Ctrl+C is Cmd+C. */
static uint8_t swap_ctrl_cmd(uint8_t usage) {
    switch (usage) {
    case 0xE0: return 0xE3; case 0xE3: return 0xE0; case 0xE4: return 0xE7; case 0xE7: return 0xE4;
    }
    return usage;
}

static uint16_t consumer_usage(unsigned vk) {
    switch (vk) {
    case 0xAD: return 0xE2; case 0xAE: return 0xEA; case 0xAF: return 0xE9;    /* mute, volume down, up */
    case 0xB0: return 0xB5; case 0xB1: return 0xB6; case 0xB2: return 0xB7; case 0xB3: return 0xCD;   /* media */
    }
    return 0;
}
#define USAGE_HOME 0x0223       /* AC Home */

static int notches(float *rest, float add_notches) {
    *rest += add_notches;
    int n = (int) *rest;
    *rest -= (float) n;
    return n;
}

void hid_event(hid_state_t *s, const im_input_event_t *e) {
    switch (e->type) {
    case IM_INPUT_MOVE:
        if (e->dx || e->dy) mouse(s, s->buttons, e->dx, e->dy, 0, 0);
        break;
    case IM_INPUT_BUTTON:
        if (e->button == IM_BUTTON_MIDDLE) consumer(s, e->down ? USAGE_HOME : 0);
        else mouse(s, (uint8_t) (e->down ? s->buttons | e->button : s->buttons & ~e->button), 0, 0, 0, 0);
        break;
    case IM_INPUT_WHEEL: {
        int y = notches(&s->wheel_y, e->wheel_y), x = notches(&s->wheel_x, e->wheel_x);
        if (x || y) mouse(s, s->buttons, 0, 0, y, x);
        break;
    }
    case IM_INPUT_KEY: {
        uint16_t c = consumer_usage(e->vk);
        if (c) {
            consumer(s, e->down ? c : 0);
            break;
        }
        uint8_t u = swap_ctrl_cmd(hid_usage(e->scan));
        if (!u || e->repeat) break;     /* the phone repeats held keys by itself */
        if (u >= 0xE0) {
            uint8_t bit = (uint8_t) (1u << (u - 0xE0));
            uint8_t mods = (uint8_t) (e->down ? s->mods | bit : s->mods & ~bit);
            if (mods == s->mods) break;
            s->mods = mods;
        } else {
            int at = -1, room = -1;
            for (int i = 5; i >= 0; i--) {
                if (s->keys[i] == u) at = i;
                if (!s->keys[i]) room = i;
            }
            if (e->down) {
                if (at >= 0 || room < 0) break;
                s->keys[room] = u;
            } else {
                if (at < 0) break;
                s->keys[at] = 0;
            }
        }
        keyboard(s);
        break;
    }
    case IM_INPUT_TEXT:
        break;                          /* the keys say it all: the phone has its own layout */
    }
}
