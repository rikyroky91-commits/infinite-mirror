/*
 * Infinite Mirror - runs Google's adb.exe (see adb_client.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#define _WIN32_WINNT 0x0A00
#include <windows.h>

#include "adb_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>

struct adb_process_s {
    HANDLE process, pipe;
    GThread *reader;
    void (*on_line)(const char *line, void *user);
    void *user;
};

bool adb_safe_word(const char *s) {
    if (!s || !*s) return false;
    for (; *s; s++) if (!g_ascii_isalnum(*s) && !strchr("._:-/=,[]%@", *s)) return false;
    return true;
}

const char *adb_path(void) {
    static char *path = NULL;
    if (g_once_init_enter(&path)) {
        char *found = g_strdup(g_getenv("IM_ADB"));
        if (!found || !g_file_test(found, G_FILE_TEST_IS_REGULAR)) {
            g_free(found);
            found = NULL;
            wchar_t exe[MAX_PATH];
            DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
            char *self = n && n < MAX_PATH ? g_utf16_to_utf8((const gunichar2 *) exe, n, NULL, NULL, NULL) : NULL;
            char *dir = self ? g_path_get_dirname(self) : g_strdup(".");
            const char *places[] = { "adb\\adb.exe", "adb.exe" };
            for (size_t i = 0; i < G_N_ELEMENTS(places) && !found; i++) {
                char *p = g_build_filename(dir, places[i], NULL);
                if (g_file_test(p, G_FILE_TEST_IS_REGULAR)) found = p;
                else g_free(p);
            }
            g_free(dir);
            g_free(self);
            if (!found) found = g_find_program_in_path("adb.exe");
            if (!found) found = g_strdup("adb.exe");
        }
        g_once_init_leave(&path, found);
    }
    return path;
}

/* Starts adb with only the given pipe inherited. Handing down every inheritable handle would give our own
 * stdout to the adb server, which outlives us: the GUI would then never see the end of our output. */
static HANDLE start(const char *args, HANDLE *read_end) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE r = NULL, w = NULL;
    if (!CreatePipe(&r, &w, &sa, 0)) return NULL;
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    char *line = g_strdup_printf("\"%s\" %s", adb_path(), args);
    wchar_t *wline = (wchar_t *) g_utf8_to_utf16(line, -1, NULL, NULL, NULL);
    g_free(line);

    HANDLE inherit[2] = { w, nul };
    DWORD handles = nul != INVALID_HANDLE_VALUE ? 2 : 1;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST list = (LPPROC_THREAD_ATTRIBUTE_LIST) g_malloc0(size);
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = handles == 2 ? nul : NULL;
    si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = w;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL ok = FALSE;
    if (wline && InitializeProcThreadAttributeList(list, 1, 0, &size)) {
        if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, handles * sizeof(HANDLE), NULL, NULL)) {
            si.lpAttributeList = list;
            ok = CreateProcessW(NULL, wline, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL,
                                NULL, &si.StartupInfo, &pi);
        }
        DeleteProcThreadAttributeList(list);
    }
    g_free(list);
    g_free(wline);
    CloseHandle(w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(r);
        return NULL;
    }
    CloseHandle(pi.hThread);
    *read_end = r;
    return pi.hProcess;
}

bool adb_run(const char *args, char *out, size_t out_size, int timeout_ms, adb_stop_fn stop) {
    if (out && out_size) out[0] = 0;
    HANDLE pipe, process = start(args, &pipe);
    if (!process) return false;
    size_t used = 0;
    gint64 deadline = g_get_monotonic_time() + (gint64) timeout_ms * 1000;
    bool ended = false, ok = false;
    while (true) {
        DWORD avail = 0;
        while (PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL) && avail) {
            char buf[2048];
            DWORD n = 0;
            if (!ReadFile(pipe, buf, avail < sizeof buf ? avail : sizeof buf, &n, NULL) || !n) break;
            if (out && used + 1 < out_size) {
                size_t k = MIN((size_t) n, out_size - 1 - used);
                memcpy(out + used, buf, k);
                used += k;
                out[used] = 0;
            }
        }
        if (ended) break;   /* one last look at the pipe after the end */
        if (WaitForSingleObject(process, 10) == WAIT_OBJECT_0) {
            DWORD code = 1;
            GetExitCodeProcess(process, &code);
            ok = code == 0;
            ended = true;
        } else if (g_get_monotonic_time() > deadline || (stop && stop())) {
            TerminateProcess(process, 1);
            break;
        }
    }
    CloseHandle(pipe);
    CloseHandle(process);
    return ok;
}

