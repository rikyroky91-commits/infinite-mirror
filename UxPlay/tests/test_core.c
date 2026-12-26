/*
 * Infinite Mirror - tests of the modules that only turn bytes into bytes. Run with ctest.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../renderers/h264_sps.h"
#include "../renderers/hid_report.h"
#include "../renderers/im_clock.h"
#include "../renderers/scrcpy_proto.h"
#include "../renderers/unscale_math.h"
#ifdef _WIN32
#include <glib.h>
#include "../renderers/adb_client.h"
#include "../renderers/android_source.h"
#include "../renderers/nx_usb.h"
#endif

static int failures = 0, checks = 0;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define SAME(buf, n, ...) do { const uint8_t want[] = { __VA_ARGS__ }; \
        CHECK((n) == sizeof want); CHECK(!memcmp(buf, want, sizeof want)); } while (0)

/* ---- scrcpy: the expected bytes are those of scrcpy's own test_control_msg_serialize.c */

static void test_scrcpy_messages(void) {
    uint8_t b[512];
    size_t n = scrcpy_key(b, false, 66, 5, 0x41);
    SAME(b, n, 0x00, 0x01, 0, 0, 0, 0x42, 0, 0, 0, 5, 0, 0, 0, 0x41);

    n = scrcpy_text(b, "hello, world!");
    SAME(b, n, 0x01, 0, 0, 0, 0x0d, 'h', 'e', 'l', 'l', 'o', ',', ' ', 'w', 'o', 'r', 'l', 'd', '!');

    scrcpy_pos_t p = { 100, 200, 1080, 1920 };
    n = scrcpy_touch(b, SCRCPY_DOWN, 0x1234567887654321LL, &p, 1.0f, 1, 1);
    SAME(b, n, 0x02, 0x00, 0x12, 0x34, 0x56, 0x78, 0x87, 0x65, 0x43, 0x21, 0, 0, 0, 0x64, 0, 0, 0, 0xc8,
         0x04, 0x38, 0x07, 0x80, 0xff, 0xff, 0, 0, 0, 1, 0, 0, 0, 1);
    n = scrcpy_touch(b, SCRCPY_HOVER_MOVE, SCRCPY_POINTER_MOUSE, &p, 0, 0, 0);
    CHECK(n == 32 && b[1] == 7 && b[2] == 0xff && b[9] == 0xff && b[22] == 0 && b[23] == 0);

    scrcpy_pos_t q = { 260, 1026, 1080, 1920 };
    n = scrcpy_scroll(b, &q, 16, -16, 1);
    SAME(b, n, 0x03, 0, 0, 1, 4, 0, 0, 4, 2, 0x04, 0x38, 0x07, 0x80, 0x7f, 0xff, 0x80, 0x00, 0, 0, 0, 1);

    n = scrcpy_back_or_screen_on(b, false);
    SAME(b, n, 0x04, 0x01);
    n = scrcpy_set_clipboard(b, 0x0102030405060708ULL, true, "hello, world!");
    SAME(b, n, 0x09, 1, 2, 3, 4, 5, 6, 7, 8, 1, 0, 0, 0, 0x0d, 'h', 'e', 'l', 'l', 'o', ',', ' ', 'w', 'o', 'r', 'l', 'd', '!');
    n = scrcpy_set_display_power(b, true);
    SAME(b, n, 0x0a, 1);
    n = scrcpy_reset_video(b);
    SAME(b, n, 0x11);

    /* long texts are cut between characters, never inside one */
    char text[400];
    memset(text, 'a', 299);
    strcpy(text + 299, "\xc3\xa8 fine");
    n = scrcpy_text(b, text);
    CHECK(n == 5 + 299 && b[3] == 1 && b[4] == 0x2b);
}

static void test_scrcpy_headers(void) {
    scrcpy_packet_t p;
    const uint8_t session[12] = { 0x80, 0, 0, 0, 0, 0, 0x07, 0x80, 0, 0, 0x04, 0x38 };
    scrcpy_parse_header(session, true, &p);
    CHECK(p.session && p.width == 1920 && p.height == 1080);
    const uint8_t key[12] = { 0x20, 0, 0, 0, 0, 0x01, 0x86, 0xa0, 0, 0, 0x10, 0 };
    scrcpy_parse_header(key, true, &p);
    CHECK(!p.session && p.key && !p.config && p.pts_us == 100000 && p.size == 4096);
    const uint8_t config[12] = { 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x20 };
    scrcpy_parse_header(config, true, &p);
    CHECK(p.config && !p.key && p.size == 32);
}

