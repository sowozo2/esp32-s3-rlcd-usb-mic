#!/usr/bin/env python3
"""Render text (incl. Chinese) to a 1bpp bitmap and push it to the ESP32
board's screen text box over the CDC serial port (`tbmp` command).

Usage standalone:  python board_text.py "要显示的文字"
As a module:       from board_text import push_text; push_text("...")
"""
import glob
import sys
import time

import serial
from PIL import Image, ImageDraw, ImageFont

# text box inner area on the 400x300 screen (see ui.c draw_textbox)
BMP_W, BMP_H = 156, 120
FONT_PATHS = (
    "/System/Library/Fonts/PingFang.ttc",
    "/System/Library/Fonts/STHeiti Light.ttc",
    "/System/Library/Fonts/Hiragino Sans GB.ttc",
)
FONT_SIZE = 15
LEADING = 19          # line height
MAX_CHARS = 220       # keep the tail if longer


def _load_font():
    for p in FONT_PATHS:
        try:
            return ImageFont.truetype(p, FONT_SIZE)
        except Exception:
            continue
    return ImageFont.load_default()


def render_bitmap(text):
    """text -> (bytes, w, h): 1bpp, MSB-first, row-major, 1 = black pixel."""
    text = (text or "").strip()[-MAX_CHARS:]
    img = Image.new("L", (BMP_W, BMP_H), 255)
    d = ImageDraw.Draw(img)
    font = _load_font()
    # wrap by measured width
    lines, cur = [], ""
    for ch in text:
        if ch == "\n":
            lines.append(cur); cur = ""; continue
        if d.textlength(cur + ch, font=font) > BMP_W - 4:
            lines.append(cur); cur = ch
        else:
            cur += ch
    if cur:
        lines.append(cur)
    max_lines = BMP_H // LEADING
    lines = lines[-max_lines:]
    y = 1
    for ln in lines:
        d.text((2, y), ln, font=font, fill=0)
        y += LEADING
    # to 1bpp MSB-first
    px = img.load()
    out = bytearray((BMP_W * BMP_H + 7) // 8)
    for yy in range(BMP_H):
        for xx in range(BMP_W):
            if px[xx, yy] < 128:
                idx = yy * BMP_W + xx
                out[idx >> 3] |= 0x80 >> (idx & 7)
    return bytes(out), BMP_W, BMP_H


def _find_port():
    ps = sorted(p for p in glob.glob("/dev/cu.usbmodem*") if "12345678" in p)
    return ps[0] if ps else (glob.glob("/dev/cu.usbmodem*") or [None])[-1]


def push_text(text, port=None, quiet=True):
    """Render + push to board. Returns True on success. Never raises."""
    try:
        data, w, h = render_bitmap(text)
        port = port or _find_port()
        if not port:
            return False
        ser = serial.Serial(port, 115200, timeout=0.5)
        time.sleep(0.1)
        ser.reset_input_buffer()
        ser.write(f"tbmp {w} {h}\r\n".encode())
        t0 = time.time()
        ready = False
        while time.time() - t0 < 4:
            b = ser.read(256)
            if b"TBMP_READY" in b:
                ready = True
                break
            if b"TBMP_ERR" in b:
                ser.close()
                return False
        if not ready:
            ser.close()
            return False
        CH = 512
        for i in range(0, len(data), CH):
            ser.write(data[i:i + CH])
        time.sleep(0.2)
        ser.close()
        if not quiet:
            print(f"[board_text] pushed {len(data)} bytes: {text[:30]!r}")
        return True
    except Exception as e:
        if not quiet:
            print(f"[board_text] push failed: {e}")
        return False


if __name__ == "__main__":
    t = sys.argv[1] if len(sys.argv) > 1 else "你好，这是一段屏幕测试文字。"
    ok = push_text(t, quiet=False)
    print("OK" if ok else "FAIL")
