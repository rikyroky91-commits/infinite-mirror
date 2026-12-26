/*
 * Infinite Mirror - Nintendo Switch source (see nx_source.h).
 *
 * Two ways to the console, chosen in its own settings: the network, or a USB cable (nx_usb.c).
 *
 * Wire format ("SFTR" v2, little-endian), as published by Switch Frame Tap:
 *   TCP 9950 on the console, one viewer at a time; the console also broadcasts
 *   "SFTAP1 <ip> <port> ..." on UDP 9951 about once a second while nobody is connected.
 *   Every packet starts with a 32-byte header:
 *     0  u32 magic "SFTR"        4  u16 version (2)     6  u16 flags
 *     8  u32 width  (audio: sample rate)               12  u32 height (audio: channels)
 *    16  u32 console age in us: game present -> packet sent
 *    20  u32 payload size       24  u32 (unused here)  28  u32 sequence
 *   flags: 2 video (H.264 Annex-B access unit), 4 keyframe, 8 audio (S16LE 48 kHz stereo),
 *          8|16 status (why there is no picture), 8|256 log report, 128 "takes a controller".
 *   An empty header (flags 0, size 0) only checks that the viewer reads.
 *   Viewer -> console: "SFTK" asks for a keyframe now; "SFTG" (0.7.24 and later) for its settings and log, which
 *   come as text in pieces of a log report: parts under "===== name =====", height 1 on the last piece.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "im_net.h"

#include <stdio.h>
#include <string.h>
#include <glib.h>
#include "im_live.h"
#include "nx_source.h"
#ifdef _WIN32
#include "nx_usb.h"
#endif

#define SFT_MAGIC     0x52544653u   /* "SFTR" */
#define F_VIDEO       2
#define F_KEY         4
#define F_AUDIO       8
#define F_STATUS      16
#define F_CROP        32
#define F_CROP_MID    64
#define F_INPUT       128
#define F_REPORT      256
#define MAX_VIDEO     (8 * 1024 * 1024)
#define MAX_AUDIO     65536
#define MAX_STATUS    4096
#define MAX_REPORT    0x4000
#define NX_PORT       9950
#define NX_BEACON     9951
#define MS            1000000LL     /* ns */
#define READ_TIMEOUT_MS 5000        /* a packet that has begun must be complete within this time */

static bool by_usb, by_net;           /* where to look for the console */
static const char *net_target;        /* "auto", "auto:<ip>" or an address */

/* the connection: a socket, or the cable */
typedef struct {
    im_sock_t sock;
    uint32_t ip;
#ifdef _WIN32
    nx_usb_t *usb;
#endif
} link_t;
static GMutex link_lock;
static link_t cur = { .sock = IM_BAD_SOCK };

static gint64 now_ns(void) { return g_get_monotonic_time() * 1000; }
static uint32_t le32(const uint8_t *b) { return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t) b[3] << 24); }
static uint16_t le16(const uint8_t *b) { return (uint16_t) (b[0] | (b[1] << 8)); }

static int link_read(const link_t *l, void *buf, size_t len, bool idle_ok, int timeout_ms) {
#ifdef _WIN32
    if (l->usb) return nx_usb_read_full(l->usb, buf, len, idle_ok, timeout_ms, im_live_stopping);
#endif
    return im_net_read_full(l->sock, buf, len, idle_ok, timeout_ms, im_live_stopping);
}

static bool on_usb(const link_t *l) {
#ifdef _WIN32
    return l->usb != NULL;
#else
    (void) l;
    return false;
#endif
}

/* part of the stream was lost on the way (only the cable: TCP ends the connection instead) */
static bool link_lost(const link_t *l) {
#ifdef _WIN32
    return l->usb && nx_usb_lost(l->usb);
#else
    (void) l;
    return false;
#endif
}

static void link_close(link_t *l) {
#ifdef _WIN32
    nx_usb_close(l->usb);
#endif
    if (l->sock != IM_BAD_SOCK) im_sock_close(l->sock);
}

/* ------------------------------------------------------------------ finding the console */

