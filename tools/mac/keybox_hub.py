#!/usr/bin/env python3
"""KeyBox hub (macOS): the one process that talks to the badge.

It does all that keybox_bridge.py does with --lan, and serves the link of docs/link-protocol.md over USB and Wi-Fi:
what the coding agents are doing, speech as typed text or notes, and today's calendar and weather.
"""
from __future__ import annotations
import argparse
import base64
import binascii
import glob
import json
import os
import queue
import re
import secrets
import signal
import socket
import subprocess
import sys
import threading
import time
from http.server import ThreadingHTTPServer
from pathlib import Path

import keybox_models
import keybox_settings
import keybox_markets
import keybox_today
import keybox_tools
import keybox_coder
from keybox_assistant import Assistant, login_environment
from keybox_later import Later
import keybox_eye
import keybox_voice
from keybox_eye import Helper
from keybox_agents import AgentWatch, one_line
from keybox_bridge import HID_HELPER, KBHID_LINE, BridgeState, KeyInjector, find_keybox_serial_port, load_or_make_token, make_handler
from keybox_replies import Replies, window_of
from keybox_markets import Markets
from keybox_link import LINK_PORT, MAX_JSON, TO_BADGE, Cipher, InvalidTag, cut, derive_key, fit, pack, take_frame
from keybox_ssh import SshAgent
from keybox_speech import Recording, Speech
from keybox_voice import ENGINE, Script, Voice

HTTP_PORT = 53420
HANDSHAKE_S = 5.0
MAX_STRANGERS = 4
PING_AFTER, LOST_AFTER = 10.0, 25.0
USB_PING_S = 1.5
WATCHED_S = 300.0        # how long the details of a session stay up to date on the badge
HID_LINES = 24
ACTIONS = {"vol_up", "vol_down", "mute", "play_pause", "next", "prev", "lock", "mission"}
NEEDS_TRUST = {"play_pause", "next", "prev", "lock"}
TOOLS = {"clip": keybox_tools.clipboard, "stats": keybox_tools.stats}
GUARD = {"on": "on guard", "off": "off duty", "move": "something moves in the room", "noise": "there is a noise in the room"}
PART_S = 0.15            # between two pieces of an answer that still grows
TOLD_KEPT = 20           # reminders whose whole text the badge can still ask for
NOT_DONE = {"key": ("the key of the model was refused", "模型的密钥不对"), "credit": ("the model's account is empty", "模型账户没钱了"), "busy": ("the model is busy", "模型正忙"), "net": ("no connection", "没有网络"),
            "failed": ("something went wrong", "出错了")}
NOTES_SHOWN = 3000        # characters of the newest notes, for the assistant
HERE = Path(__file__).resolve().parent
DRY_RUN = os.environ.get("KEYBOX_DRY_RUN")


def say(text: str) -> None:
    sys.stdout.write(f"{time.strftime('%H:%M:%S')}  {text}\n")       # one write, so that lines of two threads never mix
    sys.stdout.flush()


def mac_name() -> str:
    found = subprocess.run(["/usr/sbin/scutil", "--get", "ComputerName"], capture_output=True, text=True).stdout.strip()
    return found or socket.gethostname().removesuffix(".local")


