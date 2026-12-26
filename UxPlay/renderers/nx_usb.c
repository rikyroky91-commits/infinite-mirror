/*
 * Infinite Mirror - the Nintendo Switch on a USB cable (see nx_usb.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include <winsock2.h>
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <winusb.h>
#include <string.h>
#include <wchar.h>
#include <glib.h>
#include "nx_usb.h"

#define DEVICE_ID    L"USB\\VID_1209&PID_5F1E"      /* Switch Frame Tap and NXBeam */
#define WEBCAM_ID    L"USB\\VID_1209&PID_5F1F"      /* the same module set to be a webcam */
#define MAGIC        0x52544653u                    /* "SFTR" */
#define HEADER       32
#define MAX_CONTENT  (8u * 1024 * 1024)
#define CHUNK        (1024u * 1024)                 /* of one read; a multiple of every packet size */
#define QUEUE        (24u * 1024 * 1024)
#define SILENCE_MS   5000                           /* a packet that has begun must go on within this time */
#define SEND_MS      200

struct nx_usb_s {
    HANDLE file;
    WINUSB_INTERFACE_HANDLE dev;       /* NULL: a pipe that stands for the cable (tests) */
    UCHAR in, out;
    uint32_t unit;                     /* packet size of the IN endpoint */
    OVERLAPPED rd;
    bool reading;
    int errors;                        /* in a row */
    HANDLE stop;
    GThread *thread;

    GMutex lock;                       /* the queue: whole packets, one after the other */
    GCond changed;
    uint8_t *queue;
    size_t head, used;
    bool gone, interrupted;
    gint lost;

    GMutex send_lock;
};

static uint32_t le32(const uint8_t *b) { return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t) b[3] << 24); }

/* ------------------------------------------------------------------ framing */

int nx_usb_packet(nx_usb_transfer_fn transfer, void *ctx, uint32_t unit, uint8_t **buf, uint32_t *cap, bool *lost) {
    if (*cap < HEADER + unit) {
        *cap = CHUNK;
        *buf = (uint8_t *) g_realloc(*buf, *cap);
    }
    int n = transfer(ctx, *buf, (HEADER + unit - 1) / unit * unit, 1000);
    if (n == NX_USB_GONE) return n;
    if (n == 0 || n == NX_USB_TIMEOUT) return 0;
    if (n != HEADER || le32(*buf) != MAGIC) {
        *lost = true;                  /* the rest of something that began before us: go on until a header comes */
        return 0;
    }
    const uint32_t size = le32(*buf + 20);
    if (size > MAX_CONTENT) {
        *lost = true;
        return 0;
    }
    if (*cap < HEADER + size + unit) {
        *cap = HEADER + size + size / 2 + unit;
        *buf = (uint8_t *) g_realloc(*buf, *cap);
    }
    /* Never more than the content, rounded up to whole USB packets: a transfer that fills its last packet has no
     * visible end, and a longer read would wait for the next one. */
    int silent = 0;
    for (uint32_t done = 0; done < size;) {
        uint32_t want = (size - done + unit - 1) / unit * unit;
        if (want > CHUNK) want = CHUNK;
        n = transfer(ctx, *buf + HEADER + done, want, 1000);
        if (n == NX_USB_GONE) return n;
        if (n == NX_USB_TIMEOUT) {
            if (++silent * 1000 >= SILENCE_MS) return NX_USB_GONE;   /* open it again: that also ends this read */
            continue;
        }
        if (n < 0 || (uint32_t) n > size - done || ((uint32_t) n < want && done + (uint32_t) n < size && n > 0)) {
            *lost = true;
            return 0;
        }
        done += (uint32_t) n;
    }
    return (int) (HEADER + size);
}

/* ------------------------------------------------------------------ the cable */

static int cable_transfer(void *ctx, uint8_t *buf, uint32_t cap, int timeout_ms) {
    nx_usb_t *u = (nx_usb_t *) ctx;
    DWORD got = 0, err = 0;
    if (!u->reading) {
        ResetEvent(u->rd.hEvent);
        BOOL ok = u->dev ? WinUsb_ReadPipe(u->dev, u->in, buf, cap, NULL, &u->rd) : ReadFile(u->file, buf, cap, NULL, &u->rd);
        err = ok ? 0 : GetLastError();
        u->reading = ok || err == ERROR_IO_PENDING || err == ERROR_MORE_DATA;
    }
    if (u->reading) {
        HANDLE both[2] = { u->stop, u->rd.hEvent };
        DWORD w = WaitForMultipleObjects(2, both, FALSE, (DWORD) timeout_ms);
        if (w == WAIT_TIMEOUT) return NX_USB_TIMEOUT;
        if (w != WAIT_OBJECT_0 + 1) return NX_USB_GONE;
        u->reading = false;
        BOOL ok = u->dev ? WinUsb_GetOverlappedResult(u->dev, &u->rd, &got, FALSE)
                         : GetOverlappedResult(u->file, &u->rd, &got, FALSE);
        err = ok ? 0 : GetLastError();
        if (!err || err == ERROR_MORE_DATA) {
            u->errors = 0;
            return (int) got;
        }
    }
    if (!u->dev || ++u->errors >= 8 || err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_NO_SUCH_DEVICE ||
        err == ERROR_BAD_COMMAND || err == ERROR_FILE_NOT_FOUND) return NX_USB_GONE;
    WinUsb_ResetPipe(u->dev, u->in);   /* a stalled endpoint stays so until it is told */
    Sleep(5);
    return NX_USB_ERROR;
}

