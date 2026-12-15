/*
 * Infinite Mirror - Nintendo Switch source (see nx_source.h).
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
 *   Viewer -> console: "SFTK" asks for a keyframe now.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifdef _WIN32
#ifndef FD_SETSIZE
#define FD_SETSIZE 256
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
typedef SOCKET nx_sock_t;
#define NX_BAD_SOCK INVALID_SOCKET
#define nx_close closesocket
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
typedef int nx_sock_t;
#define NX_BAD_SOCK (-1)
#define nx_close close
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include "video_renderer.h"
#include "nx_source.h"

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

static logger_t *logger = NULL;
static nx_options_t opt;
static GMainLoop *loop = NULL;
static GMutex loop_lock;
static volatile gint stop_flag = 0;
static volatile gint quit_flag = 0;

static GMutex sock_lock;
static nx_sock_t cur_sock = NX_BAD_SOCK;

/* audio */
static GstElement *apipe = NULL, *asrc = NULL;
static GstClock *aclock = NULL;
static gboolean a_anchored = FALSE;
static GstClockTime a_next = 0;

/* stats, reset every second */
static gint64 st_start = 0, st_last_frame = 0, st_max_gap = 0, st_age_min = 0, st_age_max = 0, st_bytes = 0;
static unsigned int st_frames = 0, st_apk = 0, st_aresync = 0;
static gint64 st_amax = 0;

static void report(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void report(const char *fmt, ...) {
    if (!opt.stats) return;
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static gint64 now_ns(void) { return g_get_monotonic_time() * 1000; }
static bool stopping(void) { return g_atomic_int_get(&stop_flag) != 0; }

static uint32_t le32(const uint8_t *b) { return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t) b[3] << 24); }
static uint16_t le16(const uint8_t *b) { return (uint16_t) (b[0] | (b[1] << 8)); }

/* ------------------------------------------------------------------ sockets */

static void set_blocking(nx_sock_t s, bool blocking) {
#ifdef _WIN32
    u_long nb = blocking ? 0 : 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, blocking ? (fl & ~O_NONBLOCK) : (fl | O_NONBLOCK));
#endif
}

static int sock_error(nx_sock_t s) {
    int err = 0;
    socklen_t len = sizeof(err);
    getsockopt(s, SOL_SOCKET, SO_ERROR, (char *) &err, &len);
    return err;
}

static void ip_str(uint32_t addr_be, char *out, size_t n) {
    struct in_addr a;
    a.s_addr = addr_be;
    inet_ntop(AF_INET, &a, out, (socklen_t) n);
}

/* Non-blocking connects to every address at once; the first that completes wins.
 * Returns the connected socket (blocking again) or NX_BAD_SOCK; *which = its index. */
static nx_sock_t connect_any(const uint32_t *addrs, int count, uint16_t port, int timeout_ms, int *which) {
    nx_sock_t socks[128];
    if (count > 128) count = 128;
    int open = 0;
    for (int i = 0; i < count; i++) {
        socks[i] = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socks[i] == NX_BAD_SOCK) continue;
        set_blocking(socks[i], false);
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        sa.sin_addr.s_addr = addrs[i];
        connect(socks[i], (struct sockaddr *) &sa, sizeof(sa));
        open++;
    }
    nx_sock_t found = NX_BAD_SOCK;
    gint64 deadline = now_ns() + (gint64) timeout_ms * MS;
    while (open > 0 && found == NX_BAD_SOCK && !stopping()) {
        gint64 left = deadline - now_ns();
        if (left <= 0) break;
        fd_set wr, ex;
        FD_ZERO(&wr);
        FD_ZERO(&ex);
        nx_sock_t maxfd = 0;
        for (int i = 0; i < count; i++) {
            if (socks[i] == NX_BAD_SOCK) continue;
            FD_SET(socks[i], &wr);
            FD_SET(socks[i], &ex);
            if (socks[i] > maxfd) maxfd = socks[i];
        }
        if (left > 200 * MS) left = 200 * MS;   /* wake up regularly to notice a stop */
        struct timeval tv = { 0, (long) (left / 1000) };
        int r = select((int) maxfd + 1, NULL, &wr, &ex, &tv);
        if (r <= 0) continue;
        for (int i = 0; i < count; i++) {
            if (socks[i] == NX_BAD_SOCK) continue;
            if (FD_ISSET(socks[i], &ex) || (FD_ISSET(socks[i], &wr) && sock_error(socks[i]) != 0)) {
                nx_close(socks[i]);
                socks[i] = NX_BAD_SOCK;
                open--;
            } else if (FD_ISSET(socks[i], &wr) && found == NX_BAD_SOCK) {
                found = socks[i];
                socks[i] = NX_BAD_SOCK;
                if (which) *which = i;
            }
        }
    }
    for (int i = 0; i < count; i++) {
        if (socks[i] != NX_BAD_SOCK) nx_close(socks[i]);
    }
    if (found != NX_BAD_SOCK) set_blocking(found, true);
    return found;
}