class HubInjector(KeyInjector):
    """The Swift helper, with its answers."""

    def __init__(self, helper_bin: Path) -> None:
        self.answers: queue.Queue = queue.Queue()
        self.asking = threading.Lock()
        self.trusted = False
        super().__init__(helper_bin)

    def _spawn(self) -> None:
        if self.proc and self.proc.poll() is None:
            return
        self.proc = subprocess.Popen([str(self.helper_bin)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                     cwd=str(self.helper_bin.parent), bufsize=1, text=True, encoding="utf-8")
        threading.Thread(target=self._listen, args=(self.proc,), daemon=True).start()

    def _listen(self, proc: subprocess.Popen) -> None:
        for line in proc.stdout:
            if line.startswith("dry "):
                sys.stdout.write(line)
                sys.stdout.flush()
            else:
                self.answers.put(line.split())

    def _ask(self, line: str, answer: str, timeout: float) -> int | None:
        with self.asking:
            while not self.answers.empty():
                self.answers.get_nowait()
            with self.lock:
                try:
                    self._spawn()
                    self.proc.stdin.write(line + "\n")
                    self.proc.stdin.flush()
                except (OSError, ValueError):
                    self.errors += 1
                    return None
            end = time.monotonic() + timeout
            while (left := end - time.monotonic()) > 0:
                try:
                    words = self.answers.get(timeout=left)
                except queue.Empty:
                    break
                if len(words) == 2 and words[0] == answer:
                    return int(words[1])
            return None

    def check_trust(self) -> bool:
        before, self.trusted = self.trusted, self._ask("Q", "trusted", 3.0) == 1
        if self.trusted and not before and not DRY_RUN:
            # A process that ran before the permission was given may still be ignored.
            with self.lock:
                self.proc.terminate()
                self.proc.wait(timeout=2)
        return self.trusted

    def type_text(self, text: str) -> bool:
        if not self.check_trust():
            return False
        encoded = base64.b64encode(text.encode("utf-8")).decode("ascii")
        return bool(self._ask(f"T {encoded}", "typed", 10.0 + len(text) / 50))

    def action(self, action: str) -> bool:
        if action in NEEDS_TRUST and not self.trusted and not self.check_trust():
            return False
        return super().action(action)

    def extradispatch(self, action: str) -> bool:
        if action == "lock":
            self.send("K 9 20")
            self.send("K 0 0")
            return True
        if action == "mission":
            if DRY_RUN:
                print("dry mission", flush=True)
                return True
            return subprocess.run(["/usr/bin/open", "-a", "Mission Control"], capture_output=True).returncode == 0
        return bool(DRY_RUN) or super().extradispatch(action)


class WholeWrites:
    """A serial port whose writes never mix, whoever writes."""

    def __init__(self, port) -> None:
        self._port = port
        self._lock = threading.Lock()
        self._is_torn = False

    def write(self, data: bytes) -> int:
        with self._lock:
            try:
                done = self._port.write(b"\n" + data if self._is_torn else data)
                self._is_torn = False
                return done
            except Exception:
                self._is_torn = True
                raise

    def __getattr__(self, name: str):
        return getattr(self._port, name)


class UsbState(BridgeState):
    """What the bridge keeps about the USB side. Lines of the link go to the hub."""

    def __init__(self, token: str, hub: "Hub") -> None:
        super().__init__(token, injector=HubInjector(HID_HELPER))
        self.hub = hub

    def _process_serial_line(self, line: str) -> None:
        text = line.strip("\r\n")
        if not text.lstrip().startswith(("KBOUT ", "{")):
            found = re.search(r"KBHUB (\{.*\})\s*$|KBMIC ([A-Za-z0-9+/=]+)\s*$", text)
            if found:
                self.last_badge_rx = time.time()
                self.hub.usb.receive(found.group(1), found.group(2))
                return
        super()._process_serial_line(line)


class UsbLink:
    name = "USB"
    voice_burst = 3             # pieces at once: the badge loses what comes faster than it reads

    def __init__(self, hub: "Hub", port: str | None) -> None:
        self.hub, self.fixed = hub, port
        self.is_linked = False
        self.greeted = 0.0
        self.quiet_until = 0.0
        self.trouble = ""

    @property
    def is_up(self) -> bool:
        return bool(self.hub.state.serial)

    def send(self, message: dict) -> None:
        port = self.hub.state.serial
        if port:
            try:
                port.write(b'{"cmd":"hub","id":-1,"m":' + pack(message) + b"}\n")
            except Exception:
                pass

    def send_voice(self, data: bytes, at: int) -> None:
        self.send({"t": "voice", "at": at, "d": base64.b64encode(data).decode("ascii")})

    def ping(self) -> None:
        port = self.hub.state.serial
        if port:
            try:
                port.write(json.dumps({"cmd": "bridge_ping", "id": -1, "epoch": int(time.time())}).encode("ascii") + b"\n")
            except Exception:
                pass

    def greet(self) -> None:
        self.greeted = time.monotonic()
        self.send(self.hub.hello())

    def receive(self, message: str | None, audio: str | None) -> None:
        try:
            if audio:
                self.hub.on_audio(self, base64.b64decode(audio, validate=True))
                return
            given = json.loads(message or "")
        except (ValueError, binascii.Error):
            return
        if not isinstance(given, dict):
            return
        if given.get("t") == "hello":
            if not self.is_linked:
                say(f"Badge connected via USB (firmware {clean(given.get('fw'))})")
            self.is_linked = True
            # The badge may answer a hello with its own. That must not go round in circles.
            if time.monotonic() - self.greeted > 3:
                self.greet()
            self.hub.send_all_to(self)
        else:
            self.hub.on_message(self, given)

    def release(self, seconds: float) -> None:
        """Leaves the port to another program for a while."""
        self.quiet_until = time.monotonic() + seconds
        if seconds > 0:
            self._close()

    def _find(self) -> str | None:
        if self.fixed:
            return self.fixed if os.path.exists(self.fixed) else None
        return find_keybox_serial_port() if glob.glob("/dev/cu.usbmodem*") else None

    def _close(self) -> None:
        state = self.hub.state
        with state.serial_lock:
            port, state.serial = state.serial, None
        if port:
            try:
                port.close()
            except Exception:
                pass
            self.hub.forget(self)
            if self.is_linked:
                say("Badge disconnected from USB")
            self.is_linked = False

    def run(self) -> None:
        state = self.hub.state
        while not state.stop_event.is_set():
            try:
                name = self._find() if time.monotonic() >= self.quiet_until else None
                if name:
                    state.attach_serial(name)
                    with state.serial_lock:
                        state.serial.timeout = 0.5
                        state.serial = WholeWrites(state.serial)
                    if self.trouble:
                        self.trouble = ""
                    say("USB cable connected")
                    self.ping()
                    self.greet()
                    self.hub.send_all_to(self)
                    self._read(state.serial)
            except Exception as error:
                if str(error) != self.trouble:
                    self.trouble = str(error)
                    say(f"The USB port did not open: {error}")
            self._close()
            state.stop_event.wait(1.5)

    def _read(self, port) -> None:
        buffer = bytearray()
        state = self.hub.state
        while not state.stop_event.is_set() and state.serial is port:
            try:
                data = port.read(1)
                if data and port.in_waiting:
                    data += port.read(port.in_waiting)
            except Exception:
                return
            buffer.extend(data)
            while (end := buffer.find(b"\n")) >= 0:
                line = bytes(buffer[:end])
                del buffer[:end + 1]
                try:
                    state._process_serial_line(line.decode("utf-8", "ignore"))
                except Exception as error:
                    say(f"A line from the badge was not understood ({type(error).__name__})")
            if len(buffer) > 20000:
                buffer.clear()


def clean(value) -> str:
    return re.sub(r"[^\w. -]", "", str(value))[:20] or "unknown"


class WifiLink:
    name = "Wi-Fi"
    voice_burst = 0

    def __init__(self, hub: "Hub", sock: socket.socket) -> None:
        self.hub, self.sock = hub, sock
        self.writing = threading.Lock()
        self.buffer = bytearray()
        self.is_open = True
        self.cipher: Cipher | None = None
        self.last_sent = self.last_got = time.monotonic()

    def send(self, message: dict) -> None:
        self._put(b"J" + pack(message))

    def send_voice(self, data: bytes, at: int) -> None:
        self._put(b"A" + data)

    def _put(self, plain: bytes) -> None:
        with self.writing:
            if not self.is_open:
                return
            try:
                self.sock.sendall(self.cipher.seal(plain))
                self.last_sent = time.monotonic()
            except OSError:
                self.close()

    def close(self) -> None:
        self.is_open = False
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()

    def _more(self) -> bool:
        """Waits up to the timeout of the socket. False once the other end is gone."""
        try:
            data = self.sock.recv(8192)
        except TimeoutError:
            return True
        except OSError:
            return False
        self.buffer += data
        return bool(data)

    def _next(self) -> bytes | None:
        body = take_frame(self.buffer)
        if body is None:
            return None
        plain = self.cipher.open(body)
        self.last_got = time.monotonic()
        return plain

    def shake_hands(self, token: str) -> dict | None:
        """The hello of the badge, once it has shown that it knows the token."""
        end = time.monotonic() + HANDSHAKE_S
        self.sock.settimeout(0.5)
        hs = secrets.token_bytes(16)
        self.sock.sendall(b"KBH1" + hs)
        while self.is_open and time.monotonic() < end:
            if not self.cipher and len(self.buffer) >= 20:
                if self.buffer[:4] != b"KBC1":
                    return None
                self.cipher = Cipher(derive_key(token, hs, bytes(self.buffer[4:20])), TO_BADGE)
                del self.buffer[:20]
                self.send(self.hub.hello())
            plain = self._next() if self.cipher else None
            if plain is not None:
                given = json.loads(plain[1:].decode("utf-8")) if plain[:1] == b"J" else None
                return given if isinstance(given, dict) and given.get("t") == "hello" else None
            if not self._more():
                return None
        return None

    def run(self) -> None:
        """Reads until the badge is gone, or sends something that nobody with the key would send."""
        self.sock.settimeout(1.0)
        while self.is_open:
            while (plain := self._next()) is not None:
                if plain[:1] == b"A":
                    self.hub.on_audio(self, plain[1:])
                elif plain[:1] == b"J":
                    given = json.loads(plain[1:].decode("utf-8"))
                    if isinstance(given, dict):
                        self.hub.on_message(self, given)
            now = time.monotonic()
            if now - self.last_got > LOST_AFTER:
                return
            if now - self.last_sent > PING_AFTER:
                self.send({"t": "ping"})
            if not self._more():
                return


class Hands:
    """What the assistant can do, on this Mac and on the badge that asked."""

    def __init__(self, hub: "Hub") -> None:
        self.hub = hub
        self.link = None
        self.lock = threading.Lock()
        self.number = 0
        self.replies: queue.Queue = queue.Queue()
        self.recording: Recording | None = None
        self.script: Script | None = None
        self.grew_at = 0.0

    @property
    def later(self) -> Later:
        return self.hub.later

    def begin(self, link, recording: Recording) -> None:
        self.link, self.recording, self.script = link, recording, None

    def partly(self, text: str) -> None:
        """The answer as far as it is written. An older badge waits for the whole of it."""
        recording, now = self.recording, time.monotonic()
        if not recording or not recording.part or recording.stop.is_set():
            return
        if recording.say:
            if not self.script:
                self.script = Script(recording.stop)
                self.hub.spoken = recording
                threading.Thread(target=self.hub._speak, args=(self.script, self.link, recording), daemon=True).start()
            self.script.more(text)
        if now - self.grew_at >= PART_S:
            self.grew_at = now
            self.link.send(fit({"t": "said", "ok": True, "how": "part", "text": cut(text, 600, "…")}))

    def tell(self, message: dict) -> None:
        self.link.send(fit({**message, "t": "said", "ok": True, "text": cut(message["text"], 160, "…")}))

    def show(self, message: dict) -> None:
        if message.get("t") == "said":
            self.tell(message)
        else:
            self.link.send(fit(message))

    def eye_helper(self) -> Helper:
        return Helper()

    def note(self, text: str) -> None:
        say(text)

    def config(self) -> dict:
        return keybox_today.load_config()

    def front_app(self) -> str:
        front = subprocess.run(["/usr/bin/lsappinfo", "front"], capture_output=True, text=True, timeout=3).stdout.strip()
        name = subprocess.run(["/usr/bin/lsappinfo", "info", "-only", "name", front], capture_output=True, text=True, timeout=3).stdout
        found = re.search(r'="(.*)"', name)
        return found.group(1) if found else "unknown"

    def _ask_badge(self, message: dict, link=None) -> dict | None:
        link = link or self.link
        if not link:
            return None
        with self.lock:
            self.number += 1
            while not self.replies.empty():
                self.replies.get_nowait()
            link.send(fit({"t": "ask", "n": self.number, **message}))
            end = time.monotonic() + 15
            while (left := end - time.monotonic()) > 0:
                try:
                    reply = self.replies.get(timeout=left)
                except queue.Empty:
                    break
                if reply.get("n") == self.number:
                    return reply
            return None

    def badge_names(self, kind: str) -> list[tuple[int, str]] | None:
        reply = self._ask_badge({"a": "names", "k": kind})
        return [(int(slot), str(name)) for slot, name in reply["l"]] if reply and reply.get("ok") else None

    def badge_state(self) -> dict | None:
        """Nothing when the badge is silent, or its firmware is older than 3.7."""
        reply = self._ask_badge({"a": "state"})
        return reply["l"] if reply and reply.get("ok") and isinstance(reply.get("l"), dict) else None

    def badge_do(self, message: dict) -> tuple[str, bool]:
        reply = self._ask_badge(message)
        if not reply:
            return "The badge did not answer.", False
        return ("Done.", True) if reply.get("ok") else (f"The badge says: {reply.get('err') or 'it did not work'}", False)

    def type_text(self, text: str) -> bool:
        return self.hub.state.injector.type_text(text)

    def mac_action(self, action: str) -> bool:
        return self.hub.state.injector.action(action)

    def save_note(self, text: str) -> None:
        self.hub._note(text)

    def holdings(self, is_hidden: bool) -> tuple[str, bool]:
        return self.hub.markets.tell_holdings(is_hidden)

    def price(self, name: str, symbol: str, is_hidden: bool) -> tuple[str, bool]:
        return self.hub.markets.tell_price(name, symbol, is_hidden)

    def followed_markets(self) -> tuple[str, bool]:
        return self.hub.markets.tell_watched()

    def my_day(self) -> str:
        return self.hub.today.words()

    def mac_status(self) -> str:
        now = keybox_tools.stats()
        return f"Processor {now['cpu']}% busy, memory {now['mem']}% used, {now['disk']} GB of the disk free. Busiest, in % of the whole Mac: " + ", ".join(f"{one['name']} {one['cpu']}%" for one in now["top"])

    def last_notes(self) -> str:
        path = keybox_today.notes_path(self.config())
        return f"{path}\n{path.read_text(encoding='utf-8')[-NOTES_SHOWN:]}" if path.exists() else "There are no notes yet."

    def hub_facts(self) -> str:
        status, config = self.hub.status(), self.config()
        return "\n".join((
            f"On the Mac: types for the badge: {'allowed' if status['can_type'] else 'not allowed (Accessibility)'}; sees the screen: {'allowed' if status.get('sees_screen') else 'not allowed (Screen & System Audio Recording)'}; "
            f"answers questions of Claude Code from the badge: {'on' if status.get('answers') else 'off (keybox agents on)'}; calendar: {status['calendar']}",
            f"Voice: {status.get('voice') or 'macOS'} (Chinese {keybox_voice.chosen(config, 'zh')}, English {keybox_voice.chosen(config, 'en')}), speed {keybox_voice.speed(config):g}; weather city: {config.get('place') or 'none'}; "
            f"Trading 212 key: {'set' if keybox_markets.load_key() else 'none'}; followed markets: {', '.join(config.get('watch', keybox_markets.DEFAULT)) or 'none'}"))

    def keybox(self, *words: str) -> tuple[str, bool]:
        """The command line changes the settings, so there is one place that checks them."""
        done = subprocess.run([sys.executable, str(HERE / "keybox_cli.py"), *words], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
        return (done.stdout.strip() or done.stderr.strip())[-600:], done.returncode == 0

    def do_to_agent(self, key: str, action: str) -> bool:
        return self.hub.do_to_agent(key, action)

    def agents_report(self) -> str:
        with self.hub.agents_lock:
            return self.hub.agents.report() or "No session is running."

    def agent_sessions(self) -> list:
        with self.hub.agents_lock:
            self.hub.agents.poll()
            return list(self.hub.agents.agents.values())

    def tell_agent(self, agent, words: str, env: dict[str, str]) -> tuple[str, bool]:
        sent = self.hub.replies.tell(agent, words)
        if sent is None and agent.is_job:
            return keybox_coder.go_on(env, agent.key, Path(agent.folder) if agent.folder else None, words)
        if sent is None:
            return ("It is still working and cannot be interrupted from here." if agent.st == "work" else
                    "It cannot be reached from here. The owner answers in its window, or turns on `keybox agents on` once, for sessions started afterwards."), False
        return ("It has the message.", True) if sent else ("It did not take the message.", False)


class Alone(Hands):
    """The same for a request that runs at a planned time: nobody watches, and whichever badge is there gets what is done on it."""

    def tell(self, message: dict) -> None:
        pass

    show = tell

    def partly(self, text: str) -> None:
        pass

    def _ask_badge(self, message: dict, link=None) -> dict | None:
        links = self.hub.links()
        return self.hub.hands._ask_badge(message, links[0]) if links else None


class Hub:
    def __init__(self, token: str, port: str | None, link_port: int) -> None:
        self.token, self.link_port = token, link_port
        self.name = cut(mac_name(), 60)
        self.state = UsbState(token, self)
        self.usb = UsbLink(self, port)
        self.wifi: WifiLink | None = None
        self.wifi_lock = threading.Lock()
        self.strangers = threading.BoundedSemaphore(MAX_STRANGERS)
        self.agents = AgentWatch(Path.home())
        self.agents_lock = threading.Lock()
        self.replies = Replies(self.knows_agent)
        self.ssh = SshAgent(self._ask_key, say)
        self.key_link = None                        # where the badge with the SSH key is
        self.viewed: tuple[str, int] = ("", 0)      # the session whose details went to the badge last, and its open question
        self.viewed_at, self.viewed_last = 0.0, {}  # when the badge asked for them, and what it was told
        self.windows: dict[int, str] = {}           # the app around a session, by its process
        self.today = keybox_today.Today()
        self.markets = Markets(say)
        self.speech = Speech()
        self.speed = keybox_tools.SpeedTest(self.broadcast)
        self.asked_tools: set[str] = set()
        self.hands = Hands(self)
        self.assistant = Assistant(self.hands)
        self.later = Later(self._do_later, self.remind, say, login_environment)
        self.reminded: dict[str, dict] = {}         # by the id that the badge asks with
        self.untold: list[dict] = []                # no badge was there to hear it
        self.voice = Voice(say)
        self.working: Recording | None = None
        self.spoken: Recording | None = None        # whose answer is read out
        self.recording: tuple[object, Recording] | None = None
        self.recording_lock = threading.Lock()
        self.jobs: queue.Queue = queue.Queue()
        self.last_list: dict | None = None
        self.last_today: dict | None = None
        self.last_hello: tuple = ()
        self.last_counts = ""
        self.refused_at = 0.0

    # Messages out

    def links(self) -> list:
        return [link for link in (self.usb if self.usb.is_up else None, self.wifi) if link]

    def broadcast(self, message: dict) -> None:
        message = fit(message)
        for link in self.links():
            link.send(message)

    def hello(self) -> dict:
        return {"t": "hello", "v": 2, "mac": self.name, "epoch": int(time.time()),
                "tz": time.localtime().tm_gmtoff // 60, "type": self.state.injector.trusted, "ai": bool(self.assistant.is_on)}

    def send_all_to(self, link) -> None:
        with self.agents_lock:
            agents = self.agents.list_message()
        link.send(fit(agents))
        link.send(fit(self.today.message()))
        link.send({"t": "key", "n": 1})
        if link is not self.usb or self.usb.is_linked:          # an open port alone does not mean that a badge listens
            untold, self.untold = self.untold, []
            for event in untold:
                link.send(fit(event))

    def remind(self, key: str, name: str, text: str) -> None:
        """Words that the owner wanted to get at this time. Without a badge the Mac shows them, and the badge once it is back."""
        key, text = f"plan{key}", cut(text, 640, "…")
        self.reminded.pop(key, None)
        self.reminded[key] = {"name": name, "text": text, "at": int(time.time())}
        while len(self.reminded) > TOLD_KEPT:
            del self.reminded[next(iter(self.reminded))]
        event = {"t": "event", "id": key, "name": cut(name, 60), "st": "done", "secs": 60, "note": True, "text": cut(text, 200, "…")}
        say(f"Reminder: {name}")
        if self.wifi or self.usb.is_linked:
            self.broadcast(event)
            return
        self.untold = [*self.untold, event][-TOLD_KEPT:]
        if DRY_RUN:
            print("dry notification", flush=True)
        else:
            subprocess.Popen(["/usr/bin/osascript", "-e", "on run given", "-e", 'display notification (item 2 of given) with title "KeyBox" subtitle (item 1 of given)', "-e", "end run", name, text],
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def _do_later(self, words: str) -> str:
        answer = Assistant(Alone(self), True).handle([words], threading.Event())
        if answer.get("ok"):
            return answer["text"]
        english, chinese = NOT_DONE.get(answer.get("err"), NOT_DONE["failed"])
        return f"没做成：{chinese}" if re.search(r"[\u4e00-\u9fff]", words) else f"Not done: {english}"

    def _ask_key(self, message: dict) -> bool:
        """To the badge as it is: a request that lost its end could not be signed."""
        if self.key_link not in self.links():
            return False
        self.key_link.send(message)
        return True

    # Messages in

    def on_message(self, link, given: dict) -> None:
        kind = given.get("t")
        if kind == "get":
            if given.get("id"):
                self._details(link, str(given["id"]), not given.get("peek"))
            else:
                self.viewed_at = 0.0
        elif kind == "act":
            threading.Thread(target=self._act, args=(link, str(given.get("id") or ""), given.get("a")), daemon=True).start()
        elif kind == "rec":
            self._record(link, given)
        elif kind == "hid":
            for line in (given.get("l") or [])[:HID_LINES] if isinstance(given.get("l"), list) else []:
                if isinstance(line, str) and KBHID_LINE.match(line):
                    self.state.injector.send(line)
        elif kind == "do":
            action = str(given.get("a") or "")
            ok = action in ACTIONS and self.state.injector.action(action)
            link.send(fit({"t": "did", "a": cut(action, 20), "ok": bool(ok)}))
        elif kind == "tool":
            self._tool(link, given.get("a"))
        elif kind == "mkt":
            self._tool_once(link, f"prices {given.get('tab')} {given.get('k')}", lambda: self.markets.answer(given))
        elif kind == "heard":
            self.voice.heard(given)
        elif kind == "hush":
            if self.spoken:
                self.spoken.stop.set()
        elif kind == "may":
            self.assistant.approve(given)
        elif kind == "key":
            self.key_link = link
            self.ssh.on_key(given)
        elif kind == "sig":
            self.ssh.on_signature(given)
        elif kind == "guard":
            self._guard(given.get("k"))
        elif kind == "ans":
            self.hands.replies.put(given)
        elif kind == "reply" and isinstance(given.get("n"), int):
            threading.Thread(target=self._reply, args=(link, given["n"], given.get("i"), given.get("s")), daemon=True).start()

    def _guard(self, what) -> None:
        if what in GUARD:
            say(f"Guard dog: {GUARD[what]}")
        if what in ("move", "noise") and not DRY_RUN:
            script = f'display notification "{GUARD[what].capitalize()}" with title "KeyBox" subtitle "Guard dog"'
            subprocess.Popen(["/usr/bin/osascript", "-e", script], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def _tool(self, link, tool) -> None:
        if tool == "speed":
            self.speed.start()
        elif tool == "stop":
            self.speed.stop()
        elif tool in TOOLS:
            self._tool_once(link, tool, lambda: [fit(TOOLS[tool]())])

    def _tool_once(self, link, tool: str, work) -> None:
        if tool not in self.asked_tools:
            self.asked_tools.add(tool)
            threading.Thread(target=self._answer_tool, args=(link, tool, work), daemon=True).start()

    def _answer_tool(self, link, tool: str, work) -> None:
        try:
            for message in work():
                link.send(message)
        except Exception as error:
            say(f"{tool}: {type(error).__name__}")
        finally:
            self.asked_tools.discard(tool)

    def _details(self, link, key: str, is_read: bool) -> None:
        if told := self.reminded.get(key):
            link.send(fit({"t": "agent", "id": key, "name": cut(told["name"], 60), "st": "done", "at": told["at"], "ask": "", "text": told["text"], "can": "r"}))
            return
        with self.agents_lock:
            message = self._detail_message(key, is_read)
            self.agents.poll()
            listed = self.agents.list_message()
            self.viewed_at = time.monotonic()
        link.send(fit(message or {"t": "agent", "id": cut(key, 8), "name": "", "st": "idle", "at": 0, "ask": "", "text": ""}))
        self._show_list(listed)

    def _detail_message(self, key: str, is_read: bool = True) -> dict | None:
        message = self.agents.detail_message(key, is_read)
        if message:
            agent = self.agents.agents[key]
            message |= self.replies.offer(agent, message)
            full = {**message, "app": agent.app, "dir": cut(one_line(os.path.basename(agent.folder)), 32), "can": self._can(agent)}
            if message.get("k") != "may" or len(pack(full)) <= MAX_JSON:
                message = full
            self.viewed, self.viewed_last = (key, message.get("n", 0)), message
        return message

    def _can(self, agent) -> str:
        """What the badge may ask of this session: r read its words aloud, w show its window, x stop it."""
        if agent.pid and agent.pid not in self.windows:
            self.windows[agent.pid] = window_of(agent.pid)
        return ("r" if agent.text else "") + ("w" if self.windows.get(agent.pid) else "") + ("x" if agent.is_job and agent.st == "work" else "")

    def do_to_agent(self, key: str, action) -> bool:
        with self.agents_lock:
            agent = self.agents.agents.get(key)
            wants = {"read": "r", "show": "w", "stop": "x"}.get(action)
            is_good = bool(agent and wants and wants in self._can(agent))
        try:
            if is_good and action == "show":
                is_good = bool(DRY_RUN) or subprocess.run(["/usr/bin/open", self.windows[agent.pid]], timeout=10).returncode == 0
            elif is_good and action == "stop":
                is_good = keybox_coder.stop(login_environment(), agent.key)
        except (OSError, subprocess.SubprocessError):
            is_good = False
        say(f"{action if wants else 'unknown'}, for an agent: {'done' if is_good else 'not possible'}")
        return is_good

    def _act(self, link, key: str, action) -> None:
        if (told := self.reminded.get(key)) and action == "read":
            is_good, text = True, told["text"]
        else:
            is_good = self.do_to_agent(key, action)
            with self.agents_lock:
                text = self.agents.detail_message(key, False)["text"] if is_good else ""
        link.send({"t": "did", "a": "act", "ok": is_good})
        if is_good and action == "read":
            recording = Recording("ask")
            with self.recording_lock:
                if self.spoken:
                    self.spoken.stop.set()
                self.spoken = recording
            self._speak(text, link, recording)

    def knows_agent(self, key: str) -> bool:
        with self.agents_lock:
            if key not in self.agents.agents:
                self.agents.poll()
            return key in self.agents.agents

    def _is_working(self, key: str) -> bool:
        with self.agents_lock:
            agent = self.agents.agents.get(key)
            return bool(agent and agent.st == "work")

    def _reply(self, link, number: int, choice, words) -> None:
        if choice is None and not isinstance(words, str):
            words = self.replies.words[1]
            sent = self.replies.send_words(number, self._is_working)
            say(f"Reply to an agent, spoken: {sent}")
            link.send({"t": "said", "ok": sent in ("sent", "later"), "how": sent, "err": sent, "text": cut(words, 600, "…")})
            return
        if isinstance(words, str):
            is_sent = self.replies.hear(number, words) and self.replies.send_words(number, self._is_working) in ("sent", "later")
        else:
            is_sent = isinstance(choice, int) and self.replies.pick(number, choice)
        say(f"Reply to an agent, chosen: {'sent' if is_sent else 'too late'}")
        with self.agents_lock:
            message = self._detail_message(self.viewed[0], False)
        if message:
            link.send(fit(message))
        link.send({"t": "did", "a": "reply", "ok": is_sent})

    def _record(self, link, given: dict) -> None:
        with self.recording_lock:
            if given.get("on") or given.get("drop"):
                self._give_up()
            if given.get("on"):
                self.recording = (link, Recording(given["to"] if given.get("to") in ("note", "ask", "reply") else "type"))
                self.recording[1].number = given.get("n")
                self.recording[1].say, self.recording[1].part = bool(given.get("say")), bool(given.get("part"))
                if given.get("to") == "ask" and self.assistant.is_on:
                    threading.Thread(target=self.assistant.expect, daemon=True).start()
                if given.get("say") and self.assistant.is_on:
                    threading.Thread(target=self.voice.wake, daemon=True).start()
                return
            whose, recording = self.recording or (None, None)
            if whose is not link:
                return
            self.recording = None
            if not given.get("drop"):
                self.working = recording
                self.jobs.put((link, recording))

    def _give_up(self) -> None:
        """Nobody waits any more for what was said last."""
        if self.working:
            self.working.stop.set()
            self.assistant.cancel()

    def on_audio(self, link, data: bytes) -> None:
        with self.recording_lock:
            whose, recording = self.recording or (None, None)
            if whose is link:
                recording.add(data)
                if recording.purpose != "ask" or not self.assistant.is_on:
                    self.speech.listen_early(recording)

    def forget(self, link) -> None:
        """Whatever a lost link has left half done: a key that is still down, words nobody finished."""
        self.state.injector.send("K 0 0")
        self.speed.stop()
        with self.recording_lock:
            if self.recording and self.recording[0] is link:
                self.recording = None
            if self.hands.link is link:
                self._give_up()
        if self.key_link is link:
            self.key_link = None
            self.ssh.lost()
            for other in self.links():
                if other is not link:
                    other.send({"t": "key", "n": 1})

    # Speech

    def transcribe(self) -> None:
        while (job := self.jobs.get()) is not None:
            link, recording = job
            began = time.monotonic()
            if recording.purpose == "ask" and self.assistant.is_on:
                self._assist(link, recording)
                continue
            try:
                text = self.speech.text_of(recording)
                if recording.stop.is_set():
                    say("Speech: cancelled")
                    continue
                answer = {"ok": False, "err": "silence"} if not text else self._check(text, recording.number) if recording.purpose == "reply" else \
                    self._deliver(text, recording.purpose)
            except LookupError:
                answer = {"ok": False, "err": "model"}
            except Exception as error:
                say(f"Speech failed: {error}")
                answer = {"ok": False, "err": "failed"}
            say(f"Speech: {recording.seconds:.1f} s, {answer.get('how') or answer.get('err')}, took {time.monotonic() - began:.1f} s")
            self.broadcast({"t": "said", **answer})

    def _assist(self, link, recording: Recording) -> None:
        self.hands.begin(link, recording)
        began = time.monotonic()
        answer = {"t": "said", "ok": False, "err": "silence"}
        try:
            if recording.stop.is_set():
                return
            if heard := self.speech.hear(recording):
                self.hands.tell({"how": "heard", "text": heard[0]})
                answer = self.assistant.handle(heard, recording.stop)
        except LookupError:
            answer = {"t": "said", "ok": False, "err": "model"}
        except Exception as error:
            say(f"The assistant failed: {type(error).__name__}: {error}")
            answer = {"t": "said", "ok": False, "err": "failed"}
        script = self.hands.script
        result = (answer.get("how") or answer.get("err")) if answer else "cancelled"
        say(f"Assistant: {recording.seconds:.1f} s of speech, {result}, took {time.monotonic() - began:.1f} s")
        if answer and not recording.stop.is_set():
            text = cut(answer.get("text", ""), 600, "…")
            self.spoken = recording
            link.send(fit({**answer, "text": text}))
            if script:
                script.end(text if answer.get("how") == "done" else "")
            elif recording.say and answer.get("how") == "done" and text:
                threading.Thread(target=self._speak, args=(text, link, recording), daemon=True).start()

    def _speak(self, text: str | Script, link, recording: Recording) -> None:
        seconds = self.voice.speak(text, link, recording.stop)
        gaps = f", {self.voice.dry} gaps, {self.voice.lost} samples lost" if self.voice.dry or self.voice.lost else ""
        say(f"Voice: {seconds:.1f} s{', stopped' if recording.stop.is_set() else ''}{gaps}")

    def _check(self, text: str, number) -> dict:
        return {"ok": True, "how": "check", "text": cut(text, 600, "…")} if self.replies.hear(number, text) else {"ok": False, "err": "gone"}

    def _deliver(self, text: str, purpose: str) -> dict:
        shown = cut(text, 600, "…")
        if purpose == "note":
            self._note(text)
            return {"ok": True, "how": "note", "text": shown}
        if self.state.injector.type_text(text):
            return {"ok": True, "how": "typed", "text": shown}
        if DRY_RUN:
            print("dry copy", flush=True)
        else:
            subprocess.run(["/usr/bin/pbcopy"], input=text.encode("utf-8"), check=True, timeout=5, env={**os.environ, "LC_CTYPE": "UTF-8"})
        return {"ok": True, "how": "copied", "text": shown}

    def _note(self, text: str) -> None:
        path = keybox_today.notes_path(keybox_today.load_config())
        path.parent.mkdir(parents=True, exist_ok=True)
        heading = time.strftime("## %Y-%m-%d")
        old = path.read_text(encoding="utf-8") if path.exists() else ""
        days = re.findall(r"^## .*$", old, re.M)
        start = "" if not old or old.endswith("\n") else "\n"
        if not days or days[-1].strip() != heading:
            start += f"{chr(10) if old else ''}{heading}\n\n"
        with open(path, "a", encoding="utf-8") as file:
            file.write(f"{start}- {time.strftime('%H:%M')} {text}\n")

    # Wi-Fi

    def answer_calls(self, sock: socket.socket) -> None:
        while not self.state.stop_event.is_set():
            try:
                data, sender = sock.recvfrom(64)
                if len(data) == 14 and data.startswith(b"KBHUB?"):
                    sock.sendto(b"KBHUB!" + data[6:], sender)
            except OSError:
                self.state.stop_event.wait(0.5)

    def accept(self, server: socket.socket) -> None:
        while not self.state.stop_event.is_set():
            try:
                sock, _ = server.accept()
            except OSError:
                self.state.stop_event.wait(0.5)
                continue
            if not self.strangers.acquire(blocking=False):
                sock.close()
                continue
            threading.Thread(target=self._serve, args=(sock,), daemon=True).start()

    def _serve(self, sock: socket.socket) -> None:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        link = WifiLink(self, sock)
        hello = None
        try:
            hello = link.shake_hands(self.token)
        except InvalidTag:
            if time.monotonic() - self.refused_at > 60 or not self.refused_at:
                self.refused_at = time.monotonic()
                say("Refused a badge with another token. Plug it in and run: keybox link-mac")
        except (OSError, ValueError):
            pass
        finally:
            self.strangers.release()
        if not hello:
            link.close()
            return
        with self.wifi_lock:
            before, self.wifi = self.wifi, link
        if before:
            before.close()
            self.forget(before)
        say(f"Badge connected via Wi-Fi (firmware {clean(hello.get('fw'))})")
        try:
            self.send_all_to(link)
            link.run()
        except (InvalidTag, OSError, ValueError):
            pass
        except Exception as error:
            say(f"The Wi-Fi link stopped: {type(error).__name__}")
        link.close()
        self.forget(link)
        with self.wifi_lock:
            was_last = self.wifi is link
            if was_last:
                self.wifi = None
        if was_last:
            say("Badge disconnected from Wi-Fi")

    # What goes on by itself

    def _show_list(self, listed: dict) -> None:
        if listed != self.last_list:
            self.last_list = listed
            self.broadcast(listed)

    def watch_agents(self) -> None:
        with self.agents_lock:
            self.agents.asking = self.replies.questions()
            self.agents.poll()
            events, listed, counts = self.agents.take_events(), self.agents.list_message(), self.agents.counts()
            self.replies.sweep(self.agents.agents)
            before, last = self.viewed, self.viewed_last
            viewed = self._detail_message(before[0], False)
            is_watched = time.monotonic() - self.viewed_at < WATCHED_S
        if viewed and (viewed.get("n", 0) != before[1] or is_watched and viewed != last):
            self.broadcast(fit(viewed))
        self._show_list(listed)
        for event in events:
            self.broadcast(event)
        line = f"Agents: {counts['work']} working, {counts['ask']} waiting for you, {counts['done']} done, {counts['limit']} out of quota, {counts['idle']} idle"
        if line != self.last_counts:
            self.last_counts = line
            say(line)

    def watch_today(self) -> None:
        while not self.state.stop_event.is_set():
            try:
                self.voice.rest()
                self.watch_trust()
                self.today.refresh()
                message = self.today.message()
                if message != self.last_today:
                    self.last_today = message
                    self.broadcast(message)
            except Exception as error:
                say(f"Calendar, weather or permissions: {type(error).__name__}")
            self.state.stop_event.wait(5)

    def watch_trust(self) -> None:
        before = self.state.injector.trusted
        now = self.state.injector.check_trust()
        facts = (now, time.localtime().tm_gmtoff, bool(self.assistant.is_on))
        if facts != self.last_hello:
            is_change, self.last_hello = bool(self.last_hello), facts
            if is_change:
                self.broadcast(self.hello())
            if now and not before and is_change:
                say("Accessibility is allowed now: the badge can type")

    def tick(self) -> None:
        next_ping = next_poll = 0.0
        while not self.state.stop_event.is_set():
            now = time.monotonic()
            if now >= next_ping:
                next_ping = now + USB_PING_S
                self.usb.ping()
            if now >= next_poll:
                next_poll = now + 1
                try:
                    self.watch_agents()
                except Exception as error:
                    say(f"Agents: {type(error).__name__}: {error}")
            self.state.stop_event.wait(max(0.05, min(next_ping, next_poll) - time.monotonic()))

    def status(self) -> dict:
        model = self.speech.model
        return {"usb": self.usb.is_up, "usb_link": self.usb.is_linked, "wifi_link": bool(self.wifi), "agents": self.agents.counts(),
                "can_type": self.state.injector.trusted, "speech_model": model.name if model else None,
                "assistant": keybox_models.label(self.hands.config()) if self.assistant.is_on else None,
                "voice": "Qwen3-TTS" if ENGINE.exists() else "macOS",
                "sees_screen": keybox_eye.allowed()[0] if self.assistant.is_on else None,
                "calendar": self.today.message()["cal"], "weather": "wx" in self.today.message(), "weather_error": self.today.weather_error,
                "city": bool(self.today.config.get("city")), "answers": keybox_settings.is_on()}


def make_hub_handler(hub: Hub):
    class Handler(make_handler(hub.state)):
        def _json_reply(self, code: int, obj: dict) -> None:
            if self.command == "GET" and code == 200:
                obj["hub"] = hub.status()
            super()._json_reply(code, obj)

        def do_POST(self) -> None:
            if self.path.split("?")[0] != "/api/release":
                super().do_POST()
            elif not self._auth_ok():
                self._json_reply(403, {"ok": False, "err": "authentication required"})
            else:
                try:
                    size = min(200, int(self.headers.get("Content-Length", "0")))
                    seconds = min(600.0, max(0.0, float(json.loads(self.rfile.read(size))["seconds"])))
                except (ValueError, KeyError, TypeError):
                    self._json_reply(400, {"ok": False, "err": "seconds"})
                    return
                hub.usb.release(seconds)
                self._json_reply(200, {"ok": True})

    return Handler


def open_ports(link_port: int, http_port: int, hub: Hub):
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    tcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    http = ThreadingHTTPServer(("0.0.0.0", http_port), make_hub_handler(hub))
    udp.bind(("0.0.0.0", link_port))
    tcp.bind(("0.0.0.0", link_port))
    tcp.listen(8)
    return udp, tcp, http


def main() -> None:
    parser = argparse.ArgumentParser(description="KeyBox hub")
    parser.add_argument("--port", help="the badge's /dev/cu.usbmodem... (default: found by itself)")
    parser.add_argument("--no-serial", action="store_true", help="leave USB alone")
    parser.add_argument("--http-port", type=int, default=HTTP_PORT)
    parser.add_argument("--link-port", type=int, default=LINK_PORT)
    args = parser.parse_args()

    for busy in (args.http_port, args.link_port):
        with socket.socket() as probe:
            if probe.connect_ex(("127.0.0.1", busy)) == 0:
                raise SystemExit(f"Port {busy} is in use. Stop the other `keybox hub` or `keybox bridge` first.")

    hub = Hub(load_or_make_token(), args.port, args.link_port)
    try:
        udp, tcp, http = open_ports(args.link_port, args.http_port, hub)
        hooks = hub.replies.listen()
        keys = hub.ssh.listen()
    except OSError as error:
        hub.state.injector.close()
        hub.speech.close()
        raise SystemExit(f"The hub could not open its ports: {error}")

    stop = hub.state.stop_event
    for number in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(number, lambda *_: stop.set())

    say(f"KeyBox hub is running on {hub.name}. Commands on port {args.http_port}, badge on port {args.link_port}.")
    hub.watch_trust()
    if not hub.state.injector.trusted:
        say("The badge cannot type yet. Allow it in System Settings, Privacy & Security, Accessibility:")
        say(f"  add the program that started this hub (Terminal, or {keybox_today.program_to_allow(sys.executable)} after hub-install).")
        say("  Until then, speech goes to the clipboard.")
    if not hub.speech.model:
        say("Speech is off: it needs `brew install whisper-cpp` and a model in ~/.cache/whisper.cpp")
    hub.watch_agents()

    jobs = [(hub.tick, ()), (hub.watch_today, ()), (hub.transcribe, ()), (hub.answer_calls, (udp,)), (hub.accept, (tcp,)), (hub.replies.accept, (hooks,)), (hub.later.run, (stop,)), (hub.ssh.accept, (keys,)),
            (http.serve_forever, (5.0,)), (hub.markets.run, (stop,))]
    if not args.no_serial:
        jobs.append((hub.usb.run, ()))
    if hub.assistant.is_on:
        say("Voice assistant is on: hold OK on the badge and say what to do")
        if not keybox_eye.allowed()[0]:
            say("It cannot see the screen yet. Ask it something about the screen: macOS then asks whether this program may record the screen.")
        threading.Thread(target=lambda: (hub.assistant.warm_up(), hub.assistant.expect()), daemon=True).start()
    for job, given in jobs:
        threading.Thread(target=job, args=given, daemon=True).start()
    try:
        while not stop.wait(3600):
            pass
    finally:
        stop.set()
        hub.usb._close()
        if hub.wifi:
            hub.wifi.close()
        hub.state.injector.close()
        hub.speech.close()
        hub.voice.close()
        say("KeyBox hub stopped")


if __name__ == "__main__":
    main()