static gpointer read_thread(gpointer data) {
    nx_usb_t *u = (nx_usb_t *) data;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    uint8_t *buf = NULL;
    uint32_t cap = 0;
    for (;;) {
        bool lost = false;
        int n = nx_usb_packet(cable_transfer, u, u->unit, &buf, &cap, &lost);
        if (lost) g_atomic_int_set(&u->lost, 1);
        g_mutex_lock(&u->lock);
        if (n > 0) {
            while (QUEUE - u->used < (size_t) n && !u->interrupted) g_cond_wait(&u->changed, &u->lock);
            if (!u->interrupted) {
                size_t at = (u->head + u->used) % QUEUE, first = MIN((size_t) n, QUEUE - at);
                memcpy(u->queue + at, buf, first);
                memcpy(u->queue, buf + first, (size_t) n - first);
                u->used += (size_t) n;
            }
        }
        if (n < 0 || u->interrupted) u->gone = true;
        const bool end = u->gone;
        g_cond_broadcast(&u->changed);
        g_mutex_unlock(&u->lock);
        if (end) break;
    }
    /* the buffer is the driver's until its read has ended */
    if (u->reading) {
        DWORD got;
        if (u->dev) {
            WinUsb_AbortPipe(u->dev, u->in);
            WinUsb_GetOverlappedResult(u->dev, &u->rd, &got, TRUE);
        } else {
            CancelIoEx(u->file, &u->rd);
            GetOverlappedResult(u->file, &u->rd, &got, TRUE);
        }
    }
    g_free(buf);
    return NULL;
}

int nx_usb_read_full(nx_usb_t *u, void *out, size_t len, bool idle_ok, int timeout_ms, bool (*stop)(void)) {
    const gint64 deadline = g_get_monotonic_time() + (gint64) timeout_ms * 1000;
    int result = 1;
    g_mutex_lock(&u->lock);
    while (u->used < len) {
        const gint64 now = g_get_monotonic_time();
        if (u->gone || u->interrupted || (stop && stop())) { result = 0; break; }
        if (!idle_ok && now >= deadline) { result = -1; break; }
        g_cond_wait_until(&u->changed, &u->lock, now + 200000);
    }
    if (result == 1) {
        size_t first = MIN(len, QUEUE - u->head);
        memcpy(out, u->queue + u->head, first);
        memcpy((uint8_t *) out + first, u->queue, len - first);
        u->head = (u->head + len) % QUEUE;
        u->used -= len;
        g_cond_broadcast(&u->changed);
    }
    g_mutex_unlock(&u->lock);
    return result;
}

bool nx_usb_lost(nx_usb_t *u) { return g_atomic_int_compare_and_exchange(&u->lost, 1, 0); }

bool nx_usb_send(nx_usb_t *u, const void *buf, size_t len) {
    OVERLAPPED wr;
    memset(&wr, 0, sizeof wr);
    wr.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!wr.hEvent) return false;
    DWORD sent = 0;
    g_mutex_lock(&u->send_lock);
    BOOL ok = u->dev ? WinUsb_WritePipe(u->dev, u->out, (PUCHAR) buf, (ULONG) len, NULL, &wr)
                     : WriteFile(u->file, buf, (DWORD) len, NULL, &wr);
    if (ok || GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(wr.hEvent, SEND_MS) != WAIT_OBJECT_0) {
            if (u->dev) WinUsb_AbortPipe(u->dev, u->out);
            else CancelIoEx(u->file, &wr);
        }
        ok = u->dev ? WinUsb_GetOverlappedResult(u->dev, &wr, &sent, TRUE) : GetOverlappedResult(u->file, &wr, &sent, TRUE);
    }
    g_mutex_unlock(&u->send_lock);
    CloseHandle(wr.hEvent);
    return ok && sent == len;
}

void nx_usb_interrupt(nx_usb_t *u) {
    g_mutex_lock(&u->lock);
    u->interrupted = true;
    g_cond_broadcast(&u->changed);
    g_mutex_unlock(&u->lock);
    SetEvent(u->stop);
}

void nx_usb_close(nx_usb_t *u) {
    if (!u) return;
    nx_usb_interrupt(u);
    if (u->thread) g_thread_join(u->thread);
    nx_usb_send(u, "SFTQ", 4);
    if (u->dev) WinUsb_Free(u->dev);
    CloseHandle(u->file);
    CloseHandle(u->rd.hEvent);
    CloseHandle(u->stop);
    g_mutex_clear(&u->lock);
    g_mutex_clear(&u->send_lock);
    g_cond_clear(&u->changed);
    g_free(u->queue);
    g_free(u);
}

/* ------------------------------------------------------------------ finding it */