#ifdef _WIN32
/* the cable, if there is one; what stands in the way is reported when it changes */
static bool find_usb(link_t *l) {
    static nx_usb_state_t told = NX_USB_OPEN;
    static int same = 0;
    nx_usb_state_t state;
    l->usb = nx_usb_open(&state);
    same = state == told ? same + 1 : 0;
    told = state;
    if (l->usb) return true;
    /* a console that has just been plugged in is "busy" for a moment */
    if (same == (state == NX_USB_BUSY ? 3 : 0) && (state != NX_USB_ABSENT || !by_net))
        im_live_report("@@NXSEARCH usb %s", state == NX_USB_NO_DRIVER ? "driver" : state == NX_USB_WEBCAM ? "webcam"
                                            : state == NX_USB_BUSY ? "busy" : "none");
    return false;
}
#else
static bool find_usb(link_t *l) { (void) l; return false; }
#endif

/* Many Wi-Fi routers drop broadcasts between wireless devices, so the beacon may never arrive:
 * try every address of each local /24 (the PC's own hotspot included). */
static uint32_t not_consoles[8];      /* machines with port 9950 open that are not a Switch: the scan skips them */
static int not_console_count = 0;

static bool is_not_console(uint32_t ip) {
    for (int i = 0; i < not_console_count; i++) if (not_consoles[i] == ip) return true;
    return false;
}

static im_sock_t scan_subnets(uint32_t *found_ip) {
    uint32_t mine[16];
    int n = im_net_local_addresses(mine, 16);
    for (int k = 0; k < n && !im_live_stopping(); k++) {
        uint32_t base = ntohl(mine[k]) & 0xFFFFFF00u;
        bool dup = false;
        for (int j = 0; j < k; j++) if ((ntohl(mine[j]) & 0xFFFFFF00u) == base) dup = true;
        if (dup) continue;
        char net[32];
        im_net_ip_str(htonl(base), net, sizeof net);
        im_live_report("@@NXSEARCH scan %s/24", net);
        for (int start = 1; start < 255 && !im_live_stopping(); start += 127) {
            uint32_t addrs[127];
            int c = 0;
            for (int h = start; h < start + 127 && h < 255; h++) {
                uint32_t a = htonl(base | (uint32_t) h);
                if (a != mine[k] && !is_not_console(a)) addrs[c++] = a;
            }
            int which = -1;
            im_sock_t s = im_net_connect_any(addrs, c, NX_PORT, 600, &which, im_live_stopping);
            if (s != IM_BAD_SOCK) {
                *found_ip = addrs[which];
                return s;
            }
        }
    }
    return IM_BAD_SOCK;
}

/* waits up to timeout_ms for "SFTAP1 <ip> <port>" on UDP 9951 */
static bool wait_beacon(int timeout_ms, uint32_t *ip, uint16_t *port) {
    im_sock_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u == IM_BAD_SOCK) return false;
    int one = 1;
    setsockopt(u, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(NX_BEACON);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    bool ok = false;
    if (bind(u, (struct sockaddr *) &sa, sizeof sa) == 0) {
        gint64 deadline = now_ns() + (gint64) timeout_ms * MS;
        while (!ok && !im_live_stopping()) {
            gint64 left = deadline - now_ns();
            if (left <= 0) break;
            if (left > 200 * MS) left = 200 * MS;
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(u, &rd);
            struct timeval tv = { 0, (long) (left / 1000) };
            if (select((int) u + 1, &rd, NULL, NULL, &tv) <= 0) continue;
            char buf[256];
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            int r = recvfrom(u, buf, sizeof buf - 1, 0, (struct sockaddr *) &from, &fl);
            if (r <= 0) continue;
            buf[r] = 0;
            char tag[16], addr[64];
            int p = 0;
            if (sscanf(buf, "%15s %63s %d", tag, addr, &p) == 3 && !strcmp(tag, "SFTAP1") && p > 0 && p < 65536) {
                struct in_addr ia;
                if (inet_pton(AF_INET, addr, &ia) == 1) {
                    *ip = ia.s_addr;
                    *port = (uint16_t) p;
                    ok = true;
                }
            }
        }
    }
    im_sock_close(u);
    return ok;
}

static bool parse_ip_port(const char *s, uint32_t *ip, uint16_t *port) {
    char host[64];
    int p = NX_PORT;
    if (!s || !*s) return false;
    if (sscanf(s, "%63[^:]:%d", host, &p) < 1) return false;
    struct in_addr ia;
    if (inet_pton(AF_INET, host, &ia) != 1 || p <= 0 || p > 65535) return false;
    *ip = ia.s_addr;
    *port = (uint16_t) p;
    return true;
}

