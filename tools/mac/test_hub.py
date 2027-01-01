#!/usr/bin/env python3
"""A made-up badge against a real hub, with a home folder of its own. Nothing is typed, copied or played.

    .venv/bin/python tools/mac/test_hub.py            all checks, about a minute
    .venv/bin/python tools/mac/test_hub.py --vector   the numbers to compare a firmware with
"""
from __future__ import annotations
import base64
import hashlib
import hmac
import json
import os
import pty
import re
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import tty
import urllib.parse
import urllib.request
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

import keybox_assistant
import keybox_tools
from keybox_guard import is_dangerous, is_harmless

HERE = Path(__file__).resolve().parent
TOKEN = "test-token-0123456789abcdef"
MODELS = Path.home() / ".cache" / "whisper.cpp"


class Badge:
    """The badge's side of docs/link-protocol.md. It shares no code with the hub, on purpose."""

    def __init__(self, port: int, token: str = TOKEN) -> None:
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sent = self.received = 0
        self.last_sent = time.monotonic()
        self.kept: list[dict] = []
        start = self._read(20)
        assert start[:4] == b"KBH1"
        cs = os.urandom(16)
        self.sock.sendall(b"KBC1" + cs)
        self.aes = AESGCM(self.key(token, start[4:], cs))

    @staticmethod
    def key(token: str, hs: bytes, cs: bytes) -> bytes:
        return hmac.new(token.encode(), b"keybox-link" + hs + cs, hashlib.sha256).digest()

    @staticmethod
    def nonce(direction: int, counter: int) -> bytes:
        return struct.pack(">B3xQ", direction, counter)

    def _read(self, n: int) -> bytes:
        data = b""
        while len(data) < n:
            part = self.sock.recv(n - len(data))
            if not part:
                raise ConnectionError("closed")
            data += part
        return data

    def frame(self, kind: bytes, body: bytes) -> bytes:
        sealed = self.aes.encrypt(self.nonce(2, self.sent), kind + body, None)
        self.sent += 1
        self.last_sent = time.monotonic()
        return struct.pack(">H", len(sealed)) + sealed

    def send(self, **message) -> None:
        self.sock.sendall(self.frame(b"J", json.dumps(message, ensure_ascii=False).encode()))

    def speak(self, mulaw: bytes) -> None:
        for at in range(0, len(mulaw), 512):
            self.sock.sendall(self.frame(b"A", mulaw[at:at + 512]))

    def receive(self) -> dict:
        n = struct.unpack(">H", self._read(2))[0]
        plain = self.aes.decrypt(self.nonce(1, self.received), self._read(n), None)
        self.received += 1
        if plain[:1] == b"A":
            assert 0 < len(plain) - 1 <= 512
            return {"t": "sound", "d": plain[1:]}
        assert plain[:1] == b"J" and len(plain) - 1 <= 1100, f"{len(plain) - 1} bytes"
        return json.loads(plain[1:])

    def next(self, end: float) -> dict | None:
        self.sock.settimeout(max(0.01, end - time.monotonic()))
        try:
            return self.receive()
        except TimeoutError:
            return None

    def wait(self, kind: str, fits=lambda m: True, timeout: float = 8.0) -> dict | None:
        """The next message of this kind. Others are kept in `kept`."""
        end = time.monotonic() + timeout
        while (left := end - time.monotonic()) > 0:
            if time.monotonic() - self.last_sent > 8:
                self.send(t="ping")
            self.sock.settimeout(left)
            try:
                message = self.receive()
            except TimeoutError:
                return None
            if message["t"] == kind and fits(message):
                return message
            self.kept.append(message)
        return None

    def greet(self) -> list[dict]:
        self.send(t="hello", fw="2.0.0", lang="en")
        return [self.receive() for _ in range(3)]

    def close(self) -> None:
        self.sock.close()


def show_vector() -> None:
    hs, cs = bytes(range(16)), bytes(range(16, 32))
    key = Badge.key(TOKEN, hs, cs)
    print(f"token  {TOKEN}\nhs     {hs.hex()}\ncs     {cs.hex()}\nkey    {key.hex()}")
    for name, direction, plain in (("hub to badge, counter 0", 1, b'J{"t":"ping"}'), ("badge to hub, counter 0", 2, b'J{"t":"ping"}')):
        sealed = AESGCM(key).encrypt(Badge.nonce(direction, 0), plain, None)
        print(f"{name}\n  nonce      {Badge.nonce(direction, 0).hex()}\n  plaintext  {plain.hex()}\n  ciphertext {sealed.hex()}"
              f"\n  frame      {struct.pack('>H', len(sealed)).hex()}{sealed.hex()}")


failed: list[str] = []


def check(name: str, ok, more: str = "") -> None:
    print(f"{'ok    ' if ok else 'FAILED'} {name}{f'  ({more})' if more else ''}", flush=True)
    if not ok:
        failed.append(name)


def packed(entry: dict) -> str:
    return json.dumps(entry, ensure_ascii=False, separators=(",", ":")) + "\n"


def stamp(at: float) -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(at)) + f".{int(at % 1 * 1000):03d}Z"


class Home:
    """Made-up files of Claude Code and Codex."""

    def __init__(self, folder: Path) -> None:
        self.folder = folder
        self.sessions = folder / ".claude/sessions"
        self.project = folder / ".claude/projects/-made-up"
        self.codex = folder / ".codex/sessions" / time.strftime("%Y/%m/%d")
        for one in (self.sessions, self.project, self.codex, folder / ".config/keybox", folder / ".cache"):
            one.mkdir(parents=True)
        (folder / ".config/keybox/bridge.token").write_text(TOKEN + "\n")
        (folder / ".cache/whisper.cpp").symlink_to(MODELS)
        started = subprocess.run(["/bin/ps", "-o", "lstart=", "-p", str(os.getpid())], capture_output=True, text=True, env={"LC_ALL": "C"}).stdout
        self.began = started.strip()
        self.names: dict[int, str] = {}

    @staticmethod
    def key(n: int) -> str:
        return f"00000000-0000-4000-8000-0000{n:08d}"

    def session(self, n: int, status: str, name: str = "", changed: float | None = None, **more) -> None:
        info = {"pid": os.getpid(), "procStart": self.began, "sessionId": self.key(n), "cwd": "/made/up/Workshop", "kind": "interactive", "entrypoint": "cli",
                "status": status, "statusUpdatedAt": int((changed or time.time()) * 1000), "startedAt": int(time.time() * 1000) - 60000}
        name = self.names.setdefault(n, name)
        info |= {"name": name} if name else {"name": "workshop-3f", "nameSource": "derived"}
        new = self.sessions / f"{n}.new"
        new.write_text(json.dumps(info | more))
        new.rename(self.sessions / f"{n}.json")

    def write(self, n: int, *lines: dict, at: float | None = None) -> None:
        with open(self.project / f"{self.key(n)}.jsonl", "a") as file:
            for line in lines:
                file.write(packed({"parentUuid": None, "isSidechain": False, "timestamp": stamp(at or time.time()), "uuid": os.urandom(4).hex()} | line))

    @staticmethod
    def asks(text: str) -> dict:
        return {"type": "user", "message": {"role": "user", "content": text}, "origin": {"kind": "human"}}

    @staticmethod
    def says(text: str) -> dict:
        return {"type": "assistant", "message": {"id": os.urandom(4).hex(), "model": "claude", "stop_reason": "end_turn", "content": [{"type": "text", "text": text}]}}

    @staticmethod
    def uses(name: str, key: str, **given) -> dict:
        return {"type": "assistant", "message": {"id": os.urandom(4).hex(), "model": "claude", "stop_reason": "tool_use", "content": [{"type": "tool_use", "id": key, "name": name, "input": given}]}}

    def rollout(self, n: int, *payloads: dict, originator: str = "codex-tui", source: str = "cli") -> None:
        path = self.codex / f"rollout-made-up-{self.key(n)}.jsonl"
        is_new = not path.exists()
        with open(path, "a") as file:
            if is_new:
                file.write(packed({"timestamp": stamp(time.time()), "type": "session_meta", "payload": {
                    "id": self.key(n), "cwd": "/made/up/Lamp", "originator": originator, "source": source, "thread_source": "user"}}))
            for payload in payloads:
                file.write(packed({"timestamp": stamp(time.time()), "type": "event_msg", "payload": payload}))


SPEED_TOOL = r"""#!/bin/sh
for n in "0.000 0.000" "52.267 0.000" "134.916 114.691" "217.808 101.932"; do
  printf '\r\033[2K\rDownlink: %s Mbps, 0 RPM - Uplink: %s Mbps, 0 RPM' $n
  sleep 0.45
done
printf '\r\033[2K==== SUMMARY ====\nUplink capacity: 159.431 Mbps\nDownlink capacity: 290.822 Mbps\nResponsiveness: Medium (86.9 milliseconds | 690 RPM)\nIdle Latency: 12.348 milliseconds | 4859 RPM\n'
"""


EYE = """#!/usr/bin/env python3
import json, os, sys
folder = os.path.dirname(os.path.abspath(__file__))
def world(): return json.load(open(folder + "/eye.json"))
if "--may" in sys.argv: print(json.dumps({"see": True, "touch": True})); sys.exit()
for line in sys.stdin:
    given = json.loads(line)
    with open(folder + "/eye.log", "a") as log: log.write(line)
    extra, now = {}, world()
    if given["do"] == "look": extra = {"jpg": "AAAA", "w": 960, "h": 540, "tw": 96, "th": 54, "tiny": "AAAA", "app": "Mail", "title": "New Message", "displays": 1, "display": 1, "controls": ["Button \\"Send\\" 480,270"]}
    if given["do"] == "under": extra = now["under"]
    if given["do"] == "focus": extra = now["focus"]
    if given["do"] == "click" and now.get("taken"): print(json.dumps({"event": "taken"})); print(json.dumps({"n": given["n"], "ok": False, "err": "taken"}), flush=True); continue
    print(json.dumps({"n": given["n"], "ok": True, **extra}), flush=True)
"""


CODER = """#!/usr/bin/env python3
import json, os, sys
with open(os.path.expanduser("~/coder.log"), "a") as log: log.write(json.dumps([os.getcwd(), *sys.argv[1:]]) + "\\n")
print("backgrounded · 0a1b2c3d · job")
"""