/* the path WinUSB gives the device: under whatever interface GUID its installation chose */
static bool device_path(HDEVINFO set, SP_DEVINFO_DATA *d, wchar_t *path, ULONG chars) {
    wchar_t guids[512] = L"", id[MAX_DEVICE_ID_LEN];
    DWORD size = sizeof guids - 2 * sizeof(wchar_t), type;
    HKEY key = SetupDiOpenDevRegKey(set, d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return false;
    LSTATUS rc = RegQueryValueExW(key, L"DeviceInterfaceGUIDs", NULL, &type, (BYTE *) guids, &size);
    if (rc != ERROR_SUCCESS) {
        size = sizeof guids - 2 * sizeof(wchar_t);
        rc = RegQueryValueExW(key, L"DeviceInterfaceGUID", NULL, &type, (BYTE *) guids, &size);
    }
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || !SetupDiGetDeviceInstanceIdW(set, d, id, MAX_DEVICE_ID_LEN, NULL)) return false;
    for (wchar_t *g = guids; *g; g += wcslen(g) + 1) {
        GUID guid;
        if (SUCCEEDED(CLSIDFromString(g, &guid)) &&
            CM_Get_Device_Interface_ListW(&guid, id, path, chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS &&
            path[0]) return true;
    }
    return false;
}

static bool is_device(const wchar_t *id, const wchar_t *wanted) {
    const size_t n = wcslen(wanted);
    return !_wcsnicmp(id, wanted, n) && (!id[n] || id[n] == L'&');
}

static nx_usb_state_t find(wchar_t *path, ULONG chars) {
    nx_usb_state_t state = NX_USB_ABSENT;
    HDEVINFO set = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return state;
    SP_DEVINFO_DATA d = { .cbSize = sizeof d };
    for (DWORD i = 0; state != NX_USB_OPEN && SetupDiEnumDeviceInfo(set, i, &d); i++) {
        wchar_t ids[1024] = L"", service[64] = L"";
        if (!SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, NULL, (BYTE *) ids, sizeof ids - 4, NULL)) continue;
        if (is_device(ids, WEBCAM_ID)) state = NX_USB_WEBCAM;
        if (!is_device(ids, DEVICE_ID)) continue;
        SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_SERVICE, NULL, (BYTE *) service, sizeof service - 2, NULL);
        if (!_wcsicmp(service, L"usbccgp")) continue;          /* several functions: each is in the list too */
        state = !_wcsicmp(service, L"WinUSB") && device_path(set, &d, path, chars) ? NX_USB_OPEN : NX_USB_NO_DRIVER;
    }
    SetupDiDestroyDeviceInfoList(set);
    return state;
}

static bool open_endpoints(nx_usb_t *u) {
    USB_INTERFACE_DESCRIPTOR desc;
    if (!WinUsb_Initialize(u->file, &u->dev)) {
        u->dev = NULL;
        return false;
    }
    if (!WinUsb_QueryInterfaceSettings(u->dev, 0, &desc)) return false;
    for (UCHAR i = 0; i < desc.bNumEndpoints; i++) {
        WINUSB_PIPE_INFORMATION p;
        if (!WinUsb_QueryPipe(u->dev, 0, i, &p) || p.PipeType != UsbdPipeTypeBulk) continue;
        if (USB_ENDPOINT_DIRECTION_IN(p.PipeId)) {
            u->in = p.PipeId;
            u->unit = p.MaximumPacketSize;
        } else {
            u->out = p.PipeId;
        }
    }
    return u->in && u->out && u->unit && CHUNK % u->unit == 0;
}

nx_usb_t *nx_usb_open(nx_usb_state_t *state) {
    wchar_t path[512] = L"";
    /* for the tests: a message pipe, where one message stands for one transfer (tests/fake_switch.py --usb) */
    const DWORD n = GetEnvironmentVariableW(L"INFINITE_MIRROR_USB_PIPE", path, 512);
    const bool test = n > 0 && n < 512;
    if (!test && (*state = find(path, 512)) != NX_USB_OPEN) return NULL;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, test ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        *state = GetLastError() == ERROR_FILE_NOT_FOUND ? NX_USB_ABSENT : NX_USB_BUSY;
        return NULL;
    }
    nx_usb_t *u = g_new0(nx_usb_t, 1);
    u->file = file;
    bool ok;
    if (test) {
        DWORD mode = PIPE_READMODE_MESSAGE;
        u->unit = 512;
        ok = SetNamedPipeHandleState(file, &mode, NULL, NULL);
    } else {
        ok = open_endpoints(u);
    }
    if (!ok) {
        if (u->dev) WinUsb_Free(u->dev);
        CloseHandle(file);
        g_free(u);
        *state = NX_USB_BUSY;
        return NULL;
    }
    u->rd.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    u->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    u->queue = (uint8_t *) g_malloc(QUEUE);
    g_mutex_init(&u->lock);
    g_mutex_init(&u->send_lock);
    g_cond_init(&u->changed);
    u->thread = g_thread_new("nx-usb", read_thread, u);
    *state = NX_USB_OPEN;
    return u;
}