/* IPv4 addresses of this PC's active adapters (no loopback / link-local) */
static int local_addresses(uint32_t *out, int max) {
    int n = 0;
#ifdef _WIN32
    ULONG len = 16384;
    IP_ADAPTER_ADDRESSES *list = NULL;
    for (int tries = 0; tries < 3; tries++) {
        list = (IP_ADAPTER_ADDRESSES *) malloc(len);
        ULONG rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                        GAA_FLAG_SKIP_DNS_SERVER, NULL, list, &len);
        if (rc == NO_ERROR) break;
        free(list);
        list = NULL;
        if (rc != ERROR_BUFFER_OVERFLOW) break;
    }
    for (IP_ADAPTER_ADDRESSES *a = list; a && n < max; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) continue;
        if (a->Description && !wcsstr(a->Description, L"Wi-Fi Direct Virtual")) {
            static const wchar_t *const skip[] = {
                L"WSL", L"Hyper-V", L"vEthernet", L"Docker", L"VirtualBox", L"VMware",
                L"WireGuard", L"Tailscale", L"Wintun", L"TAP-", L"ZeroTier", L"OpenVPN"
            };
            bool virt = false;
            for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
                if (wcsstr(a->Description, skip[i])) { virt = true; break; }
            }
            if (virt) continue;
        }
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
            struct sockaddr_in *sa = (struct sockaddr_in *) u->Address.lpSockaddr;
            if (sa->sin_family != AF_INET) continue;
            uint32_t h = ntohl(sa->sin_addr.s_addr);
            if ((h >> 24) == 127 || (h >> 16) == 0xA9FE) continue;
            out[n++] = sa->sin_addr.s_addr;
        }
    }
    free(list);
#else
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) == 0) {
        for (struct ifaddrs *i = ifa; i && n < max; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
            uint32_t a = ((struct sockaddr_in *) i->ifa_addr)->sin_addr.s_addr;
            uint32_t h = ntohl(a);
            if ((h >> 24) == 127 || (h >> 16) == 0xA9FE) continue;
            out[n++] = a;
        }
        freeifaddrs(ifa);
    }
#endif
    return n;
}

/* Many Wi-Fi routers drop broadcasts between wireless devices, so the beacon may never arrive:
 * try every address of each local /24 (the PC's own hotspot included). */
static nx_sock_t scan_subnets(uint32_t *found_ip) {
    uint32_t mine[16];
    int n = local_addresses(mine, 16);
    for (int k = 0; k < n && !stopping(); k++) {
        uint32_t base = ntohl(mine[k]) & 0xFFFFFF00u;
        bool dup = false;
        for (int j = 0; j < k; j++) if ((ntohl(mine[j]) & 0xFFFFFF00u) == base) dup = true;
        if (dup) continue;
        char net[32];
        ip_str(htonl(base), net, sizeof net);
        report("@@NXSEARCH scan %s/24", net);
        for (int start = 1; start < 255 && !stopping(); start += 127) {
            uint32_t addrs[127];
            int c = 0;
            for (int h = start; h < start + 127 && h < 255; h++) {
                uint32_t a = htonl(base | (uint32_t) h);
                if (a != mine[k]) addrs[c++] = a;
            }
            int which = -1;
            nx_sock_t s = connect_any(addrs, c, NX_PORT, 600, &which);
            if (s != NX_BAD_SOCK) {
                *found_ip = addrs[which];
                return s;
            }
        }
    }
    return NX_BAD_SOCK;
}

