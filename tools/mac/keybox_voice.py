"""Answers spoken on the badge. The voice is made on this Mac: by Qwen3-TTS after `keybox voice install`, by macOS until then."""
from __future__ import annotations
import array
import itertools
import math
import operator
import queue
import re
import struct
import subprocess
import tempfile
import threading
import time
import wave
from pathlib import Path

import keybox_today
from keybox_speech import CJK, RATE

FOLDER = Path.home() / ".cache" / "keybox" / "voice"
ENGINE, MODEL = FOLDER / "engine", FOLDER / "qwen3"          # the engine is put there last, so it says that all is ready
VOICES = {"zh": ("Vivian", "Serena", "Dylan", "Eric", "Uncle_Fu"), "en": ("Aiden", "Ryan")}
LANGUAGES = {"zh": "Chinese", "en": "English"}
MACOS = {"zh": "Tingting", "en": "Samantha"}
PIECE = 480                 # samples in a message
HOLDS = 12288 - 512         # samples the badge has room for
START = 8000                # samples in store before the first goes out, so that a busy Mac is not heard
AHEAD_S = 0.42              # for a badge that does not tell what it has played
PIECES_S = 66               # to a link that can lose them: twice as fast as they play
GONE_S = 6.0                # nothing played for so long: nobody listens
IDLE_S = 90                 # the engine takes memory, and is back within a second
PACE = 1.3                  # the voices of Qwen3-TTS take their time
SLOWEST, FASTEST, STEP = 0.8, 1.5, 0.15          # what the owner can choose on top of that
PART = 240                  # one breath of the engine, which keeps its tone best over whole paragraphs


def _mulaw_bytes() -> bytes:
    """The µ-law byte of every 14-bit sample."""
    table = bytearray(1 << 14)
    for place in range(1 << 14):
        value = (place - (1 << 14) if place >= 1 << 13 else place) * 4
        sign, size = (0x80, -value) if value < 0 else (0, value)
        size = min(size, 32635) + 132
        part = size.bit_length() - 8
        table[place] = ~(sign | part << 4 | size >> (part + 3) & 0x0F) & 0xFF
    return bytes(table)


MULAW = _mulaw_bytes()


def mulaw(samples: bytes) -> bytes:
    return bytes(MULAW[one >> 2 & 0x3FFF] for (one,) in struct.iter_unpack("<h", samples))


def language(text: str) -> str:
    return "zh" if re.search(f"[{CJK}]", text) else "en"


def speakable(text: str) -> str:
    """The text without what sounds wrong when it is read out."""
    is_zh = language(text) == "zh"
    text = re.sub(r"https?://(?:www\.)?([^\s/，。]+)\S*", r"\1", text)
    text = re.sub(r"(?<![\w/])~?/(?:[^\s/，。]+/)*\.?([^\s/，。]+)/?", r"\1", text)          # a path: its last name is enough
    text = re.sub(r"[`*_#|<>\[\]{}~]+", " ", text)
    text = re.sub(r"[\U0001F000-\U0001FAFF\u2600-\u27BF\uFE0F\u200D]", "", text)
    text = re.sub(r"\s*\n+\s*", "。" if is_zh else ". ", text.strip())
    if is_zh:
        text = re.sub(r"(\d+(?:\.\d+)?)\s*%", r"百分之\1", text)
        text = re.sub(r"(\d+(?:\.\d+)?)\s*°C?", r"\1 度", text)
        text = re.sub(r"(?<![\d:])(\d{1,2}):(\d\d)(?![\d:])", lambda m: f"{int(m[1])}点" + ("" if m[2] == "00" else f"{m[2]}分"), text)
    else:
        text = re.sub(r"\b(\d{1,2}(?::\d\d)?)\s*([ap])\.?m\b\.?", lambda m: f"{m[1]} {m[2].upper()}.M.", text, flags=re.I)
        text = re.sub(r"(\d+(?:\.\d+)?)\s*°C?", r"\1 degrees", text)
        text = re.sub(r"(\d)\s*%", r"\1 percent", text)
    text = re.sub(r"([。.!?！？，,；;])[\s。.，,；;]*(?=[。.，,；;])", r"\1", text)
    return re.sub(r"\s+", " ", text).strip()


def parts(text: str) -> list[str]:
    """Whole sentences together, as long as the engine can hold its tone."""
    done: list[str] = []
    for one in re.findall(r".+?(?:[。！？；]+|[.!?;]+(?=\s|$)|$)", text):
        while len(one) > PART:
            cut = max(one.rfind(mark, 20, PART) for mark in "，,、 ") + 1 or PART
            done.append(one[:cut])
            one = one[cut:]
        if done and len(done[-1]) + len(one) <= PART:
            done[-1] += one
        else:
            done.append(one)
    done = [one.strip() for one in done if one.strip(" 。.!?！？；;,，")]
    return [one if one[-1] in "。.!?！？；;，,、" else one + ("。" if language(one) == "zh" else ".") for one in done]