/* one look on the network */
static im_sock_t find_on_network(uint32_t *ip_out) {
    const char *target = net_target;
    bool automatic = !strncmp(target, "auto", 4);
    uint32_t hint = 0, ip = 0;
    uint16_t hint_port = NX_PORT, port = NX_PORT;
    if (automatic) {
        if (target[4] == ':') parse_ip_port(target + 5, &hint, &hint_port);
    } else if (!parse_ip_port(target, &hint, &hint_port)) {
        im_live_log(LOGGER_ERR, "invalid address \"%s\"", target);
        im_live_report("@@NXSEARCH invalid %s", target);
        by_net = false;                       /* it will not get better: only the cable is left, if anything */
        return IM_BAD_SOCK;
    }
    char a[32];
    if (hint) {
        im_net_ip_str(hint, a, sizeof a);
        im_live_report("@@NXSEARCH connect %s", a);
        im_sock_t s = im_net_connect_any(&hint, 1, hint_port, automatic ? 800 : 1500, NULL, im_live_stopping);
        if (s != IM_BAD_SOCK) { *ip_out = hint; return s; }
    }
    if (!automatic) {
        im_live_sleep_ms(by_usb ? 500 : 2000);   /* fixed address: again soon */
        return IM_BAD_SOCK;
    }
    im_live_report("@@NXSEARCH beacon");
    if (wait_beacon(2500, &ip, &port)) {
        im_net_ip_str(ip, a, sizeof a);
        im_live_report("@@NXSEARCH connect %s", a);
        im_sock_t s = im_net_connect_any(&ip, 1, port, 1500, NULL, im_live_stopping);
        if (s != IM_BAD_SOCK) { *ip_out = ip; return s; }
    }
    return scan_subnets(ip_out);
}

/* finds and connects to the console; blocks until connected, stopping, or there is nowhere left to look */
static bool find_console(link_t *l) {
    while (!im_live_stopping() && (by_usb || by_net)) {
        memset(l, 0, sizeof *l);
        l->sock = IM_BAD_SOCK;
        if (by_usb && find_usb(l)) return true;
        if (by_net) {
            l->sock = find_on_network(&l->ip);
            if (l->sock != IM_BAD_SOCK) return true;
        } else {
            im_live_sleep_ms(500);
        }
    }
    return false;
}

static void send_message(const char *four) {
    g_mutex_lock(&link_lock);
#ifdef _WIN32
    if (cur.usb) nx_usb_send(cur.usb, four, 4);
#endif
    if (cur.sock != IM_BAD_SOCK) im_net_send_full(cur.sock, four, 4);
    g_mutex_unlock(&link_lock);
}

static void nx_request_keyframe(void) { send_message("SFTK"); }
static void nx_request_report(void) { send_message("SFTG"); }

static void nx_interrupt(void) {
    g_mutex_lock(&link_lock);
#ifdef _WIN32
    if (cur.usb) nx_usb_interrupt(cur.usb);
#endif
    if (cur.sock != IM_BAD_SOCK) shutdown(cur.sock, 2);
    g_mutex_unlock(&link_lock);
}

/* ------------------------------------------------------------------ session */

static void sanitize(char *s) {
    for (; *s; s++) if (*s == '|' || *s == '\n' || *s == '\r') *s = ' ';
}

static void cstr(const uint8_t *d, uint32_t n, uint32_t off, uint32_t max, char *out, size_t outsz) {
    size_t k = 0;
    for (uint32_t i = off; i < n && i < off + max && d[i] && k + 1 < outsz; i++) out[k++] = (char) d[i];
    out[k] = 0;
    sanitize(out);
}

/* The console says why it sends no picture (no game, protected screen...). Repeated texts are dropped. */
static void handle_status(const uint8_t *buf, uint32_t n, char *last, size_t last_size) {
    char head[72], detail[128], line[256];
    cstr(buf, n, 8, 64, head, sizeof head);
    cstr(buf, n, 72, 120, detail, sizeof detail);
    snprintf(line, sizeof line, "%u|%s|%s", (unsigned) le32(buf + 4), head, detail);
    if (!strcmp(line, last)) return;
    g_strlcpy(last, line, last_size);
    im_live_log(LOGGER_INFO, "%s %s", head, detail);
    im_live_report("@@STATUS %s", line);
}

