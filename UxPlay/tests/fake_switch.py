#!/usr/bin/env python3
"""Infinite Mirror - pretends to be a Switch running Switch Frame Tap (SFTR v2, port 9950 or a USB cable).

    fake_switch.py <folder with one H.264 access unit per file> [--seconds N] [--burst MS] [--drop-after N] [--ini FILE] [--log TEXT]
                   [--size WxH] [--usb NAME] [--damage N]

With --usb the cable is the message pipe \\\\.\\pipe\\NAME, one message for each USB transfer; give its full name to uxplay
in the environment variable INFINITE_MIRROR_USB_PIPE.

Make the folder with:
    gst-launch-1.0 videotestsrc num-buffers=600 ! video/x-raw,width=1280,height=720,framerate=60/1 ! nvh264enc bframes=0 \
        zerolatency=true gop-size=120 ! h264parse config-interval=-1 ! video/x-h264,stream-format=byte-stream,alignment=au \
        ! multifilesink location=au%04d.h264
"""
import argparse, glob, math, os, socket, struct, sys, threading, time
from multiprocessing.connection import Listener

VIDEO, KEY, AUDIO, STATUS, REPORT = 2, 4, 8, 16, 256


def packet(flags, a, b, age_us, payload):
    # 32 bytes: magic, version, flags, width/rate, height/channels, age, size, reserved
    return struct.pack("<IHHIIIII", 0x52544653, 2, flags, a, b, age_us, len(payload), 0)[:32].ljust(32, b"\0") + payload


class Cable:
    """the USB cable as a socket: a transfer for each header and one for what follows, an empty one after a full packet"""
    def __init__(self, conn):
        self.conn = conn

    def recv(self, _):
        try:
            return self.conn.recv_bytes()
        except EOFError:
            return b""

    def sendall(self, data):
        while data:
            size = struct.unpack_from("<I", data, 20)[0]
            self.conn.send_bytes(data[:32])
            if size:
                self.conn.send_bytes(data[32:32 + size])
                if size % 512 == 0:
                    self.conn.send_bytes(b"")
            data = data[32 + size:]

    def close(self):
        self.conn.close()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("folder")
    p.add_argument("--seconds", type=float, default=20)
    p.add_argument("--burst", type=int, default=0, help="hold frames and send them together every MS milliseconds")
    p.add_argument("--drop-after", type=float, default=0, help="close the first connection after N seconds")
    p.add_argument("--ini", help="config.ini to send when asked for a report")
    p.add_argument("--size", default="1280x720", help="of the pictures in the folder")
    p.add_argument("--usb", help="name of the pipe that stands for the cable")
    p.add_argument("--damage", type=float, default=0, help="USB: a cut transfer every N seconds, and one before the start")
    p.add_argument("--rhythm", help="pictures a second and for how long, as in a game that loads: 60:5,0:2,20:4,30:8,60:20")
    p.add_argument("--log", default="encoding 1280x720 (the handheld picture, 1:1)", help="what its log says about the size")
    p.add_argument("--game", default="1920x1080", help="what the game draws, for its log")
    o = p.parse_args()
    width, height = map(int, o.size.split("x"))
    ini = open(o.ini, "rb").read() if o.ini else b"quality = high\nmax_resolution = 1080\nscale_to_1080 = 0\n"
    report = (b"\n===== config.ini =====\n" + ini + b"\n===== log =====\n" + b"nothing of interest\n" * 1500 +
              b"   nvstream: game swapchain " + o.game.encode() + b" stride 1920 px, block height 2^4, 3 slot(s) of 8355840 B, format 0x1\n"
              b"   nvstream: " + o.log.encode() + b"\n   nvstream: network rate control - QP 20 now, 20-23 this window "
              b"(quality setting 20), sender busy 12% on average\n\n===== end =====\n")
    aus = [open(f, "rb").read() for f in sorted(glob.glob(os.path.join(o.folder, "au*.h264")))]
    keys = [any(au[i:i + 3] == b"\0\0\1" and au[i + 3] & 31 == 5 for i in range(min(len(au) - 3, 400))) for au in aus]
    tone = [int(3000 * math.sin(2 * math.pi * 440 * i / 48000)) for i in range(4800)]
    if o.usb:
        srv = Listener("\\\\.\\pipe\\" + o.usb, "AF_PIPE")
        threading.Timer(o.seconds + 1, lambda: os._exit(0)).start()      # accept() has no time limit
    else:
        srv = socket.socket()
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", 9950))
        srv.listen(1)
        srv.settimeout(o.seconds)
    end = time.perf_counter() + o.seconds
    first = True
    while time.perf_counter() < end:
        try:
            c = Cable(srv.accept()) if o.usb else srv.accept()[0]
        except OSError:
            break
        print("client connected", flush=True)
        if not o.usb:
            c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        want_key, want_report = threading.Event(), threading.Event()

        def reader():
            try:
                while True:
                    m = c.recv(4)
                    if not m:
                        return
                    if m == b"SFTK":
                        want_key.set()
                    if m == b"SFTG":
                        want_report.set()
                    if m == b"SFTQ":
                        print("goodbye", flush=True)
            except OSError:
                pass
        threading.Thread(target=reader, daemon=True).start()
        start = time.perf_counter()
        n, i, out = 0, 0, b""
        rhythm = [tuple(map(float, x.split(":"))) for x in o.rhythm.split(",")] if o.rhythm else []
        due = 0.0
        damage = 0
        try:
            if o.usb and o.damage:
                c.conn.send_bytes(b"\x55" * 70000)
            while time.perf_counter() < end:
                if want_key.is_set():
                    want_key.clear()
                    print("keyframe requested", flush=True)
                    while not keys[i % len(aus)]:
                        i += 1
                if want_report.is_set():
                    want_report.clear()
                    print("report requested", flush=True)
                    for k in range(0, len(report), 0x4000):
                        out += packet(AUDIO | REPORT, 0, int(k + 0x4000 >= len(report)), 0, report[k:k + 0x4000])
                au = aus[i % len(aus)]
                out += packet(VIDEO | (KEY if keys[i % len(aus)] else 0), width, height, 9000, au)
                pcm = b"".join(struct.pack("<hh", tone[(n * 800 + k) % 4800], tone[(n * 800 + k) % 4800]) for k in range(800))
                out += packet(AUDIO, 48000, 2, 0, pcm)
                if o.usb and o.damage and time.perf_counter() - start > (damage + 1) * o.damage:
                    damage += 1
                    print("damaged transfer", flush=True)
                    c.conn.send_bytes(out[:32])
                    c.conn.send_bytes(out[32:32 + len(au) // 2 | 1])
                    out = b""
                n += 1
                i += 1
                if not o.burst or n % max(1, round(o.burst * 60 / 1000)) == 0:
                    c.sendall(out)
                    out = b""
                rate, until = 60, 0
                for fps, seconds in rhythm:
                    until += seconds
                    if due < until:
                        rate = fps
                        break
                due = due + 1 / rate if rate else until
                delay = start + due - time.perf_counter()
                if delay > 0:
                    time.sleep(delay)
                if first and o.drop_after and time.perf_counter() - start > o.drop_after:
                    print("dropping the connection", flush=True)
                    break
        except OSError as e:
            print("client gone:", e, flush=True)
        first = False
        c.close()


main()