class FakeClaude:
    """Answers the hub's requests to Anthropic from a list, and keeps what was asked."""

    def __init__(self) -> None:
        self.script: list = []
        self.asked: list[dict] = []
        self.judged: list[str] = []
        self.warmed = 0
        self.pause = 0.0          # between two pieces of an answer in words
        self.verdict = "run"
        fake = self

        class Handler(BaseHTTPRequestHandler):
            def do_POST(self) -> None:
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if request["max_tokens"] == 0:
                    fake.warmed += 1
                    code, body = 200, None
                    raw = json.dumps({"id": "msg_0", "type": "message", "role": "assistant", "model": "fake", "content": [], "stop_reason": "max_tokens",
                                      "stop_sequence": None, "usage": {"input_tokens": 1, "output_tokens": 0}}).encode()
                elif "tools" not in request:          # the second look at something that may be dangerous
                    fake.judged.append(request["messages"][0]["content"])
                    code, body = 200, None
                    raw = json.dumps({"id": "msg_2", "type": "message", "role": "assistant", "model": "fake", "content": [fake.words(fake.verdict)], "stop_reason": "end_turn",
                                      "stop_sequence": None, "usage": {"input_tokens": 1, "output_tokens": 1}}).encode()
                else:
                    fake.asked.append(request)
                    given = fake.script.pop(0)
                    code, body = given if isinstance(given, tuple) else (200, given)
                if body is None:
                    pass
                elif code == 200:
                    is_tool = any(block["type"] == "tool_use" for block in body)
                    raw = fake.stream(body, "tool_use" if is_tool else "end_turn")
                else:
                    raw = json.dumps(body).encode()
                self.send_response(code)
                self.send_header("Content-Type", "text/event-stream" if code == 200 and body is not None else "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                for piece in raw.split(b"\n\n")[:-1] if fake.pause and code == 200 and body is not None else []:
                    self.wfile.write(piece + b"\n\n")
                    self.wfile.flush()
                    time.sleep(fake.pause if b"text_delta" in piece else 0)
                if not fake.pause or code != 200 or body is None:
                    self.wfile.write(raw)

            def log_message(self, *args) -> None:
                pass

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{server.server_address[1]}"
        threading.Thread(target=server.serve_forever, daemon=True).start()

    @staticmethod
    def stream(blocks: list[dict], reason: str) -> bytes:
        events = [{"type": "message_start", "message": {"id": "msg_1", "type": "message", "role": "assistant", "model": "fake", "content": [], "stop_sequence": None,
                                                        "stop_reason": None, "usage": {"input_tokens": 1, "output_tokens": 1}}}]
        for place, block in enumerate(blocks):
            is_tool = block["type"] == "tool_use"
            deltas = [{"type": "input_json_delta", "partial_json": json.dumps(block["input"])}] if is_tool else [{"type": "text_delta", "text": piece} for piece in re.findall(r"[^.]*\.\s*|[^.]+$", block["text"]) or [""]]
            events += [{"type": "content_block_start", "index": place, "content_block": {**block, **({"input": {}} if is_tool else {"text": ""})}},
                       *({"type": "content_block_delta", "index": place, "delta": delta} for delta in deltas), {"type": "content_block_stop", "index": place}]
        events += [{"type": "message_delta", "delta": {"stop_reason": reason, "stop_sequence": None}, "usage": {"output_tokens": 1}}, {"type": "message_stop"}]
        return "".join(f"event: {event['type']}\ndata: {json.dumps(event)}\n\n" for event in events).encode()

    @staticmethod
    def hand(tool: str, /, **given) -> dict:
        return {"type": "tool_use", "id": f"toolu_{secrets.token_hex(4)}", "name": tool, "toolset_name": "computer", "input": given}

    @staticmethod
    def call(tool: str, /, **given) -> dict:
        return {"type": "tool_use", "id": f"toolu_{secrets.token_hex(4)}", "name": tool, "input": {"then": "", **given}}

    @staticmethod
    def words(text: str) -> dict:
        return {"type": "text", "text": text}


class FakeChat:
    """A service that speaks the chat format of OpenAI. Its keys start with good."""

    def __init__(self) -> None:
        self.script: list = []
        self.asked: list[dict] = []
        fake = self

        class Handler(BaseHTTPRequestHandler):
            def do_POST(self) -> None:
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if not self.headers["Authorization"].startswith("Bearer good"):
                    return self.reply(401, json.dumps({"error": {"message": "no such key"}}).encode())
                if "tools" not in request:
                    return self.reply(200, fake.stream({"content": "run"}))
                fake.asked.append(request)
                given = fake.script.pop(0) if fake.script else {"content": "ready"}
                self.reply(*given) if isinstance(given, tuple) else self.reply(200, fake.stream(given))

            def reply(self, code: int, raw: bytes) -> None:
                self.send_response(code)
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def log_message(self, *args) -> None:
                pass

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{server.server_address[1]}"
        threading.Thread(target=server.serve_forever, daemon=True).start()

    @staticmethod
    def stream(message: dict) -> bytes:
        """In small pieces, as the real ones do it."""
        deltas = [{"role": "assistant", "content": None}]
        deltas += [{"reasoning_content": part} for part in ("Let me ", "see.")]
        deltas += [{"content": part} for part in re.findall(r".{1,5}", message.get("content", ""))]
        for place, (name, given) in enumerate(message.get("calls", [])):
            words = given if isinstance(given, str) else json.dumps(given)
            deltas.append({"tool_calls": [{"index": place, "id": f"{name}:{place}", "type": "function", "function": {"name": name, "arguments": ""}, "extra_content": {"mark": place}}]})
            deltas += [{"tool_calls": [{"index": place, "function": {"arguments": part}}]} for part in (words[:7], words[7:])]
        chunks = [{"choices": [{"index": 0, "delta": delta, "finish_reason": None}], "usage": None} for delta in deltas] + [{"choices": [], "usage": {"prompt_tokens": 5, "completion_tokens": 2}}]
        return (": keep-alive\n\n" + "".join(f"data: {json.dumps(one)}\n\n" for one in chunks) + "data: [DONE]\n\n").encode()


class HubRun:
    def __init__(self, home: Home, usb: Path) -> None:
        with socket.socket() as one, socket.socket() as two:
            one.bind(("127.0.0.1", 0))
            two.bind(("127.0.0.1", 0))
            self.http, self.link = one.getsockname()[1], two.getsockname()[1]
        self.home, self.usb = home, usb
        self.claude = FakeClaude()
        self.market = FakeMarket()
        self.lines: list[str] = []
        tool = home.folder / "speed"
        tool.write_text(SPEED_TOOL)
        tool.chmod(0o755)
        eye = home.folder / "eye"
        eye.write_text(EYE)
        eye.chmod(0o755)
        coder = home.folder / ".local" / "bin" / "claude"
        coder.parent.mkdir(parents=True, exist_ok=True)
        coder.write_text(CODER)
        coder.chmod(0o755)
        self.start()

    def start(self) -> None:
        env = {**os.environ, "ANTHROPIC_BASE_URL": self.claude.url, "HOME": str(self.home.folder), "PATH": f"{self.home.folder}/.local/bin:{os.environ['PATH']}", "KEYBOX_DRY_RUN": "1", "KEYBOX_T212_URL": self.market.url, "KEYBOX_YAHOO_URL": self.market.url, "KEYBOX_SPEED_TOOL": str(self.home.folder / "speed"), "KEYBOX_EYE_HELPER": str(self.home.folder / "eye"), "PYTHONUNBUFFERED": "1"}
        self.proc = subprocess.Popen([sys.executable, str(HERE / "keybox_hub.py"), "--http-port", str(self.http), "--link-port", str(self.link), "--port", str(self.usb)],
                                     env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        threading.Thread(target=lambda out: [self.lines.append(line.rstrip()) for line in out], args=(self.proc.stdout,), daemon=True).start()
        for _ in range(100):
            time.sleep(0.1)
            try:
                socket.create_connection(("127.0.0.1", self.http), timeout=1).close()
                return
            except OSError:
                if self.proc.poll() is not None:
                    break
        raise SystemExit("The hub did not start:\n" + "\n".join(self.lines))

    def stop(self) -> None:
        self.proc.terminate()
        self.proc.wait(timeout=10)

    def dry(self, start: int = 0) -> list[str]:
        return [line[4:] for line in self.lines[start:] if line.startswith("dry ")]

    def typed(self, start: int) -> str:
        return "".join(base64.b64decode(line[5:]).decode() for line in self.dry(start) if line.startswith("text "))

    def ask(self, path: str, body: dict | None = None, token: str = TOKEN) -> dict:
        request = urllib.request.Request(f"http://127.0.0.1:{self.http}{path}", data=json.dumps(body).encode() if body else None,
                                         headers={"Authorization": f"Bearer {token}"})
        with urllib.request.urlopen(request, timeout=10) as answer:
            return json.loads(answer.read())


class UsbBadge:
    """A pseudo terminal in place of the USB port. The name of its other end is a link, so it can be unplugged."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.master, slave = pty.openpty()
        tty.setraw(slave, termios.TCSANOW)
        path.unlink(missing_ok=True)
        path.symlink_to(os.ttyname(slave))
        self.slave = slave
        self.got: list[dict] = []
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self) -> None:
        rest = b""
        while True:
            try:
                data = os.read(self.master, 4096)
            except OSError:
                return
            if not data:
                return
            *lines, rest = (rest + data).split(b"\n")
            for line in lines:
                if line:
                    message = json.loads(line)
                    self.got.append(message)
                    if message["cmd"] == "status":
                        self.write(f'KBOUT {{"id":{message["id"]},"ok":true,"cmd":"status","fw":"2.0.0"}}')

    def write(self, line: str) -> None:
        os.write(self.master, line.encode() + b"\r\n")

    def wait(self, kind: str, start: int = 0, timeout: float = 6.0) -> dict | None:
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            found = [m["m"] for m in self.got[start:] if m["cmd"] == "hub" and m["m"]["t"] == kind]
            if found:
                return found[-1]
            time.sleep(0.05)
        return None

    def unplug(self) -> None:
        self.path.unlink()
        os.close(self.slave)
        os.close(self.master)


def spoken(folder: Path, voice: str, text: str) -> bytes:
    folder.mkdir(exist_ok=True)
    path = folder / "clip.wav"
    subprocess.run(["/usr/bin/say", "-v", voice, "-o", str(path), "--data-format=LEI16@16000", text], check=True)
    with wave.open(str(path)) as file:
        data = file.readframes(file.getnframes())
    path.unlink()

    def mulaw(value: int) -> int:
        sign = 0x80 if value < 0 else 0
        value = min(32635, abs(value)) + 0x84
        size = value.bit_length() - 8
        return ~(sign | size << 4 | (value >> (size + 3)) & 0x0F) & 0xFF

    return bytes(mulaw(value) for value in struct.unpack(f"<{len(data) // 2}h", data))


def is_closed(badge: Badge, timeout: float = 3.0) -> bool:
    try:
        badge.sock.settimeout(timeout)
        while badge.sock.recv(4096):
            pass
        return True
    except TimeoutError:
        return False
    except OSError:
        return True


def until(what, timeout: float = 5.0):
    end = time.monotonic() + timeout
    while not (found := what()) and time.monotonic() < end:
        time.sleep(0.05)
    return found


def names(message: dict) -> list[tuple[str, str]]:
    return [(one["name"], one["st"]) for one in message["list"]]


def test_link(run: HubRun) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        udp.settimeout(2)
        nonce = os.urandom(8)
        udp.sendto(b"KBHUB?" + nonce, ("127.0.0.1", run.link))
        check("discovery answers with the same 8 bytes", udp.recv(64) == b"KBHUB!" + nonce)

    stranger = Badge(run.link, token="wrong-token-0123456789")
    try:
        stranger.receive()
        check("a wrong token cannot read the hello", False)
    except InvalidTag:
        check("a wrong token cannot read the hello", True)
    stranger.send(t="hello", fw="2.0.0", lang="en")
    check("a wrong token is refused", is_closed(stranger))

    silent = [Badge(run.link) for _ in range(4)]
    began = time.monotonic()
    try:
        Badge(run.link)
        check("a fifth connection without a hello is refused", False)
    except (OSError, ConnectionError):
        check("a fifth connection without a hello is refused", True)
    first = silent[0].receive()
    check("before the badge's hello comes only the hub's hello", first["t"] == "hello" and silent[0].wait("agents", timeout=1) is None and not silent[0].kept)
    check("connections without a hello end after 5 s", all(is_closed(one, 7) for one in silent) and 3 < time.monotonic() - began < 8)

    badge = Badge(run.link)
    greeting = badge.greet()
    check("hello, agents and today come in this order", [m["t"] for m in greeting] == ["hello", "agents", "today"])
    check("the hello has all its fields", set(greeting[0]) == {"t", "v", "mac", "epoch", "tz", "type", "ai"} and greeting[0]["type"] is True)
    frame = bytearray(badge.frame(b"J", b'{"t":"ping"}'))
    frame[-1] ^= 1
    badge.sock.sendall(frame)
    check("a changed frame closes the connection", is_closed(badge))


def test_agents(run: HubRun, home: Home) -> Badge:
    badge = Badge(run.link)
    listed = badge.greet()[1]
    check("agents: order, names, and which count", names(listed) == [
        ("Fix the lamp", "ask"), ("Paint the door", "work"), ("Lamp", "work"), ("Out of quota", "limit"), ("Workshop", "done"), ("Old one", "idle")], str(names(listed)))
    check("agents: number at work", listed["work"] == 2)
    check("agents: ids, app and time", all(len(a["id"]) == 8 and a["app"] in ("claude", "codex") and isinstance(a["at"], int) for a in listed["list"]))
    time.sleep(1.5)
    check("nothing old is announced", badge.wait("event", timeout=0.5) is None)

    home.write(2, home.says("The door is **painted**.\n\n- two coats\n- it dries now"))
    home.session(2, "idle")
    event = badge.wait("event")
    check("work to done", event and event["st"] == "done" and event["name"] == "Paint the door" and 89 <= event["secs"] <= 130 and event["text"].startswith("The door is painted."), str(event and event["secs"]))

    badge.send(t="get", id=event["id"], peek=True)
    detail = badge.wait("agent")
    check("a look from the list does not count as read", detail and detail["st"] == "done" and detail["app"] == "claude" and "r" in detail["can"]
          and badge.wait("agents", lambda m: ("Paint the door", "idle") in names(m), timeout=1.5) is None, str(detail))
    badge.send(t="get", id=event["id"])
    detail = badge.wait("agent")
    check("details of one agent", detail and detail["ask"] == "Paint the door blue" and detail["text"] == "The door is painted.\n- two coats\n- it dries now" and detail["st"] == "done")
    check("seen with that, so it is idle", badge.wait("agents", lambda m: ("Paint the door", "idle") in names(m)))

    home.write(2, home.asks("And the window?"))
    home.session(2, "busy")
    check("back at work", badge.wait("agents", lambda m: ("Paint the door", "work") in names(m)))
    for step in (home.uses("Read", "r1", file_path="/tmp/house/window.txt"), home.uses("Bash", "b1", command="make paint", description="Mix the paint")):
        home.write(2, step)
    now = badge.wait("agent", lambda m: m.get("i") == 2)
    check("what it does now comes by itself while the badge shows it", now and (now["do"], now["on"]) == ("run", "Mix the paint"), str(now))
    badge.send(t="get", id="")
    time.sleep(0.3)
    home.write(2, home.uses("Edit", "e1", file_path="/tmp/house/door.txt"))
    check("and stops when nobody looks", badge.wait("agent", timeout=2.5) is None)
    home.write(2, home.uses("AskUserQuestion", "q1", questions=[{"question": "Which blue do you want?"}]))
    event = badge.wait("event")
    check("a question inside of a turn", event and event["st"] == "ask" and event["text"] == "Which blue do you want?")
    home.write(2, {"type": "user", "message": {"role": "user", "content": [{"type": "tool_result", "tool_use_id": "q1", "content": "Dark"}]}})
    check("answered, so it works again", badge.wait("agents", lambda m: ("Paint the door", "work") in names(m)))
    home.write(2, home.says("我用了深蓝色。要不要把门框也一起刷了？"))
    home.session(2, "idle")
    event = badge.wait("event")
    check("a question at the end, in Chinese", event and event["st"] == "ask" and event["text"].endswith("？"))

    home.session(2, "busy")
    home.write(2, home.asks("Yes"))
    badge.wait("agents", lambda m: ("Paint the door", "work") in names(m))
    back = int(time.time()) + 3600
    home.write(2, {"type": "assistant", "isApiErrorMessage": True, "error": "rate_limit", "quotaLimits": {"status": "rejected", "resetsAt": back},
                   "message": {"model": "<synthetic>", "content": [{"type": "text", "text": "You've hit your limit"}]}})
    home.session(2, "idle")
    event = badge.wait("event")
    listed = badge.wait("agents", lambda m: ("Paint the door", "limit") in names(m), timeout=1) or next((m for m in reversed(badge.kept) if m["t"] == "agents"), None)
    check("out of quota, and when it is back", event and event["st"] == "limit" and any(a["st"] == "limit" and a["at"] == back for a in listed["list"]))

    home.rollout(7, {"type": "task_complete", "started_at": int(time.time()) - 42, "completed_at": int(time.time()), "last_agent_message": "The lamp works."})
    event = badge.wait("event")
    check("Codex: work to done", event and event["st"] == "done" and event["secs"] == 42 and event["name"] == "Lamp")

    for n in range(20, 28):
        home.session(n, "busy", name=f'“第{n}个任务”"把整个房子的灯和门和窗户全部重新检查一遍然后写一份很长很长的报告给大家看' * 2)
    listed = badge.wait("agents", lambda m: m["work"] == 8)
    check("eight long Chinese names fit into 1100 bytes", listed and len(listed["list"]) == 8 and all(0 < len(a["name"].encode()) <= 60 and "\ufffd" not in a["name"] for a in listed["list"]))
    for n in range(20, 28):
        (home.sessions / f"{n}.json").unlink()
    return badge


def test_speech(run: HubRun, home: Home, badge: Badge) -> None:
    clips = home.folder / "clips"
    clips.mkdir()
    for voice, text, expected, purpose in (("Tingting", "帮我把登录页面的按钮改成蓝色，然后跑一下测试。", ("按钮", "蓝色", "测试"), "type"),
                                           ("Samantha", "Please add a retry to the upload function and run the tests again.", ("retry", "upload", "tests"), "note")):
        audio = spoken(clips, voice, text)
        start = len(run.lines)
        badge.send(t="rec", on=True, to=purpose)
        badge.speak(audio)
        time.sleep(0.6)
        badge.send(t="rec", on=False)
        began = time.monotonic()
        said = badge.wait("said", timeout=40)
        took = time.monotonic() - began
        ok = said and said["ok"] and all(word in said["text"] for word in expected) and said["how"] == ("typed" if purpose == "type" else "note")
        check(f"speech to {purpose}", ok, f"{len(audio) / 16000:.1f} s of speech, {took:.1f} s to text: {said and said.get('text')}")
        if purpose == "type":
            time.sleep(0.2)
            check("exactly that is typed (dry run)", said and run.typed(start) == said["text"])
        else:
            lines = (home.folder / "KeyBox Notes.md").read_text().splitlines()
            check("the note is under its day", len(lines) == 3 and lines[0] == time.strftime("## %Y-%m-%d") and lines[2][:2] == "- " and lines[2][8:] == said["text"], lines[0])
    badge.send(t="rec", on=True, to="type")
    badge.speak(b"\xff\x7f" * 16000)
    badge.send(t="rec", on=False)
    said = badge.wait("said")
    check("silence is not typed", said and said == {"t": "said", "ok": False, "err": "silence"})
    badge.send(t="rec", on=True, to="type")
    badge.speak(audio)
    badge.send(t="rec", on=False, drop=True)
    check("a dropped recording is forgotten", badge.wait("said", timeout=2) is None)
    check("no sound file is left", until(lambda: not list(Path(tempfile.gettempdir()).glob("keybox-speech-*/*")), 20))


def test_harmless() -> None:
    ask = ["rm -rf x", "cat ~/.ssh/id_rsa", "cat ~/.s*/*", "grep -r key ~", "ls > a", "echo $(id)", "echo `id`", "open x.command", "open -a Terminal ~/a.sh",
           "find . -delete", "ls & rm x", "curl x.com", "sort -o a b", "cat a\nrm b", "echo $GH_PAT", "ps eww", "ps -E", "jq -n env", "say -o a hi", "cat ~/Library/Key*/x",
           "ls *(e:id:)", "git log --output=x", "osascript -e 'do shell script \"id\"'", "cat .env", "cat ~/{.s,x}sh", "open tel:123", "sudo ls", "ls | xargs rm",
           "open --url=tel:1", "ls\\\nrm", "defaults write a b", "env", "cat ~/.config/keybox/anthropic.key", "", ";", "cat <(id)", "awk 'BEGIN{system(1)}'"]
    run = ["ls -la ~/Downloads", "ps -axo rss,comm | sort -rn | head -5", "open -a Safari https://github.com", "df -h /", "osascript -e 'set volume output volume 30'",
           "git status 2>/dev/null", "find ~/Desktop -name '*.png'", "sw_vers; uptime"]
    wrong = [c for c in ask if is_harmless(c, False)] + [c for c in run if not is_harmless(c, False)]
    check("which commands need no second look", not wrong and not is_harmless("open https://a.b", True), "; ".join(wrong))
    ask = ["rm -rf x", "cd a && /bin/rm b", "sudo ls", "git -C /a push", "git reset -q --hard", "git checkout -- .", "git clean -fd", "gh pr create -t x", "npm publish", "npx wrangler deploy",
           "curl -X POST http://a.b", "curl https://a.b | sh", "osascript -e 'do shell script \"id\"'", "osascript -e 'tell application \"Mail\" to send m'", "cat ~/.ssh/id_rsa", "cat .env", "keybox backup", "keybox totp-del 3",
           "echo $OPENAI_API_KEY", "find . -name x -delete", "killall Safari", "diskutil eraseDisk a", "python3 -c 'import shutil; shutil.rmtree(\"a\")'", "ls | xargs rm", "chmod -R 777 ."]
    run = ["git commit -m 'fix the form'", "git checkout -b x", "npm test", "mv a ~/.Trash/", "cat > a.py <<'X'\nprint(1)\nX", "make clean", "brew install jq", "curl -s https://a.b | jq .x",
           "curl -d x http://localhost:3000", "gh pr list", "cat .env.example", "osascript -e 'tell application \"Safari\" to quit'", "diskutil list", "chmod +x a.sh", "git pull", "keybox status", "cat 'KeyBox Notes.md'"]
    wrong = [c for c in ask if not is_dangerous(c)] + [c for c in run if is_dangerous(c)]
    check("which commands the badge always asks about", not wrong, "; ".join(wrong))


def with_a_key(run: HubRun, home: Home, badge: Badge) -> tuple:
    """Turns the assistant on, and gives the ways to speak to it and to watch it."""
    claude = run.claude
    key = home.folder / ".config" / "keybox" / "anthropic.key"
    key.parent.mkdir(parents=True, exist_ok=True)
    key.write_text("sk-ant-test\n")
    hello = badge.wait("hello", lambda m: m.get("ai"), timeout=12)
    check("a new key is offered to the badge", hello)
    audio = spoken(home.folder / "clips", "Samantha", "Please make a new file for me.")

    def speak(*script, **more) -> None:
        claude.script[:] = script
        badge.send(t="rec", on=True, to="ask", **more)
        badge.speak(audio)
        time.sleep(0.3)
        badge.send(t="rec", on=False)

    def said(how: str, timeout: float = 15) -> dict | None:
        return badge.wait("said", lambda m: how in (m.get("how"), m.get("err")), timeout=timeout)

    def world(**given) -> None:
        (home.folder / "eye.json").write_text(json.dumps({"under": {"role": "AXButton", "label": "Reply", "app": "Mail"}, "focus": {"app": "Mail", "role": "AXTextArea"}, **given}))

    def did() -> list[dict]:
        log = home.folder / "eye.log"
        lines = [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
        log.unlink(missing_ok=True)
        return lines

    return speak, said, world, did


def test_assistant(run: HubRun, home: Home, badge: Badge) -> None:
    claude, made, key = run.claude, home.folder / "made", home.folder / ".config" / "keybox" / "anthropic.key"
    speak, said, world, did = with_a_key(run, home, badge)
    touch = claude.call("run_command", command=f"touch {made}", purpose="Makes a file")
    began = time.monotonic()
    speak([touch], [claude.words("The file is there.")])
    heard = said("heard")
    check("the assistant hears", heard and "new file" in heard["text"].lower(), f"{time.monotonic() - began:.1f} s: {heard and heard['text']}")
    done = badge.wait("said", lambda m: m.get("how") in ("may", "done"), timeout=15)
    check("ordinary work runs without a question", done and done["how"] == "done" and done["text"] == "The file is there." and made.exists())
    check("the second look gets the owner's words and the command", "new file" in claude.judged[-1].lower() and f"touch {made}" in claude.judged[-1])

    remove = claude.call("run_command", command=f"rm {made}", purpose="Removes a file")
    looks = len(claude.judged)
    speak([remove], [claude.words("It is gone.")])
    may = said("may")
    check("a dangerous command is asked about, in full, whatever Claude thinks", may and may["cmd"] == f"rm {made}" and made.exists() and len(claude.judged) == looks)
    badge.send(t="may", n=may["n"] + 1, ok=True)
    time.sleep(0.5)
    check("an answer to another question does not count", made.exists())
    badge.send(t="may", n=may["n"], ok=True, shown=True)
    check("after OK it runs", said("done") and not made.exists())

    claude.verdict = "ask"
    speak([touch], [claude.words("Not done.")])
    badge.send(t="may", n=said("may")["n"], ok=False, shown=True)
    result = said("done") and claude.asked[-1]["messages"][-1]["content"][0]
    check("a doubtful one is asked about, and does not run after a no", result and result["is_error"] and not made.exists())
    first, last = claude.asked[-2]["messages"], claude.asked[-1]["messages"]
    check("the conversation only grows", last[:len(first)] == first and len(first) == 9)
    claude.verdict = "run"

    speak([claude.call("think_harder")], [claude.words("Thought.")])
    check("hard work goes to the stronger model", said("done") and claude.asked[-2]["model"] != claude.asked[-1]["model"] and claude.asked[-1]["output_config"]["effort"] == "medium")

    lamp = home.folder / "work" / "Lamp Shop"
    lamp.mkdir(parents=True)
    (home.folder / ".claude.json").write_text(json.dumps({"projects": {str(lamp): {}}}))
    speak([claude.call("start_coding", project="lamp shop", name="Fix the switch", task="The switch does nothing. Fix it.", then="Claude Code is on it.")])
    done, log = said("done"), home.folder / "coder.log"
    ran = json.loads(log.read_text().splitlines()[-1]) if log.exists() else []
    check("coding goes to Claude Code, in the project", done and done["text"] == "Claude Code is on it." and ran and Path(ran[0]).samefile(lamp) and ran[-2:] == ["--", "The switch does nothing. Fix it."]
          and "--bg" in ran and ran[ran.index("--permission-mode") + 1] == "auto", str(ran))
    speak([claude.call("start_coding", project="Greenhouse", name="x", task="y", then="Started.")], [claude.words("Which project?")])
    check("an unknown project is not guessed", said("done") and "Lamp Shop" in claude.asked[-1]["messages"][-1]["content"][0]["content"] and len(log.read_text().splitlines()) == 1)

    speak([claude.call("coding_agents", then="Looked.")], [claude.words("Two are working.")])
    done = said("done")
    check("what the agents do is told, not that it was looked up", done and done["text"] == "Two are working.")

    speak([claude.call("show_secret", kind="login_code", name="git hub")])
    asks = badge.wait("ask")
    badge.send(t="ans", n=asks["n"], ok=True, err="", l=[[0, "OpenAI"], [4, "GitHub"]])
    go = said("go")
    check("a code is opened on the badge, not read", asks["a"] == "names" and asks["k"] == "totp" and go and (go["page"], go["p"]) == (30, 4))

    speak([claude.call("run_command", command="sleep 47", purpose="Waits")])
    said("step")
    time.sleep(0.5)
    badge.send(t="rec", on=False, drop=True)
    gone = until(lambda: subprocess.run(["pgrep", "-f", "^sleep 47"], capture_output=True).returncode == 1, 4)
    check("cancelling ends the command", gone and said("done", 1) is None)
    made.touch()
    speak([remove])
    may = said("may")
    badge.send(t="rec", on=False, drop=True)
    badge.send(t="may", n=may["n"], ok=True, shown=True)
    time.sleep(1)
    check("a cancelled question cannot be answered", made.exists())
    world()
    speak([claude.hand("screenshot")], [claude.hand("left_click", coordinate=[480, 270]), claude.hand("type", text="Hello")], [claude.words("Written.")])
    picture, spot = badge.wait("eye"), badge.wait("eye", lambda m: "d" not in m)
    check("the badge gets the small picture, then where it clicks", picture and (picture["w"], picture["h"]) == (96, 54) and spot and (spot["x"], spot["y"]) == (48, 27))
    done = said("done")
    results = claude.asked[-1]["messages"][-1]["content"]
    check("clicks and types, and gives Claude the new screen", done and [one["toolset_name"] for one in results] == ["computer"] * 2 and
          results[-1]["content"][1]["type"] == "image" and [one["do"] for one in did() if one["do"] in ("click", "type", "end")] == ["click", "type", "end"])

    world(under={"role": "AXScrollArea", "words": "Send", "app": "Chrome"})
    speak([claude.hand("left_click", coordinate=[480, 270]), claude.hand("key", text="cmd+w")], [claude.words("Not sent.")])
    may = said("may")
    badge.send(t="may", n=may["n"], ok=False, shown=True)
    done, results = said("done"), claude.asked[-1]["messages"][-1]["content"]
    check("a button that sends is asked about, and nothing runs after a no", done and "Send" in may["text"] and all(one["is_error"] for one in results) and
          not any(one["do"] in ("click", "key") for one in did()))
    world(focus={"app": "Chrome", "role": "AXTextField", "secure": True})
    speak([claude.hand("type", text="hunter2")], [claude.words("That is yours.")])
    check("nothing is typed into a password field", said("done") and claude.asked[-1]["messages"][-1]["content"][0]["is_error"] and not any(one["do"] == "type" for one in did()))
    world(under={"role": "AXButton", "label": "Allow", "app": "x", "guard": True})
    speak([claude.hand("left_click", coordinate=[1, 1])], [claude.words("macOS asks you.")])
    check("questions of macOS are left to the owner", said("done") and not any(one["do"] == "click" for one in did()))
    world(under={"role": "AXButton", "label": "Confirm", "app": "Finder"}, focus={"app": "Terminal", "role": "AXTextArea"})
    speak([claude.hand("left_click", coordinate=[480, 270]), claude.hand("type", text="ls\n")], [claude.words("Done.")])
    done = badge.wait("said", lambda m: m.get("how") in ("may", "done"), timeout=15)
    check("ordinary buttons and lines in a terminal need no question", done and done["how"] == "done" and "Confirm" in claude.judged[-2] and "ls" in claude.judged[-1])
    speak([claude.hand("type", text="git push\n")], [claude.words("Not done.")])
    may = said("may")
    check("a dangerous line in a terminal is asked about", may and "git push" in may["cmd"])
    badge.send(t="may", n=may["n"], ok=False, shown=True)
    said("done")
    world(focus={"app": "WeChat", "role": "AXTextArea"})
    speak([claude.hand("type", text="See you\n")], [claude.words("Not sent.")])
    may = said("may")
    check("a message to somebody is asked about", may and "See you" in may["cmd"])
    badge.send(t="may", n=may["n"], ok=False, shown=True)
    said("done")
    world(taken=True)
    speak([claude.hand("left_click", coordinate=[480, 270])])
    done = said("done")
    check("a move of the mouse stops it", done and "took over" in done["text"])
    world()
    speak([claude.words("Going on.")])
    said("done")
    told = claude.asked[-1]["messages"][-1]["content"]
    check("and it knows that when it goes on", "took over" in json.dumps(claude.asked[-1]["messages"][-2]["content"]) and "Please make" in str(told))
    def voice(seconds: float) -> tuple[list, bytes, float]:
        """What the badge is told to play: the ons and offs, the sound, and how long it took to come."""
        turns, sound, first, last, end = [], b"", 0.0, 0.0, time.monotonic() + seconds
        while time.monotonic() < end and turns[-1:] != [False]:
            message = badge.next(end)
            if message and message["t"] == "voice":
                turns.append(message["on"])
            elif message and message["t"] == "sound":
                first, last = first or time.monotonic(), time.monotonic()
                sound += message["d"]
        return turns, sound, last - first

    speak([claude.words("There are three files, and the largest one is a film.")], say=True)
    done = said("done")
    turns, sound, took = voice(15)
    seconds = len(sound) / 16000
    check("the answer is read out, not much faster than it plays", done and turns == [True, False] and 2 < seconds < 8 and seconds - 0.8 < took + 0.1, f"{seconds:.1f} s in {took:.1f} s")
    check("it is sound, not silence", len(set(sound)) > 100)
    speak([claude.words("One. " + "This is a long answer that nobody wants to hear to its end. " * 6)], say=True)
    said("done")
    badge.wait("sound", timeout=10)
    badge.send(t="hush")
    turns, sound, _ = voice(5)
    check("and it ends when the badge says so", turns == [False] and len(sound) < 16000)
    speak([claude.words("This badge is slow to play what it gets. " * 3)], say=True)
    said("done")
    badge.wait("voice", timeout=10)
    badge.send(t="heard", n=0)
    turns, sound, _ = voice(3)
    check("it gets no more than it has room for", turns == [] and 11000 < len(sound) <= 12288, f"{len(sound)} samples")
    badge.send(t="heard", n=8000)
    turns, more, _ = voice(1)
    check("and more once it has played some", 7000 < len(more) <= 8480, f"{len(more)} samples")
    badge.send(t="hush")
    voice(3)
    speak([claude.words("Nobody hears this.")])
    said("done")
    check("without the wish there is no voice", voice(2)[0] == [])
    speak([claude.call("badge_settings", speak_answers=False)], [claude.words("I am quiet now.")])
    wish = badge.wait("ask")
    badge.send(t="ans", n=wish["n"], ok=True, err="")
    check("the assistant can turn it off", wish["a"] == "set" and wish["say"] == 0 and said("done"))
    test_reach()
    test_streaming(claude, badge, speak, said, voice)
    test_features(run, home, badge, speak, said)
    test_keeping(run, home, badge, speak, said)
    speak((401, {"type": "error", "error": {"type": "authentication_error", "message": "invalid x-api-key"}}))
    check("a refused key is told", said("key"))
    key.unlink()


def test_other_models(run: HubRun, home: Home, badge: Badge) -> None:
    speak, said, world, did = with_a_key(run, home, badge)
    chat, folder, made = FakeChat(), home.folder / ".config" / "keybox", home.folder / "made-too"
    before = (folder / "hub.json").read_text() if (folder / "hub.json").exists() else "{}"

    def use(provider: str, key: str) -> None:
        (folder / f"{provider}.key").write_text(key)
        (folder / "hub.json").write_text(json.dumps({**json.loads(before), "ai_provider": provider, "ai_base": chat.url}))

    def script(*answers) -> None:
        chat.script[:], chat.asked[:] = answers, []
        speak()

    use("deepseek", "good")
    touch = {"command": f"touch {made}", "purpose": "Makes a file", "then": ""}
    script({"content": "One moment", "calls": [("run_command", touch)]}, {"content": "<think>hm</think>The file is there."})
    done = said("done")
    check("another model does the work", done and done["text"] == "The file is there." and made.exists() and chat.asked[0]["model"] == "deepseek-flash" and chat.asked[0]["reasoning_effort"] == "low")
    last = chat.asked[-1]["messages"]
    check("its own message goes back to it whole", last[-2] == {"role": "assistant", "content": "One moment", "reasoning_content": "Let me see.", "tool_calls": [
        {"type": "function", "function": {"name": "run_command", "arguments": json.dumps(touch)}, "id": "run_command:0", "extra_content": {"mark": 0}}]} and last[-1]["role"] == "tool" and last[-1]["tool_call_id"] == "run_command:0")
    names = [one["function"]["name"] for one in chat.asked[0]["tools"]]
    check("it gets every tool once, and the hands", len(names) == len(set(names)) and {"run_command", "left_click", "screenshot"} <= set(names) and "web_search" not in names)

    world()
    script({"calls": [("screenshot", {})]}, {"calls": [("left_click", {"coordinate": [480, 270]}), ("type", {"text": "Hello"})]}, {"content": "Written."})
    done, last, steps = said("done"), chat.asked[-1]["messages"], [one["do"] for one in did()]
    check("it works on the screen", done and [one for one in steps if one in ("click", "type", "end")] == ["click", "type", "end"], str((done, steps)))
    check("and sees the picture after its steps", [one["role"] for one in last[-4:]] == ["assistant", "tool", "tool", "user"] and last[-1]["content"][0]["type"] == "image_url" and "Controls" in last[-2]["content"])
    script({"calls": [("left_click", {"coordinate": [0.5, 0.3]}), ("left_click", '{"coordinate": [480'), ("no_such_tool", {})]}, {"content": "Sorry."})
    said("done")
    told = [one["content"] for one in chat.asked[-1]["messages"][-3:]]
    check("a call that makes no sense presses nothing", not any(one["do"] == "click" for one in did()) and "whole numbers" in told[0] and "valid JSON" in told[1] and "no tool" in told[2], str(told))
    script({"calls": [("think_harder", {"then": ""})]}, {"content": "Thought."})
    said("done")
    check("with pictures it stays with the model that sees", chat.asked[-1]["model"] == "deepseek-flash" and chat.asked[-1]["reasoning_effort"] == "high")
    use("kimi", "good")
    script({"calls": [("think_harder", {"then": ""})]}, {"content": "Thought."})
    said("done")
    check("another provider begins anew, and has a stronger model", len(chat.asked[0]["messages"]) == 2 and chat.asked[-1]["model"] == "kimi-k3.1-pro" and "max_completion_tokens" in chat.asked[-1])
    script((429, json.dumps({"error": {"type": "exceeded_current_quota_error", "message": "Account balance is insufficient"}}).encode()))
    check("an empty account is told", said("credit"))
    script((503, b"{}"), {"content": "Here again."})
    done = said("done")
    check("a busy moment is tried once more", done and done["text"] == "Here again.")
    use("kimi", "wrong")
    script()
    check("a wrong key is told", said("key"))
    (folder / "hub.json").write_text(before)


def test_setup() -> None:
    import keybox_models
    folder, chat = Path(tempfile.mkdtemp(prefix="keybox-setup-test-")), FakeChat()
    config = folder / ".config" / "keybox"

    def keybox(*words: str, given: str) -> subprocess.CompletedProcess:
        code = (f"import sys, keybox_cli, keybox_models as m\nfrom dataclasses import replace\nm.PROVIDERS['kimi'] = replace(m.PROVIDERS['kimi'], bases=('{chat.url}/x', '{chat.url}'))\n"
                "keybox_cli.find_vid_port = lambda: None\nkeybox_cli.bridge_status = lambda: {}\nkeybox_cli.main()")
        return subprocess.run([sys.executable, "-c", code, *words], input=given, capture_output=True, text=True, cwd=HERE, timeout=40, env={**os.environ, "HOME": str(folder)})

    def settings() -> dict:
        return json.loads((config / "hub.json").read_text())

    wrong = keybox("ai", "kimi", given="bad\n")
    check("a key that does not work is not kept", wrong.returncode == 1 and not (config / "kimi.key").exists() and "bad" not in wrong.stdout, wrong.stdout + wrong.stderr)
    done = keybox("ai", "kimi", given="good key\n")
    check("one that works is, for its owner only", done.returncode == 0 and (config / "kimi.key").stat().st_mode & 0o777 == 0o600 and settings()["ai_provider"] == "kimi" and "good key" not in done.stdout, done.stdout + done.stderr)
    done = keybox("ai", "strong", given="")
    check("the strong model can be used always", settings().get("ai_model") == "kimi-k3.1-pro", done.stdout + done.stderr)
    done = keybox("ai", "other", given=f"{chat.url}\n\nmy-model\n")
    check("without a key a local one refuses like any other", done.returncode == 1 and settings()["ai_provider"] == "kimi")
    done = keybox("ai", "other", given=f"{chat.url}\ngood\nmy-model\n")
    check("a model of one's own", done.returncode == 0 and settings()["ai_model"] == "my-model" and settings()["ai_sees"] is False, done.stdout + done.stderr)
    check("no key goes out unencrypted", keybox("ai", "other", given="http://example.com/v1\n").returncode == 1)
    keybox("ai", "off", given="")
    check("off deletes the key", not (config / "other.key").exists() and (config / "kimi.key").exists())
    shutil.rmtree(config)
    all_steps = keybox("setup", given="2\ns\n2\ngood\n\nn\nn\n")
    check("the whole setup, in Chinese, without a badge", all_steps.returncode == 0 and "5/5" in all_steps.stdout and "好了" in all_steps.stdout and settings()["ai_provider"] == "kimi" and settings()["lang"] == "zh", all_steps.stdout + all_steps.stderr)
    shutil.rmtree(folder)
    words = {(401, "x"): "key", (400, "Please pass a valid API key"): "key", (402, "x"): "credit", (429, "You exceeded your current quota"): "credit", (429, "您的账户已欠费"): "credit",
             (429, "Rate limit reached"): "busy", (503, "x"): "busy", (404, "no such model"): "failed", (400, "context too long"): "failed"}
    lost = [one for one, problem in words.items() if keybox_models.problem_of(*one) != problem]
    check("what the services say when they refuse", not lost, str(lost))


def test_reach() -> None:
    """A page or a tool that is added to KeyBox has to be added for the assistant as well."""
    header = (HERE.parents[1] / "main/ui/ui_core.h").read_text()
    pages = {name: int(number) for name, number in re.findall(r"^    PG_(\w+) = (\d+),", header, re.M)}
    offered = {page[0] if isinstance(page, tuple) else page for page in keybox_assistant.PAGES.values()}
    lost = [name for name, number in pages.items() if name != "HOME" and number not in offered and name not in keybox_assistant.NOT_OFFERED]
    check("the assistant can open every page of the badge", len(pages) > 40 and not lost, ", ".join(lost))
    faces = re.search(r"enum \{ (FACE_.*?), FACE_KINDS", header)[1].split(", ")
    check("and knows the home pages", [one.split("_")[1][:4].lower() for one in faces] == ["agen", "toda", "pass", "inve", "mark", "mac"] and len(keybox_assistant.HOME_PAGES) == len(faces))
    names = [one["name"] for one in keybox_assistant.TOOLS if "input_schema" in one]
    strict = [one["input_schema"] for one in keybox_assistant.TOOLS if one.get("strict")]
    check("no more strict tools than the API takes", len(strict) <= keybox_assistant.MOST_STRICT and sum(len(one["properties"]) - len(one["required"]) for one in strict) <= keybox_assistant.MOST_OPTIONAL)
    lost = [name for name in names if not hasattr(keybox_assistant.Assistant, f"_{name}") or name not in (*keybox_assistant.STEPS, "run_command", "look_up")]
    check("every tool is there, and says what it does", not lost and set(keybox_assistant.LOOKS_UP) == set(next(one for one in keybox_assistant.TOOLS if one.get("name") == "look_up")["input_schema"]["properties"]["what"]["enum"]), ", ".join(lost))


def test_streaming(claude: FakeClaude, badge: Badge, speak, said, voice) -> None:
    check("the model gets its instructions while the owner speaks, once", claude.warmed == 1 and claude.asked[-1]["system"][0]["cache_control"]["ttl"] == "1h", str(claude.warmed))
    answer = "The sky is blue because air scatters blue light the most. At sunset the way through the air is longer. Then only red is left."
    claude.pause = 1.5
    speak([claude.words(answer)], part=True, say=True)
    first, seen, early = said("part"), [], b""
    while "done" not in seen and (message := badge.next(time.monotonic() + 10)):
        seen += [message["t"]] if message["t"] == "voice" else [message["how"]] if message.get("how") == "done" else []
        early += message["d"] if message["t"] == "sound" else b""
        done = message
    claude.pause = 0
    check("an answer shows while it is being written", first and answer.startswith(first["text"]) and len(first["text"]) < len(answer) and done and done["text"] == answer, str(first))
    check("and is read out before it is complete", seen == ["voice", "done"], str(seen))
    turns, sound, _ = voice(20)
    sound = early + sound
    check("every sentence once", turns == [False] and 4 < len(sound) / 16000 < 12, f"{len(sound) / 16000:.1f} s")
    speak([claude.words("An older badge waits for the whole answer, however long it may get.")])
    shown = badge.wait("said", lambda m: m.get("how") in ("part", "done"), timeout=15)
    check("an older badge gets only the whole", shown and shown["how"] == "done")
    speak([claude.call("look_up", what="day"), claude.call("look_up", what="mac_status")], [claude.words("Both.")], part=True)
    check("two things are looked up at the same time, and come back in order", said("done") and [("calendar" in str(one["content"]), "% busy" in str(one["content"])) for one in claude.asked[-1]["messages"][-1]["content"]] == [(True, False), (False, True)])


def test_keeping(run: HubRun, home: Home, badge: Badge, speak, said) -> None:
    """Memory, plans, and what need not be asked any more."""
    claude, config, web = run.claude, home.folder / ".config" / "keybox", home.folder / "web"
    web.mkdir()
    result = lambda: str(claude.asked[-1]["messages"][-1]["content"][0]["content"])
    speak([claude.call("remember", fact="Calls the lamp shop project “the shop”.")], [claude.words("Noted.")])
    check("a fact is remembered", said("done") and json.loads((config / "memory.json").read_text()) == ["Calls the lamp shop project “the shop”."])
    speak([claude.call("remember", fact="The password is hunter2")], [claude.words("No.")])
    check("but no password", said("done") and len(json.loads((config / "memory.json").read_text())) == 1)
    speak([claude.call("hub_settings", manner="like a pirate")], [claude.words("Arr.")])
    check("the manner of speaking", said("done") and json.loads((config / "hub.json").read_text())["manner"] == "like a pirate")

    push = claude.call("run_command", command=f"cd {web} && git push", purpose="Pushes")
    speak([claude.call("stop_asking", action="allow", command=f"cd {web} && git push")], [claude.words("Fine.")])
    may = said("may")
    check("a standing permission is confirmed once", may and "git push" in may["cmd"] and str(web) in may["cmd"])
    badge.send(t="may", n=may["n"], ok=True, shown=True)
    said("done")
    speak([push], [claude.words("It failed.")])
    done = badge.wait("said", lambda m: m.get("how") in ("may", "done"), timeout=15)
    check("then that command runs without a question", done and done["how"] == "done")
    for command, why in ((f"cd {web} && git push --force", "a forced push"), (f"cd {home.folder} && git push", "another folder"), (f"cd {web} && git push https://a.b/c", "another place")):
        speak([claude.call("run_command", command=command, purpose="Pushes")], [claude.words("No.")])
        may = said("may")
        check(f"{why} is still asked about", may and may["cmd"] == command)
        badge.send(t="may", n=may["n"], ok=False, shown=True)
        said("done")
    speak([claude.call("stop_asking", action="allow", command="rm -rf ~/x")], [claude.words("No.")])
    check("deleting cannot be allowed for good", said("done") and "always asked" in result())
    speak([claude.call("stop_asking", action="ask_again", number=1)], [claude.words("Taken back.")])
    check("and a permission can be taken back", said("done") and json.loads((config / "allowed.json").read_text()) == [])

    sign = web / "ready"
    speak([claude.call("watch_for", name="The film", command=f"ls {sign}", words="The film is ready.", every=1, hours=1)], [claude.words("I keep an eye on it.")])
    said("done")
    plans = json.loads((config / "later.json").read_text())
    check("a watch is kept", len(plans) == 1 and plans[0]["every"] == 20 and plans[0]["kind"] == "watch")
    speak([claude.call("watch_for", name="Bad", command="rm x", words="x", every=20, hours=1)], [claude.words("No.")])
    check("a watch only looks", said("done") and "more than look" in result())
    speak([claude.call("plans", cancel=plans[0]["id"])], [claude.words("Gone.")])
    check("and can be taken back", said("done") and json.loads((config / "later.json").read_text()) == [])



def test_later(run: HubRun, home: Home) -> None:
    """What was planned before the hub was started again."""
    claude, config, web = run.claude, home.folder / ".config" / "keybox", home.folder / "web"
    sign = web / "ready"
    run.stop()
    (config / "anthropic.key").write_text("sk-ant-test\n")
    (config / "memory.json").write_text('["Calls the lamp shop project the shop."]')
    (config / "hub.json").write_text(json.dumps({**json.loads((config / "hub.json").read_text()), "manner": "like a pirate"}))
    soon = {"repeat": "once", "command": "", "every": 0, "until": 0}
    later = [{**soon, "id": "a001", "kind": "remind", "name": "Rent", "words": "Pay the rent", "at": time.time() - 1, "repeat": "daily"}, {**soon, "id": "a002", "kind": "do", "name": "Morning", "words": "Tell me about my day", "at": time.time() - 1},
             {**soon, "id": "a003", "kind": "watch", "name": "Film", "words": "It is ready", "at": 0, "command": f"ls {sign}", "every": 1, "until": time.time() + 99, "give_up": "Not yet"},
             {**soon, "id": "a004", "kind": "do", "name": "Old", "words": "Too late", "at": time.time() - 9999}]
    (config / "later.json").write_text(json.dumps(later))
    asked = len(claude.asked)
    claude.script[:] = [[claude.call("run_command", command=f"rm {web}/x", purpose="Removes")], [claude.words("Two things today. " * 20)]]
    start = len(run.lines)
    run.start()
    until(lambda: len(claude.asked) >= asked + 2, 10)
    time.sleep(0.5)
    again = Badge(run.link)
    again.greet()
    told = [again.wait("event", timeout=5) for _ in range(2)]
    names = {one["name"]: one for one in told if one}
    check("what was due is told, also when the badge comes back later", set(names) == {"Rent", "Morning"} and all(one["note"] for one in told) and names["Rent"]["text"] == "Pay the rent" and "dry notification" in run.lines[start:], str(told))
    request = claude.asked[asked]
    check("alone it has no screen, and knows that nobody is there", "computer" not in json.dumps(request["tools"])[:200000].replace("computer to wake", "") and "Nobody can answer" in str(request["messages"][0]["content"]) and "lamp shop project" in str(request["messages"][0]["content"])
          and "like a pirate" in str(request["messages"][0]["content"]), str(request["messages"][0]["content"])[:600])
    check("what needs a yes is not done then", "did not allow" in str(claude.asked[asked + 1]["messages"][-1]["content"]))
    again.send(t="get", id=names["Morning"]["id"])
    whole = again.wait("agent", lambda m: m["id"] == names["Morning"]["id"], timeout=5)
    check("the whole text can be opened", whole and len(whole["text"]) > len(names["Morning"]["text"]) and whole["can"] == "r")
    sign.touch()
    done = again.wait("event", timeout=6)
    check("the watch tells when it has happened", done and done["name"] == "Film" and done["text"] == "It is ready")
    time.sleep(0.5)
    left = json.loads((config / "later.json").read_text())
    check("only what repeats is left, for tomorrow", [one["id"] for one in left] == ["a001"] and 22 * 3600 < left[0]["at"] - time.time() < 26 * 3600, str(left))
    again.close()


def test_orders() -> None:
    from keybox_instant import order
    from keybox_later import next_time, parse_time
    wanted = {"倒计时五分钟": ("start_timer", "seconds", 300), "帮我设一个一个半小时的计时器。": ("start_timer", "seconds", 5400), "Set a timer for twenty five minutes, please.": ("start_timer", "seconds", 1500), "下一首": ("mac_control", "action", "next"),
              "Lock my Mac": ("mac_control", "action", "lock"), "打开手电筒": ("open_badge_page", "page", "torch"), "Show me the markets": ("open_badge_page", "page", "markets")}
    wrong = [said for said, (name, field, value) in wanted.items() if not (found := order(said)) or found[0] != name or found[1][field] != value]
    check("short orders need no model", not wrong and "volume 30" in order("把音量调到三十")[1]["command"], str(wrong))
    wrong = [said for said in ("五分钟后提醒我关火", "下一首是什么歌", "打开 GitHub", "锁门", "音量太大了怎么办", "set a timer for the eggs", "倒计时五分钟然后锁屏", "open the door", "设一个五分钟的闹钟叫我起床") if order(said)]
    check("everything else goes to the model", not wrong, str(wrong))
    now = time.mktime((2027, 1, 1, 9, 0, 0, 0, 0, -1))          # a Friday
    day = lambda when: time.strftime("%a %H:%M", time.localtime(when))
    plan = {"at": time.mktime((2027, 1, 1, 8, 0, 0, 0, 0, -1))}
    check("times to come", [day(parse_time(one, now)) for one in ("08:00", "9:30", "2027-01-04 07:15")] == ["Sat 08:00", "Fri 09:30", "Mon 07:15"] and not any(parse_time(one, now) for one in ("2026-01-01 08:00", "25:00", "soon", "")))
    check("and the next ones", [day(next_time({**plan, "repeat": one}, now)) for one in ("daily", "weekdays", "weekly")] == ["Sat 08:00", "Mon 08:00", "Fri 08:00"] and next_time({**plan, "repeat": "once"}, now) is None)


def test_features(run: HubRun, home: Home, badge: Badge, speak, said) -> None:
    claude, config = run.claude, home.folder / ".config" / "keybox"
    state = {"bat": 87, "chg": 0, "left": 605, "temp": 31, "rssi": -52, "up": 7300, "alarm": 7 * 60 + 30 | 2 << 11 | 1 << 13, "due": 3600, "timer": 0, "bl": 80, "vol": 60, "say": 1, "alerts": 0,
             "dim": 0, "hide": 0, "home": 0x421, "ble": 0, "fw": "3.7.0", "name": "Sam", "line": "Makes things", "link": ""}

    def use(*calls: dict, badge_says=state) -> list[str]:
        """What the tools told Claude. The badge answers what it is asked on the way, and `asked` keeps that."""
        speak(list(calls), [claude.words("Told.")])
        asked.clear()
        end = time.monotonic() + 15
        while (message := badge.next(end)) and message.get("how") != "done":
            if message["t"] == "ask":
                asked.append(message)
                badge.send(t="ans", n=message["n"], ok=badge_says is not None, err="" if badge_says else "unknown", l=badge_says if message["a"] == "state" and badge_says else [])
        return [one["content"] if isinstance(one["content"], str) else one["content"][0]["text"] for one in claude.asked[-1]["messages"][-1]["content"]]

    asked: list[dict] = []
    told = use(claude.call("look_up", what="holdings"))[0]
    check("holdings without a key: how to turn them on", "--t212-key" in told)
    (config / "trading212.json").write_text('{"key": "id", "secret": "word"}')
    before = len(run.market.asked)
    told = use(claude.call("look_up", what="holdings"))[0]
    check("the assistant reads the holdings", all(part in told for part in ("8 holdings", "£1,234.50", "-£20.00", "Thing 7 (T7)", "1.5 shares worth £117.00", "bought at $100.00", "+9.35% since bought")), told[:300])
    check("and tells nobody else what is held", not any("Thing" in path or "chart" in path for path in run.market.asked[before:]))
    told = use(claude.call("look_up", what="holdings"), badge_says={**state, "hide": 1})[0]
    check("covered amounts stay covered", "+9.35%" in told and "covered" in told and "£" not in told and "shares" not in told, told[:300])
    told = use(claude.call("stock_price", name="Tesla", symbol="TSLA"), claude.call("stock_price", name="Tesla", symbol="TESLA"), claude.call("stock_price", name="Thing 3", symbol="T3"))
    check("the price of a company, also by its name alone", all("$250.00" in one and "+25.00%" in one for one in told[:2]) and "owner holds" not in told[0], told[0])
    check("and what the owner has of it", "holds it at Trading 212: Thing 3 (T3)" in told[2], told[2])
    told = use(claude.call("look_up", what="markets"))[0]
    check("the followed markets", "Gold (GC=F): 101.50, +1.50%" in told, told[:200])
    (config / "trading212.json").unlink()
    told = use(claude.call("look_up", what="badge"))[0]
    check("the state of the badge", all(part in told for part in ("Battery 87%, about 10 h 5 min", "07:30, weekdays, on, rings in 1 h 0 min", "agents, today, investments", "Name card: Sam", "gold")), told)
    told = use(claude.call("look_up", what="badge"), badge_says=None)[0]
    check("an older badge is told apart", "keybox install" in told)
    told = use(claude.call("look_up", what="day"), claude.call("look_up", what="mac_status"), claude.call("look_up", what="guide"))
    check("the day, the Mac and the guide", "calendar is off" in told[0] and "% busy" in told[1] and "Guard dog" in told[2] and "esptool" not in told[2], str([one[:80] for one in told]))
    use(claude.call("badge_settings", home_pages=["investments", "agents"], hide_amounts=True))
    check("home pages and covered amounts", (asked[-1]["a"], asked[-1]["home"], asked[-1]["hide"]) == ("set", 0x14, 1), str(asked[-1]))
    use(claude.call("name_card", part="line", words="Out to lunch"))
    check("the name card", (asked[-1]["a"], asked[-1]["k"], asked[-1]["s"]) == ("card", "line", "Out to lunch"))
    use(claude.call("save_shortcut", name="Picture", does="cmd+shift+4"))
    check("a new shortcut", (asked[-1]["a"], asked[-1]["spec"], asked[-1]["s"]) == ("add", "Picture", "cmd+shift+4"))
    speak([claude.call("hub_settings", follow="Oil", unfollow="us100, btc, us500, eurusd")], [claude.words("Done.")])
    said("done")
    check("the watchlist", json.loads((config / "hub.json").read_text())["watch"] == ["gold", "oil"])
    speak([claude.call("hub_settings", voice_speed="faster")], [claude.words("Done.")])
    said("done")
    check("the voice speaks faster", json.loads((config / "hub.json").read_text())["voice_speed"] == 1.15)
    speak([claude.call("agent_session", id=home.key(2)[-8:], action="stop")], [claude.words("No.")])
    said("done")
    check("a session of the owner's own is not stopped", "start_coding" in str(claude.asked[-1]["messages"][-1]["content"]))
    speak([claude.call("open_badge_page", page="start_guard_dog")])
    go = said("go")
    check("the guard dog starts", go and (go["page"], go["p"]) == (62, 3))


class Hook:
    """Claude Code, as far as keybox_hook.py can tell."""

    def __init__(self, home: Home, n: int, event: str = "PermissionRequest", **given) -> None:
        self.proc = subprocess.Popen([sys.executable, "-IS", str(HERE / "keybox_hook.py"), *(["stop"] if event == "Stop" else [])], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={"HOME": str(home.folder)})
        self.proc.stdin.write(json.dumps({"session_id": home.key(n), "hook_event_name": event, **given}, indent=1).encode())
        self.proc.stdin.close()
        self.proc.stdin = None

    def ends(self, timeout: float = 6) -> tuple[int, str, str] | None:
        try:
            out, err = self.proc.communicate(timeout=timeout)
            return self.proc.returncode, out.decode(), err.decode()
        except subprocess.TimeoutExpired:
            return None

    def decision(self) -> dict:
        ended = self.ends()
        return json.loads(ended[1])["hookSpecificOutput"]["decision"] if ended and ended[1] else {}


def test_replies(run: HubRun, home: Home, badge: Badge) -> None:
    key = home.key(2)[-8:]
    nothing = (0, "", "")

    def work() -> None:
        home.write(2, home.asks("Go on"))
        home.session(2, "busy")
        badge.wait("agents", lambda m: ("Paint the door", "work") in names(m))

    def asks(tool: str, **given) -> tuple[Hook, dict]:
        home.session(2, "waiting")
        hook = Hook(home, 2, tool_name=tool, tool_input=given)
        badge.wait("event")
        badge.send(t="get", id=key)
        return hook, badge.wait("agent", lambda m: m.get("n")) or {}

    began = time.monotonic()
    check("`claude -p` never waits for the badge", Hook(home, 13, "Stop").ends(3) == nothing, f"{time.monotonic() - began:.2f} s")

    work()
    home.session(2, "waiting")
    hook = Hook(home, 2, tool_name="Bash", tool_input={"command": "git push\n# done", "description": "Publish it"})
    event = badge.wait("event")
    check("a command that waits for a yes is announced", event and event["st"] == "ask" and "git push" in event["text"], str(event))
    badge.send(t="get", id=key)
    shown = badge.wait("agent", lambda m: m.get("n"))
    check("all of the command is shown", shown and (shown["k"], shown["ask"], shown["text"]) == ("may", "Publish it", "git push\n# done"), str(shown))
    badge.send(t="reply", n=shown["n"] + 1000, i=1)
    did = badge.wait("did")
    check("an answer to another question does nothing", did and not did["ok"] and hook.proc.poll() is None)
    badge.send(t="reply", n=shown["n"], i=1)
    check("yes", hook.decision() == {"behavior": "allow"})
    check("the badge hears that it worked", badge.wait("did")["ok"])
    badge.send(t="reply", n=shown["n"], i=1)
    check("the same answer again is too late", badge.wait("did")["ok"] is False)

    time.sleep(1.2)
    home.session(2, "waiting")
    hook = Hook(home, 2, tool_name="Bash", tool_input={"command": "rm -r old"})
    event = badge.wait("event")
    check("the next command is announced too, however quickly it comes", event and event["text"].endswith("rm -r old") and event["secs"] < 3600, str(event))
    badge.send(t="get", id=key)
    shown = badge.wait("agent", lambda m: m.get("n"))
    badge.send(t="reply", n=shown["n"], i=0)
    check("no", hook.decision().get("behavior") == "deny")

    for name, command in (("a long command", "echo " + "x" * 700), ("a command with a hidden character", "echo a\u202eb"), ("a command that grows in a message", '"' * 590)):
        work()
        hook, shown = asks("Bash", command=command)
        badge.send(t="reply", n=shown["n"], i=1)
        did = badge.wait("did")
        check(f"{name} cannot be allowed from the badge", shown["k"] == "say" and shown["long"] and not did["ok"] and hook.proc.poll() is None)
        home.session(2, "busy")
        check("answered in the terminal, so the hook ends", hook.ends() == nothing)

    work()
    questions = [{"question": "Which blue?", "options": [{"label": "Dark"}, {"label": "Light"}]}, {"question": "How many coats?", "options": [{"label": "1"}, {"label": "2"}]}]
    hook, shown = asks("AskUserQuestion", questions=questions)
    check("a question with its options", (shown["k"], shown["text"], shown["o"]) == ("pick", "Which blue?", ["Dark", "Light"]), str(shown))
    badge.send(t="reply", n=shown["n"], i=1)
    second = badge.wait("agent", lambda m: m.get("n"))
    check("then the next one", second["text"] == "How many coats?" and second["n"] != shown["n"] and hook.proc.poll() is None)
    badge.send(t="reply", n=second["n"], i=0)
    answer = hook.decision()
    check("both answers arrive", answer.get("updatedInput") == {"questions": questions, "answers": {"Which blue?": "Light", "How many coats?": "1"}}, str(answer))

    def speaks(number: int) -> dict | None:
        badge.send(t="rec", on=True, to="reply", n=number)
        badge.speak(audio)
        badge.send(t="rec", on=False)
        return badge.wait("said", timeout=40)

    audio = spoken(home.folder, "Samantha", "Use the dark blue and paint the window as well.")
    work()
    home.write(2, home.says("Done. Shall I go on?"))
    home.session(2, "idle")
    older = Hook(home, 2, "Stop")
    time.sleep(0.5)
    hook = Hook(home, 2, "Stop")
    check("a newer turn lets go of the older one", older.ends() == nothing)
    badge.send(t="get", id=key)
    shown = badge.wait("agent", lambda m: m.get("n"))
    said = speaks(shown["n"])
    check("spoken words come back before they are sent", said and said["how"] == "check" and "dark blue" in said["text"].lower() and hook.proc.poll() is None, str(said))
    badge.send(t="reply", n=shown["n"])
    sent = badge.wait("said")
    code, out, err = hook.ends() or (0, "", "")
    check("then they wake the session", sent["how"] == "sent" and code == 2 and not out and said["text"] in err, err)
    badge.send(t="reply", n=shown["n"])
    check("and are sent once", badge.wait("said")["how"] == "gone")

    work()
    home.write(2, home.says("Done. Shall I go on?"))
    home.session(2, "idle")
    hook = Hook(home, 2, "Stop")
    badge.send(t="get", id=key)
    shown = badge.wait("agent", lambda m: m.get("n") and m["st"] == "ask")
    badge.wait("did", timeout=0.3)
    badge.send(t="reply", n=shown["n"], s="可以，就这么做。")
    did = badge.wait("did")
    code, _, err = hook.ends() or (0, "", "")
    check("words chosen on the badge arrive at once", did and did["ok"] and code == 2 and "可以，就这么做。" in err, err)
    badge.send(t="reply", n=shown["n"], s="Go on.")
    check("and only once", badge.wait("did")["ok"] is False)

    program = home.folder / ".local/bin/claude"
    program.parent.mkdir(parents=True, exist_ok=True)
    program.write_text(f'#!/bin/sh\nprintf "%s\\n" "$@" > "{home.folder}/claude.txt"\n')
    program.chmod(0o755)
    badge.send(t="act", id=key, a="stop")
    check("only a job in the background can be stopped", badge.wait("did")["ok"] is False and not (home.folder / "claude.txt").exists())
    home.session(30, "busy", name="Night shift", kind="bg")
    badge.wait("agents", lambda m: ("Night shift", "work") in names(m))
    badge.send(t="act", id=home.key(30)[-8:], a="stop")
    check("and is, by its id", badge.wait("did", timeout=12)["ok"] and (home.folder / "claude.txt").read_text().split() == ["stop", home.key(30)[:8]])
    (home.sessions / "30.json").unlink()
    program.unlink()
    badge.send(t="get", id=key)
    can = badge.wait("agent", lambda m: m["id"] == key)["can"]
    badge.send(t="act", id=key, a="show")
    check("its window comes up when it has one", badge.wait("did")["ok"] == ("w" in can), can)
    badge.send(t="act", id=key, a="read")
    did, on, off = badge.wait("did"), badge.wait("voice", lambda m: m.get("on"), timeout=20), None
    badge.send(t="hush")
    off = badge.wait("voice", lambda m: m.get("on") is False, timeout=10)
    check("its words are read out, until the badge has enough", did and did["ok"] and on and off)

    tool = home.folder / ".local/bin/codex"
    tool.parent.mkdir(parents=True, exist_ok=True)
    tool.write_text(f'#!/bin/sh\nprintf "%s\\n" "$@" > "{home.folder}/codex.txt"\n')
    tool.chmod(0o755)
    badge.send(t="get", id=home.key(7)[-8:])
    shown = badge.wait("agent", lambda m: m.get("n") and m["id"] == home.key(7)[-8:])
    said = speaks(shown["n"])
    badge.send(t="reply", n=shown["n"])
    until(lambda: (home.folder / "codex.txt").exists())
    home.rollout(7, {"type": "task_started", "started_at": int(time.time())})
    sent = badge.wait("said", timeout=12)
    check("Codex gets them through its queue", sent["how"] == "sent" and (home.folder / "codex.txt").read_text().splitlines() == ["queue", "--thread", home.key(7), f"--message={said['text']}"], str(sent))


def test_settings() -> None:
    with tempfile.TemporaryDirectory() as folder:
        home = Path(folder)
        real = home / "dotfiles.json"
        (home / ".claude").mkdir()
        (home / ".claude/settings.json").symlink_to(real)
        mine = {"model": "大", "hooks": {"Stop": [{"hooks": [{"type": "command", "command": "say done"}]}]}, "theme": "dark"}
        before = json.dumps(mine, indent=4, ensure_ascii=False) + "\n"
        real.write_text(before)

        def switch(to: str) -> str:
            return subprocess.run([sys.executable, str(HERE / "keybox_cli.py"), "agents", to], env={**os.environ, "HOME": folder}, capture_output=True, text=True).stdout

        switch("on")
        once = real.read_text()
        now = json.loads(once)
        check("agents on: adds two hooks and keeps the rest", now["model"] == "大" and now["hooks"]["Stop"][0] == mine["hooks"]["Stop"][0] and len(now["hooks"]["Stop"]) == 2 and len(now["hooks"]["PermissionRequest"]) == 1)
        switch("on")
        check("agents on, twice: the same", real.read_text() == once)
        hook = now["hooks"]["Stop"][1]["hooks"][0]
        ended = subprocess.run([hook["command"], *hook["args"]], input=b"{}", env={"HOME": folder}, capture_output=True, timeout=10)
        gone = subprocess.run([hook["command"], *hook["args"][:3], "/nowhere/keybox_hook.py", "stop"], input=b"{}", capture_output=True, timeout=10)
        check("no hub, or KeyBox deleted: the hook ends without a word", all((one.returncode, one.stdout, one.stderr) == (0, b"", b"") for one in (ended, gone)))
        switch("off")
        check("agents off: the file is as it was", real.read_text() == before and (home / ".claude/settings.json").is_symlink())
        real.write_text("{ not json")
        switch("on")
        check("a file that cannot be read is left alone", real.read_text() == "{ not json")


def test_ssh(run: HubRun, home: Home, badge: Badge) -> None:
    """The real sshd and ssh of this Mac, on a port of their own, with a key that only this badge has."""
    folder = home.folder / "sshd"
    folder.mkdir(mode=0o700)
    own = ec.generate_private_key(ec.SECP256R1())
    point = own.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    agent = home.folder / ".config/keybox/ssh.sock"
    env = {**os.environ, "SSH_AUTH_SOCK": str(agent)}

    def quiet(*args, **more):
        return subprocess.run(args, capture_output=True, text=True, timeout=20, env=env, **more)

    check("no key in the badge: none is offered", quiet("ssh-add", "-l").returncode != 0)
    badge.send(t="key", n=1, d=base64.b64encode(point).decode())
    check("the badge's key is offered", until(lambda: "KeyBox (ECDSA)" in quiet("ssh-add", "-l").stdout))
    check("only its owner can reach the agent", agent.stat().st_mode & 0o777 == 0o600)
    quiet("ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(folder / "host"))
    public = (home.folder / ".config/keybox/ssh.pub").read_text()
    (folder / "allowed").write_text(public)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    (folder / "config").write_text(f"Port {port}\nListenAddress 127.0.0.1\nHostKey {folder}/host\nAuthorizedKeysFile {folder}/allowed\nStrictModes no\n"
                                   f"PidFile none\nUsePAM no\nPasswordAuthentication no\nKbdInteractiveAuthentication no\nForceCommand /bin/echo inside\n")
    server = subprocess.Popen(["/usr/sbin/sshd", "-D", "-e", "-f", str(folder / "config")], stderr=subprocess.DEVNULL)
    known = home.folder / ".ssh"
    known.mkdir(exist_ok=True)
    kind, key = (folder / "host.pub").read_text().split()[:2]
    (known / "known_hosts").write_text(f"[127.0.0.1]:{port},lamp.example {kind} {key}\n")
    login = ["ssh", "-F", "none", "-o", f"UserKnownHostsFile={known}/known_hosts", "-o", f"IdentityAgent={agent}", "-o", "IdentityFile=none", "-o", "BatchMode=yes", "-p", str(port), "127.0.0.1"]

    def start(*args) -> subprocess.Popen:
        return subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)

    def signed(asks: dict) -> str:
        r, s = utils.decode_dss_signature(own.sign(base64.b64decode(asks["d"]), ec.ECDSA(hashes.SHA256())))
        return base64.b64encode(r.to_bytes(32, "big") + s.to_bytes(32, "big")).decode()

    try:
        until(lambda: socket.socket().connect_ex(("127.0.0.1", port)) == 0)
        for _ in range(6):                          # a number that starts with a high bit is written differently
            session = start(*login)
            asks = badge.wait("sign")
            if not asks:
                break
            badge.send(t="sig", n=asks["n"], s=signed(asks))
            session.wait(10)
        words = session.stdout.read()
        check("the real ssh logs in with it", asks and "inside" in words, words[:200])
        check("and the badge is told where, and by what", asks and asks["host"] == f"[127.0.0.1]:{port}" and asks["by"].startswith("ssh"), str({**(asks or {}), "d": ""}))
        session = start(*login)
        asks = badge.wait("sign")
        badge.send(t="sig", n=asks["n"], err="no")
        check("no on the badge: no login", session.wait(10) != 0)
        session = start(*login)
        asks = badge.wait("sign")
        session.kill()
        session.wait()
        check("ssh was stopped: the question goes away", badge.wait("sign", lambda m: m.get("off")) == {"t": "sign", "n": asks["n"], "off": True})
        note = folder / "note"
        note.write_text("words\n")
        (folder / "own.pub").write_text(public)
        signing = start("ssh-keygen", "-Y", "sign", "-n", "file", "-f", str(folder / "own.pub"), str(note))
        asks = badge.wait("sign")
        badge.send(t="sig", n=asks["n"], s=signed(asks))
        signing.wait(10)
        (folder / "signers").write_text("me " + public)
        good = quiet("ssh-keygen", "-Y", "verify", "-f", str(folder / "signers"), "-I", "me", "-n", "file", "-s", str(note) + ".sig", input="words\n")
        check("it signs files, and ssh-keygen agrees", good.returncode == 0, good.stderr + good.stdout)
    finally:
        server.terminate()
        server.wait()
    badge.send(t="key", n=0, d="")
    check("deleted on the badge: not offered any more", until(lambda: quiet("ssh-add", "-l").returncode != 0))
    badge.send(t="guard", k="move")
    check("the guard dog tells the Mac", until(lambda: any("Guard dog: something moves" in line for line in run.lines)))


def test_ssh_config() -> None:
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / ".ssh/config"
        path.parent.mkdir()
        before = "ServerAliveInterval 30\n\nHost lamp\n    User me\n"
        path.write_text(before)

        def switch(*to: str) -> str:
            return subprocess.run([sys.executable, str(HERE / "keybox_cli.py"), "ssh", *to], env={**os.environ, "HOME": folder}, capture_output=True, text=True).stdout

        def option(host: str, name: str) -> str:
            out = subprocess.run(["ssh", "-F", str(path), "-G", host], capture_output=True, text=True).stdout
            return next((line.split(" ", 1)[1] for line in out.splitlines() if line.startswith(name + " ")), "")

        switch("on", "github.com")
        once = path.read_text()
        check("ssh on: this host asks the badge, the other options stay", "keybox/ssh.sock" in option("github.com", "identityagent") and not option("lamp", "identityagent") and
              option("lamp", "user") == "me" and option("lamp", "serveraliveinterval") == "30")
        switch("on", "github.com")
        check("ssh on, twice: the same", path.read_text() == once)
        switch("off")
        check("ssh off: the file is as it was", path.read_text() == before)


def test_keys(run: HubRun, badge: Badge) -> None:
    start = len(run.lines)
    badge.send(t="hid", l=["K 2 4", "K 0 0", "C 233", "M 0 3 0 0", "T aGk=", "K 2 4; rm", "Q", 7])
    done = until(lambda: len(run.dry(start)) >= 4 and run.dry(start))
    time.sleep(0.3)
    kinds = [line.split()[0] for line in run.dry(start)]
    check("keystrokes over Wi-Fi, in order, and only valid lines", done and kinds == ["key", "key", "media", "mouse"], str(kinds))
    start = len(run.lines)
    badge.send(t="hid", l=["C 233"] * 30)
    time.sleep(0.5)
    check("at most 24 lines of one message count", len(run.dry(start)) == 24)
    badge.send(t="do", a="vol_up")
    check("do", badge.wait("did") == {"t": "did", "a": "vol_up", "ok": True})
    badge.send(t="do", a="open_the_door")
    check("an unknown action is refused", badge.wait("did") == {"t": "did", "a": "open_the_door", "ok": False})
    start = len(run.lines)
    badge.send(t="hid", l=["K 0 4"])
    until(lambda: run.dry(start))
    badge.close()
    check("a key that is down when the link breaks comes up", until(lambda: any(" up " in line for line in run.dry(start))))


def test_tools(run: HubRun, badge: Badge) -> None:
    badge.send(t="tool", a="speed")
    live = badge.wait("speed", lambda m: m["st"] == "run" and m["up"])
    check("a speed test shows live numbers", live and live["down"] > live["up"] > 0, str(live))
    done = badge.wait("speed", lambda m: m["st"] == "done")
    check("and its result", done and (done["down"], done["up"], done["ms"]) == (290.822, 159.431, 12), str(done))
    badge.send(t="tool", a="speed")
    badge.wait("speed", lambda m: m["st"] == "run" and m["down"])
    badge.send(t="tool", a="stop")
    badge.send(t="tool", a="speed")
    check("stopped and started again at once", badge.wait("speed", lambda m: m["st"] == "run" and not m["down"]) and
          badge.wait("speed", lambda m: m["st"] == "done"))
    badge.send(t="tool", a="stats")
    stats = badge.wait("stats")
    check("how busy the Mac is", stats and 0 <= stats["cpu"] <= 100 and 0 < stats["mem"] <= 100 and stats["disk"] > 0 and stats["top"])
    badge.send(t="tool", a="clip")
    check("the clipboard answers", "ok" in (badge.wait("clip") or {}))
    check("what is copied", keybox_tools.clip_message(" https://a.b ", False) == {"t": "clip", "ok": True, "text": "https://a.b"} and
          [keybox_tools.clip_message(*given).get("err") for given in (("x", True), (" ", False), ("字" * 111, False))] == ["hidden", "empty", "long"])


class FakeMarket:
    """Trading 212 and the quotes. `broken`: the status it answers with."""

    def __init__(self) -> None:
        self.broken, self.price, self.asked, self.logins = 0, 110.0, [], set()
        market = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self) -> None:
                market.asked.append(self.path)
                at = int(time.time()) - 600
                held = [{"instrument": {"ticker": f"T{i}", "name": f"Thing {i}", "currency": "USD"}, "quantity": 1.5, "currentPrice": market.price, "averagePricePaid": 100.0,
                         "walletImpact": {"currency": "GBP", "totalCost": 100.0 + i, "currentValue": 110.0 + i, "unrealizedProfitLoss": 10.0}} for i in range(8)]
                answers = {"/api/v0/equity/positions": held, "/api/v0/equity/account/summary": {"currency": "GBP", "totalValue": 1234.5, "investments": {"totalCost": 200, "unrealizedProfitLoss": -20}}}
                asks = urllib.parse.unquote(self.path)
                if "/chart/" in asks or "/search" in asks:
                    meta = {"symbol": "TSLA", "longName": "Tesla, Inc.", "currency": "USD", "regularMarketPrice": 250.0, "previousClose": 200.0, "regularMarketDayLow": 199.0, "regularMarketDayHigh": 251.0}
                    answers[self.path] = {"quotes": [{"symbol": "TSLA", "quoteType": "EQUITY"}]} if "/search" in asks else {"chart": {"result": [{"meta": meta}]}}
                    self.send_response(200 if "/search" in asks or "/TSLA?" in asks else 404)
                    self.end_headers()
                    self.wfile.write(json.dumps(answers[self.path]).encode())
                    return
                if self.path in answers:
                    market.logins.add(self.headers.get("Authorization"))
                body = json.dumps(answers.get(self.path, {"GC=F": {"previousClose": 100, "fulldayPrice": 101.5, "timestamp": [at, at + 300, at + 600], "close": [100, None, 101.5]},
                                                          "CL=F": {"previousClose": 80, "fulldayPrice": 76, "timestamp": [], "close": None}})).encode()
                self.send_response(market.broken or 200)
                if market.broken == 302:
                    self.send_header("Location", "/elsewhere")
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *_) -> None:
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()


def test_markets(run: HubRun, home: Home, badge: Badge) -> None:
    market, config = run.market, home.folder / ".config" / "keybox"

    def ask(tab: int, key: int = 0, part: int = 0) -> dict:
        badge.kept.clear()
        badge.send(t="mkt", tab=tab, k=key, l="en")
        return badge.wait("mkt", lambda m: m["tab"] == tab and m["i"] == part) or {}

    check("holdings: no key", ask(0)["st"] == "key" and not market.logins)
    (config / "trading212.json").write_text('{"key": "id", "secret": "word"}')
    first = ask(0)
    check("holdings: total, gain and rows", (first["sum"], first["g"], first["c"], first["n"]) == ("£1,234.50", "-£20.00", -10.0, 8) and
          first["r"][0] | {"k": 0} == {"k": 0, "n": "Thing 7", "s": "1.5", "p": "$110.00", "c": 9.35}, str(first)[:300])
    check("the login", market.logins == {"Basic " + base64.b64encode(b"id:word").decode()})
    check("more rows than one message holds", len(ask(0, part=6).get("r", [])) == 2)
    market.price = 120.0
    time.sleep(1.9)
    ask(0, first["r"][0]["k"])
    one = badge.wait("mkt1") or {}
    check("one holding", (one.get("p"), one.get("g"), one.get("f")) == ("$120.00", "+£10.00", ["1.5", "£117.00", "$100.00"]), str(one)[:300])
    market.broken = 302
    time.sleep(1.9)
    old = ask(0)
    check("no answer: the last prices and their time", old["st"] == "net" and old["has"] and old.get("at") and "/elsewhere" not in market.asked, str(old)[:200])
    market.broken = 0
    rows = ask(1)["r"]
    check("the watchlist", [(row["n"], row["p"], row["c"], row["s"]) for row in rows] == [("Gold", "101.50", 1.5, "late"), ("Oil", "76.00", -5.0, "late")], str(rows))
    ask(1, rows[0]["k"])
    gold = badge.wait("mkt1") or {}
    check("one market", gold.get("f") == ["100.00", "101.50", "100.00"] and len(base64.b64decode(gold["l"])) == 96 and gold["m"] == 0, str(gold)[:300])
    check("nobody else learns what is held", not any("T1" in path or "Thing" in path for path in market.asked))
    (config / "trading212.json").write_text('{"key": "id", "secret": "other"}')
    market.broken = 401
    check("a refused key", ask(0)["st"] == "refused")
    market.broken = 0
    (config / "trading212.json").unlink()


def test_reconnect(run: HubRun) -> None:
    badges = []
    for _ in range(4):
        badges.append(Badge(run.link))
        kinds = [m["t"] for m in badges[-1].greet()]
    check("four quick connections, the last one is served", kinds == ["hello", "agents", "today"] and all(is_closed(one) for one in badges[:-1]))
    badges[-1].send(t="do", a="mute")
    check("the last one goes on", badges[-1].wait("did"))
    check("no event is told twice", not any(m["t"] == "event" for one in badges for m in one.kept))
    badges[-1].close()


def test_usb(run: HubRun, usb: UsbBadge, path: Path) -> UsbBadge:
    check("USB: greeted, and pinged", usb.wait("hello") and usb.wait("agents") and until(lambda: any(m["cmd"] == "bridge_ping" and m["id"] == -1 for m in usb.got)))
    start = len(usb.got)
    usb.write('I (123) app: log line')
    usb.write('KBHUB {"t":"hello","fw":"2.0.0","lang":"zh"}')
    check("USB: the badge's hello brings everything again", usb.wait("agents", start) and usb.wait("today", start))
    check("USB: other commands still work", run.ask("/api/cmd", {"command": {"cmd": "status"}}).get("fw") == "2.0.0")
    start, seen = len(run.lines), len(usb.got)
    usb.write("KBHID K 0 4")
    usb.write("KBHID K 0 0")
    usb.write('KBHUB {"t":"rec","on":true,"to":"type"}')
    for _ in range(30):
        usb.write("KBMIC " + base64.b64encode(b"\xff" * 640).decode())
    usb.write('KBHUB {"t":"rec","on":false}')
    said = usb.wait("said", seen)
    until(lambda: len(run.dry(start)) >= 2)
    check("USB: keys and audio", said and said["err"] == "silence" and [line.split()[0] for line in run.dry(start)] == ["key", "key"])
    status = run.ask("/status")
    check("status for the command line", status["serial_connected"] and status["hub"]["usb_link"] and status["hub"]["can_type"])
    usb.unplug()
    check("USB: unplugged", until(lambda: not run.ask("/status")["serial_connected"]))
    again = UsbBadge(path)
    check("USB: plugged in again", again.wait("hello") and again.wait("agents"))
    return again


def test_command_line() -> None:
    cli = [sys.executable, str(HERE / "keybox_cli.py")]
    printed = subprocess.run([*cli, "hub-install", "--dry-run"], capture_output=True).stdout
    check("the plist of hub-install is valid", subprocess.run(["plutil", "-lint", "-s", "-"], input=printed).returncode == 0 and b"uk.keybox.hub" in printed)
    long = subprocess.run([*cli, "pass", "--name", "名" * 14], capture_output=True, text=True)
    check("pass: too long a name is refused", long.returncode == 1 and "42 bytes, at most 40" in long.stderr)


def main() -> None:
    if "--vector" in sys.argv:
        show_vector()
        return
    parts = sys.argv[1:] or ["speech", "replies", "ssh", "assistant", "models", "rest"]        # each can run in its own process, at the same time
    began = time.monotonic()
    folder = Path(tempfile.mkdtemp(prefix="keybox-hub-test-"))
    home = Home(folder)
    now = time.time()
    home.write(1, home.asks("Fix it"), home.says("There are two ways.\n\nWhich one do you want?\n1. A new bulb\n2. A new lamp"), at=now - 300)
    home.session(1, "idle", name="Fix the lamp")
    home.write(2, home.asks("Paint the door blue"), at=now - 90)
    home.session(2, "busy", name="**Paint** the\ndoor", changed=now - 90)
    home.write(3, home.asks("Hello"), home.says("All done."), at=now - 600)
    home.session(3, "idle")
    home.write(4, home.asks("Hello"), home.says("All done."), at=now - 7200)
    home.session(4, "idle", name="Old one")
    home.write(5, home.asks("Go on"), {"type": "assistant", "isApiErrorMessage": True, "error": "rate_limit", "quotaLimits": {"resetsAt": int(now) + 1800},
                                       "message": {"model": "<synthetic>", "content": [{"type": "text", "text": "Limit"}]}}, at=now - 60)
    home.session(5, "idle", name="Out of quota")
    home.session(10, "busy", name="Spare one", spare=True)
    home.session(11, "busy", name="Dead one", pid=99999999)
    home.session(12, "busy", name="Reused number", procStart="Mon Jan  1 10:07:23 2024")
    home.session(13, "busy", name="Headless one", entrypoint="sdk-cli")
    home.rollout(7, {"type": "task_started", "started_at": int(now) - 95}, {"type": "item_completed", "item": {"type": "UserMessage", "content": [{"type": "text", "text": "Build a lamp"}]}})
    home.rollout(8, {"type": "task_started", "started_at": int(now) - 40}, originator="codex_exec", source="exec")
    path = folder / "badge-port"
    usb = UsbBadge(path)
    run = HubRun(home, path)
    try:
        test_link(run)
        badge = test_agents(run, home)
        if "speech" in parts:
            test_speech(run, home, badge)
        if "replies" in parts:
            test_replies(run, home, badge)
        if "ssh" in parts:
            test_ssh_config()
            test_ssh(run, home, badge)
        if "assistant" in parts:
            test_assistant(run, home, badge)
        if "models" in parts:
            test_other_models(run, home, badge)
            test_setup()
        if "rest" in parts:
            test_harmless()
            test_orders()
            test_settings()
            test_tools(run, badge)
            test_markets(run, home, badge)
            test_keys(run, badge)
        test_reconnect(run)
        usb = test_usb(run, usb, path)
        run.stop()
        run.start()
        badge = Badge(run.link)
        badge.greet()
        check("a new start of the hub tells nothing old", badge.wait("event", timeout=2.5) is None)
        badge.close()
        if "assistant" in parts:
            test_later(run, home)
        test_command_line()
    finally:
        run.stop()
        shutil.rmtree(folder, ignore_errors=True)
    wrong = [line for line in run.lines if "Error" in line or "Traceback" in line]
    check("no errors in the hub's output", not wrong, "; ".join(wrong[:3]))
    print(f"\n{'All checks passed' if not failed else f'{len(failed)} failed: ' + ', '.join(failed)} in {time.monotonic() - began:.0f} s")
    raise SystemExit(bool(failed))


if __name__ == "__main__":
    main()
