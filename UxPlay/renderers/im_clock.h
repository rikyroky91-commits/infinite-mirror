/*
 * Infinite Mirror - translates a device's clock into this PC's clock from the arrival times alone.
 *
 * Every packet arrives late by an unknown amount that is never negative, so the smallest "arrival - capture"
 * seen lately is the best estimate of the difference between the two clocks (plus the fastest trip). A slow
 * upward leak follows clocks that drift apart. Pure arithmetic, no threads: easy to test.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef IM_CLOCK_H
#define IM_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool valid;
    int64_t offset_us;         /* local = device + offset */
    int64_t last_device_us, last_arrival_us;
} im_clock_t;

#define IM_CLOCK_LEAK_PPM 200        /* quartz clocks stay well within this */
#define IM_CLOCK_JUMP_US 2000000     /* a jump of the device's clock: start over */

static inline void im_clock_reset(im_clock_t *c) { c->valid = false; }

/* time (on this PC's clock) that corresponds to device_us; never later than arrival_us */
static inline int64_t im_clock_to_local(im_clock_t *c, int64_t device_us, int64_t arrival_us) {
    int64_t diff = arrival_us - device_us;
    if (c->valid) {
        int64_t gone = arrival_us - c->last_arrival_us;
        if (gone > 0) c->offset_us += gone * IM_CLOCK_LEAK_PPM / 1000000;
        /* the device restarted its clock, or the PC's clock was set */
        if (device_us < c->last_device_us - IM_CLOCK_JUMP_US || diff - c->offset_us > 5 * (int64_t) IM_CLOCK_JUMP_US ||
            gone < 0) c->valid = false;
    }
    if (!c->valid || diff < c->offset_us) c->offset_us = diff;
    c->valid = true;
    c->last_device_us = device_us;
    c->last_arrival_us = arrival_us;
    return device_us + c->offset_us;
}

#endif