SENTENCES = re.compile(r".*(?:[。！？；\n]|[.!?](?=\s))", re.S)


class Script:
    """An answer that is read out while it is still being written: whole sentences, as they come."""

    def __init__(self, stop: threading.Event) -> None:
        self.stop = stop
        self.lines: queue.Queue = queue.Queue()
        self.given = ""

    def more(self, text: str) -> None:
        """`text`: the answer so far."""
        if text.startswith(self.given) and (whole := SENTENCES.match(text, len(self.given))):
            self.lines.put(whole[0])
            self.given = text[:whole.end()]

    def end(self, text: str) -> None:
        """`text`: the whole answer. It is another one when the model thought again after its first words."""
        self.lines.put(text[len(self.given):] if text.startswith(self.given) else text)
        self.lines.put(None)

    def __iter__(self):
        while not self.stop.is_set():
            try:
                text = self.lines.get(timeout=0.1)
            except queue.Empty:
                continue
            while text is not None and not self.lines.empty() and self.lines.queue[0] is not None:
                text += self.lines.get()
            if text is None:
                return
            yield text


def sentences(text):
    """(language, one breath) for a text, or for every text of a Script. An answer in Chinese keeps the Chinese voice for its English sentences."""
    tongue = "en"
    for one in [text] if isinstance(text, str) else text:
        plain = speakable(one)
        tongue = "zh" if tongue == "zh" else language(plain)
        for breath in parts(plain):
            yield tongue, breath


def chosen(config: dict, tongue: str) -> str:
    name = config.get(f"voice_{tongue}")
    return name if name in VOICES[tongue] else VOICES[tongue][0]


def speed(config: dict) -> float:
    wanted = config.get("voice_speed")
    return min(FASTEST, max(SLOWEST, wanted)) if isinstance(wanted, (int, float)) else 1.0


