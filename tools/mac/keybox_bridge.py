#!/usr/bin/env python3
"""Passport KeyBox Local Bridge (macOS only).

Features:
- Owns one connected ESP32-C3 KeyBox USB-Serial-JTAG port without interfering or flashing.
- Forwards clean `KBHID ...` lines emitted by the badge into a persistent native Swift `keyboxhids` channel.
- Sends `bridge_ping` heartbeats so badge enables USB keyboard/mouse/remote routing.
- Local authenticated HTTP RPC:
    POST /api/cmd   JSON command envelope forwarded to badge (line JSON over serial), reply returned.
    POST /api/do    Badge/Web Wi-Fi remote HTTP action like {"action":"vol_up"|...} executed on this Mac.
    GET  /status    Read-only status summary.
"""
from __future__ import annotations
import argparse
import hmac
import json
import os
import queue
import re
import shlex
import subprocess
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HOME = Path.home()
CONF_DIR = HOME / ".config" / "keybox"
TOKEN_PATH = CONF_DIR / "bridge.token"
HERE = Path(__file__).resolve().parent
HID_HELPER = HERE / "keyboxhids"

KBHID_LINE = re.compile(r"^(?:K \d{1,3} \d{1,3}|C \d{1,5}|M \d{1,3} -?\d{1,3} -?\d{1,3} -?\d{1,3})$")
LOCAL_ACTIONS = {
    "vol_up", "vol_down", "mute", "play_pause", "play", "pause", "next", "prev", "previous", "lock", "mission", "spotlight",
}
ACTION_NORMALIZE = {
    "play": "play_pause", "pause": "play_pause", "previous": "prev",
}