static void test_scrcpy_keys(void) {
    CHECK(scrcpy_keycode('A', 0x1e) == 29 && scrcpy_keycode('Z', 0x2c) == 54);
    CHECK(scrcpy_keycode(0x0D, 0x1c) == 66 && scrcpy_keycode(0x0D, 0x11c) == 160);
    CHECK(scrcpy_keycode(0x10, 0x2a) == 59 && scrcpy_keycode(0x10, 0x36) == 60);
    CHECK(scrcpy_keycode(0x11, 0x11d) == 114 && scrcpy_keycode(0x25, 0x14b) == 21);
    CHECK(scrcpy_keycode(0x70, 0x3b) == 131 && scrcpy_keycode(0xFF, 0) == 0);
    CHECK(scrcpy_meta(IM_MOD_CTRL | IM_MOD_SHIFT) == (0x3000 | 0x41));
    CHECK(scrcpy_key_is_text('1') && scrcpy_key_is_text(0xBA) && !scrcpy_key_is_text('A') && !scrcpy_key_is_text(0x0D));
}

/* ---- H.264 SPS */

typedef struct { uint8_t b[64]; size_t p; } writer_t;
static void put(writer_t *w, uint32_t v, int n) {
    for (int i = n - 1; i >= 0; i--, w->p++) if ((v >> i) & 1) w->b[w->p >> 3] |= (uint8_t) (0x80 >> (w->p & 7));
}
static void ue(writer_t *w, uint32_t v) {
    int n = 0;
    while (((v + 1) >> n) > 1) n++;
    put(w, 0, n);
    put(w, v + 1, n + 1);
}

/* a baseline SPS with VUI and bitstream restriction, as low-latency encoders write it */
static size_t make_sps(uint8_t *nal, int level, int mb_w, int mb_h, uint32_t reorder, uint32_t dpb) {
    writer_t w;
    memset(&w, 0, sizeof w);
    put(&w, 0x67, 8); put(&w, 66, 8); put(&w, 0, 8); put(&w, (uint32_t) level, 8);
    ue(&w, 0); ue(&w, 0); ue(&w, 2); ue(&w, 1); put(&w, 0, 1);      /* id, frame_num, poc type 2, 1 ref, gaps */
    ue(&w, (uint32_t) mb_w - 1); ue(&w, (uint32_t) mb_h - 1); put(&w, 1, 1); put(&w, 1, 1);
    put(&w, 0, 1);                                                    /* no cropping */
    put(&w, 1, 1);                                                    /* VUI: only the bitstream restriction */
    put(&w, 0, 1); put(&w, 0, 1); put(&w, 0, 1); put(&w, 0, 1); put(&w, 0, 1); put(&w, 0, 1); put(&w, 0, 1); put(&w, 0, 1);
    put(&w, 1, 1); put(&w, 1, 1); ue(&w, 2); ue(&w, 1); ue(&w, 16); ue(&w, 16); ue(&w, reorder); ue(&w, dpb);
    put(&w, 1, 1);
    memcpy(nal, w.b, (w.p + 7) / 8);
    return (w.p + 7) / 8;
}

