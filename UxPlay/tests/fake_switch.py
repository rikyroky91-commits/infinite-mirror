#!/usr/bin/env python3
"""Infinite Mirror - pretends to be a Switch running Switch Frame Tap (SFTR v2, port 9950).

    fake_switch.py <folder with one H.264 access unit per file> [--seconds N] [--burst MS] [--drop-after N]

Make the folder with:
    gst-launch-1.0 videotestsrc num-buffers=600 ! video/x-raw,width=1280,height=720,framerate=60/1 ! nvh264enc bframes=0 \
        zerolatency=true gop-size=120 ! h264parse config-interval=-1 ! video/x-h264,stream-format=byte-stream,alignment=au \
        ! multifilesink location=au%04d.h264
"""
import argparse, glob, math, os, socket, struct, sys, threading, time

VIDEO, KEY, AUDIO, STATUS = 2, 4, 8, 16


def packet(flags, a, b, age_us, payload):
    # 32 bytes: magic, version, flags, width/rate, height/channels, age, size, reserved
    return struct.pack("<IHHIIIII", 0x52544653, 2, flags, a, b, age_us, len(payload), 0)[:32].ljust(32, b"\0") + payload


def main():
    p = argparse.ArgumentParser()
    p.add_argument("folder")
    p.add_argument("--seconds", type=float, default=20)
    p.add_argument("--burst", type=int, default=0, help="hold frames and send them together every MS milliseconds")
    p.add_argument("--drop-after", type=float, default=0, help="close the first connection after N seconds")
    o = p.parse_args()
    aus = [open(f, "rb").read() for f in sorted(glob.glob(os.path.join(o.folder, "au*.h264")))]
    keys = [any(au[i:i + 3] == b"\0\0\1" and au[i + 3] & 31 == 5 for i in range(min(len(au) - 3, 400))) for au in aus]
    tone = [int(3000 * math.sin(2 * math.pi * 440 * i / 48000)) for i in range(4800)]
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 9950))
    srv.listen(1)
    srv.settimeout(o.seconds)
    end = time.perf_counter() + o.seconds
    first = True
    while time.perf_counter() < end:
        try:
            c, _ = srv.accept()
        except OSError:
            break
        print("client connected", flush=True)
        c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        want_key = threading.Event()

        def reader():
            try:
                while True:
                    m = c.recv(4)
                    if not m:
                        return
                    if m == b"SFTK":
                        want_key.set()
            except OSError:
                pass
        threading.Thread(target=reader, daemon=True).start()
        start = time.perf_counter()
        n, i, out = 0, 0, b""
        try:
            while time.perf_counter() < end:
                if want_key.is_set():
                    want_key.clear()
                    print("keyframe requested", flush=True)
                    while not keys[i % len(aus)]:
                        i += 1
                au = aus[i % len(aus)]
                out += packet(VIDEO | (KEY if keys[i % len(aus)] else 0), 1280, 720, 9000, au)
                pcm = b"".join(struct.pack("<hh", tone[(n * 800 + k) % 4800], tone[(n * 800 + k) % 4800]) for k in range(800))
                out += packet(AUDIO, 48000, 2, 0, pcm)
                n += 1
                i += 1
                if not o.burst or n % max(1, round(o.burst * 60 / 1000)) == 0:
                    c.sendall(out)
                    out = b""
                delay = start + n / 60 - time.perf_counter()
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
