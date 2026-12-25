/*
 * Infinite Mirror - small socket helpers shared by the live sources (Nintendo Switch, Android).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef IM_NET_H
#define IM_NET_H

#ifdef _WIN32
#ifndef FD_SETSIZE
#define FD_SETSIZE 256
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET im_sock_t;
#define IM_BAD_SOCK INVALID_SOCKET
#define im_sock_close closesocket
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
typedef int im_sock_t;
#define IM_BAD_SOCK (-1)
#define im_sock_close close
#endif

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* every blocking helper gives up as soon as this returns true (checked at least every 200 ms) */
typedef bool (*im_net_stop_fn)(void);

/* Non-blocking connects to every address (network byte order) at once; the first that completes wins.
 * Returns the connected socket, blocking again, or IM_BAD_SOCK; *which = its index (may be NULL). */
im_sock_t im_net_connect_any(const uint32_t *addrs, int count, uint16_t port, int timeout_ms, int *which,
                             im_net_stop_fn stop);

/* IPv4 addresses of this PC's active adapters, without loopback, link-local and virtual ones */
int im_net_local_addresses(uint32_t *out, int max);

/* Reads exactly len bytes. idle_ok: the first byte may take any time (nothing to send right now), then the
 * rest must follow within timeout_ms; otherwise the whole read must. 1 = ok, 0 = closed / error / stop,
 * -1 = the peer went silent in the middle of the data. */
int im_net_read_full(im_sock_t s, void *buf, size_t len, bool idle_ok, int timeout_ms, im_net_stop_fn stop);

/* sends everything or fails */
bool im_net_send_full(im_sock_t s, const void *buf, size_t len);

/* no Nagle delay, keep-alive, large receive buffer: what a live stream needs */
void im_net_tune_stream(im_sock_t s);

void im_net_ip_str(uint32_t addr_be, char *out, size_t n);

#ifdef __cplusplus
}
#endif

#endif