static void test_sps(void) {
    uint8_t nal[64], out[128], again[128];
    uint32_t old = 99;
    size_t n = make_sps(nal, 40, 80, 45, 0, 1), k;
    k = h264_fix_sps(nal, n, out, sizeof out, &old);
    CHECK(k > 0 && old == 1);
    uint8_t want[64];
    CHECK(k == make_sps(want, 40, 80, 45, 0, 4) && !memcmp(out, want, k));
    CHECK(h264_fix_sps(out, k, again, sizeof again, &old) == 0);              /* nothing left to do */
    /* pictures reordered: B-frames, not ours to touch */
    n = make_sps(nal, 40, 80, 45, 1, 2);
    CHECK(h264_fix_sps(nal, n, out, sizeof out, &old) == 0);
    /* 2560x1600 at level 5: 110400 / 16000 = 6 allowed; at level 4 only 2 */
    n = make_sps(nal, 50, 160, 100, 0, 1);
    k = h264_fix_sps(nal, n, out, sizeof out, &old);
    CHECK(k == make_sps(want, 50, 160, 100, 0, 4) && !memcmp(out, want, k));
    n = make_sps(nal, 40, 160, 100, 0, 1);
    k = h264_fix_sps(nal, n, out, sizeof out, &old);
    CHECK(k == make_sps(want, 40, 160, 100, 0, 2) && !memcmp(out, want, k));
    /* damaged data never crashes and never "succeeds" with nonsense */
    n = make_sps(nal, 40, 80, 45, 0, 1);
    for (size_t cut = 0; cut + 2 < n; cut++) CHECK(h264_fix_sps(nal, cut, out, sizeof out, &old) == 0);

    /* whole access unit: SPS + PPS + slice */
    uint8_t au[256];
    size_t m = 0;
    const uint8_t sc[] = { 0, 0, 0, 1 }, pps[] = { 0x68, 0xce, 0x3c, 0x80 }, slice[] = { 0x65, 0x88, 0x84, 1, 2, 3 };
    memcpy(au + m, sc, 4); m += 4; memcpy(au + m, nal, n); m += n;
    memcpy(au + m, sc, 4); m += 4; memcpy(au + m, pps, 4); m += 4;
    memcpy(au + m, sc, 4); m += 4; memcpy(au + m, slice, 6); m += 6;
    uint32_t len = (uint32_t) m;
    uint8_t *fixed = h264_fix_access_unit(au, &len, &old);
    CHECK(fixed != au && len >= m && !memcmp(fixed + len - 6, slice, 6));
    uint8_t p_frame[] = { 0, 0, 0, 1, 0x41, 0x9a, 1, 2, 3, 4 };
    len = sizeof p_frame;
    CHECK(h264_fix_access_unit(p_frame, &len, &old) == p_frame && len == sizeof p_frame);
}

/* ---- H.264 quantiser: headers as the Switch's encoder writes them (POC type 0, CABAC) */

static size_t slice(uint8_t *au, bool idr, int32_t delta) {
    writer_t w;
    memset(&w, 0, sizeof w);
    put(&w, 1, 32); put(&w, idr ? 0x65 : 0x41, 8);
    ue(&w, 0); ue(&w, idr ? 7 : 5); ue(&w, 0); put(&w, 3, 4);       /* first block, I or P, PPS, frame_num */
    if (idr) ue(&w, 1);
    put(&w, 6, 4);                                                    /* POC */
    if (!idr) { put(&w, 0, 1); put(&w, 0, 1); }                       /* references as they are */
    put(&w, 0, idr ? 2 : 1);
    if (!idr) ue(&w, 0);                                              /* cabac_init_idc */
    ue(&w, delta > 0 ? (uint32_t) (2 * delta - 1) : (uint32_t) (-2 * delta));
    put(&w, 1, 1);
    memcpy(au, w.b, (w.p + 7) / 8 + 4);
    return (w.p + 7) / 8 + 4;
}

static void test_qp(void) {
    uint8_t au[256];
    writer_t w;
    size_t n = slice(au, false, 0);
    CHECK(h264_picture_qp(au, (uint32_t) n) == -1);                   /* nothing known yet */
    memset(&w, 0, sizeof w);
    put(&w, 1, 32); put(&w, 0x67, 8); put(&w, 100, 8); put(&w, 0, 8); put(&w, 32, 8);
    ue(&w, 0); ue(&w, 1); ue(&w, 0); ue(&w, 0); put(&w, 0, 1); put(&w, 0, 1);       /* id, 4:2:0, 8 bit, no matrices */
    ue(&w, 0); ue(&w, 0); ue(&w, 0); ue(&w, 1); put(&w, 0, 1);        /* 4 bits of frame_num, POC type 0, 4 bits */
    ue(&w, 79); ue(&w, 44); put(&w, 1, 1); put(&w, 1, 1); put(&w, 0, 1); put(&w, 0, 1); put(&w, 1, 1);
    size_t m = (w.p + 7) / 8;
    memcpy(au, w.b, m);
    memset(&w, 0, sizeof w);
    put(&w, 1, 32); put(&w, 0x68, 8);
    ue(&w, 0); ue(&w, 0); put(&w, 1, 1); put(&w, 0, 1); ue(&w, 0); ue(&w, 0); ue(&w, 0); put(&w, 0, 3);
    ue(&w, 0); ue(&w, 0); ue(&w, 0); put(&w, 4, 3); put(&w, 1, 1);    /* quantiser 26 */
    memcpy(au + m, w.b, (w.p + 7) / 8);
    m += (w.p + 7) / 8;
    n = m + slice(au + m, true, -6);
    CHECK(h264_picture_qp(au, (uint32_t) n) == 20);
    n = slice(au, false, 18);
    CHECK(h264_picture_qp(au, (uint32_t) n) == 44);
    n = slice(au, false, -4);
    CHECK(h264_picture_qp(au, (uint32_t) n) == 22);
    n = slice(au, false, 40);
    CHECK(h264_picture_qp(au, (uint32_t) n) == -1);                   /* impossible: damaged */
    for (uint32_t cut = 0; cut < 7; cut++) CHECK(h264_picture_qp(au, cut) == -1);
}