/* waits up to timeout_ms for "SFTAP1 <ip> <port>" on UDP 9951 */
static bool wait_beacon(int timeout_ms, uint32_t *ip, uint16_t *port) {
    nx_sock_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u == NX_BAD_SOCK) return false;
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
        while (!ok && !stopping()) {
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
    nx_close(u);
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

/* finds and connects to the console; blocks until connected or stopping */
static nx_sock_t find_console(uint32_t *ip_out) {
    bool automatic = !strncmp(opt.target, "auto", 4);
    uint32_t hint = 0, ip = 0;
    uint16_t hint_port = NX_PORT, port = NX_PORT;
    if (automatic) {
        if (opt.target[4] == ':') parse_ip_port(opt.target + 5, &hint, &hint_port);
    } else if (!parse_ip_port(opt.target, &hint, &hint_port)) {
        logger_log(logger, LOGGER_ERR, "Nintendo Switch: invalid address \"%s\"", opt.target);
        report("@@NXSEARCH invalid %s", opt.target);
        return NX_BAD_SOCK;
    }
    while (!stopping()) {
        char a[32];
        if (hint) {
            ip_str(hint, a, sizeof a);
            report("@@NXSEARCH connect %s", a);
            nx_sock_t s = connect_any(&hint, 1, hint_port, automatic ? 800 : 1500, NULL);
            if (s != NX_BAD_SOCK) { *ip_out = hint; return s; }
        }
        if (!automatic) {
            /* fixed address: try again every 2 s */
            for (int i = 0; i < 10 && !stopping(); i++) g_usleep(200000);
            continue;
        }
        report("@@NXSEARCH beacon");
        if (wait_beacon(2500, &ip, &port)) {
            ip_str(ip, a, sizeof a);
            report("@@NXSEARCH connect %s", a);
            nx_sock_t s = connect_any(&ip, 1, port, 1500, NULL);
            if (s != NX_BAD_SOCK) { *ip_out = ip; return s; }
        }
        nx_sock_t s = scan_subnets(&ip);
        if (s != NX_BAD_SOCK) { *ip_out = ip; return s; }
    }
    return NX_BAD_SOCK;
}

static bool send_msg(const char *m, int len) {
    bool ok = false;
    g_mutex_lock(&sock_lock);
    if (cur_sock != NX_BAD_SOCK) ok = send(cur_sock, m, len, 0) == len;
    g_mutex_unlock(&sock_lock);
    return ok;
}

void nx_source_request_keyframe(void) {
    send_msg("SFTK", 4);
}

static gboolean quit_loop_idle(gpointer data) {
    g_main_loop_quit((GMainLoop *) data);
    return G_SOURCE_REMOVE;
}

void nx_source_quit(void) {
    g_atomic_int_set(&quit_flag, 1);
    g_atomic_int_set(&stop_flag, 1);
    g_mutex_lock(&sock_lock);
    if (cur_sock != NX_BAD_SOCK) shutdown(cur_sock, 2);
    g_mutex_unlock(&sock_lock);
    g_mutex_lock(&loop_lock);
    if (loop) {
        g_main_loop_ref(loop);
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, quit_loop_idle, loop, (GDestroyNotify) g_main_loop_unref);
    }
    g_mutex_unlock(&loop_lock);
}

bool nx_source_quit_requested(void) {
    return g_atomic_int_get(&quit_flag) != 0;
}

/* reads exactly len bytes. idle_ok: the first byte may take any time (console idle, no game),
 * otherwise the whole read must finish within 5 s. 1 = ok, 0 = closed/error/stop */
static int read_full(nx_sock_t s, uint8_t *buf, size_t len, bool idle_ok) {
    size_t done = 0;
    gint64 deadline = idle_ok ? 0 : now_ns() + 5000 * MS;
    while (done < len) {
        if (stopping()) return 0;
        if (deadline && now_ns() > deadline) {
            logger_log(logger, LOGGER_INFO, "Nintendo Switch: incomplete packet (read timed out)");
            return 0;
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        struct timeval tv = { 0, 200000 };
        int r = select((int) s + 1, &rd, NULL, NULL, &tv);
        if (r < 0) return 0;
        if (r == 0) continue;
        int n = recv(s, (char *) buf + done, (int) (len - done), 0);
        if (n <= 0) return 0;
        if (done == 0 && idle_ok) deadline = now_ns() + 5000 * MS;
        done += (size_t) n;
    }
    return 1;
}

/* ------------------------------------------------------------------ audio */

static void audio_init(void) {
    if (!opt.audiosink || !*opt.audiosink) return;
    GString *launch = g_string_new("appsrc name=nx_audio ! queue ! audioconvert ! audioresample ! volume name=nx_volume ! ");
    g_string_append(launch, opt.audiosink);
    g_string_append(launch, " sync=true");
    GError *err = NULL;
    apipe = gst_parse_launch(launch->str, &err);
    if (err) {
        logger_log(logger, LOGGER_ERR, "Nintendo Switch: audio pipeline \"%s\" failed: %s", launch->str, err->message);
        g_clear_error(&err);
        if (apipe) { gst_object_unref(apipe); apipe = NULL; }
        g_string_free(launch, TRUE);
        return;
    }
    logger_log(logger, LOGGER_DEBUG, "Nintendo Switch audio pipeline: \"%s\"", launch->str);
    g_string_free(launch, TRUE);
    aclock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(apipe), aclock);
    asrc = gst_bin_get_by_name(GST_BIN(apipe), "nx_audio");
    GstCaps *caps = gst_caps_from_string("audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved");
    g_object_set(asrc, "caps", caps, "is-live", TRUE, "format", GST_FORMAT_TIME, "stream-type", 0, NULL);
    gst_caps_unref(caps);
    gst_element_set_state(apipe, GST_STATE_PLAYING);
}

