/*
 * Infinite Mirror - messages of the scrcpy 5.2 protocol (see scrcpy_proto.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "scrcpy_proto.h"

#include <string.h>
#include "im_input.h"

static uint32_t rd32(const uint8_t *b) { return ((uint32_t) b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]; }
static void wr16(uint8_t *b, uint16_t v) { b[0] = (uint8_t) (v >> 8); b[1] = (uint8_t) v; }
static void wr32(uint8_t *b, uint32_t v) { wr16(b, (uint16_t) (v >> 16)); wr16(b + 2, (uint16_t) v); }
static void wr64(uint8_t *b, uint64_t v) { wr32(b, (uint32_t) (v >> 32)); wr32(b + 4, (uint32_t) v); }

void scrcpy_parse_header(const uint8_t h[SCRCPY_HEADER_SIZE], bool video, scrcpy_packet_t *out) {
    memset(out, 0, sizeof *out);
    if (video && (h[0] & 0x80)) {
        out->session = true;
        out->width = rd32(h + 4);
        out->height = rd32(h + 8);
        return;
    }
    uint64_t v = ((uint64_t) rd32(h) << 32) | rd32(h + 4);
    out->config = (v >> 62) & 1;
    out->key = (v >> 61) & 1;
    out->pts_us = (int64_t) (v & ((UINT64_C(1) << 61) - 1));
    out->size = rd32(h + 8);
}

/* message types (their order is the protocol's) */
enum { T_KEYCODE = 0, T_TEXT = 1, T_TOUCH = 2, T_SCROLL = 3, T_BACK_OR_SCREEN_ON = 4, T_SET_CLIPBOARD = 9,
       T_SET_DISPLAY_POWER = 10, T_RESET_VIDEO = 17 };

size_t scrcpy_key(uint8_t *b, bool down, uint32_t keycode, uint32_t repeat, uint32_t meta) {
    b[0] = T_KEYCODE;
    b[1] = down ? SCRCPY_DOWN : SCRCPY_UP;
    wr32(b + 2, keycode);
    wr32(b + 6, repeat);
    wr32(b + 10, meta);
    return 14;
}

/* length of the text cut to max bytes without splitting a character */
static size_t utf8_cut(const char *s, size_t max) {
    size_t n = strlen(s);
    if (n <= max) return n;
    n = max;
    while (n > 0 && ((uint8_t) s[n] & 0xC0) == 0x80) n--;
    return n;
}

size_t scrcpy_text(uint8_t *b, const char *utf8) {
    size_t n = utf8_cut(utf8, SCRCPY_MAX_TEXT);
    b[0] = T_TEXT;
    wr32(b + 1, (uint32_t) n);
    memcpy(b + 5, utf8, n);
    return 5 + n;
}

static void wr_pos(uint8_t *b, const scrcpy_pos_t *p) {
    wr32(b, (uint32_t) p->x);
    wr32(b + 4, (uint32_t) p->y);
    wr16(b + 8, p->w);
    wr16(b + 10, p->h);
}

size_t scrcpy_touch(uint8_t *b, int action, int64_t pointer, const scrcpy_pos_t *pos, float pressure,
                    uint32_t action_button, uint32_t buttons) {
    b[0] = T_TOUCH;
    b[1] = (uint8_t) action;
    wr64(b + 2, (uint64_t) pointer);
    wr_pos(b + 10, pos);
    /* 16-bit fixed point, 1.0 = 0xffff */
    float p = pressure < 0 ? 0 : pressure > 1 ? 1 : pressure;
    uint32_t fp = (uint32_t) (p * 65536.0f);
    wr16(b + 22, (uint16_t) (fp > 0xffff ? 0xffff : fp));
    wr32(b + 24, action_button);
    wr32(b + 28, buttons);
    return 32;
}

/* [-16, 16] notches as a signed 16-bit fixed-point number in [-1, 1] */
static uint16_t scroll_fp(float notches) {
    float v = notches / 16;
    v = v < -1 ? -1 : v > 1 ? 1 : v;
    int32_t fp = (int32_t) (v * 32768.0f);
    return (uint16_t) (int16_t) (fp > 0x7fff ? 0x7fff : fp);
}

size_t scrcpy_scroll(uint8_t *b, const scrcpy_pos_t *pos, float h, float v, uint32_t buttons) {
    b[0] = T_SCROLL;
    wr_pos(b + 1, pos);
    wr16(b + 13, scroll_fp(h));
    wr16(b + 15, scroll_fp(v));
    wr32(b + 17, buttons);
    return 21;
}