/* ---- clock recovery */

static void test_clock(void) {
    im_clock_t c;
    im_clock_reset(&c);
    /* device clock 1 s ahead of nothing in particular; trips of 5..40 ms */
    const int trip[] = { 20, 35, 5, 40, 12, 5, 30 };
    int64_t local = 0;
    for (int i = 0; i < 7; i++) {
        int64_t device = 1000000 + i * 16667, arrival = 50000000 + i * 16667 + trip[i] * 1000;
        local = im_clock_to_local(&c, device, arrival);
        CHECK(local <= arrival);
    }
    int64_t ideal = 50000000 + 6 * 16667 + 5000;
    CHECK(local >= ideal && local < ideal + 200);              /* as if every trip had been the fastest */
    /* the device restarted: starts over instead of showing frames in the past */
    int64_t arrival = 60000000;
    CHECK(im_clock_to_local(&c, -90000000, arrival) == arrival);
}

/* ---- HID */

static im_input_event_t key(unsigned vk, unsigned scan, bool down) {
    im_input_event_t e;
    memset(&e, 0, sizeof e);
    e.type = IM_INPUT_KEY;
    e.vk = vk;
    e.scan = scan;
    e.down = down;
    return e;
}

static void test_hid(void) {
    static hid_state_t s;
    hid_report_t r;
    hid_reset(&s);
    CHECK(!hid_pop(&s, &r));
    /* Ctrl+C becomes Cmd+C */
    im_input_event_t e = key(0x11, 0x1d, true);  hid_event(&s, &e);
    e = key('C', 0x2e, true);                     hid_event(&s, &e);
    e.repeat = true;                              hid_event(&s, &e);
    e = key('C', 0x2e, false);                    hid_event(&s, &e);
    e = key(0x11, 0x1d, false);                   hid_event(&s, &e);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0x08, 0, 0, 0, 0, 0, 0, 0);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0x08, 0, 0x06, 0, 0, 0, 0, 0);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0x08, 0, 0, 0, 0, 0, 0, 0);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!hid_pop(&s, &r));

    /* movements add up, a click stays in its place between them */
    memset(&e, 0, sizeof e);
    e.type = IM_INPUT_MOVE; e.dx = 100; e.dy = -3;
    hid_event(&s, &e); hid_event(&s, &e); hid_event(&s, &e);
    e.type = IM_INPUT_BUTTON; e.button = IM_BUTTON_LEFT; e.down = true;
    hid_event(&s, &e);
    e.type = IM_INPUT_MOVE; e.dx = -1; e.dy = 0;
    hid_event(&s, &e);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0, 0x2c, 0x01, 0xf7, 0xff, 0, 0);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 1, 0xff, 0xff, 0, 0, 0, 0);
    CHECK(!hid_pop(&s, &r));
    hid_release_all(&s);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!hid_pop(&s, &r));

    /* half notches of a smooth wheel */
    memset(&e, 0, sizeof e);
    e.type = IM_INPUT_WHEEL; e.wheel_y = -0.5f;
    hid_event(&s, &e);
    CHECK(!hid_pop(&s, &r));
    hid_event(&s, &e);
    CHECK(hid_pop(&s, &r)); SAME(r.data, r.size, 0, 0, 0, 0, 0, 0xff, 0);

    /* nobody reads: the last state survives */
    for (int i = 0; i < 1000; i++) {
        e = key('A', 0x1e, (i & 1) == 0);
        hid_event(&s, &e);
    }
    hid_report_t last = { 0 };
    while (hid_pop(&s, &r)) if (r.id == HID_KEYBOARD) last = r;
    SAME(last.data, last.size, 0, 0, 0, 0, 0, 0, 0, 0);

    /* the sizes promised by the descriptor: count the input bits of every report */
    size_t bits[4] = { 0 };
    int id = 0, size = 0, count = 0, depth = 0;
    for (size_t i = 0; i < hid_report_map_size;) {
        uint8_t t = hid_report_map[i], len = (t & 3) == 3 ? 4 : (t & 3);
        int v = len ? hid_report_map[i + 1] : 0;
        switch (t & 0xfc) {
        case 0x84: id = v; break;
        case 0x74: size = v; break;
        case 0x94: count = v; break;
        case 0x80: bits[id] += (size_t) (size * count); break;
        case 0xa0: depth++; break;
        case 0xc0: depth--; break;
        }
        i += 1u + len;
    }
    CHECK(depth == 0 && bits[1] == HID_KEYBOARD_SIZE * 8 && bits[2] == HID_MOUSE_SIZE * 8 && bits[3] == HID_CONSUMER_SIZE * 8);
}

