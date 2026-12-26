/*
 * Infinite Mirror - small socket helpers shared by the live sources (see im_net.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "im_net.h"

#ifdef _WIN32
#include <iphlpapi.h>
#ifndef TCP_KEEPIDLE            /* Windows 10 1709 and later; missing in some MinGW headers */
#define TCP_KEEPIDLE  3
#define TCP_KEEPCNT   16
#define TCP_KEEPINTVL 17
#endif
#ifndef SIO_TCP_SET_ACK_FREQUENCY
#define SIO_TCP_SET_ACK_FREQUENCY _WSAIOW(IOC_VENDOR, 23)
#endif
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <fcntl.h>
#include <errno.h>
#endif

#include <stdlib.h>
#include <string.h>
#include <glib.h>

#define MS 1000000LL     /* ns */

static gint64 now_ns(void) { return g_get_monotonic_time() * 1000; }

static void set_blocking(im_sock_t s, bool blocking) {
#ifdef _WIN32
    u_long nb = blocking ? 0 : 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, blocking ? (fl & ~O_NONBLOCK) : (fl | O_NONBLOCK));
#endif
}

static int sock_error(im_sock_t s) {
    int err = 0;
    socklen_t len = sizeof(err);
    getsockopt(s, SOL_SOCKET, SO_ERROR, (char *) &err, &len);
    return err;
}

void im_net_ip_str(uint32_t addr_be, char *out, size_t n) {
    struct in_addr a;
    a.s_addr = addr_be;
    inet_ntop(AF_INET, &a, out, (socklen_t) n);
}

im_sock_t im_net_connect_any(const uint32_t *addrs, int count, uint16_t port, int timeout_ms, int *which,
                             im_net_stop_fn stop) {
    im_sock_t socks[128];
    if (count > 128) count = 128;
    int open = 0;
    for (int i = 0; i < count; i++) {
        socks[i] = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socks[i] == IM_BAD_SOCK) continue;
        set_blocking(socks[i], false);
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        sa.sin_addr.s_addr = addrs[i];
        connect(socks[i], (struct sockaddr *) &sa, sizeof(sa));
        open++;
    }
    im_sock_t found = IM_BAD_SOCK;
    gint64 deadline = now_ns() + (gint64) timeout_ms * MS;
    while (open > 0 && found == IM_BAD_SOCK && !(stop && stop())) {
        gint64 left = deadline - now_ns();
        if (left <= 0) break;
        fd_set wr, ex;
        FD_ZERO(&wr);
        FD_ZERO(&ex);
        im_sock_t maxfd = 0;
        for (int i = 0; i < count; i++) {
            if (socks[i] == IM_BAD_SOCK) continue;
            FD_SET(socks[i], &wr);
            FD_SET(socks[i], &ex);
            if (socks[i] > maxfd) maxfd = socks[i];
        }
        if (left > 200 * MS) left = 200 * MS;   /* wake up regularly to notice a stop */
        struct timeval tv = { 0, (long) (left / 1000) };
        int r = select((int) maxfd + 1, NULL, &wr, &ex, &tv);
        if (r <= 0) continue;
        for (int i = 0; i < count; i++) {
            if (socks[i] == IM_BAD_SOCK) continue;
            if (FD_ISSET(socks[i], &ex) || (FD_ISSET(socks[i], &wr) && sock_error(socks[i]) != 0)) {
                im_sock_close(socks[i]);
                socks[i] = IM_BAD_SOCK;
                open--;
            } else if (FD_ISSET(socks[i], &wr) && found == IM_BAD_SOCK) {
                found = socks[i];
                socks[i] = IM_BAD_SOCK;
                if (which) *which = i;
            }
        }
    }
    for (int i = 0; i < count; i++) {
        if (socks[i] != IM_BAD_SOCK) im_sock_close(socks[i]);
    }
    if (found != IM_BAD_SOCK) set_blocking(found, true);
    return found;
}

int im_net_local_addresses(uint32_t *out, int max) {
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

int im_net_read_full(im_sock_t s, void *out, size_t len, bool idle_ok, int timeout_ms, im_net_stop_fn stop) {
    char *buf = (char *) out;
    size_t done = 0;
    gint64 deadline = idle_ok ? 0 : now_ns() + (gint64) timeout_ms * MS;
    while (done < len) {
        if (stop && stop()) return 0;
        if (deadline && now_ns() > deadline) return -1;
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        struct timeval tv = { 0, 200000 };   /* wakes up regularly to notice a stop */
        int r = select((int) s + 1, &rd, NULL, NULL, &tv);
        if (r < 0) return 0;
        if (r == 0) continue;
        size_t want = len - done;
        int n = recv(s, buf + done, (int) (want > (1 << 30) ? (1 << 30) : want), 0);
        if (n <= 0) return 0;
        if (done == 0 && idle_ok) deadline = now_ns() + (gint64) timeout_ms * MS;
        done += (size_t) n;
    }
    return 1;
}

bool im_net_send_full(im_sock_t s, const void *buf, size_t len) {
    const char *p = (const char *) buf;
    while (len > 0) {
        int n = send(s, p, (int) (len > (1 << 30) ? (1 << 30) : len), 0);
        if (n <= 0) return false;
        p += n;
        len -= (size_t) n;
    }
    return true;
}

void im_net_tune_stream(im_sock_t s) {
    int one = 1, rcv = 4 * 1024 * 1024;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *) &one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *) &rcv, sizeof rcv);
#ifdef _WIN32
    /* Acknowledge every segment at once. Windows otherwise holds acknowledgements back: a sender with a small buffer
     * waits for them, and the Switch takes that wait for a full network and lowers the picture quality. */
    int every = 1;
    DWORD got = 0;
    WSAIoctl(s, SIO_TCP_SET_ACK_FREQUENCY, &every, sizeof every, NULL, 0, &got, NULL, NULL);
#endif
    /* a device that vanished (Wi-Fi lost, sleep) closes nothing: with the system's default keep-alive the
     * connection would look alive for two hours. Probe after 3 s of silence, give up after 5 lost probes. */
#if defined(TCP_KEEPIDLE) && defined(TCP_KEEPINTVL) && defined(TCP_KEEPCNT)
    int idle = 3, interval = 1, count = 5;
    setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, (const char *) &idle, sizeof idle);
    setsockopt(s, IPPROTO_TCP, TCP_KEEPINTVL, (const char *) &interval, sizeof interval);
    setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, (const char *) &count, sizeof count);
#endif
}