static void audio_destroy(void) {
    if (!apipe) return;
    gst_app_src_end_of_stream(GST_APP_SRC(asrc));
    gst_element_set_state(apipe, GST_STATE_NULL);
    gst_object_unref(asrc);
    gst_object_unref(apipe);
    gst_object_unref(aclock);
    apipe = asrc = NULL;
    aclock = NULL;
}

/* Samples are laid on one continuous timeline (no gaps, no clicks), anchored "jitter" ms after
 * the arrival of the first packet. It is re-anchored only when it runs dry (a stall longer than
 * the buffer) or holds too much (the console's clock ran faster than the PC's). */
static void audio_push(const uint8_t *data, uint32_t n) {
    if (!apipe) return;
    GstClockTime base = gst_element_get_base_time(apipe);
    GstClockTime now = gst_clock_get_time(aclock);
    if (now < base) return;
    now -= base;
    gint64 delay = (gint64) opt.jitter_ms * MS + (opt.video_sync ? opt.audio_delay_ns : 0);
    if (delay < 0) delay = 0;
    GstClockTime target = now + (GstClockTime) delay;
    GstClockTime dur = gst_util_uint64_scale(n / 4, GST_SECOND, 48000);
    if (!a_anchored || a_next < now + 5 * MS || a_next > target + 80 * MS) {
        if (a_anchored) st_aresync++;
        a_next = target;
        a_anchored = TRUE;
    }
    GstBuffer *b = gst_buffer_new_allocate(NULL, n, NULL);
    gst_buffer_fill(b, 0, data, n);
    GST_BUFFER_PTS(b) = a_next;
    GST_BUFFER_DURATION(b) = dur;
    a_next += dur;
    gint64 buffered = (gint64) (a_next - now);
    if (buffered > st_amax) st_amax = buffered;
    st_apk++;
    gst_app_src_push_buffer(GST_APP_SRC(asrc), b);
}

static gboolean audio_bus_cb(GstBus *bus, GstMessage *m, gpointer data) {
    if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gst_message_parse_error(m, &e, NULL);
        logger_log(logger, LOGGER_ERR, "Nintendo Switch: audio error: %s", e ? e->message : "?");
        if (e) g_error_free(e);
    }
    return TRUE;
}

/* ------------------------------------------------------------------ video */

static bool video_chosen = false;
static int cur_w = 0, cur_h = 0;

static void stats_frame(uint32_t len, uint32_t age_us) {
    if (!opt.stats) return;
    gint64 now = now_ns();
    if (!st_start) st_start = now;
    if (st_last_frame && now - st_last_frame > st_max_gap) st_max_gap = now - st_last_frame;
    st_last_frame = now;
    gint64 age = (gint64) age_us * 1000;
    if (age > 0 && age < 10000 * MS) {
        if (age > st_age_max) st_age_max = age;
        if (!st_age_min || age < st_age_min) st_age_min = age;
    }
    st_bytes += len;
    st_frames++;
    gint64 el = now - st_start;
    if (el < 1000 * MS) return;
    double secs = (double) el / 1e9;
    /* same layout as the AirPlay report; netmin/netmax carry the console's own delay
     * (game present -> packet sent: capture + encode) */
    printf("@@STATS kbps=%.0f fps=%.1f codec=H.264 gap=%.0f dropped=%u netmin=%.0f netmax=%.0f pc=%d"
           " apk=%u alost=0 alate=%u amax=%d aconc=0 areord=0 atoolate=0 anodata=0 src=nx\n",
           (double) st_bytes * 8.0 / 1000.0 / secs, st_frames / secs, (double) st_max_gap / 1e6,
           video_renderer_take_dropped_frames(),
           st_age_min ? (double) st_age_min / 1e6 : -1.0, st_age_max ? (double) st_age_max / 1e6 : -1.0,
           video_renderer_take_pc_delay_ms(), st_apk, st_aresync, (int) (st_amax / MS));
    fflush(stdout);
    st_start = now;
    st_bytes = 0;
    st_frames = 0;
    st_max_gap = 0;
    st_age_min = st_age_max = 0;
    st_apk = st_aresync = 0;
    st_amax = 0;
}

