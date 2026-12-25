/*
 * Infinite Mirror - Android source (see android_source.h).
 *
 * adb pushes scrcpy's server to the phone and runs it; the server opens a local socket that adb forwards to this
 * PC. Three connections: video, audio, control. When they close, the server restores what it changed and exits.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "im_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include "adb_client.h"
#include "android_source.h"
#include "im_input.h"
#include "scrcpy_proto.h"

#define REMOTE_JAR "/data/local/tmp/infinite-mirror-server.jar"
#define MAX_PACKET (16 * 1024 * 1024)
#define READ_TIMEOUT_MS 10000

static android_options_t A;

/* ------------------------------------------------------------------ options */

static bool parse_int(const char *s, int lo, int hi, int *out) {
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!*s || *end || v < lo || v > hi) return false;
    *out = (int) v;
    return true;
}

bool android_parse_options(const char *text, android_options_t *o, char *why, size_t why_size) {
    memset(o, 0, sizeof *o);
    g_strlcpy(o->device, "auto", sizeof o->device);
    o->fps = 60;
    o->bitrate_kbps = 16000;
    o->control = true;
    bool ok = true;
    gchar **items = g_strsplit(text ? text : "", ",", -1);
    for (int i = 0; items[i] && ok; i++) {
        char *k = items[i], *v = strchr(k, '=');
        if (!*k) continue;
        int n = 0;
        if (v) *v++ = 0;
        if (!v || !*v) ok = false;
        else if (!strcmp(k, "device")) {
            ok = adb_safe_word(v) && strlen(v) < sizeof o->device;
            if (ok) g_strlcpy(o->device, v, sizeof o->device);
        } else if (!strcmp(k, "desktop")) {
            int w = 0, h = 0, d = 0, used = 0;
            ok = sscanf(v, "%dx%d/%d%n", &w, &h, &d, &used) == 3 && !v[used] && w >= 320 && w <= 7680 && h >= 320 &&
                 h <= 4320 && d >= 72 && d <= 640;
            o->desktop = true;
            o->width = w & ~7;     /* encoders want multiples of 8 */
            o->height = h & ~7;
            o->dpi = d;
        } else if (!strcmp(k, "maxsize")) ok = parse_int(v, 0, 7680, &o->max_size);
        else if (!strcmp(k, "fps")) ok = parse_int(v, 10, 240, &o->fps);
        else if (!strcmp(k, "bitrate")) ok = parse_int(v, 500, 200000, &o->bitrate_kbps);
        else if (!strcmp(k, "codec")) {
            o->h265 = !strcmp(v, "h265");
            ok = o->h265 || !strcmp(v, "h264");
        } else if (!strcmp(k, "control")) { ok = parse_int(v, 0, 1, &n); o->control = n != 0; }
        else if (!strcmp(k, "screenoff")) { ok = parse_int(v, 0, 1, &n); o->screen_off = n != 0; }
        else ok = false;
        if (!ok && why) g_snprintf(why, (gulong) why_size, "%s=%s", k, v ? v : "");
    }
    g_strfreev(items);
    return ok;
}

/* ------------------------------------------------------------------ state of the session */

static GMutex lock;                        /* sockets */
static im_sock_t video_sock = IM_BAD_SOCK, audio_sock = IM_BAD_SOCK, control_sock = IM_BAD_SOCK;
static adb_process_t *server = NULL;       /* "adb shell app_process ...": lives as long as the session */
static volatile gint picture_size = 0;     /* width << 16 | height of the current video */
static GMutex log_lock;
static char server_error[256];
static bool h265_failed = false;

static void set_status(const char *title, const char *detail) {
    static char last[512];
    char line[512];
    snprintf(line, sizeof line, "%s|%s", title, detail);
    if (!strcmp(line, last)) return;
    g_strlcpy(last, line, sizeof last);
    im_live_report("@@STATUS %d|%s", *title ? 1 : 0, line);
    if (*title) im_live_log(LOGGER_INFO, "%s - %s", title, detail);
}

