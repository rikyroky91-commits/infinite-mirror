/*
 * Infinite Mirror - runs Google's adb.exe (Windows only).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef ADB_CLIENT_H
#define ADB_CLIENT_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char serial[128];          /* USB serial, "ip:port" or an mDNS name */
    char state[24];            /* "device", "unauthorized", "offline"... */
    char model[64];
    bool wireless;
} adb_device_t;

typedef bool (*adb_stop_fn)(void);

/* where adb.exe is: IM_ADB if set, .\adb\adb.exe or .\adb.exe next to this program, else the PATH */
const char *adb_path(void);

/* Runs "adb <args>" and waits. out (may be NULL) receives stdout + stderr, always terminated.
 * true = adb ended with code 0 within the time. */
bool adb_run(const char *args, char *out, size_t out_size, int timeout_ms, adb_stop_fn stop);

/* true if the text can go on a command line as it is (serials, addresses, server options) */
bool adb_safe_word(const char *s);

/* "adb devices -l"; returns how many, or -1 if adb does not work */
int adb_devices(adb_device_t *out, int max, adb_stop_fn stop);
int adb_parse_devices(const char *text, adb_device_t *out, int max);

/* first "ip:port" announced for the service ("_adb-tls-connect._tcp") in "adb mdns services" */
bool adb_parse_mdns(const char *text, const char *service, char *addr, size_t addr_size);

/* A command that keeps running (the server on the phone). Every line it prints goes to on_line, from a thread. */
typedef struct adb_process_s adb_process_t;
adb_process_t *adb_spawn(const char *args, void (*on_line)(const char *line, void *user), void *user);
bool adb_process_running(adb_process_t *p);
/* waits up to grace_ms for it to end, then ends it */
void adb_process_close(adb_process_t *p, int grace_ms);

#endif