/* ------------------------------------------------------------------ SPS fix-up
 * Switch Frame Tap's encoder declares max_dec_frame_buffering = 1 in its SPS. The D3D12 (and D3D11)
 * decoders size their picture pool from it: 1 + 1 + 2 = 4 surfaces, the minimum. With one surface in
 * the DPB, one being decoded and two on their way to the screen, the decoder has to wait for a free
 * surface, which only comes back when the next frame arrives: every picture was held for one frame
 * interval, and for the whole gap when Wi-Fi delivers frames in bursts (measured: 55-190 ms; 3-4 ms
 * with the value raised). The value is raised to NX_DPB_FRAMES (still within the level limits for
 * 720p and 1080p); max_num_reorder_frames stays 0, so pictures are still output immediately. */
#define NX_DPB_FRAMES 4

typedef struct { const uint8_t *b; size_t n, p; bool bad; } nx_bits_t;

static uint32_t nx_u(nx_bits_t *r, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (r->p >= r->n * 8) { r->bad = true; return 0; }
        v = (v << 1) | ((r->b[r->p >> 3] >> (7 - (r->p & 7))) & 1);
        r->p++;
    }
    return v;
}

static uint32_t nx_ue(nx_bits_t *r) {
    int z = 0;
    while (!r->bad && nx_u(r, 1) == 0) if (++z > 31) { r->bad = true; return 0; }
    return z ? (1u << z) - 1 + nx_u(r, z) : 0;
}

static int32_t nx_se(nx_bits_t *r) {
    uint32_t k = nx_ue(r);
    return (k & 1) ? (int32_t) ((k + 1) / 2) : -(int32_t) (k / 2);
}

static void nx_hrd(nx_bits_t *r) {
    uint32_t n = nx_ue(r) + 1;
    nx_u(r, 8);
    for (uint32_t i = 0; i < n && i < 32 && !r->bad; i++) { nx_ue(r); nx_ue(r); nx_u(r, 1); }
    nx_u(r, 20);
}

