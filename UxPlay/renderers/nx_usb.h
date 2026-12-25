/*
 * Infinite Mirror - the Nintendo Switch on a USB cable (Windows, through WinUSB).
 *
 * The stream is the one of the network (see nx_source.c), one bulk transfer for a packet's header and one for what
 * follows it. The console sends the next packet only when this one was read, so a thread does nothing but read.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef NX_USB_H
#define NX_USB_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct nx_usb_s nx_usb_t;

typedef enum {
    NX_USB_OPEN,
    NX_USB_ABSENT,       /* no console on the cable */
    NX_USB_NO_DRIVER,    /* it is there, without WinUSB */
    NX_USB_WEBCAM,       /* it is there as a webcam */
    NX_USB_BUSY,         /* another program is using it */
} nx_usb_state_t;

/* the console on the cable, or NULL and the reason */
nx_usb_t *nx_usb_open(nx_usb_state_t *state);

/* Same contract as im_net_read_full(): 1 = ok, 0 = unplugged or stop, -1 = silent in the middle of the data. */
int nx_usb_read_full(nx_usb_t *u, void *buf, size_t len, bool idle_ok, int timeout_ms, bool (*stop)(void));

/* one short message to the console; false = it did not take it */
bool nx_usb_send(nx_usb_t *u, const void *buf, size_t len);

/* true once after part of the stream was lost: the pictures need a new keyframe */
bool nx_usb_lost(nx_usb_t *u);

void nx_usb_interrupt(nx_usb_t *u);      /* ends a read that is waiting */
void nx_usb_close(nx_usb_t *u);          /* says goodbye: the console stops sending at once */

/* ---- the framing alone, for the tests */
#define NX_USB_TIMEOUT (-1)      /* nothing yet: the same read goes on at the next call */
#define NX_USB_ERROR   (-2)      /* this transfer is lost */
#define NX_USB_GONE    (-3)
/* One bulk read: up to cap bytes (a multiple of the endpoint's packet size), fewer when the console's transfer ends
 * before. Returns the bytes, 0 for an empty transfer, or one of the above. */
typedef int (*nx_usb_transfer_fn)(void *ctx, uint8_t *buf, uint32_t cap, int timeout_ms);
/* Reads one packet, header and content, into *buf (grown as needed). Returns its size; 0 = none this time, with *lost
 * set when what came was not a whole packet; NX_USB_GONE. */
int nx_usb_packet(nx_usb_transfer_fn transfer, void *ctx, uint32_t unit, uint8_t **buf, uint32_t *cap, bool *lost);

#ifdef __cplusplus
}
#endif

#endif