size_t scrcpy_back_or_screen_on(uint8_t *b, bool down) {
    b[0] = T_BACK_OR_SCREEN_ON;
    b[1] = down ? SCRCPY_DOWN : SCRCPY_UP;
    return 2;
}

size_t scrcpy_set_clipboard(uint8_t *b, uint64_t sequence, bool paste, const char *utf8) {
    size_t n = utf8_cut(utf8, SCRCPY_MAX_CLIPBOARD);
    b[0] = T_SET_CLIPBOARD;
    wr64(b + 1, sequence);
    b[9] = paste;
    wr32(b + 10, (uint32_t) n);
    memcpy(b + 14, utf8, n);
    return 14 + n;
}

size_t scrcpy_set_display_power(uint8_t *b, bool on) {
    b[0] = T_SET_DISPLAY_POWER;
    b[1] = on;
    return 2;
}

size_t scrcpy_reset_video(uint8_t *b) {
    b[0] = T_RESET_VIDEO;
    return 1;
}

/* ------------------------------------------------------------------ keys
 * Numbers instead of VK_* / AKEYCODE_* names: this file also compiles where neither header exists. */

uint32_t scrcpy_keycode(unsigned vk, unsigned scan) {
    bool ext = (scan & 0x100) != 0;
    if (vk >= 'A' && vk <= 'Z') return 29 + (vk - 'A');
    if (vk >= '0' && vk <= '9') return 7 + (vk - '0');
    if (vk >= 0x70 && vk <= 0x7B) return 131 + (vk - 0x70);              /* F1..F12 */
    if (vk >= 0x60 && vk <= 0x69) return 144 + (vk - 0x60);  
    switch (vk) {
    case 0x08: return 67;                       /* Backspace -> DEL */
    case 0x09: return 61;                       /* Tab */
    case 0x0D: return ext ? 160 : 66;           /* Enter, keypad Enter */
    case 0x10: return (scan & 0xff) == 0x36 ? 60 : 59;   /* Shift: the right one has its own scan code */
    case 0x11: return ext ? 114 : 113;          /* Ctrl */
    case 0x12: return ext ? 58 : 57;            /* Alt */
    case 0xA0: return 59; case 0xA1: return 60;
    case 0xA2: return 113; case 0xA3: return 114;
    case 0xA4: return 57; case 0xA5: return 58;
    case 0x13: return 121;                      /* Pause */
    case 0x14: return 115;                      /* Caps Lock */
    case 0x1B: return 111;                      /* Esc */
    case 0x20: return 62;                       /* Space */
    case 0x21: return 92; case 0x22: return 93; /* Page Up, Page Down */
    case 0x23: return 123; case 0x24: return 122;   /* End, Home */
    case 0x25: return 21; case 0x26: return 19; case 0x27: return 22; case 0x28: return 20;   /* arrows */
    case 0x2C: return 120;                      /* Print Screen */
    case 0x2D: return 124; case 0x2E: return 112;   /* Insert, Delete -> FORWARD_DEL */
    case 0x5B: return 117; case 0x5C: return 118;   /* Windows */
    case 0x5D: return 82;                       /* menu key */
    case 0x6A: return 155; case 0x6B: return 157; case 0x6D: return 156; case 0x6E: return 158; case 0x6F: return 154;
    case 0x90: return 143; case 0x91: return 116;   /* Num Lock, Scroll Lock */
    case 0xA6: return 4;                        /* browser back */
    case 0xAD: return 164; case 0xAE: return 25; case 0xAF: return 24;   /* mute, volume */
    case 0xB0: return 87; case 0xB1: return 88; case 0xB2: return 86; case 0xB3: return 85;   /* media */
    }
    return 0;
}

uint32_t scrcpy_meta(unsigned mods) {
    uint32_t m = 0;
    if (mods & IM_MOD_SHIFT) m |= ANDROID_META_SHIFT;
    if (mods & IM_MOD_ALT) m |= ANDROID_META_ALT;
    if (mods & IM_MOD_CTRL) m |= ANDROID_META_CTRL;
    if (mods & IM_MOD_WIN) m |= ANDROID_META_META;
    if (mods & IM_MOD_CAPS) m |= ANDROID_META_CAPS;
    if (mods & IM_MOD_NUM) m |= ANDROID_META_NUM;
    return m;
}

bool scrcpy_key_is_text(unsigned vk) {
    return (vk >= '0' && vk <= '9') || (vk >= 0x60 && vk <= 0x6F) || (vk >= 0xBA && vk <= 0xC0) || (vk >= 0xDB && vk <= 0xDF) || vk == 0xE2;
}