/* The console's report, for the GUI: its settings ("@@NXINI key = value"), the last thing its log says about size
 * and quality ("@@NXLOG text"), then "@@NXEND". The rest stays here. */
static void handle_report(char *text) {
    static const char *const about[] = { "nvstream: encoding ", "network rate control", "the game's picture size", "nvstream: content ",
                                         "game swapchain ", "the game presents " };
    enum { SWAPCHAIN = 4, PRESENTS = 5 };
    char *last[G_N_ELEMENTS(about)] = { NULL };
    const char *keep = g_getenv("IM_NX_REPORT");               /* a file for the whole of it, to look into problems */
    if (keep) g_file_set_contents(keep, text, -1, NULL);
    enum { OTHER, SETTINGS, LOG } part = OTHER;
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        sanitize(line);
        g_strstrip(line);
        if (!strncmp(line, "===== ", 6)) {
            part = !strncmp(line + 6, "config.ini", 10) ? SETTINGS :
                   !strncmp(line + 6, "log ", 4) || !strncmp(line + 6, "lines held", 10) ? LOG : OTHER;
        } else if (part == SETTINGS && line[0] != '#' && line[0] != ';' && strchr(line, '=')) {
            im_live_report("@@NXINI %.200s", line);
        } else if (part == LOG) {
            for (size_t i = 0; i < G_N_ELEMENTS(about); i++) if (strstr(line, about[i])) last[i] = line;
            if (last[SWAPCHAIN] == line) last[PRESENTS] = NULL;   /* another game: how much it shows is not known yet */
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(about); i++) if (last[i]) im_live_report("@@NXLOG %.300s", last[i]);
    im_live_report("@@NXEND");
}

/* Reads packets until the connection ends. false = whoever answered never spoke like a console. */
static bool session(const link_t *link, const char *where) {
    static uint8_t *buf = NULL;
    static uint32_t cap = 0;
    bool have_key = false, confirmed = false;
    const bool usb = on_usb(link);
    gint64 connected = now_ns(), last_key_req = connected;
    char last_status[256] = "";
    GString *report = g_string_new(NULL);
    nx_request_keyframe();
    while (!im_live_stopping()) {
        uint8_t h[32];
        /* Until the first valid header this is just some machine with port 9950 open (the scan tries the whole
         * network): it gets 15 s to speak. A real console then may stay silent as long as it likes; on the cable
         * there is no doubt who it is. */
        int r = link_read(link, h, sizeof h, confirmed || usb, confirmed ? READ_TIMEOUT_MS : 15000);
        if (r <= 0) {
            if (r < 0) im_live_log(LOGGER_INFO, confirmed ? "incomplete packet (read timed out)"
                                                          : "%s accepts connections but sends nothing", where);
            break;
        }
        if (le32(h) != SFT_MAGIC) {
            im_live_log(LOGGER_ERR, "invalid packet header from %s (not a Switch Frame Tap stream?)", where);
            break;
        }
        if (!confirmed) {
            confirmed = true;
            im_live_log(LOGGER_INFO, "connected to %s", where);
            im_live_report("@@NXFOUND %s", usb ? "usb" : where);
            im_live_report("@@CLIENT ok|Nintendo Switch|%s", usb ? "cavo USB" : where);
        }
        if (le16(h + 4) != 2) {
            im_live_log(LOGGER_ERR, "protocol version %u not supported (2 required)", le16(h + 4));
            im_live_report("@@STATUS 0|Versione non supportata|Aggiorna Switch Frame Tap sulla console");
            im_live_sleep_ms(3000);   /* it will not change by itself: do not hammer the console */
            break;
        }
        uint32_t flags = le16(h + 6) & ~F_INPUT;
        uint32_t w = le32(h + 8), ht = le32(h + 12), age = le32(h + 16), n = le32(h + 20);
        if (flags == 0 && n == 0) continue;   /* "are you reading?" */
        if (flags & ~(F_VIDEO | F_KEY | F_AUDIO | F_STATUS | F_CROP | F_CROP_MID | F_REPORT)) {
            im_live_log(LOGGER_ERR, "unsupported stream format (flags 0x%x)", (unsigned) flags);
            break;
        }
        bool valid;
        if (flags & F_REPORT) valid = flags == (F_AUDIO | F_REPORT) && n && n <= MAX_REPORT;
        else if (flags & F_STATUS) valid = flags == (F_AUDIO | F_STATUS) && n >= 8 && n <= MAX_STATUS;
        else if (flags & F_AUDIO) valid = flags == F_AUDIO && w == 48000 && ht == 2 && n && n <= MAX_AUDIO && n % 4 == 0;
        else valid = (flags & F_VIDEO) && w >= 16 && w <= 1920 && ht >= 16 && ht <= 1088 && !(w & 1) && !(ht & 1)
                     && n && n <= MAX_VIDEO;
        if (!valid) {
            im_live_log(LOGGER_ERR, "invalid packet (flags 0x%x, %ux%u, %u bytes)", (unsigned) flags, (unsigned) w,
                        (unsigned) ht, (unsigned) n);
            break;
        }
        if (n > cap) {
            cap = n < 1024 * 1024 ? 1024 * 1024 : n;
            buf = (uint8_t *) g_realloc(buf, cap);
        }
        r = link_read(link, buf, n, false, READ_TIMEOUT_MS);
        if (r <= 0) {
            if (r < 0) im_live_log(LOGGER_INFO, "incomplete packet (read timed out)");
            break;
        }

        if (flags & F_REPORT) {
            if (report->len < 1024 * 1024) g_string_append_len(report, (const char *) buf, (gssize) n);
            if (ht == 1) {
                handle_report(report->str);
                g_string_truncate(report, 0);
            }
            continue;
        }
        if (flags & F_STATUS) {
            handle_status(buf, n, last_status, sizeof last_status);
            continue;
        }
        if (flags & F_AUDIO) {
            im_live_push_audio(buf, n);
            continue;
        }
        /* video */
        if (last_status[0]) {
            last_status[0] = 0;
            im_live_report("@@STATUS 0||");
        }
        if (link_lost(link)) {
            have_key = false;                 /* what follows refers to pictures that never came */
            last_key_req = 0;
        }
        if (!have_key) {
            if (!(flags & F_KEY)) {
                /* joined mid-stream: a P-frame without its keyframe would show garbage */
                gint64 t = now_ns();
                if (t - last_key_req > 1000 * MS) {
                    last_key_req = t;
                    nx_request_keyframe();
                }
                continue;
            }
            have_key = true;
            im_live_log(LOGGER_INFO, "first keyframe after %.0f ms", (double) (now_ns() - connected) / 1e6);
        }
        im_live_frame_t f = { buf, n, (int) w, (int) ht, false, -1, age };
        im_live_push_video(&f);
    }
    g_string_free(report, TRUE);
    return confirmed || im_live_stopping();
}

