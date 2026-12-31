#!/usr/bin/env python3
"""Decode screen_snap C RLE stream (serial log file or stdin) into an RGB PNG.

Usage:
  python3 tools/host/snap_to_png.py [capture_log.txt] [-o screen_snap.png]
  python3 tools/host/snap_to_png.py capture_log.txt screen_snap.png
  some-serial-session-capture | python3 tools/host/snap_to_png.py - -o screen_snap.png

Pure stdlib (no Pillow). Accepts lines containing "KBSNAP " amid other serial noise:
  KBSNAP META <width> <height> <rle_bytes> <total_lines>
  KBSNAP DATA <line_index_0based> <base64_block_ascii>
  KBSNAP END
  (and rejects KBSNAP ERROR / "KB PNG ERROR" diagnostics from the device)

Binary envelope decoded from DATA blocks (concatenated in index order, exact bytes):
  Each area record, in arrival order with no inter-record padding:
    byte +0..1 : 0x5A 0xA5 magic
    byte +2..3 : uint16_le x
    byte +4..5 : uint16_le y
    byte +6..7 : uint16_le w
    byte +8..9 : uint16_le h
    byte +10.. : RLE pairs of uint16_le {count, rgb565_color} (count >= 1),
                 repeated until sum(count) == w*h exactly; then next header starts.
  Replay areas onto a canvas initialized to 0x0000 (pure black) in record order, so
  overlapping flushes reproduce the same panel pixel overwrite order. RGB565 cells
  are converted to RGB888 via bit replication for a non-interlaced 8-bit RGB PNG.
"""

import argparse
import base64
import binascii
from pathlib import Path
import struct
import sys
import zlib

HEADER_SIZE = 10
MAGIC = b"\x5a\xa5"
RUN_BYTES = 4
RGB565_LUT = None


def _int_token(tokens, what, line_no):
    try:
        return int(tokens, 10)
    except (ValueError, TypeError) as exc:
        raise ValueError(f"invalid {what} {tokens!r} on line {line_no}") from exc


def parse_snap_text(text):
    """Return (payload_bytes, width, height) of the last complete KBSNAP frame."""
    completed = []
    active = None
    for line_no, raw_line in enumerate(text.splitlines(), 1):
        # Fast-loud failure signal emitted on capture overflow explicitly.
        if "KB PNG ERROR" in raw_line and "KBSNAP " not in raw_line:
            raise ValueError(f"device reported capture error on line {line_no}: {raw_line.strip()}")
        at = raw_line.find("KBSNAP ")
        if at < 0:
            continue  # Ordinary BOOT/ESP_LOG/KBOUT line; ignore.

        tokens = raw_line[at:].strip().split()
        kind = tokens[1] if len(tokens) > 1 else ""

        if kind == "ERROR":
            detail = " ".join(tokens[2:]) or "unknown"
            raise ValueError(f"device reported KBSNAP ERROR ({detail}) on line {line_no}")

        if kind == "META":
            if len(tokens) != 6:  # ['KBSNAP', 'META', w, h, bytes, lines]
                raise ValueError(f"malformed KBSNAP META on line {line_no}: {raw_line[at:].strip()}")
            w = _int_token(tokens[2], "META width", line_no)
            h = _int_token(tokens[3], "META height", line_no)
            nbytes = _int_token(tokens[4], "META rle_bytes", line_no)
            nlines = _int_token(tokens[5], "META total_lines", line_no)
            if not (0 < w <= 8192 and 0 < h <= 8192 and 0 < w * h <= 64 * 1024 * 1024):
                raise ValueError(f"unreasonable KBSNAP META dimensions {w}x{h} on line {line_no}")
            if nbytes <= 0 or nbytes > 64 * 1024 * 1024 or nlines <= 0 or nlines > nbytes:
                raise ValueError(f"unreasonable META bytes={nbytes} lines={nlines} on line {line_no}")
            active = {
                "w": w, "h": h, "nbytes": nbytes, "nlines": nlines,
                "blocks": {}, "line_no": line_no,
            }
            continue

        if kind == "DATA":
            if active is None or len(tokens) != 4:
                raise ValueError(f"unexpected/malformed KBSNAP DATA on line {line_no}")
            idx = _int_token(tokens[2], "DATA line_index", line_no)
            if idx < 0 or idx >= active["nlines"] or idx in active["blocks"]:
                raise ValueError(f"out-of-range or duplicate DATA index {idx} on line {line_no}")
            try:
                raw_block = base64.b64decode(tokens[3].encode("ascii"), validate=True)
            except (binascii.Error, UnicodeEncodeError) as exc:
                raise ValueError(f"invalid Base64 DATA block {idx} on line {line_no}: {exc}") from exc
            if not raw_block or len(raw_block) > 512:
                raise ValueError(f"DATA block {idx} size {len(raw_block)} outside (0, 512] bytes")
            active["blocks"][idx] = raw_block
            continue

        if kind == "END":
            if active is None or len(tokens) != 2:
                raise ValueError(f"unexpected or malformed KBSNAP END on line {line_no}")
            missing = [i for i in range(active["nlines"]) if i not in active["blocks"]]
            if missing:
                preview = ",".join(str(i) for i in missing[:12])
                raise ValueError(f"KBSNAP frame missing {len(missing)} DATA blocks ({preview})")
            payload = b"".join(active["blocks"][i] for i in range(active["nlines"]))
            if len(payload) != active["nbytes"]:
                raise ValueError(
                    f"payload byte count {len(payload)} != META rle_bytes {active['nbytes']} (META on line {active['line_no']})"
                )
            completed.append((payload, active["w"], active["h"]))
            active = None
            continue

    if completed:
        return completed[-1]
    if active is not None:
        raise ValueError(
            f"incomplete KBSNAP frame: META on line {active['line_no']}, got "
            f"{len(active['blocks'])}/{active['nlines']} DATA blocks, valid END missing"
        )
    raise ValueError("no complete KBSNAP frame found (expected META, DATA..., END)")


