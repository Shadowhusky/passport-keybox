#!/usr/bin/env python3
"""Capture live KeyBox LCD frame pixels from BSP rendering over USB-Serial-JTAG into a PNG image.

Usage (uses bridge-safe or direct USB port):
  python3 tools/capture_screen.py --out /tmp/keybox_home.png              # raw USB open only
  python3 tools/capture_screen.py --page 13 --out /tmp/settings.png       # navigate serial UI page then capture

The collector filters lines containing `KBSNAP` among ESP_LOG noise and hands exact text to
`tools/host/snap_to_png.py` (pure Python RLE -> RGB565 -> PNG).
"""
import argparse
import collections
import json
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "host"))
import snap_to_png  # noqa: E402


def find_port(port_opt: str | None) -> str:
    if port_opt:
        return port_opt
    from serial.tools.list_ports import comports
    ports = sorted(c.device for c in comports() if getattr(c, "vid", None) == 0x303A)
    if not ports:
        raise SystemExit("KeyBox USB-Serial-JTAG (VID 0x303A) not found.")
    return ports[0]


def send_command_and_drain(serial_obj, payload: dict, wait_ms: int = 450) -> None:
    raw = (json.dumps({"id": 77731, **payload}, separators=(",", ":")) + "\n").encode("utf-8")
    serial_obj.write(raw)
    serial_obj.flush()
    t_end = time.time() + wait_ms / 1000.0
    while time.time() < t_end:
        chunk = serial_obj.read(4096)
        if chunk:
            pass  # discarded boot/log noise before snapshot begins


def capture(port_opt: str | None, out_path: str, page: int | None, page_arg: int, timeout_s: float) -> dict:
    import serial as pyserial

    port = find_port(port_opt)
    ser = pyserial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.dtr = True
    ser.rts = True
    ser.timeout = 0.05
    ser.write_timeout = 1.0
    ser.open()

    try:
        # Drain any pre-existing residual log bytes without arming a snapshot.
        while ser.read(4096):
            pass
        if page is not None:
            jump = (json.dumps({"id": 77731, "cmd": "ui_page", "page": int(page), "p": int(page_arg)}) + "\n").encode("utf-8")
            ser.write(jump)
            end_wait = time.time() + 0.75
            while time.time() < end_wait:
                ser.read(4096)
                time.sleep(0.03)

        ser.reset_input_buffer()
        # Send ONE snapshot request (never send two and throw away first metadata lines).
        payload = (json.dumps({"id": 44331, "cmd": "snap_screen"}, separators=(",", ":")) + "\n").encode("utf-8")
        ser.write(payload)

        captured_lines = []
        raw_line = bytearray()
        deadline = time.time() + timeout_s
        have_meta = False
        while time.time() < deadline:
            chunk = ser.read(2048)
            if chunk:
                raw_line.extend(chunk)
            else:
                time.sleep(0.015)
            # Extract every complete newline-terminated line from the running buffer.
            while b"\n" in raw_line:
                one, _, rest = raw_line.partition(b"\n")
                raw_line[:] = rest
                txt = one.decode("utf-8", "replace")
                if "KBSNAP " in txt or "KB PNG ERROR" in txt:
                    captured_lines.append(txt)
                    if "KB PNG ERROR" in txt or "KBSNAP ERROR" in txt:
                        raise SystemExit(f"Device screen capture error line: {txt.strip()} (after {len(captured_lines)} lines)")
                    if "KBSNAP META" in txt:
                        have_meta = True
                        deadline = max(deadline, time.time() + 5.0)
                    if "KBSNAP END" in txt:
                        break
            else:
                continue
            if captured_lines and any("KBSNAP END" in x for x in captured_lines[-3:]):
                break

        if not captured_lines:
            raise SystemExit(f"No KBSNAP packets received within timeout from {port} (serial task blocked or screen capture API hook not fired?).")

        snap_to_png.convert_text_to_png("\n".join(captured_lines), out_path)
        print(f"Saved real on-LCD pixels rendered to LCD model to PNG: {out_path} ({len(captured_lines)} serial lines)")
        return {"png": out_path, "lines": len(captured_lines)}
    finally:
        ser.close()


def main() -> None:
    ap = argparse.ArgumentParser(description="Capture a PNG of what KeyBox's LCD is actually rendering via serial.")
    ap.add_argument("--port", default=None)
    ap.add_argument("-o", "--out", default="/tmp/keybox_screen.png")
    ap.add_argument("--page", type=int, default=None, help="Optionally jump to a page id (e.g. 13=Settings, 1=Home, 50=Confirm param CF)")
    ap.add_argument("--arg", type=int, default=0, help="param passed along with --page")
    ap.add_argument("--timeout", type=float, default=12.0)
    a = ap.parse_args()
    capture(a.port, a.out, a.page, a.arg, a.timeout)


if __name__ == "__main__":
    main()