/* ---- adb and options */

#ifdef _WIN32
static void test_adb(void) {
    adb_device_t d[4];
    int n = adb_parse_devices("* daemon not running; starting now at tcp:5037\r\n* daemon started successfully\r\n"
                              "List of devices attached\r\n"
                              "R5CY10ABCDE            device product:m3s model:SM_S948B device:m3s transport_id:1\r\n"
                              "192.168.1.20:41235     offline transport_id:2\r\n"
                              "ZZZ                    unauthorized usb:1-2 transport_id:3\r\n\r\n", d, 4);
    CHECK(n == 3);
    CHECK(!strcmp(d[0].serial, "R5CY10ABCDE") && !strcmp(d[0].state, "device") && !strcmp(d[0].model, "SM_S948B") && !d[0].wireless);
    CHECK(d[1].wireless && !strcmp(d[1].state, "offline") && !strcmp(d[2].state, "unauthorized"));
    CHECK(adb_parse_devices("adb: error", d, 4) == -1);
    char a[64];
    const char *mdns = "List of discovered mdns services\n"
                       "adb-R5CY-abc\t_adb-tls-pairing._tcp\t192.168.1.20:37001\n"
                       "adb-R5CY-abc\t_adb-tls-connect._tcp\t192.168.1.20:41235\n";
    CHECK(adb_parse_mdns(mdns, "_adb-tls-connect._tcp", a, sizeof a) && !strcmp(a, "192.168.1.20:41235"));
    CHECK(adb_parse_mdns(mdns, "_adb-tls-pairing._tcp", a, sizeof a) && !strcmp(a, "192.168.1.20:37001"));
    CHECK(!adb_parse_mdns("List of discovered mdns services\n", "_adb-tls-connect._tcp", a, sizeof a));
    CHECK(adb_safe_word("192.168.1.20:41235") && !adb_safe_word("a b") && !adb_safe_word("x;reboot") && !adb_safe_word("\"") && !adb_safe_word(""));
}

static void test_android_options(void) {
    android_options_t o;
    char why[128];
    CHECK(android_parse_options("", &o, why, sizeof why) && !strcmp(o.device, "auto") && !o.desktop && o.control);
    CHECK(android_parse_options("device=auto:192.168.1.20:5555,desktop=1925x1081/240,fps=120,bitrate=30000,codec=h265,"
                                "control=0,screenoff=1", &o, why, sizeof why));
    CHECK(!strcmp(o.device, "auto:192.168.1.20:5555") && o.desktop && o.width == 1920 && o.height == 1080 && o.dpi == 240);
    CHECK(o.fps == 120 && o.bitrate_kbps == 30000 && o.h265 && !o.control && o.screen_off);
    CHECK(!android_parse_options("device=a;reboot", &o, why, sizeof why));
    CHECK(!android_parse_options("desktop=1920x1080", &o, why, sizeof why));
    CHECK(!android_parse_options("fps=abc", &o, why, sizeof why) && !strcmp(why, "fps=abc"));
    CHECK(!android_parse_options("unknown=1", &o, why, sizeof why));
}
#endif