def rgb565_to_rgb888(color):
    r5 = (color >> 11) & 0x1F
    g6 = (color >> 5) & 0x3F
    b5 = color & 0x1F
    r = (r5 << 3) | (r5 >> 2)
    g = (g6 << 2) | (g6 >> 4)
    b = (b5 << 3) | (b5 >> 2)
    return (r, g, b)


def _paint_run_pixels(canvas, canvas_w, canvas_h, rx, ry, rect_w, start_idx, count, color):
    """Place `count` stream pixels into an (rx,ry,rect_w,...) area, clipping to canvas."""
    first_row = start_idx // rect_w
    last_row = (start_idx + count - 1) // rect_w
    for row in range(first_row, last_row + 1):
        row_start = max(start_idx, row * rect_w)
        row_end = min(start_idx + count, (row + 1) * rect_w)
        y_px = ry + row
        if y_px < 0 or y_px >= canvas_h:
            continue
        x_lo = rx + (row_start - row * rect_w)
        x_hi = rx + (row_end - row * rect_w)
        span_lo = max(0, x_lo)
        span_hi = min(canvas_w, x_hi)
        if span_hi <= span_lo:
            continue
        base = y_px * canvas_w
        canvas[base + span_lo:base + span_hi] = [color] * (span_hi - span_lo)


def decode_envelope(payload, width, height):
    """Decode overlapping rectangle RLE records in arrival order onto `(w,h)` canvas."""
    if width <= 0 or height <= 0 or width * height * 3 > 256 * 1024 * 1024:
        raise ValueError(f"unsupported canvas size {width}x{height}")
    max_rect_pixels = max(1_000_000, width * height * 16)
    canvas = [0] * (width * height)  # uint16 RGB565 words; initial black 0x0000
    pos = 0
    rect_count = 0
    pair_count = 0
    rects = []

    while pos < len(payload):
        if pos + HEADER_SIZE > len(payload):
            raise ValueError(f"truncated envelope header at byte {pos} (payload {len(payload)} B)")
        if payload[pos:pos + 2] != MAGIC:
            raise ValueError(
                f"envelope sync lost at byte {pos}: found {payload[pos:pos + 2].hex()}, expected 5aa5 "
                "(previous rectangle RLE pixel sum must equal w*h exactly)"
            )
        x, y, w, h = struct.unpack_from("<4H", payload, pos + 2)
        pos += HEADER_SIZE
        if w == 0 or h == 0:
            raise ValueError(f"zero-sized area rectangle at byte {pos - HEADER_SIZE}")
        target_px = w * h
        if target_px > max_rect_pixels:
            raise ValueError(f"unreasonable rectangle area {w}x{h} at byte {pos - HEADER_SIZE}")
        filled = 0
        rect_pairs = 0
        while filled < target_px:
            if pos + RUN_BYTES > len(payload):
                raise ValueError(
                    f"payload ended mid-rectangle: rect ({x},{y},{w},{h}) decoded {filled}/{target_px} pixels"
                )
            count, color = struct.unpack_from("<HH", payload, pos)
            pos += RUN_BYTES
            pair_count += 1
            rect_pairs += 1
            if count == 0:
                raise ValueError(f"zero-length RLE run in area ({x},{y},{w},{h}) at byte {pos - RUN_BYTES}")
            if filled + count > target_px:
                raise ValueError(
                    f"run overflow in area ({x},{y},{w},{h}): {filled}+{count} > {target_px} at byte {pos - RUN_BYTES}"
                )
            _paint_run_pixels(canvas, width, height, x, y, w, filled, count, color)
            filled += count
        rect_count += 1
        rects.append((x, y, w, h, rect_pairs))

    stats = {
        "rect_count": rect_count,
        "pair_count": pair_count,
        "rects": rects,
    }
    return canvas, stats


