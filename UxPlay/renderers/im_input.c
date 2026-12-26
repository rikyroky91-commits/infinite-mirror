/*
 * Infinite Mirror - mouse and keyboard of the PC, on their way to the mirrored device (see im_input.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "im_input.h"

#include <glib.h>

static GMutex lock;
static im_input_target_t target;
static bool has_target = false;
static volatile gint enabled = 0;
static volatile gint active = 0;      /* enabled && has_target, readable without the lock */
static volatile gint relative = 0;

static void update(void) {
    g_atomic_int_set(&relative, has_target && target.relative);
    g_atomic_int_set(&active, has_target && g_atomic_int_get(&enabled));
}

void im_input_set_target(const im_input_target_t *t) {
    g_mutex_lock(&lock);
    has_target = t != NULL;
    if (t) target = *t;
    update();
    g_mutex_unlock(&lock);
}

void im_input_enable(bool on) {
    g_mutex_lock(&lock);
    g_atomic_int_set(&enabled, on);
    update();
    g_mutex_unlock(&lock);
}

bool im_input_active(void) { return g_atomic_int_get(&active) != 0; }
bool im_input_wants_relative(void) { return g_atomic_int_get(&relative) != 0; }

void im_input_send(const im_input_event_t *event) {
    g_mutex_lock(&lock);
    if (has_target) target.event(event, target.user);   /* also when just switched off: releases must arrive */
    g_mutex_unlock(&lock);
}
