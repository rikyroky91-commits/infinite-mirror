/*
 * Infinite Mirror - messages of the scrcpy 5.2 protocol (https://github.com/Genymobile/scrcpy, Apache-2.0).
 *
 * Only bytes in and bytes out, nothing else: written from doc/develop.md and the server's reader. The protocol
 * is private to scrcpy and changes between versions: it must match SCRCPY_VERSION exactly.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef SCRCPY_PROTO_H
#define SCRCPY_PROTO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCRCPY_VERSION "5.2"

#define SCRCPY_CODEC_H264 0x68323634u
#define SCRCPY_CODEC_H265 0x68323635u
#define SCRCPY_CODEC_RAW  0x00726177u

/* ---- media sockets: 12-byte headers */
typedef struct {
    bool session;              /* the video (re)starts with a new size: width, height; no payload follows */
    uint32_t width, height;
    bool config, key;          /* config: codec parameters (SPS/PPS), to be put before the next key frame */
    int64_t pts_us;
    uint32_t size;             /* payload that follows */
} scrcpy_packet_t;
#define SCRCPY_HEADER_SIZE 12
void scrcpy_parse_header(const uint8_t h[SCRCPY_HEADER_SIZE], bool video, scrcpy_packet_t *out);

/* ---- control socket, PC -> device. Each function writes one message and returns its size. */
#define SCRCPY_SMALL_MESSAGE 32      /* enough for everything but texts */
#define SCRCPY_MAX_TEXT 300
#define SCRCPY_MAX_CLIPBOARD ((1 << 18) - 14)

enum { SCRCPY_DOWN = 0, SCRCPY_UP = 1, SCRCPY_MOVE = 2, SCRCPY_HOVER_MOVE = 7 };
enum { SCRCPY_POINTER_MOUSE = -1, SCRCPY_POINTER_FINGER = -2 };

typedef struct { int32_t x, y; uint16_t w, h; } scrcpy_pos_t;   /* place, and size of the picture it refers to */

size_t scrcpy_key(uint8_t *b, bool down, uint32_t keycode, uint32_t repeat, uint32_t meta);
size_t scrcpy_text(uint8_t *b, const char *utf8);                                     /* 5 + SCRCPY_MAX_TEXT */
size_t scrcpy_touch(uint8_t *b, int action, int64_t pointer, const scrcpy_pos_t *pos, float pressure,
                    uint32_t action_button, uint32_t buttons);
size_t scrcpy_scroll(uint8_t *b, const scrcpy_pos_t *pos, float h, float v, uint32_t buttons);
size_t scrcpy_back_or_screen_on(uint8_t *b, bool down);
size_t scrcpy_set_clipboard(uint8_t *b, uint64_t sequence, bool paste, const char *utf8);   /* 14 + text */
size_t scrcpy_set_display_power(uint8_t *b, bool on);
size_t scrcpy_reset_video(uint8_t *b);

/* ---- control socket, device -> PC */
enum { SCRCPY_DEVICE_CLIPBOARD = 0, SCRCPY_DEVICE_ACK_CLIPBOARD = 1, SCRCPY_DEVICE_UHID_OUTPUT = 2 };

/* ---- keys */
#define ANDROID_META_SHIFT 0x41       /* META_SHIFT_ON | META_SHIFT_LEFT_ON */
#define ANDROID_META_ALT   0x12
#define ANDROID_META_CTRL  0x3000
#define ANDROID_META_META  0x30000
#define ANDROID_META_CAPS  0x100000
#define ANDROID_META_NUM   0x200000

/* Android key code of a Windows virtual key, 0 = none. The scan code tells left from right modifiers and the
 * keypad's Enter. */
uint32_t scrcpy_keycode(unsigned vk, unsigned scan);
/* Android meta state for IM_MOD_* */
uint32_t scrcpy_meta(unsigned mods);
/* true for the keys sent as text instead (digits, punctuation, keypad: what they write depends on the
 * layout and on Num Lock) */
bool scrcpy_key_is_text(unsigned vk);

#ifdef __cplusplus
}
#endif

#endif