/* rewrites one SPS NAL (header byte + escaped payload) into out; returns the new size or 0 if unchanged */
static size_t nx_fix_sps(const uint8_t *nal, size_t len, uint8_t *out, size_t out_size, uint32_t *old_value) {
    static uint8_t rbsp[1024], bits[1024];
    if (len < 4 || len > sizeof(rbsp)) return 0;
    size_t rn = 0;
    for (size_t i = 1, z = 0; i < len; i++) {           /* remove emulation prevention bytes */
        if (z >= 2 && nal[i] == 3) { z = 0; continue; }
        rbsp[rn++] = nal[i];
        z = nal[i] == 0 ? z + 1 : 0;
    }
    nx_bits_t r = { rbsp, rn, 0, false };
    uint32_t profile = nx_u(&r, 8);
    nx_u(&r, 16); nx_ue(&r);
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 ||
        profile == 135) {
        uint32_t cf = nx_ue(&r);
        if (cf == 3) nx_u(&r, 1);
        nx_ue(&r); nx_ue(&r); nx_u(&r, 1);
        if (nx_u(&r, 1)) {
            for (int i = 0; i < (cf != 3 ? 8 : 12) && !r.bad; i++) {
                if (!nx_u(&r, 1)) continue;
                int last = 8, next = 8;
                for (int j = 0; j < (i < 6 ? 16 : 64) && !r.bad; j++) {
                    if (next) next = (last + nx_se(&r) + 256) % 256;
                    if (next) last = next;
                }
            }
        }
    }
    nx_ue(&r);
    uint32_t poc_type = nx_ue(&r);
    if (poc_type == 0) nx_ue(&r);
    else if (poc_type == 1) {
        nx_u(&r, 1); nx_se(&r); nx_se(&r);
        uint32_t k = nx_ue(&r);
        for (uint32_t i = 0; i < k && i < 256 && !r.bad; i++) nx_se(&r);
    }
    nx_ue(&r); nx_u(&r, 1); nx_ue(&r); nx_ue(&r);
    if (!nx_u(&r, 1)) nx_u(&r, 1);                        /* frame_mbs_only, mb_adaptive */
    nx_u(&r, 1);
    if (nx_u(&r, 1)) { nx_ue(&r); nx_ue(&r); nx_ue(&r); nx_ue(&r); }
    if (!nx_u(&r, 1)) return 0;                           /* no VUI */
    if (nx_u(&r, 1) && nx_u(&r, 8) == 255) nx_u(&r, 32);
    if (nx_u(&r, 1)) nx_u(&r, 1);
    if (nx_u(&r, 1)) { nx_u(&r, 4); if (nx_u(&r, 1)) nx_u(&r, 24); }
    if (nx_u(&r, 1)) { nx_ue(&r); nx_ue(&r); }
    if (nx_u(&r, 1)) { nx_u(&r, 32); nx_u(&r, 32); nx_u(&r, 1); }
    bool nal_hrd = nx_u(&r, 1);
    if (nal_hrd) nx_hrd(&r);
    bool vcl_hrd = nx_u(&r, 1);
    if (vcl_hrd) nx_hrd(&r);
    if (nal_hrd || vcl_hrd) nx_u(&r, 1);
    nx_u(&r, 1);
    if (!nx_u(&r, 1)) return 0;                           /* no bitstream restriction: pool is already large */
    nx_u(&r, 1); nx_ue(&r); nx_ue(&r); nx_ue(&r); nx_ue(&r);
    uint32_t reorder = nx_ue(&r);
    size_t at = r.p;
    uint32_t dpb = nx_ue(&r);
    if (r.bad || reorder != 0 || dpb >= NX_DPB_FRAMES) return 0;
    *old_value = dpb;

    /* copy the bits before max_dec_frame_buffering, then the new value, stop bit and alignment */
    memset(bits, 0, sizeof(bits));
    size_t bp = 0;
    nx_bits_t c = { rbsp, rn, 0, false };
    while (bp < at) { uint32_t v = nx_u(&c, 1); if (v) bits[bp >> 3] |= 0x80 >> (bp & 7); bp++; }
    uint32_t v = NX_DPB_FRAMES + 1;
    int nb = 0;
    while ((v >> nb) > 1) nb++;
    bp += nb;                                             /* nb leading zeros */
    for (int i = nb; i >= 0; i--, bp++) if ((v >> i) & 1) bits[bp >> 3] |= 0x80 >> (bp & 7);
    bits[bp >> 3] |= 0x80 >> (bp & 7);                    /* rbsp_stop_one_bit */
    bp++;
    size_t bn = (bp + 7) / 8;
    if (bn + 8 > sizeof(bits)) return 0;

    if (out_size < 1) return 0;
    size_t on = 0;
    out[on++] = nal[0];
    for (size_t i = 0, z = 0; i < bn; i++) {              /* add emulation prevention bytes back */
        if (z >= 2 && bits[i] <= 3) {
            if (on >= out_size) return 0;
            out[on++] = 3;
            z = 0;
        }
        if (on >= out_size) return 0;
        out[on++] = bits[i];
        z = bits[i] == 0 ? z + 1 : 0;
    }
    return on;
}

/* returns the access unit with every SPS fixed (in a buffer of its own) or data unchanged */
static uint8_t *nx_fix_au(uint8_t *data, uint32_t *n) {
    static uint8_t *fixed = NULL;
    static size_t fixed_size = 0;
    static bool logged = false;
    uint32_t len = *n;
    bool any = false;
    for (uint32_t i = 0; i + 4 < len; i++) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && (data[i + 3] & 31) == 7) { any = true; break; }
    }
    if (!any) return data;
    size_t need = (size_t) len + (size_t) len / 3 + 4096;
    if (fixed_size < need) {
        g_free(fixed);
        fixed_size = need;
        fixed = (uint8_t *) g_malloc(fixed_size);
    }
    size_t on = 0;
    bool changed = false;
    uint32_t i = 0;
    while (i + 3 <= len) {
        /* find this NAL's start code and the next one */
        if (!(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)) { i++; continue; }
        uint32_t start = i + 3, j = start;
        while (j + 3 <= len && !(data[j] == 0 && data[j + 1] == 0 && (data[j + 2] == 1 ||
               (data[j + 2] == 0 && j + 3 < len && data[j + 3] == 1)))) j++;
        uint32_t end = j + 3 <= len ? j : len;
        size_t nal_len = (size_t) (end - start);
        if (on + 4 + nal_len + 64 > fixed_size) return data; /* never write past fixed_size */
        memcpy(fixed + on, "\0\0\0\1", 4);
        on += 4;
        uint32_t old = 0;
        size_t fn = (data[start] & 31) == 7 ? nx_fix_sps(data + start, nal_len, fixed + on, fixed_size - on, &old) : 0;
        if (fn) {
            on += fn;
            changed = true;
            if (!logged) {
                logged = true;
                logger_log(logger, LOGGER_INFO, "Nintendo Switch: SPS max_dec_frame_buffering %u -> %d "
                           "(so the hardware decoder does not hold every frame)", old, NX_DPB_FRAMES);
            }
        } else {
            memcpy(fixed + on, data + start, nal_len);
            on += nal_len;
        }
        i = end;
    }
    if (!changed) return data;
    *n = (uint32_t) on;
    return fixed;
}