static void nx_run(void) {
    im_live_prepare_video(false);      /* always H.264 */
    while (!im_live_stopping()) {
        link_t l;
        if (!find_console(&l)) break;
        const bool usb = on_usb(&l);
        char a[32] = "USB";
        if (!usb) {
            im_net_tune_stream(l.sock);
            im_net_ip_str(l.ip, a, sizeof a);
        }
        g_mutex_lock(&link_lock);
        cur = l;
        g_mutex_unlock(&link_lock);

        bool console = session(&l, a);

        g_mutex_lock(&link_lock);
        memset(&cur, 0, sizeof cur);
        cur.sock = IM_BAD_SOCK;
        g_mutex_unlock(&link_lock);
        link_close(&l);
        im_live_reset_stream();
        if (!console && !usb) {
            if (not_console_count == G_N_ELEMENTS(not_consoles)) not_console_count = 0;
            if (!is_not_console(l.ip)) not_consoles[not_console_count++] = l.ip;
        }
        if (!im_live_stopping()) {
            im_live_log(LOGGER_INFO, "disconnected");
            im_live_report("@@DISCONNECTED");
            im_live_sleep_ms(500);
        }
    }
}

void nx_source_run(logger_t *logger, const char *console, const im_live_options_t *options) {
    static const im_live_source_t source = { "Nintendo Switch", "nx", nx_run, nx_interrupt, nx_request_keyframe,
                                             nx_request_report };
    if (!console || !*console) console = "auto";
    by_usb = !strcmp(console, "usb") || !strncmp(console, "any", 3);
    by_net = strcmp(console, "usb") != 0;
    /* "any:<ip>" is "auto:<ip>" and the cable */
    static char automatic[80];
    snprintf(automatic, sizeof automatic, "auto%s", console + (by_usb && by_net ? 3 : 0));
    net_target = by_usb ? automatic : console;
    im_live_run(logger, options, &source);
}