def _rgb565_lut():
    global RGB565_LUT
    if RGB565_LUT is None:
        RGB565_LUT = tuple(bytes(rgb565_to_rgb888(c)) for c in range(65536))
    return RGB565_LUT


def canvas_to_rgb888(canvas_words):
    lut = _rgb565_lut()
    out = bytearray(len(canvas_words) * 3)
    for i, color in enumerate(canvas_words):
        off = i * 3
        out[off:off + 3] = lut[color]
    return bytes(out)


def png_chunk(tag, data):
    body = tag + data
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + body + struct.pack(">I", crc)


def write_png(path, width, height, canvas_words):
    rgb = canvas_to_rgb888(canvas_words)
    row_bytes = width * 3
    raw = bytearray((row_bytes + 1) * height)
    for y in range(height):
        dst0 = y * (row_bytes + 1)
        src0 = y * row_bytes
        raw[dst0] = 0  # PNG filter type 0 (None)
        raw[dst0 + 1:dst0 + 1 + row_bytes] = rgb[src0:src0 + row_bytes]
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    iend = b""
    png = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", ihdr)
        + png_chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + png_chunk(b"IEND", iend)
    )
    out_path = Path(path)
    if str(out_path.parent):
        out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(png)


def convert_text_to_png(text, out_path):
    payload, width, height = parse_snap_text(text)
    canvas, stats = decode_envelope(payload, width, height)
    write_png(out_path, width, height, canvas)

    total_px = width * height
    non_black_px = sum(1 for c in canvas if c != 0)
    # "Bright/lit" diagnostic threshold: any RGB888 channel >= 128 (darks like
    # C_BG -> (8,16,33) do not count, while gold/cyan/text whites/light blues do).
    bright_color_count = 0
    for c in canvas:
        r = (c >> 11) & 31
        g = (c >> 5) & 63
        b = c & 31
        if max((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)) >= 128:
            bright_color_count += 1
    unique_colors_approx = len({c for c in canvas})
    summary = dict(stats)
    summary.update({
        "width": width,
        "height": height,
        "payload_bytes": len(payload),
        "total_px": total_px,
        "non_black_px": non_black_px,
        "bright_color_count": bright_color_count,
        "unique_colors_approx": unique_colors_approx,
        "out_path": str(Path(out_path).resolve()),
    })
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description="Convert KBSNAP serial RLE capture into a pure-Python RGB PNG.")
    parser.add_argument("input", nargs="?", default="-", help="capture text log path, or '-' (default) for stdin")
    parser.add_argument("output_pos", nargs="?", default=None, help="optional output PNG path (positional form)")
    parser.add_argument("-o", "--out", "--output", dest="out_opt", default=None, help="output PNG path")
    args = parser.parse_args(argv)

    try:
        if args.input == "-":
            text = sys.stdin.read()
        else:
            text = Path(args.input).read_text(encoding="utf-8", errors="replace")
        out_path = args.out_opt or args.output_pos or "screen_snap.png"
        info = convert_text_to_png(text, out_path)
    except (OSError, ValueError) as exc:
        print(f"snap_to_png: ERROR: {exc}", file=sys.stderr)
        return 1

    print(
        f"snap_to_png: wrote {info['out_path']} "
        f"({info['width']}x{info['height']}, payload={info['payload_bytes']} B, rects={info['rect_count']}, "
        f"rle_pairs={info['pair_count']}, total_px={info['total_px']}, non_black_px={info['non_black_px']}, "
        f"bright_color_count={info['bright_color_count']}, unique_colors_approx={info['unique_colors_approx']})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