#ifdef _WIN32
/* a cable that delivers the given transfers one after the other, each read by one or more calls */
typedef struct { const uint8_t *data; int size; } transfer_t;
typedef struct { const transfer_t *t; int count, at, offset; } cable_t;

static int cable_read(void *ctx, uint8_t *buf, uint32_t cap, int timeout_ms) {
    cable_t *c = (cable_t *) ctx;
    (void) timeout_ms;
    if (c->at == c->count) return NX_USB_GONE;
    const transfer_t *t = &c->t[c->at];
    if (t->size < 0) {                 /* one of the NX_USB_ codes */
        c->at++;
        return t->size;
    }
    CHECK(cap % 512 == 0);
    int n = t->size - c->offset;
    if (n > (int) cap) n = (int) cap;
    memcpy(buf, t->data + c->offset, (size_t) n);
    c->offset += n;
    if (c->offset == t->size) {
        c->at++;
        c->offset = 0;
    }
    return n;
}

static const uint8_t *usb_header(uint32_t size) {
    static uint8_t h[8][32];
    static int k;
    uint8_t *p = h[k++ % 8];
    memset(p, 0, 32);
    memcpy(p, "SFTR\2", 5);
    for (int i = 0; i < 4; i++) p[20 + i] = (uint8_t) (size >> (8 * i));
    return p;
}

static void test_usb(void) {
    static uint8_t body[3 * 1024 * 1024];
    for (size_t i = 0; i < sizeof body; i++) body[i] = (uint8_t) (i * 7 + i / 512);
    uint8_t *buf = NULL;
    uint32_t cap = 0;
    bool lost = false;
#define NEXT(c) (lost = false, nx_usb_packet(cable_read, &(c), 512, &buf, &cap, &lost))
#define CABLE(...) const transfer_t list[] = { __VA_ARGS__ }; cable_t c = { list, (int) (sizeof list / sizeof *list), 0, 0 }
    {   /* sizes around whole USB packets, nothing to say, a pause in the middle, more than one read */
        CABLE({ usb_header(700), 32 }, { body, 700 }, { usb_header(1024), 32 }, { body, 1024 }, { usb_header(0), 32 },
              { NULL, NX_USB_TIMEOUT }, { usb_header(512), 32 }, { NULL, NX_USB_TIMEOUT }, { body, 512 }, { body, 0 },
              { usb_header(sizeof body), 32 }, { body, sizeof body }, { usb_header(1), 32 }, { body, 1 });
        CHECK(NEXT(c) == 732 && !lost && !memcmp(buf + 32, body, 700));
        CHECK(NEXT(c) == 32 + 1024 && !lost && !memcmp(buf + 32, body, 1024));
        CHECK(NEXT(c) == 32 && !lost);
        CHECK(NEXT(c) == 0 && !lost);
        CHECK(NEXT(c) == 32 + 512 && !lost);
        CHECK(NEXT(c) == 0 && !lost);              /* the empty transfer after a full one */
        CHECK(NEXT(c) == (int) (32 + sizeof body) && !lost && !memcmp(buf + 32, body, sizeof body));
        CHECK(NEXT(c) == 33 && !lost);
        CHECK(NEXT(c) == NX_USB_GONE);
    }
    {   /* begun in the middle of a picture: found again at the next header */
        CABLE({ body, 1300 }, { usb_header(600), 32 }, { body, 600 });
        int n, skipped = 0;
        while ((n = NEXT(c)) == 0 && lost) skipped++;
        CHECK(n == 632 && skipped == 3);
    }
    {   /* a picture cut short, one that fails, a size that cannot be */
        CABLE({ usb_header(5000), 32 }, { body, 1000 }, { usb_header(600), 32 }, { body, 600 },
              { usb_header(5000), 32 }, { NULL, NX_USB_ERROR }, { usb_header(0xF0000000u), 32 }, { usb_header(8), 32 }, { body, 8 });
        CHECK(NEXT(c) == 0 && lost);
        CHECK(NEXT(c) == 632 && !lost);
        CHECK(NEXT(c) == 0 && lost);
        CHECK(NEXT(c) == 0 && lost);
        CHECK(NEXT(c) == 40 && !lost);
    }
    {   /* unplugged, or silent for good, in the middle */
        CABLE({ usb_header(5000), 32 }, { NULL, NX_USB_GONE });
        CHECK(NEXT(c) == NX_USB_GONE);
        const transfer_t t = { NULL, NX_USB_TIMEOUT };
        const transfer_t silent[] = { { usb_header(5000), 32 }, t, t, t, t, t, t, t };
        cable_t s = { silent, 8, 0, 0 };
        CHECK(NEXT(s) == NX_USB_GONE && s.at < 8);
    }
    g_free(buf);
}
#endif

