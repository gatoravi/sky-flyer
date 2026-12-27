#!/usr/bin/env python3
"""Save the Captain's screen as a PNG while Sky Flyer runs (over USB serial; no pyserial needed).

  screenshot.py PORT OUT.png [VIEW]     VIEW = 1..6 jumps to a preset viewpoint first, P toggles pause
  screenshot.py PORT --info             print one status line (map, position, fps, free PSRAM)
  screenshot.py PORT --send CHARS       send command characters (n/b = fly New York/Bay Area, x = back, P = pause)
"""
import os, sys, time, termios, select, struct
from PIL import Image

def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0                                   # iflag: raw
    attrs[1] = 0                                   # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL   # no HUPCL: don't drop DTR on close
    attrs[3] = 0                                   # lflag: no echo, no canonical mode
    attrs[4] = attrs[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd

def read_exact(fd, n, timeout=5.0):
    buf, end = bytearray(), time.time() + timeout
    while len(buf) < n:
        r, _, _ = select.select([fd], [], [], max(0, end - time.time()))
        if not r: raise TimeoutError(f"got {len(buf)} of {n} bytes")
        buf += os.read(fd, n - len(buf))
    return bytes(buf)

def send(fd, s):
    os.write(fd, s.encode()); termios.tcdrain(fd); time.sleep(0.1)

def drain(fd, secs=0.2):
    end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r: os.read(fd, 65536)

def shot(fd, out):
    drain(fd)
    send(fd, "S")
    win = b""
    while not win.endswith(b"SHOT"):
        win = (win + read_exact(fd, 1))[-4:]
    w, h = struct.unpack("<HH", read_exact(fd, 4))
    px = read_exact(fd, w * h * 2)
    img = Image.new("RGB", (w, h))
    data = []
    for i in range(0, len(px), 2):
        v = (px[i] << 8) | px[i + 1]               # sprite buffer is RGB565 big-endian
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        data.append((r * 255 // 31, g * 255 // 63, b * 255 // 31))
    img.putdata(data)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    img.save(out)
    print("saved", out, f"{w}x{h}")

def main():
    port = sys.argv[1]
    fd = open_port(port)
    try:
        if len(sys.argv) > 2 and sys.argv[2] == "--info":
            drain(fd); send(fd, "I")
            line = b""
            while not line.endswith(b"\n"): line += read_exact(fd, 1)
            print(line.decode().strip())
            return
        if len(sys.argv) > 3 and sys.argv[2] == "--send":
            send(fd, sys.argv[3]); return
        out = sys.argv[2]
        if len(sys.argv) > 3:                     # jump to a viewpoint, paused, then resume after the shot
            send(fd, sys.argv[3] + "P"); time.sleep(1.2)
            shot(fd, out)
            send(fd, "P")
        else:
            shot(fd, out)
    finally:
        os.close(fd)

if __name__ == "__main__":
    main()