static void video_push(uint8_t *data, uint32_t n, int w, int h, uint32_t age_us) {
    if (!video_chosen || w != cur_w || h != cur_h) {
        if (!video_chosen) {
            video_geometry_t g = { w, h, 0, 0, w, h };
            if (video_renderer_choose_codec_and_size(false, false, &g) < 0) {
                logger_log(logger, LOGGER_ERR, "Nintendo Switch: no H.264 video renderer");
                return;
            }
            video_chosen = true;
        }
        logger_log(logger, LOGGER_INFO, "Nintendo Switch: video %dx%d", w, h);
        cur_w = w;
        cur_h = h;
    }
    uint32_t stats_n = n;
    data = nx_fix_au(data, &n);
    int len = (int) n;
    int nal_count = 1;
    uint64_t pts = 0;
    if (opt.video_sync) {
        /* paced: shown "jitter" ms after arrival (the pipeline clock is the real-time clock) */
        pts = (uint64_t) (g_get_real_time() * 1000 + (gint64) opt.jitter_ms * MS);
    }
    video_renderer_render_buffer(data, &len, &nal_count, &pts);
    stats_frame(stats_n, age_us);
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

/* reads packets until the connection ends */
static void session(nx_sock_t s) {
    static uint8_t *buf = NULL;
    static uint32_t cap = 0;
    bool have_key = false;
    gint64 connected = now_ns(), last_key_req = connected;
    char last_status[256] = "";
    send_msg("SFTK", 4);
    while (!stopping()) {
        uint8_t h[32];
        if (!read_full(s, h, sizeof h, true)) break;
        if (le32(h) != SFT_MAGIC) {
            logger_log(logger, LOGGER_ERR, "Nintendo Switch: invalid packet header (not a Switch Frame Tap stream?)");
            break;
        }
        if (le16(h + 4) != 2) {
            logger_log(logger, LOGGER_ERR, "Nintendo Switch: protocol version %u not supported (2 required)", le16(h + 4));
            report("@@NXSTATUS 0|Versione non supportata|Aggiorna Switch Frame Tap sulla console");
            break;
        }
        uint32_t flags = le16(h + 6) & ~F_INPUT;
        uint32_t w = le32(h + 8), ht = le32(h + 12), age = le32(h + 16), n = le32(h + 20);
        if (flags == 0 && n == 0) continue;   /* "are you reading?" */
        if (flags & ~(F_VIDEO | F_KEY | F_AUDIO | F_STATUS | F_CROP | F_CROP_MID | F_REPORT)) {
            logger_log(logger, LOGGER_ERR, "Nintendo Switch: unsupported stream format (flags 0x%x)", flags);
            break;
        }
        bool valid;
        if (flags & F_REPORT) valid = flags == (F_AUDIO | F_REPORT) && n && n <= MAX_REPORT;
        else if (flags & F_STATUS) valid = flags == (F_AUDIO | F_STATUS) && n >= 8 && n <= MAX_STATUS;
        else if (flags & F_AUDIO) valid = flags == F_AUDIO && w == 48000 && ht == 2 && n && n <= MAX_AUDIO && n % 4 == 0;
        else valid = (flags & F_VIDEO) && w >= 16 && w <= 1920 && ht >= 16 && ht <= 1088 && !(w & 1) && !(ht & 1)
                     && n && n <= MAX_VIDEO;
        if (!valid) {
            logger_log(logger, LOGGER_ERR, "Nintendo Switch: invalid packet (flags 0x%x, %ux%u, %u bytes)", flags, w, ht, n);
            break;
        }
        if (n > cap) {
            cap = n < 1024 * 1024 ? 1024 * 1024 : n;
            buf = (uint8_t *) g_realloc(buf, cap);
        }
        if (!read_full(s, buf, n, false)) break;

        if (flags & F_REPORT) continue;
        if (flags & F_STATUS) {
            char head[72], detail[128], line[256];
            cstr(buf, n, 8, 64, head, sizeof head);
            cstr(buf, n, 72, 120, detail, sizeof detail);
            snprintf(line, sizeof line, "%u|%s|%s", le32(buf + 4), head, detail);
            if (strcmp(line, last_status)) {
                strcpy(last_status, line);
                logger_log(logger, LOGGER_INFO, "Nintendo Switch: %s %s", head, detail);
                report("@@NXSTATUS %s", line);
            }
            continue;
        }
        if (flags & F_AUDIO) {
            audio_push(buf, n);
            continue;
        }
        /* video */
        if (last_status[0]) {
            last_status[0] = 0;
            report("@@NXSTATUS 0||");
        }
        if (!have_key) {
            if (!(flags & F_KEY)) {
                /* joined mid-stream: a P-frame without its keyframe would show garbage */
                gint64 t = now_ns();
                if (t - last_key_req > 1000 * MS) {
                    last_key_req = t;
                    nx_source_request_keyframe();
                }
                continue;
            }
            have_key = true;
            logger_log(logger, LOGGER_INFO, "Nintendo Switch: first keyframe after %.0f ms",
                       (double) (now_ns() - connected) / 1e6);
        }
        video_push(buf, n, (int) w, (int) ht, age);
    }
}

static gpointer reader_thread(gpointer data) {
    while (!stopping()) {
        uint32_t ip = 0;
        nx_sock_t s = find_console(&ip);
        if (s == NX_BAD_SOCK) {
            if (strncmp(opt.target, "auto", 4) && !stopping()) {
                uint32_t dummy;
                uint16_t p;
                if (!parse_ip_port(opt.target, &dummy, &p)) break;   /* invalid address: give up */
            }
            continue;
        }
        int one = 1, rcv = 4 * 1024 * 1024;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof one);
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *) &one, sizeof one);
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *) &rcv, sizeof rcv);
        char a[32];
        ip_str(ip, a, sizeof a);
        logger_log(logger, LOGGER_INFO, "Nintendo Switch: connected to %s", a);
        report("@@NXFOUND %s", a);
        report("@@CLIENT ok|Nintendo Switch|%s", a);
        g_mutex_lock(&sock_lock);
        cur_sock = s;
        g_mutex_unlock(&sock_lock);

        session(s);

        g_mutex_lock(&sock_lock);
        cur_sock = NX_BAD_SOCK;
        g_mutex_unlock(&sock_lock);
        nx_close(s);
        a_anchored = FALSE;
        if (!stopping()) {
            logger_log(logger, LOGGER_INFO, "Nintendo Switch: disconnected");
            report("@@DISCONNECTED");
            st_start = st_last_frame = st_max_gap = st_age_min = st_age_max = st_bytes = st_amax = 0;
            st_frames = st_apk = st_aresync = 0;
            g_usleep(500000);
        }
    }
    return NULL;
}