/* ---- undoing an enlargement */

/* a picture of the game, one column: waves with some noise */
static void draw(float *game, int n) {
    unsigned r = 1;
    for (int i = 0; i < n; i++) {
        r = r * 1103515245u + 12345u;
        game[i] = 120 + 60 * sinf((float) i * 0.7f) + 30 * sinf((float) i * 0.11f) + (float) (r >> 16 & 31);
    }
}

/* what the console makes of it */
static void enlarge(const float *game, int drawn, float *sent, int n, int kind) {
    for (int k = 0; k < n; k++) {
        double x = kind == UNSCALE_CENTRE ? (k + 0.5) * drawn / n - 0.5 : kind == UNSCALE_CORNER ? (double) k * drawn / n
                                                                        : (double) k * (drawn - 1) / (n - 1);
        x = x < 0 ? 0 : x > drawn - 1 ? drawn - 1 : x;
        int i = (int) x < drawn - 1 ? (int) x : drawn - 2;
        sent[k] = (float) (game[i] * (1 - (x - i)) + game[i + 1] * (x - i));
    }
}

static void test_unscale(void) {
    static float game[1600], sent[1920], rows[UNSCALE_KINDS][1600 * UNSCALE_ROW];
    static const int sizes[][2] = { { 720, 1080 }, { 900, 1080 }, { 1280, 1920 }, { 1600, 1920 }, { 792, 1080 }, { 576, 1080 } };
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        const int drawn = sizes[s][0], n = sizes[s][1];
        draw(game, drawn);
        for (int k = 0; k < UNSCALE_KINDS; k++) unscale_rows(drawn, n, k, rows[k]);
        for (int kind = 0; kind < UNSCALE_KINDS; kind++) {
            enlarge(game, drawn, sent, n, kind);
            double error = 0;
            bool inside = true;
            for (int i = 0; i < drawn; i++) {
                const float *row = rows[kind] + i * UNSCALE_ROW;
                float back = 0, sum = 0;
                if (row[0] < 0 || row[0] + UNSCALE_TAPS > (float) n) { inside = false; continue; }
                for (int t = 0; t < UNSCALE_TAPS; t++) back += row[1 + t] * sent[(int) row[0] + t], sum += row[1 + t];
                error += (back - game[i]) * (back - game[i]);
                if (fabsf(sum - 1) > 1e-4f) inside = false;
            }
            CHECK(inside);                                    /* every weight on a pixel that exists, the brightness kept */
            CHECK(sqrt(error / drawn) < 3);                   /* of a swing of 180 */
            float detail, own = unscale_misfit(sent, 1, n, drawn, kind, rows[kind], &detail);
            CHECK(own < 0.01f * detail);
            for (int other = 0; other < UNSCALE_KINDS; other++) {
                if (other != kind) CHECK(unscale_misfit(sent, 1, n, drawn, other, rows[other], NULL) > own);
            }
        }
        if (n == 1080) {                                       /* a picture that nobody enlarged */
            draw(sent, n);
            float detail, off = unscale_misfit(sent, 1, n, drawn, UNSCALE_CENTRE, rows[UNSCALE_CENTRE], &detail);
            CHECK(off > 0.02f * detail);
        }
    }
}

int main(void) {
    test_scrcpy_messages();
    test_scrcpy_headers();
    test_scrcpy_keys();
    test_sps();
    test_qp();
    test_clock();
    test_hid();
    test_unscale();
#ifdef _WIN32
    test_usb();
    test_adb();
    test_android_options();
#endif
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
