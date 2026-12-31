"""Answers spoken on the badge. The voice is made on this Mac: by MOSS-TTS-Nano after `keybox voice install`, by macOS until then."""
from __future__ import annotations
import json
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

HERE = Path(__file__).resolve().parent
FOLDER = Path.home() / ".cache" / "keybox" / "voice"
PYTHON, MODEL = FOLDER / "venv" / "bin" / "python", FOLDER / "model"
READY = FOLDER / "ready"
VOICES = {"zh": ("Xiaoyu", "Yuewen", "Lingyu", "Junhao", "Zhiming", "Weiguo"), "en": ("Ava", "Bella", "Adam", "Nathan")}
MACOS = {"zh": "Tingting", "en": "Samantha"}
PIECE = 480                 # samples in a message
AHEAD_S = 0.42              # the badge holds 0.77 s
IDLE_S = 180                # the engine takes 1.7 GB, so it goes when nobody talks
SENTENCE = 120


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
        text = re.sub(r"\b(\d{1,2}):(\d\d)\b", lambda m: f"{int(m[1])}点" + ("" if m[2] == "00" else f"{m[2]}分"), text)
    else:
        text = re.sub(r"\b(\d{1,2}(?::\d\d)?)\s*([ap])\.?m\b\.?", lambda m: f"{m[1]} {m[2].upper()}.M.", text, flags=re.I)
        text = re.sub(r"(\d+(?:\.\d+)?)\s*°C?", r"\1 degrees", text)
        text = re.sub(r"(\d)\s*%", r"\1 percent", text)
    text = re.sub(r"([。.!?！？，,；;])[\s。.，,；;]*(?=[。.，,；;])", r"\1", text)
    return re.sub(r"\s{2,}", " ", text).strip()


def sentences(text: str) -> list[str]:
    """Short enough to begin at once, long enough to sound like one thought."""
    parts = [one.strip() for one in re.findall(r".+?(?:[。！？；]+|[.!?;]+(?=\s|$)|$)", text) if one.strip(" 。.!?！？；;,，")]
    done: list[str] = []
    for part in parts:
        while len(part) > SENTENCE and (cut := max(part.rfind(mark, 20, SENTENCE) for mark in "，,、 ")) > 0:
            done.append(part[:cut + 1].strip())
            part = part[cut + 1:]
        if done and len(done[-1]) < 6 and len(done) > 1:
            done[-1] += " " + part
        else:
            done.append(part)
    return [one if one[-1] in "。.!?！？；;，,、" else one + ("。" if language(one) == "zh" else ".") for one in done]


def chosen(config: dict, tongue: str) -> str:
    name = config.get(f"voice_{tongue}")
    return name if name in VOICES[tongue] else VOICES[tongue][0]


class Voice:
    def __init__(self, note) -> None:
        self.note = note
        self.lock = threading.Lock()          # one answer at a time
        self.starting = threading.Lock()
        self.proc: subprocess.Popen | None = None
        self.job = 0
        self.used = 0.0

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
        """Loads the engine while somebody still speaks. It takes 2 s."""
        self.used = time.monotonic()
        if not READY.exists():
            return
        with self.starting:
            if self.proc and self.proc.poll() is None:
                return
            self.proc = subprocess.Popen([str(PYTHON), "-I", str(HERE / "keybox_voice_engine.py"), str(MODEL)],
                                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def _made_here(self, text: str, stop: threading.Event):
        tongue = language(text)
        self.wake()
        proc = self.proc
        self.job += 1
        order = {"job": self.job, "voice": chosen(keybox_today.load_config(), tongue), "text": sentences(text)}
        proc.stdin.write(json.dumps(order).encode("ascii") + b"\n")
        proc.stdin.flush()
        while not stop.is_set():
            head = proc.stdout.read(8)
            if len(head) < 8:
                raise OSError("the voice engine ended")
            job, size = struct.unpack(">II", head)
            sound = proc.stdout.read(size)
            if job != self.job:
                continue
            if not size:
                return
            yield sound
        proc.stdin.write(b'{"job":0,"voice":"","text":[]}\n')
        proc.stdin.flush()

    @staticmethod
    def _made_by_macos(text: str, stop: threading.Event):
        with tempfile.TemporaryDirectory(prefix="keybox-voice-") as folder:
            path = Path(folder) / "a.wav"
            for one in sentences(text):
                if stop.is_set():
                    return
                subprocess.run(["/usr/bin/say", "-v", MACOS[language(text)], "-o", str(path), "--data-format=LEI16@16000", "-f", "-"],
                               input=one.encode("utf-8"), check=True, timeout=30, capture_output=True)
                with wave.open(str(path)) as made:
                    yield made.readframes(made.getnframes())

    def sound(self, text: str, stop: threading.Event):
        """16 kHz s16 samples of the text, as they get ready."""
        text = speakable(text)
        if not text:
            return
        made, source = 0, self._made_here if READY.exists() else self._made_by_macos
        try:
            for part in source(text, stop):
                made += len(part)
                yield part
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            self.note(f"The voice stopped: {type(error).__name__}: {error}")
            self.close()
            if not made and source == self._made_here:
                yield from self._made_by_macos(text, stop)

    def speak(self, text: str, link, stop: threading.Event) -> float:
        """Sends the words to the badge as fast as it plays them. Returns the seconds of sound."""
        with self.lock:
            sent, began, store = 0, 0.0, b""
            for part in self.sound(text, stop):
                store += part
                while len(store) >= PIECE * 2:
                    now = time.monotonic()
                    if not sent:
                        link.send({"t": "voice", "on": True})
                        began = now
                    began = max(began, now - sent / RATE)          # the engine was late, and the badge waited
                    stop.wait(max(0.0, began + sent / RATE - AHEAD_S - now))
                    if stop.is_set():
                        break
                    link.send_voice(mulaw(store[:PIECE * 2]))
                    store = store[PIECE * 2:]
                    sent += PIECE
            if sent:
                if store and not stop.is_set():
                    link.send_voice(mulaw(store))
                link.send({"t": "voice", "on": False})
            self.used = time.monotonic()
            return sent / RATE