int nx_source_run(logger_t *render_logger, const nx_options_t *options) {
    logger = render_logger;
    opt = *options;
    if (!opt.target || !*opt.target) opt.target = "auto";
    g_atomic_int_set(&stop_flag, g_atomic_int_get(&quit_flag) ? 1 : 0);
    video_chosen = false;
    cur_w = cur_h = 0;
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_mutex_lock(&loop_lock);
    loop = g_main_loop_new(NULL, FALSE);
    g_mutex_unlock(&loop_lock);
    guint vwatch = video_renderer_listen(loop, 0);
    audio_init();
    guint awatch = 0;
    if (apipe) {
        GstBus *bus = gst_element_get_bus(apipe);
        awatch = gst_bus_add_watch(bus, audio_bus_cb, NULL);
        gst_object_unref(bus);
    }
    logger_log(logger, LOGGER_INFO, "Nintendo Switch source: %s", opt.target);
    GThread *reader = g_thread_new("nx-reader", reader_thread, NULL);

    if (!nx_source_quit_requested()) {
        g_main_loop_run(loop);   /* ends when the video window is closed or the pipeline fails */
    }

    g_atomic_int_set(&stop_flag, 1);
    g_mutex_lock(&sock_lock);
    if (cur_sock != NX_BAD_SOCK) shutdown(cur_sock, 2);
    g_mutex_unlock(&sock_lock);
    g_thread_join(reader);
    if (vwatch) g_source_remove(vwatch);
    if (awatch) g_source_remove(awatch);
    audio_destroy();
    g_mutex_lock(&loop_lock);
    GMainLoop *old_loop = loop;
    loop = NULL;
    g_mutex_unlock(&loop_lock);
    g_main_loop_unref(old_loop);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