int adb_parse_devices(const char *text, adb_device_t *out, int max) {
    int n = 0;
    bool header = false;
    gchar **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i] && n < max; i++) {
        char *l = g_strstrip(lines[i]);
        if (g_str_has_prefix(l, "List of devices")) { header = true; continue; }
        /* before the header: "* daemon started successfully" and the like */
        if (!header || !*l || *l == '*') continue;
        gchar **f = g_strsplit_set(l, " \t", -1);
        char *serial = f[0], *state = NULL, *model = NULL;
        for (int k = 1; serial && f[k]; k++) {
            if (!*f[k]) continue;
            if (!state) state = f[k];
            else if (g_str_has_prefix(f[k], "model:")) model = f[k] + 6;
        }
        if (state && adb_safe_word(serial)) {
            adb_device_t *d = &out[n++];
            g_strlcpy(d->serial, serial, sizeof d->serial);
            g_strlcpy(d->state, state, sizeof d->state);
            g_strlcpy(d->model, model ? model : "", sizeof d->model);
            d->wireless = strchr(serial, ':') != NULL || strstr(serial, "._adb-tls-connect") != NULL;
        }
        g_strfreev(f);
    }
    g_strfreev(lines);
    return header ? n : -1;
}

int adb_devices(adb_device_t *out, int max, adb_stop_fn stop) {
    static char text[16384];
    /* the first call may have to start the adb server: a few seconds */
    if (!adb_run("devices -l", text, sizeof text, 15000, stop)) return -1;
    return adb_parse_devices(text, out, max);
}

bool adb_parse_mdns(const char *text, const char *service, char *addr, size_t addr_size) {
    bool found = false;
    gchar **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i] && !found; i++) {
        /* <name> <service> <ip:port> */
        char *s = strstr(lines[i], service);
        if (!s) continue;
        s += strcspn(s, " \t");
        s = g_strstrip(s);
        if (strchr(s, ':') && adb_safe_word(s)) {
            g_strlcpy(addr, s, addr_size);
            found = true;
        }
    }
    g_strfreev(lines);
    return found;
}

static gpointer read_lines(gpointer data) {
    adb_process_t *p = (adb_process_t *) data;
    char line[1024];
    size_t used = 0;
    char buf[1024];
    DWORD n;
    while (ReadFile(p->pipe, buf, sizeof buf, &n, NULL) && n) {
        for (DWORD i = 0; i < n; i++) {
            if (buf[i] == '\r') continue;
            if (buf[i] == '\n' || used == sizeof line - 1) {
                line[used] = 0;
                if (used) p->on_line(line, p->user);
                used = 0;
                if (buf[i] == '\n') continue;
            }
            line[used++] = buf[i];
        }
    }
    line[used] = 0;
    if (used) p->on_line(line, p->user);
    return NULL;
}

adb_process_t *adb_spawn(const char *args, void (*on_line)(const char *line, void *user), void *user) {
    HANDLE pipe, process = start(args, &pipe);
    if (!process) return NULL;
    adb_process_t *p = g_new0(adb_process_t, 1);
    p->process = process;
    p->pipe = pipe;
    p->on_line = on_line;
    p->user = user;
    p->reader = g_thread_new("adb-output", read_lines, p);
    return p;
}

bool adb_process_running(adb_process_t *p) {
    return p && WaitForSingleObject(p->process, 0) == WAIT_TIMEOUT;
}

void adb_process_close(adb_process_t *p, int grace_ms) {
    if (!p) return;
    if (WaitForSingleObject(p->process, (DWORD) grace_ms) != WAIT_OBJECT_0) {
        TerminateProcess(p->process, 1);
        WaitForSingleObject(p->process, 1000);
    }
    g_thread_join(p->reader);   /* the pipe closes with the process */
    CloseHandle(p->pipe);
    CloseHandle(p->process);
    g_free(p);
}