static bool session_over(void) {
    return im_live_stopping() || !adb_process_running(server);
}

static uint32_t rd32(const uint8_t *b) { return ((uint32_t) b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]; }

/* what the server on the phone prints */
static void server_line(const char *line, void *user) {
    (void) user;
    bool error = strstr(line, "ERROR") != NULL || strstr(line, "Exception") != NULL;
    im_live_log(error ? LOGGER_ERR : LOGGER_INFO, "%s", line);
    if (!error) return;
    const char *text = strstr(line, "ERROR: ");
    text = text ? text + 7 : line;
    g_mutex_lock(&log_lock);
    if (!server_error[0]) {                /* the first one is the cause, the others follow from it */
        g_strlcpy(server_error, text, sizeof server_error);
        g_strdelimit(server_error, "|\r\n", ' ');
    }
    g_mutex_unlock(&log_lock);
}

/* ------------------------------------------------------------------ control: PC -> phone
 * Messages wait in one buffer and leave together. A pointer movement replaces the one still waiting, so a slow
 * link never builds up a queue of old positions. */

static GMutex out_lock;
static GCond out_cond;
static GByteArray *out = NULL;
static gint out_move = -1;                 /* offset of the waiting movement, if it is the last message */
static bool out_closed = true;

static void send_message(const uint8_t *msg, size_t n, bool move) {
    g_mutex_lock(&out_lock);
    if (!out_closed) {
        if (move && out_move >= 0) {
            memcpy(out->data + out_move, msg, n);
        } else if (out->len < 4 * 1024 * 1024) {
            out_move = move ? (gint) out->len : -1;
            g_byte_array_append(out, msg, (guint) n);
        }
        g_cond_signal(&out_cond);
    }
    g_mutex_unlock(&out_lock);
}

static gpointer control_sender(gpointer data) {
    im_sock_t s = *(im_sock_t *) data;
    GByteArray *sending = g_byte_array_new();
    while (true) {
        g_mutex_lock(&out_lock);
        while (!out->len && !out_closed) g_cond_wait(&out_cond, &out_lock);
        if (out_closed) {
            g_mutex_unlock(&out_lock);
            break;
        }
        GByteArray *t = out;
        out = sending;
        sending = t;
        out_move = -1;
        g_mutex_unlock(&out_lock);
        if (!im_net_send_full(s, sending->data, sending->len)) break;
        g_byte_array_set_size(sending, 0);
    }
    g_byte_array_unref(sending);
    return NULL;
}

/* ------------------------------------------------------------------ clipboard */

static char *pc_clipboard_text(void) {
    char *utf8 = NULL;
    if (!OpenClipboard(NULL)) return NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *w = h ? (const wchar_t *) GlobalLock(h) : NULL;
    if (w) {
        utf8 = g_utf16_to_utf8((const gunichar2 *) w, -1, NULL, NULL, NULL);
        GlobalUnlock(h);
    }
    CloseClipboard();
    return utf8;
}

static void set_pc_clipboard(const char *utf8) {
    glong n = 0;
    gunichar2 *w = g_utf8_to_utf16(utf8, -1, NULL, &n, NULL);
    if (!w) return;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, ((size_t) n + 1) * 2);
    if (h) {
        memcpy(GlobalLock(h), w, ((size_t) n + 1) * 2);
        GlobalUnlock(h);
        bool given = false;
        for (int i = 0; i < 5 && !given; i++) {     /* another program may have it open for a moment */
            if (OpenClipboard(NULL)) {
                EmptyClipboard();
                given = SetClipboardData(CF_UNICODETEXT, h) != NULL;
                CloseClipboard();
            } else {
                g_usleep(10000);
            }
        }
        if (!given) GlobalFree(h);
    }
    g_free(w);
}