def load_or_make_token(explicit_token: str | None = None) -> str:
    if explicit_token:
        return explicit_token
    CONF_DIR.mkdir(parents=True, exist_ok=True)
    if TOKEN_PATH.exists():
        t = TOKEN_PATH.read_text(encoding="utf-8").strip()
        if len(t) >= 16:
            return t
    import secrets
    t = secrets.token_urlsafe(28)
    fd = os.open(str(TOKEN_PATH), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(t + "\n")
    os.chmod(str(TOKEN_PATH), 0o600)
    return t


class KeyInjector:
    """Serializes native Swift stdin writes."""

    def __init__(self, helper_bin: Path) -> None:
        self.helper_bin = helper_bin
        self.proc: subprocess.Popen | None = None
        self.lock = threading.Lock()
        self.sent = 0
        self.errors = 0
        self._spawn()

    def _spawn(self) -> None:
        if self.proc and self.proc.poll() is None:
            return
        self.proc = subprocess.Popen(
            [str(self.helper_bin)],
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            cwd=str(self.helper_bin.parent),
            bufsize=1,
            text=True,
        )

    def send(self, line_block: str) -> None:
        line = line_block.strip()
        line = line[:120]
        if not KBHID_LINE.match(line):
            self.errors += 1
            return
        with self.lock:
            self._spawn()
            p = self.proc
            if not p or not p.stdin:
                return
            try:
                p.stdin.write(line + "\n")
                p.stdin.flush()
                self.sent += 1
            except (BrokenPipeError, OSError):
                self.errors += 1
                try:
                    self._spawn()
                except Exception:
                    pass

    def action(self, action: str) -> bool:
        action = ACTION_NORMALIZE.get(action, action)
        if action not in LOCAL_ACTIONS:
            return False
        if action in ("lock", "mission", "spotlight"):
            return self.extradispatch(action)

        mapping = {
            "vol_up": "C 233", "vol_down": "C 234", "mute": "C 226",
            "play_pause": "C 205", "next": "C 181", "prev": "C 182",
        }
        self.send(mapping[action])
        return True

    def extradispatch(self, action: str) -> bool:
        try:
            if action == "lock":
                cg = "/System/Library/CoreServices/Menu Extras/User.menu/Contents/Resources/CGSession"
                if os.path.exists(cg):
                    subprocess.Popen([cg, "-suspend"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    return True
                script = 'tell application "System Events" to keystroke "q" using {control down, command down}'
            elif action == "mission":
                script = 'tell application "System Events" to key code 126 using {control down}'
            else:
                script = 'tell application "System Events" to key code 49 using {command down}'
            subprocess.Popen(["/usr/bin/osascript", "-e", script], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            return True
        except Exception:
            self.errors += 1
            return False

    def close(self) -> None:
        with self.lock:
            if self.proc and self.proc.poll() is None:
                try:
                    if self.proc.stdin:
                        self.proc.stdin.write("K 0 0\n")
                        self.proc.stdin.flush()
                    self.proc.terminate()
                    self.proc.wait(timeout=2)
                except Exception:
                    try:
                        self.proc.kill()
                    except Exception:
                        pass


class BridgeState:
    def __init__(self, token: str, allowed_actions_url_http: bool = False, injector: KeyInjector | None = None) -> None:
        self.token = token
        self.allow_fwd_cmd = True
        self.injector = injector or KeyInjector(HID_HELPER)
        self.serial = None
        self.serial_port_name: str | None = None
        self.serial_lock = threading.Lock()
        self.writer_lock = threading.Lock()
        self.replies: queue.Queue = queue.Queue(maxsize=64)
        self.last_status: dict = {}
        self.last_badge_rx = 0.0
        self.commands_ok = 0
        self.commands_err = 0
        self.stop_event = threading.Event()
        self.reply_seq = 1000

    def _filter_reply(self, text: str) -> None:
        text = text.strip("\r\n")
        if not text:
            return
        for linepart in text.splitlines():
            line = linepart.strip()
            if line.startswith("KBOUT "):
                line = line[6:].strip()
            if line.startswith("{") and line.endswith("}"):
                try:
                    obj = json.loads(line)
                except Exception:
                    continue
                if isinstance(obj, dict) and ("ok" in obj or "cmd" in obj):
                    if obj.get("id") == -1:
                        continue
                    if obj.get("cmd") == "status":
                        self.last_status = obj
                    self.last_badge_rx = time.time()
                    self._offer_reply(obj)

    def _offer_reply(self, obj: dict) -> None:
        # Never drop newest heartbeat reply: drain full non-reply irrelevant stale items first? Keep drop-first-old open:
        try:
            self.replies.put_nowait(obj)
        except queue.Full:
            try:
                self.replies.get_nowait()
                self.replies.put_nowait(obj)
            except Exception:
                pass

    def attach_serial(self, port: str, baud: int = 115200) -> bool:
        try:
            import serial
        except ImportError as exc:
            raise SystemExit("pyserial is missing. Run ./setup.sh once, then start this with the keybox command.") from exc
        with self.serial_lock:
            if self.serial:
                try:
                    self.serial.close()
                except Exception:
                    pass
            s = serial.Serial()
            s.port = port
            s.baudrate = baud
            s.dtr = True
            s.rts = True
            s.timeout = 0.05
            s.write_timeout = 1.0
            s.open()
            self.serial = s
            self.serial_port_name = port
        return True

    def _wire_reader(self) -> None:
        rawbuf = bytearray()
        # rx pending max sane
        while not self.stop_event.is_set():
            s = self.serial
            if not s:
                time.sleep(0.2)
                continue
            try:
                chunk = s.read(2048)
            except Exception as exc:
                time.sleep(0.3)
                continue
            if not chunk:
                continue
            rawbuf.extend(chunk)
            if rawbuf.count(b"\n") < 32 and b"\n" not in rawbuf and len(rawbuf) > 20000:
                rawbuf.clear()
            while b"\n" in rawbuf:
                idx = rawbuf.find(b"\n")
                line_bytes = bytes(rawbuf[:idx])
                del rawbuf[:idx + 1]
                self._process_serial_line(line_bytes.decode("utf-8", "ignore"))

    def _process_serial_line(self, line: str) -> None:
        stripped = line.strip("\r\n")
        kpos = stripped.find("KBHID ")
        if kpos >= 0:
            payload = stripped[kpos + len("KBHID "):].strip()
            self.injector.send(payload)
        self._filter_reply(stripped)
        if line.strip().startswith('{"kb'):
            self._filter_reply(line.strip())

    def send_serial_json(self, obj: dict, timeout_s: float = 6.0) -> dict:
        with self.writer_lock:
            s = self.serial
            if not s:
                return {"ok": False, "err": "serial bridge not connected"}
            rid = getattr(self, "_next_id", 2001)
            self._next_id = rid + 1
            packet = dict(obj)
            if "id" not in packet:
                packet["id"] = rid
            while True:
                try:
                    self.replies.get_nowait()
                except queue.Empty:
                    break
            data = (json.dumps(packet, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
            try:
                s.write(data)
                s.flush()
            except Exception as exc:
                return {"ok": False, "err": f"serial write: {exc}"}

            deadline = time.time() + timeout_s
            while time.time() < deadline and not self.stop_event.is_set():
                remain = deadline - time.time()
                try:
                    item = self.replies.get(timeout=max(0.05, remain))
                except queue.Empty:
                    continue
                if packet.get("id") is None:
                    return item
                item_id = item.get("id")
                if item_id == packet.get("id"):
                    return item
            self.commands_err += 1
            return {"ok": False, "err": "timeout waiting for KBOUT"}

    def bridge_loop_ping(self) -> None:
        next_ping = 0.0
        while not self.stop_event.is_set():
            now = time.time()
            if now >= next_ping:
                next_ping = now + 1.5
                s = self.serial
                if s:
                    try:
                        # Fire-and-forget ping marker (firmware JSON serial treats bridge_ping idempotently)
                        pkt = {"cmd": "bridge_ping", "id": -1, "epoch": int(now)}
                        s.write((json.dumps(pkt) + "\n").encode("utf-8"))
                    except Exception:
                        pass
            time.sleep(0.1)

    def local_bridge_forward(self, url_base: str, token: str, action: str) -> dict:
        body = json.dumps({"action": action}).encode("utf-8")
        headers = {"Content-Type": "application/json",
                   "Authorization": f"Bearer {token}",
                   "X-KeyBox-Token": token}
        req = urllib.request.Request(url_base.rstrip("/") + "/api/do", data=body, headers=headers, method="POST")
        try:
            with urllib.request.urlopen(req, timeout=5.0) as resp:
                return json.loads(resp.read().decode("utf-8") or "{}")
        except Exception as exc:
            return {"ok": False, "err": str(exc)}


def make_handler(state: BridgeState):
    class Handler(BaseHTTPRequestHandler):
        server_version = "KeyBoxBridge/1.0"

        def log_message(self, fmt: str, *args) -> None:
            pass  # keep routine HTTP traffic out of noisy stdout logs

        def _auth_ok(self) -> bool:
            hdr = self.headers.get("Authorization", "")
            xtok = self.headers.get("X-KeyBox-Token", "")
            expected = state.token
            good1 = hdr.startswith("Bearer ") and hmac.compare_digest(hdr[7:], expected)
            good2 = hmac.compare_digest(xtok, expected) if xtok else False
            return bool(good1 or good2)

        def _json_reply(self, code: int, obj: dict) -> None:
            data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, OSError):
                pass

        def do_GET(self) -> None:
            if self.path.split("?")[0] == "/status":
                self._json_reply(200, {
                    "ok": True,
                    "serial_connected": bool(state.serial and state.serial.is_open),
                    "serial_port": state.serial_port_name,
                    "bridge_fresh_ms": int((time.time() - state.last_badge_rx) * 1000) if state.last_badge_rx else None,
                    "badge_status": state.last_status,
                    "inject_sent": state.injector.sent,
                    "inject_errors": state.injector.errors,
                    "commands_ok": state.commands_ok,
                    "commands_err": state.commands_err,
                })
            else:
                self._json_reply(404, {"ok": False, "err": "not found"})

        def do_POST(self) -> None:
            if not self._auth_ok():
                self._json_reply(403, {"ok": False, "err": "authentication required"})
                return
            try:
                n = min(8192, int(self.headers.get("Content-Length", "0")))
                raw = self.rfile.read(n) if n > 0 else b"{}"
                obj = json.loads(raw.decode("utf-8"))
                if not isinstance(obj, dict):
                    raise ValueError("expected JSON object")
            except Exception as exc:
                self._json_reply(400, {"ok": False, "err": str(exc)})
                return

            path = self.path.split("?")[0]
            if path == "/api/do":
                action = str(obj.get("action", ""))
                ok = state.injector.action(action)
                self._json_reply(200 if ok else 400, {"ok": ok, "action": action, "injected_age": state.injector.sent})
            elif path == "/api/cmd":
                cmd = obj.get("command") if isinstance(obj.get("command"), dict) else obj
                reply = state.send_serial_json(cmd, timeout_s=float(obj.get("timeout") or 8.0))
                self._json_reply(200, reply)
            else:
                self._json_reply(404, {"ok": False, "err": "not found"})

    return Handler


def find_keybox_serial_port() -> str | None:
    try:
        from serial.tools import list_ports
    except Exception:
        return None
    candidates = []
    for p in list_ports.comports():
        vid = getattr(p, "vid", None)
        pid = getattr(p, "pid", None)
        if vid == 0x303A:
            candidates.append(p.device)
    return sorted(candidates)[0] if candidates else None


def main() -> None:
    ap = argparse.ArgumentParser(description="Passport KeyBox local macOS HID bridge daemon")
    ap.add_argument("--port", help="Specific /dev/cu.usbmodem... serial device")
    ap.add_argument("--port-auto", action="store_true", default=True)
    ap.add_argument("--http-port", type=int, default=53420)
    ap.add_argument("--bind", default="127.0.0.1", help="Bind address (use 0.0.0.0 with --lan only if wanted)")
    ap.add_argument("--lan", action="store_true", help="Expose authenticated HTTP bridge on LAN so badge Web Remote / HTTP relay can call it")
    ap.add_argument("--token", help="Explicit bridge token (else ~/.config/keybox/bridge.token auto-generated chmod 600)")
    ap.add_argument("--no-serial", action="store_true", help="HTTP-only daemon (no USB serial open)")
    args = ap.parse_args()

    token = load_or_make_token(args.token)
    state = BridgeState(token)
    port = args.port or (None if args.no_serial else find_keybox_serial_port())
    if port and not args.no_serial:
        state.attach_serial(port)
        print(f"[keybox-bridge] opened {port}", flush=True)
        t = threading.Thread(target=state._wire_reader, daemon=True)
        t.start()
        p = threading.Thread(target=state.bridge_loop_ping, daemon=True)
        p.start()
    else:
        print("[keybox-bridge] HTTP-only (no KeyBox serial attached yet)", flush=True)

    bind_host = "0.0.0.0" if args.lan else args.bind
    server = ThreadingHTTPServer((bind_host, args.http_port), make_handler(state))
    print(f"[keybox-bridge] HTTP listening on http://{bind_host}:{args.http_port} (token in {TOKEN_PATH})", flush=True)
    try:
        server.serve_forever(poll_interval=0.3)
    except KeyboardInterrupt:
        pass
    finally:
        state.stop_event.set()
        state.injector.close()


if __name__ == "__main__":
    main()