class Pace:
    """Plays speech faster or slower at the same pitch: pieces of 40 ms, joined where their waves match."""
    SEQUENCE, OVERLAP, SEEK = 640, 128, 240

    def __init__(self, factor: float) -> None:
        self.step = factor * (self.SEQUENCE - self.OVERLAP)
        self.waiting = array.array("h")
        self.tail: array.array | None = None
        self.skip = 0.0

    def _best(self) -> int:
        """Where the sound goes on most like the end of the piece before."""
        def likeness(at: int, every: int) -> float:
            there = self.waiting[at:at + self.OVERLAP:every]
            return sum(map(operator.mul, self.tail[::every], there)) / math.sqrt(sum(map(operator.mul, there, there)) + 1)
        near = max(range(0, self.SEEK, 4), key=lambda at: likeness(at, 4))
        return max(range(max(0, near - 3), min(self.SEEK, near + 4)), key=lambda at: likeness(at, 1))

    def _joined(self, at: int) -> array.array:
        return array.array("h", ((old * (self.OVERLAP - n) + new * n) // self.OVERLAP for n, (old, new) in enumerate(zip(self.tail, self.waiting[at:at + self.OVERLAP]))))

    def more(self, samples: bytes) -> bytes:
        self.waiting.frombytes(samples)
        made = array.array("h")
        while len(self.waiting) >= max(self.SEEK + self.SEQUENCE, int(self.skip + self.step) + 1):
            at = self._best() if self.tail else 0
            made += self._joined(at) if self.tail else self.waiting[:self.OVERLAP]
            made += self.waiting[at + self.OVERLAP:at + self.SEQUENCE - self.OVERLAP]
            self.tail = self.waiting[at + self.SEQUENCE - self.OVERLAP:at + self.SEQUENCE]
            self.skip += self.step
            del self.waiting[:int(self.skip)]
            self.skip %= 1
        return made.tobytes()

    def end(self) -> bytes:
        if self.tail and len(self.waiting) >= self.OVERLAP:
            return (self._joined(0) + self.waiting[self.OVERLAP:]).tobytes()
        return (self.tail or self.waiting).tobytes()


class Voice:
    def __init__(self, note) -> None:
        self.note = note
        self.lock = threading.Lock()          # one answer at a time
        self.starting = threading.Lock()
        self.proc: subprocess.Popen | None = None
        self.job = 0
        self.used = 0.0
        self.played: int | None = None        # samples, as the badge tells it
        self.dry = self.lost = 0
        self.may_send = self.counted = 0.0

    def close(self) -> None:
        proc, self.proc = self.proc, None
        if proc:
            proc.kill()
            proc.wait()

    def rest(self) -> None:
        """Called now and then: gives the memory back."""
        if self.proc and time.monotonic() - self.used > IDLE_S and self.lock.acquire(blocking=False):
            try:
                self.close()
            finally:
                self.lock.release()

    def wake(self) -> None:
        """Loads the engine while somebody still speaks. It takes a second."""
        self.used = time.monotonic()
        if not ENGINE.exists():
            return
        with self.starting:
            if self.proc and self.proc.poll() is None:
                return
            self.proc = subprocess.Popen([str(ENGINE), str(MODEL)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                         stderr=subprocess.DEVNULL)

    def _made_here(self, breaths, stop: threading.Event):
        self.wake()
        proc, config = self.proc, keybox_today.load_config()
        for tongue, one in breaths:
            name = chosen(config, tongue)
            self.job += 1
            proc.stdin.write(f"{self.job}\t{name}\t{LANGUAGES[tongue]}\t{one}\n".encode("utf-8"))
            proc.stdin.flush()
            while True:
                head = proc.stdout.read(8)
                if len(head) < 8:
                    raise OSError("the voice engine ended")
                job, size = struct.unpack(">II", head)
                sound = proc.stdout.read(size)
                if job == self.job and not size:
                    break
                if job == self.job:
                    yield sound
                if stop.is_set():
                    proc.stdin.write(b"0\t\t\t\n")
                    proc.stdin.flush()
                    return

    @staticmethod
    def _made_by_macos(breaths, stop: threading.Event):
        with tempfile.TemporaryDirectory(prefix="keybox-voice-") as folder:
            path = Path(folder) / "a.wav"
            for tongue, one in breaths:
                if stop.is_set():
                    return
                subprocess.run(["/usr/bin/say", "-v", MACOS[tongue], "-o", str(path), "--data-format=LEI16@16000", "-f", "-"],
                               input=one.encode("utf-8"), check=True, timeout=30, capture_output=True)
                with wave.open(str(path)) as made:
                    yield made.readframes(made.getnframes())

    def sound(self, text: str | Script, stop: threading.Event):
        """16 kHz s16 samples of the text, as they get ready."""
        breaths, tried = sentences(text), []

        def kept():
            for one in breaths:
                tried.append(one)
                yield one

        made, source, factor = 0, self._made_here if ENGINE.exists() else self._made_by_macos, speed(keybox_today.load_config())
        pace = Pace(factor * (PACE if source == self._made_here else 1))
        try:
            for part in source(kept(), stop):
                made += len(part)
                yield pace.more(part)
            yield pace.end()
        except (OSError, ValueError, AttributeError, subprocess.SubprocessError) as error:
            self.note(f"The voice stopped: {type(error).__name__}: {error}")
            self.close()
            if not made and source == self._made_here:
                yield from self._made_by_macos(itertools.chain(tried, breaths), stop)

    def heard(self, given: dict) -> None:
        """The badge tells how much it has played."""
        played, self.dry, self.lost = (int(given.get(key) or 0) for key in ("n", "dry", "lost"))
        self.played = played

    def _room(self, sent: int, began: float, burst: int, stop: threading.Event) -> bool:
        """Waits until the badge has room for one more piece, and has read the ones before it."""
        while burst and not stop.is_set():
            now = time.monotonic()
            self.may_send, self.counted = min(burst, self.may_send + (now - self.counted) * PIECES_S), now
            if self.may_send >= 1:
                self.may_send -= 1
                break
            stop.wait(0.005)
        last, since = self.played, time.monotonic()
        while not stop.is_set():
            now, played = time.monotonic(), self.played
            if played is None:
                if began + sent / RATE - AHEAD_S <= now:
                    return True
            elif sent + PIECE - played <= HOLDS:
                return True
            if played != last:
                last, since = played, now
            if now - since > GONE_S:
                return False
            stop.wait(0.01)
        return False

    def speak(self, text: str | Script, link, stop: threading.Event) -> float:
        """Sends the words to the badge, as much as it has room for. Returns the seconds of sound."""
        with self.lock:
            sent, began, store = 0, 0.0, b""
            for part in itertools.chain(self.sound(text, stop), (None,)):
                store += part or b""
                if not sent and (not store or part and len(store) < START * 2):
                    continue
                if not sent:
                    self.played, self.dry, self.lost = None, 0, 0
                    link.send({"t": "voice", "on": True})
                while store and (len(store) >= PIECE * 2 or part is None):
                    began = max(began, time.monotonic() - sent / RATE)          # the engine was late, and the badge waited
                    if not self._room(sent, began, link.voice_burst, stop):
                        stop.set()
                        break
                    link.send_voice(mulaw(store[:PIECE * 2]), sent)
                    sent += len(store[:PIECE * 2]) // 2
                    store = store[PIECE * 2:]
            if sent:
                link.send({"t": "voice", "on": False})
            self.used = time.monotonic()
            return sent / RATE