static void paste_on_phone(void) {
    char *text = pc_clipboard_text();
    if (!text) return;
    uint8_t *msg = (uint8_t *) g_malloc(14 + strlen(text));
    size_t n = scrcpy_set_clipboard(msg, 0, true, text);   /* sequence 0: no answer wanted */
    send_message(msg, n, false);
    g_free(msg);
    g_free(text);
}

/* phone -> PC: the clipboard, when something is copied on the phone */
static gpointer control_receiver(gpointer data) {
    im_sock_t s = *(im_sock_t *) data;
    uint8_t h[9];
    while (im_net_read_full(s, h, 1, true, READ_TIMEOUT_MS, session_over) > 0) {
        uint32_t skip = 0;
        if (h[0] == SCRCPY_DEVICE_CLIPBOARD) {
            if (im_net_read_full(s, h, 4, false, READ_TIMEOUT_MS, session_over) <= 0) break;
            uint32_t n = rd32(h);
            if (n > (1 << 20)) break;
            char *text = (char *) g_malloc(n + 1);
            if (im_net_read_full(s, text, n, false, READ_TIMEOUT_MS, session_over) <= 0 && n) {
                g_free(text);
                break;
            }
            text[n] = 0;
            /* only while the user is working on the phone from here */
            if (im_input_active() && g_utf8_validate(text, -1, NULL)) set_pc_clipboard(text);
            g_free(text);
        } else if (h[0] == SCRCPY_DEVICE_ACK_CLIPBOARD) {
            skip = 8;
        } else if (h[0] == SCRCPY_DEVICE_UHID_OUTPUT) {
            if (im_net_read_full(s, h, 4, false, READ_TIMEOUT_MS, session_over) <= 0) break;
            skip = ((uint32_t) h[2] << 8) | h[3];
        } else {
            im_live_log(LOGGER_ERR, "unknown message %u from the phone", h[0]);
            break;
        }
        while (skip) {
            uint32_t k = MIN(skip, (uint32_t) sizeof h);
            if (im_net_read_full(s, h, k, false, READ_TIMEOUT_MS, session_over) <= 0) return NULL;
            skip -= k;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ mouse and keyboard */

static bool keys_down[1024];               /* by Android key code: only what was pressed is released */

static void send_key(uint32_t code, bool down, uint32_t repeat, uint32_t meta) {
    uint8_t b[SCRCPY_SMALL_MESSAGE];
    if (code >= G_N_ELEMENTS(keys_down) || (!down && !keys_down[code])) return;
    keys_down[code] = down;
    send_message(b, scrcpy_key(b, down, code, repeat, meta), false);
}

static bool pointer_position(const im_input_event_t *e, scrcpy_pos_t *p) {
    gint size = g_atomic_int_get(&picture_size);
    int w = (size >> 16) & 0xffff, h = size & 0xffff;
    if (!w || !h) return false;
    p->w = (uint16_t) w;
    p->h = (uint16_t) h;
    p->x = CLAMP((int) (e->x * (float) w), 0, w - 1);
    p->y = CLAMP((int) (e->y * (float) h), 0, h - 1);
    return true;
}

static void on_input(const im_input_event_t *e, void *user) {
    (void) user;
    static uint32_t repeats = 0;
    uint8_t b[SCRCPY_SMALL_MESSAGE];
    scrcpy_pos_t pos;
    switch (e->type) {
    case IM_INPUT_MOVE:
        if (pointer_position(e, &pos))
            send_message(b, scrcpy_touch(b, e->buttons ? SCRCPY_MOVE : SCRCPY_HOVER_MOVE, SCRCPY_POINTER_MOUSE, &pos, 1,
                                         0, e->buttons), true);
        break;
    case IM_INPUT_BUTTON:
        /* a phone has no use for the other buttons: Back, Home, Recents. A desktop does, except Back. */
        if (e->button == IM_BUTTON_BACK || (!A.desktop && e->button == IM_BUTTON_RIGHT)) {
            /* also wakes the phone up when its screen is off */
            send_message(b, scrcpy_back_or_screen_on(b, e->down), false);
        } else if (!A.desktop && e->button == IM_BUTTON_MIDDLE) {
            send_key(3, e->down, 0, 0);
        } else if (e->button == IM_BUTTON_FORWARD) {
            send_key(187, e->down, 0, 0);
        } else if (pointer_position(e, &pos)) {
            send_message(b, scrcpy_touch(b, e->down ? SCRCPY_DOWN : SCRCPY_UP, SCRCPY_POINTER_MOUSE, &pos, e->down,
                                         e->button, e->buttons), false);
        }
        break;
    case IM_INPUT_WHEEL:
        if (pointer_position(e, &pos))
            send_message(b, scrcpy_scroll(b, &pos, e->wheel_x, e->wheel_y, e->buttons), false);
        break;
    case IM_INPUT_KEY: {
        uint32_t code = scrcpy_keycode(e->vk, e->scan);
        if (!code) break;
        if (e->down) {
            bool command = (e->mods & (IM_MOD_CTRL | IM_MOD_ALT | IM_MOD_WIN)) && !(e->mods & IM_MOD_ALTGR);
            bool letter = e->vk >= 'A' && e->vk <= 'Z';
            if (command && !e->repeat && e->vk == 'V' && (e->mods & IM_MOD_CTRL)) {
                paste_on_phone();
                break;
            }
            /* these arrive as text instead: see IM_INPUT_TEXT */
            if (!command && scrcpy_key_is_text(e->vk)) break;
            if (!command && letter && (e->composing || (e->mods & IM_MOD_ALTGR))) break;
            if (e->composing && e->vk == 0x20) break;
            repeats = e->repeat ? repeats + 1 : 0;
        }
        send_key(code, e->down, e->down ? repeats : 0, scrcpy_meta(e->mods));
        break;
    }
    case IM_INPUT_TEXT: {
        /* letters and the space bar went as keys (games and shortcuts want keys) */
        bool as_key = !e->composing && (e->ch == ' ' || (e->ch < 128 && g_ascii_isalpha((gchar) e->ch)));
        if (e->ch < 32 || e->ch == 127 || as_key) break;
        char utf8[8];
        utf8[g_unichar_to_utf8((gunichar) e->ch, utf8)] = 0;
        send_message(b, scrcpy_text(b, utf8), false);
        break;
    }
    }
}

static void request_keyframe(void) {
    uint8_t b[SCRCPY_SMALL_MESSAGE];
    send_message(b, scrcpy_reset_video(b), false);
}

/* ------------------------------------------------------------------ audio and video */

static gpointer audio_receiver(gpointer data) {
    im_sock_t s = *(im_sock_t *) data;
    uint8_t h[SCRCPY_HEADER_SIZE];
    if (im_net_read_full(s, h, 4, true, READ_TIMEOUT_MS, session_over) <= 0) return NULL;
    uint32_t codec = rd32(h);
    if (codec != SCRCPY_CODEC_RAW) {
        im_live_log(LOGGER_INFO, codec ? "the phone could not capture its audio" : "no audio from this phone "
                    "(Android 11 or later is needed; on Android 11 the screen must be unlocked)");
        return NULL;
    }
    uint32_t cap = 65536;
    uint8_t *buf = (uint8_t *) g_malloc(cap);
    while (im_net_read_full(s, h, sizeof h, true, READ_TIMEOUT_MS, session_over) > 0) {
        scrcpy_packet_t p;
        scrcpy_parse_header(h, false, &p);
        if (!p.size || p.size > MAX_PACKET) break;
        if (p.size > cap) {
            cap = p.size;
            buf = (uint8_t *) g_realloc(buf, cap);
        }
        if (im_net_read_full(s, buf, p.size, false, READ_TIMEOUT_MS, session_over) <= 0) break;
        if (!p.config) im_live_push_audio(buf, p.size);
    }
    g_free(buf);
    return NULL;
}

/* reads video until the session ends; returns the number of pictures */
static unsigned int receive_video(im_sock_t s) {
    uint8_t h[SCRCPY_HEADER_SIZE];
    if (im_net_read_full(s, h, 4, false, 15000, session_over) <= 0) return 0;
    uint32_t codec = rd32(h);
    if (codec != SCRCPY_CODEC_H264 && codec != SCRCPY_CODEC_H265) {
        im_live_log(LOGGER_ERR, "unexpected video codec 0x%08x", codec);
        return 0;
    }
    int w = 0, ht = 0;
    unsigned int pictures = 0;
    uint32_t cap = 0, config_len = 0;       /* SPS/PPS waiting at the start of buf for the next picture */
    uint8_t *buf = NULL;
    while (true) {
        if (im_net_read_full(s, h, sizeof h, true, READ_TIMEOUT_MS, session_over) <= 0) break;
        scrcpy_packet_t p;
        scrcpy_parse_header(h, true, &p);
        if (p.session) {
            if (!p.width || !p.height || p.width > 16384 || p.height > 16384) break;
            w = (int) p.width;
            ht = (int) p.height;
            g_atomic_int_set(&picture_size, (gint) ((w << 16) | ht));
            config_len = 0;
            continue;
        }
        if (!p.size || p.size > MAX_PACKET || !w) {
            im_live_log(LOGGER_ERR, "invalid video packet (%u bytes)", p.size);
            break;
        }
        if (p.config) config_len = 0;
        if (config_len + p.size > cap) {
            cap = MAX(config_len + p.size, 1024 * 1024);
            buf = (uint8_t *) g_realloc(buf, cap);
        }
        if (im_net_read_full(s, buf + config_len, p.size, false, READ_TIMEOUT_MS, session_over) <= 0) break;
        if (p.config) {
            config_len = p.size;
            continue;
        }
        im_live_frame_t f = { buf, config_len + p.size, w, ht, codec == SCRCPY_CODEC_H265, p.pts_us, 0 };
        im_live_push_video(&f);
        config_len = 0;
        if (!pictures++) set_status("", "");
    }
    g_free(buf);
    return pictures;
}

/* ------------------------------------------------------------------ finding the phone */

static bool pick(const adb_device_t *d, int n, const char *wanted, char *serial, size_t size) {
    const adb_device_t *best = NULL;
    for (int i = 0; i < n; i++) {
        if (strcmp(d[i].state, "device") || (wanted && strcmp(d[i].serial, wanted))) continue;
        if (!best || (best->wireless && !d[i].wireless)) best = &d[i];    /* the cable is faster */
    }
    if (best) g_strlcpy(serial, best->serial, size);
    return best != NULL;
}

/* one attempt; false = no phone ready (the user has been told why) */
static bool find_phone(char *serial, size_t size) {
    adb_device_t dev[16];
    char addr[128], args[256];
    static char text[8192];
    const char *wanted = strncmp(A.device, "auto", 4) ? A.device : NULL;
    const char *last = wanted ? wanted : A.device[4] == ':' ? A.device + 5 : NULL;
    int n = adb_devices(dev, G_N_ELEMENTS(dev), im_live_stopping);
    if (n < 0) {
        if (!im_live_stopping()) set_status("adb non funziona", "Manca adb.exe accanto al programma, oppure un'altra "
                                            "versione di adb lo sta bloccando");
        return false;
    }
    if (pick(dev, n, wanted, serial, size)) return true;

    /* paired phones announce themselves; the last address may still be good when they cannot */
    if (last && strchr(last, ':')) {
        snprintf(args, sizeof args, "connect %s", last);
        adb_run(args, NULL, 0, 4000, im_live_stopping);
    }
    if (!wanted && adb_run("mdns services", text, sizeof text, 4000, im_live_stopping) &&
        adb_parse_mdns(text, "_adb-tls-connect._tcp", addr, sizeof addr)) {
        snprintf(args, sizeof args, "connect %s", addr);
        adb_run(args, NULL, 0, 4000, im_live_stopping);
    }
    if (im_live_stopping()) return false;
    n = adb_devices(dev, G_N_ELEMENTS(dev), im_live_stopping);
    if (n > 0 && pick(dev, n, wanted, serial, size)) return true;
    for (int i = 0; i < n; i++) {
        if (!strcmp(dev[i].state, "unauthorized")) {
            set_status("Autorizza questo PC sul telefono", "Sblocca il telefono e tocca Consenti nella richiesta "
                       "\"Consentire debug USB?\"");
            return false;
        }
    }
    set_status("Cerco il telefono Android", "Collega il cavo USB con il debug USB attivo, oppure accoppialo una volta "
               "sola con il Debug wireless");
    return false;
}

/* tells the GUI what was found; false = this phone cannot do what was asked */
static bool describe_phone(const char *serial) {
    char args[640], text[2048];
    snprintf(args, sizeof args, "-s %s shell \"getprop ro.product.manufacturer; getprop ro.product.model; "
             "getprop ro.build.version.sdk; getprop ro.build.version.release; "
             "grep -o 'CONFIG_DEX_MODE>[^<]*' /system/etc/floating_feature.xml 2>/dev/null; true\"", serial);
    if (!adb_run(args, text, sizeof text, 8000, im_live_stopping)) return true;    /* the server will tell */
    gchar **l = g_strsplit(text, "\n", -1);
    bool ok = true;
    if (g_strv_length(l) >= 4) {
        for (int i = 0; l[i]; i++) g_strdelimit(g_strstrip(l[i]), "|", ' ');
        int sdk = atoi(l[2]);
        bool dex = l[4] && strstr(l[4], "DEX_MODE>") && strlen(strstr(l[4], "DEX_MODE>")) > 9;
        im_live_report("@@CLIENT ok|%s %s|%s", l[0], l[1], serial);
        im_live_report("@@ANDROID serial=%s sdk=%d dex=%d", serial, sdk, dex);
        im_live_log(LOGGER_INFO, "%s %s, Android %s (API %d)%s", l[0], l[1], l[3], sdk, dex ? ", Samsung DeX" : "");
        if (sdk && A.desktop && sdk < 29) {
            set_status("Desktop non disponibile su questo telefono", "Serve Android 10 o successivo: usa la modalita' "
                       "schermo del telefono");
            ok = false;
        }
    }
    g_strfreev(l);
    return ok;
}

/* ------------------------------------------------------------------ session */

static char *server_file(void) {
    const char *env = g_getenv("IM_SCRCPY_SERVER");
    if (env && *env) return g_strdup(env);
    char *dir = g_path_get_dirname(adb_path());
    char *file = g_build_filename(dir, "scrcpy-server", NULL);
    g_free(dir);
    return file;
}

/* connects to the server through adb. The forwarded port always accepts: the server is there only when its
 * first byte arrives. */
static im_sock_t connect_first(uint16_t port) {
    uint32_t local = htonl(INADDR_LOOPBACK);
    for (int i = 0; i < 100 && !session_over(); i++) {
        im_sock_t s = im_net_connect_any(&local, 1, port, 1000, NULL, session_over);
        if (s != IM_BAD_SOCK) {
            uint8_t dummy;
            if (im_net_read_full(s, &dummy, 1, false, 1000, session_over) > 0) return s;
            im_sock_close(s);
        }
        im_live_sleep_ms(50);
    }
    return IM_BAD_SOCK;
}

static void set_sockets(im_sock_t v, im_sock_t a, im_sock_t c) {
    g_mutex_lock(&lock);
    video_sock = v;
    audio_sock = a;
    control_sock = c;
    g_mutex_unlock(&lock);
}

static void interrupt(void) {
    g_mutex_lock(&lock);
    if (video_sock != IM_BAD_SOCK) shutdown(video_sock, 2);
    if (audio_sock != IM_BAD_SOCK) shutdown(audio_sock, 2);
    if (control_sock != IM_BAD_SOCK) shutdown(control_sock, 2);
    g_mutex_unlock(&lock);
}

static char *server_command(const char *serial, uint32_t scid, bool h265) {
    GString *c = g_string_new(NULL);
    g_string_append_printf(c, "-s %s shell CLASSPATH=" REMOTE_JAR " app_process / com.genymobile.scrcpy.Server "
                           SCRCPY_VERSION " scid=%08x log_level=info tunnel_forward=true video_codec=%s audio_codec=raw "
                           "max_fps=%d video_bit_rate=%d keep_active=true", serial, scid, h265 ? "h265" : "h264", A.fps,
                           A.bitrate_kbps * 1000);
    if (A.desktop) {
        /* vd_desktop_mode: Android 17's own desktop (DeX on Samsung); older versions ignore it and show their
         * launcher for secondary displays. The keyboard on screen stays on this display, not on the phone. */
        g_string_append_printf(c, " new_display=%dx%d/%d vd_desktop_mode=true display_ime_policy=local", A.width,
                               A.height, A.dpi);
    } else if (A.max_size) {
        g_string_append_printf(c, " max_size=%d", A.max_size);
    }
    if (!A.control) g_string_append(c, " control=false");
    return g_string_free(c, FALSE);
}

/* true = pictures arrived */
static bool session(const char *serial) {
    char args[768], text[1024];
    uint32_t scid = g_random_int() & 0x7fffffff;
    bool h265 = A.h265 && !h265_failed, streamed = false;
    im_sock_t v = IM_BAD_SOCK, a = IM_BAD_SOCK, c = IM_BAD_SOCK;
    GThread *audio = NULL, *sender = NULL, *receiver = NULL;

    g_mutex_lock(&log_lock);
    server_error[0] = 0;
    g_mutex_unlock(&log_lock);
    char *file = server_file();
    bool pushed = g_file_test(file, G_FILE_TEST_IS_REGULAR);
    if (!pushed) {
        set_status("Installazione incompleta", "Manca il file scrcpy-server accanto ad adb.exe");
    } else {
        snprintf(args, sizeof args, "-s %s push \"%s\" " REMOTE_JAR, serial, file);
        pushed = adb_run(args, text, sizeof text, 20000, im_live_stopping);
        if (!pushed && !im_live_stopping()) {
            im_live_log(LOGGER_ERR, "adb push: %s", g_strstrip(text));
            set_status("Il telefono non risponde", "Scollega e ricollega il telefono, o riattiva il Debug wireless");
        }
    }
    g_free(file);
    if (!pushed) return false;

    snprintf(args, sizeof args, "-s %s forward tcp:0 localabstract:scrcpy_%08x", serial, scid);
    int port = 0;
    if (adb_run(args, text, sizeof text, 5000, im_live_stopping)) port = atoi(text);
    if (port <= 0 || port > 65535) return false;

    char *command = server_command(serial, scid, h265);
    server = adb_spawn(command, server_line, NULL);
    g_free(command);
    uint32_t local = htonl(INADDR_LOOPBACK);
    if (server) v = connect_first((uint16_t) port);
    if (v != IM_BAD_SOCK) {
        a = im_net_connect_any(&local, 1, (uint16_t) port, 2000, NULL, session_over);
        if (A.control) c = im_net_connect_any(&local, 1, (uint16_t) port, 2000, NULL, session_over);
    }
    snprintf(args, sizeof args, "-s %s forward --remove tcp:%d", serial, port);
    adb_run(args, NULL, 0, 3000, NULL);

    char name[65] = "";
    if (v != IM_BAD_SOCK && a != IM_BAD_SOCK && (!A.control || c != IM_BAD_SOCK) &&
        im_net_read_full(v, name, 64, false, READ_TIMEOUT_MS, session_over) > 0) {
        im_net_tune_stream(v);
        im_net_tune_stream(a);
        set_sockets(v, a, c);
        im_live_log(LOGGER_INFO, "connected to %s (%s)", name, serial);
        audio = g_thread_new("android-audio", audio_receiver, &a);
        if (A.control) {
            im_net_tune_stream(c);
            g_mutex_lock(&out_lock);
            if (!out) out = g_byte_array_new();
            g_byte_array_set_size(out, 0);
            out_move = -1;
            out_closed = false;
            g_mutex_unlock(&out_lock);
            memset(keys_down, 0, sizeof keys_down);
            sender = g_thread_new("android-control", control_sender, &c);
            receiver = g_thread_new("android-events", control_receiver, &c);
            if (A.screen_off) {
                uint8_t b[SCRCPY_SMALL_MESSAGE];
                send_message(b, scrcpy_set_display_power(b, false), false);
            }
            im_input_target_t target = { on_input, NULL, false };
            im_input_set_target(&target);
        }
        streamed = receive_video(v) > 0;
        im_input_set_target(NULL);
        g_atomic_int_set(&picture_size, 0);
        interrupt();
        g_mutex_lock(&out_lock);
        out_closed = true;
        g_cond_signal(&out_cond);
        g_mutex_unlock(&out_lock);
        if (audio) g_thread_join(audio);
        if (sender) g_thread_join(sender);
        if (receiver) g_thread_join(receiver);
        set_sockets(IM_BAD_SOCK, IM_BAD_SOCK, IM_BAD_SOCK);
    }
    if (v != IM_BAD_SOCK) im_sock_close(v);
    if (a != IM_BAD_SOCK) im_sock_close(a);
    if (c != IM_BAD_SOCK) im_sock_close(c);
    /* the closed sockets tell the server to clean up (screen on again) and end */
    adb_process_close(server, 3000);
    server = NULL;

    if (!streamed && !im_live_stopping()) {
        g_mutex_lock(&log_lock);
        char why[sizeof server_error];
        g_strlcpy(why, server_error, sizeof why);
        g_mutex_unlock(&log_lock);
        if (h265) {
            h265_failed = true;     /* not every phone has an H.265 encoder that works at this size */
            im_live_log(LOGGER_INFO, "no H.265 picture: trying again with H.264");
        } else {
            set_status("Il telefono non invia l'immagine", *why ? why : "Riprovo tra poco");
        }
    }
    return streamed;
}

static void run(void) {
    char known[128] = "";
    im_live_report("@@ANDROID searching");
    while (!im_live_stopping()) {
        char serial[128];
        if (!find_phone(serial, sizeof serial)) {
            known[0] = 0;
            im_live_sleep_ms(1500);
            continue;
        }
        if (strcmp(known, serial)) {
            if (!describe_phone(serial)) {
                im_live_sleep_ms(3000);
                continue;
            }
            g_strlcpy(known, serial, sizeof known);
        }
        bool streamed = session(serial);
        im_live_reset_stream();
        if (im_live_stopping()) break;
        if (streamed) {
            im_live_log(LOGGER_INFO, "disconnected");
            im_live_report("@@DISCONNECTED");
            known[0] = 0;
        }
        im_live_sleep_ms(streamed ? 500 : 2000);
    }
}

void android_source_run(logger_t *logger, const android_options_t *android, const im_live_options_t *options) {
    static const im_live_source_t source = { "Android", "android", run, interrupt, request_keyframe };
    A = *android;
    im_live_run(logger, options, &source);
}
