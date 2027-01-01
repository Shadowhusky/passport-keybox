"""Speech from the badge: µ-law audio in, text out. whisper.cpp runs on the CPU only."""
from __future__ import annotations
import array
import contextlib
import ctypes
import json
import os
import re
import shutil
import subprocess
import tempfile
import threading
import wave
from pathlib import Path

RATE = 16000
MAX_SECONDS = 120
WHISPER = Path("/opt/homebrew/bin/whisper-cli")
MODELS = Path.home() / ".cache" / "whisper.cpp"
LARGE = "ggml-large-v3-turbo-q5_0.bin"
SMALL = "ggml-base.bin"
# More threads win half a second on a free Mac and lose ten on a busy one, where they wait for each other.
THREADS = min(8, os.cpu_count() or 8)
# Below 512 the large model repeats itself or loses commas.
CONTEXT_LEAST, CONTEXT_ALL = 512, 1500
EARLY = 2.5
WORDS = "Claude Code, Codex, pull request, commit, deploy, GitHub."
PROMPTS = {
    "zh": "以下是普通话的句子，夹杂 Claude Code、Codex、pull request、commit、deploy、GitHub 这样的 English 单词。",
    "en": WORDS,
}
HEAR = Path(__file__).with_name("keyboxhear")
CJK = "\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff"

NOTHING_SAID = re.compile(
    r"thank(s| you)( (so|very) much)?( for (watching|listening|your attention))?( everyone)?|please subscribe|subscribe|bye( bye)?|you|"
    r"see you( (next time|in the next video))?|"
    r"谢谢(大家)?(的?(观看|收看|收听))?|(感谢|多谢)(大家|您|你)?的?(观看|收看|收听|聆听).*|下期再见|我们下期再见|"
    r"(中文)?字幕(由|by|志愿者|提供|制作|组).*|.*(amara\.?org|明镜与?点点|请不吝点赞).*|(请)?(点赞)?订阅.*转发.*|"
    r"subtitles? by.*|transcri(bed|ption) by.*|ご視聴ありがとうございました|시청해 ?주셔서 감사합니다", re.I)


def _mulaw_table() -> list[int]:
    table = []
    for byte in range(256):
        value = ~byte & 0xFF
        size = ((((value & 0x0F) << 3) + 0x84) << ((value >> 4) & 7)) - 0x84
        table.append(-size if value & 0x80 else size)
    return table


MULAW = _mulaw_table()


class Recording:
    def __init__(self, purpose: str) -> None:
        self.number = None          # of the question that a "reply" answers
        self.purpose = purpose
        self.say = False            # whether the badge wants to hear the answer
        self.part = False           # whether it shows an answer that still grows
        self.stop = threading.Event()         # set when the badge no longer waits for it
        self.samples = array.array("h")
        self.levels: list[float] = []
        self.language: str | None = None
        self.early: threading.Thread | None = None

    @property
    def seconds(self) -> float:
        return len(self.samples) / RATE

    def add(self, mulaw: bytes) -> None:
        room = MAX_SECONDS * RATE - len(self.samples)
        part = [MULAW[b] for b in mulaw[:max(0, room)]]
        if not part:
            return
        self.samples.extend(part)
        middle = sum(part) / len(part)
        self.levels.append((sum((x - middle) ** 2 for x in part) / len(part)) ** 0.5)

    def is_silent(self) -> bool:
        """Speech goes up and down. Noise of a room keeps its level."""
        if len(self.levels) < 5:
            return True
        floor = sorted(self.levels)[len(self.levels) // 10]
        return sum(level > max(90, 2.5 * floor) for level in self.levels) < 5


def _core_foundation():
    cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    cf.CFStringCreateWithBytes.restype = cf.CFStringCreateMutableCopy.restype = ctypes.c_void_p
    cf.CFStringCreateWithBytes.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_long, ctypes.c_uint32, ctypes.c_bool]
    cf.CFStringCreateMutableCopy.argtypes = [ctypes.c_void_p, ctypes.c_long, ctypes.c_void_p]
    cf.CFStringTransform.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_bool]
    cf.CFStringTransform.restype = ctypes.c_bool
    cf.CFStringGetLength.argtypes = [ctypes.c_void_p]
    cf.CFStringGetLength.restype = ctypes.c_long
    cf.CFStringGetCString.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_long, ctypes.c_uint32]
    cf.CFStringGetCString.restype = ctypes.c_bool
    cf.CFRelease.argtypes = [ctypes.c_void_p]
    return cf


def simplified(text: str) -> str:
    """Traditional characters as simplified ones, by the tables of macOS."""
    if not re.search(f"[{CJK}]", text):
        return text
    utf8 = 0x08000100
    cf = _core_foundation()

    def string(value: str):
        raw = value.encode("utf-8")
        return cf.CFStringCreateWithBytes(None, raw, len(raw), utf8, False)

    source, name = string(text), string("Hant-Hans")
    changed = cf.CFStringCreateMutableCopy(None, 0, source)
    try:
        if not cf.CFStringTransform(changed, None, name, False):
            return text
        room = cf.CFStringGetLength(changed) * 4 + 1
        buffer = ctypes.create_string_buffer(room)
        return buffer.value.decode("utf-8") if cf.CFStringGetCString(changed, buffer, room, utf8) else text
    finally:
        for one in (source, name, changed):
            cf.CFRelease(one)


def tidy(text: str) -> str:
    """Punctuation and spaces as people write them, in both languages."""
    full = {",": "，", ";": "；", ":": "：", "?": "？", "!": "！", ".": "。"}
    text = re.sub(rf"([{CJK}])\s+(?=[{CJK}])", r"\1", text)
    text = re.sub(rf"(?<=[{CJK}])\s*([,;:?!])\s*|([,;:?!])\s*(?=[{CJK}])", lambda m: full[m.group(1) or m.group(2)], text)
    text = re.sub(rf"(?<=[{CJK}])\.(?=\s|$)", "。", text)
    # A sentence only in English keeps English marks.
    text = re.sub(rf"([^{CJK}。！？.!?]+)([。，？！])", lambda m: _english_end(m), text)
    text = re.sub(rf"(?<=[{CJK}])(?=[A-Za-z])|(?<=[A-Za-z])(?=[{CJK}])", " ", text)
    text = re.sub(r"\s*([，。；：？！、])\s*", r"\1", text)
    return re.sub(r"\s+", " ", text).strip()


def _english_end(match: re.Match) -> str:
    words, mark = match.group(1), match.group(2)
    if match.start() and not re.search(r"[。！？.!?]\s*$", match.string[:match.start()]):
        return match.group(0)
    if len(re.findall(r"[A-Za-z]+", words)) < 2 or "，" in words:
        return match.group(0)
    return words + {"。": ". ", "，": ", ", "？": "? ", "！": "! "}[mark]


def joined(output: str) -> str:
    parts = [re.sub(r"^\[[\d:.]+ --> [\d:.]+\]\s*", "", line).strip() for line in output.splitlines()]
    return " ".join(part for part in parts if part)


def cleaned(output: str) -> str:
    """What was said, or nothing when these are only words that whisper makes up in silence."""
    text = joined(output)
    text = re.sub(r"[\[(（【*][^\])）】*]{0,40}[\])）】*]|[♪♫]", " ", text)
    text = tidy(simplified(text))
    if not re.search(rf"[\w{CJK}]", text):
        return ""
    bare = re.sub(r"[\s.,!?，。！？、…]+", " ", text).strip()
    pieces = [piece for piece in re.split(r"[.!?。！？]+\s*", text) if piece.strip()]
    if NOTHING_SAID.fullmatch(bare) or all(NOTHING_SAID.fullmatch(piece.strip(" ,，")) for piece in pieces):
        return ""
    letters = re.sub(r"\W+", "", text).lower()
    if len(letters) > 5 and any(letters in re.sub(r"\W+", "", prompt).lower() for prompt in PROMPTS.values()):
        return ""
    return text


LOOPS = (re.compile(r"(\S.{0,40}?)\1{5,}"), re.compile(r"(\S.{11,}?)(?:\s*\1){2,}"), re.compile(r"(\S.{1,40}?[。.!?！？]\s*)\1{2,}"))


def repeats(text: str) -> bool:
    return any(loop.search(text) for loop in LOOPS)


class Speech:
    def __init__(self) -> None:
        self.folder = Path(tempfile.mkdtemp(prefix="keybox-speech-"))

    @property
    def model(self) -> Path | None:
        if not WHISPER.exists():
            return None
        return next((MODELS / name for name in (LARGE, SMALL) if (MODELS / name).exists()), None)

    def close(self) -> None:
        shutil.rmtree(self.folder, ignore_errors=True)

    @contextlib.contextmanager
    def _wav(self, samples: array.array):
        self.folder.mkdir(mode=0o700, exist_ok=True)      # macOS clears out old temporary folders
        fd, name = tempfile.mkstemp(suffix=".wav", dir=self.folder)
        try:
            with os.fdopen(fd, "wb") as file, wave.open(file, "wb") as out:
                out.setnchannels(1)
                out.setsampwidth(2)
                out.setframerate(RATE)
                out.writeframes(samples.tobytes())
            yield name
        finally:
            os.unlink(name)

    def _run(self, model: Path, samples: array.array, *options: str) -> str:
        with self._wav(samples) as name:
            done = subprocess.run([str(WHISPER), "-ng", "-m", str(model), "-f", name, *options],
                                  stdin=subprocess.DEVNULL, capture_output=True, timeout=180)
        if done.returncode:
            raise RuntimeError(f"whisper-cli ended with {done.returncode}")
        out = done.stdout.decode("utf-8", "ignore")
        return out + done.stderr.decode("utf-8", "ignore") if "-dl" in options else out

    def hear(self, recording: Recording) -> list[str]:
        """What was said, in 0.2 s, by the recogniser of macOS 26: the likelier language first, a second one only if it is close."""
        if recording.is_silent():
            return []
        found = []
        if HEAR.exists():
            with self._wav(recording.samples) as name:
                for more in ([], ["--install"]):          # each build of the tool has to reserve the languages once
                    done = subprocess.run([str(HEAR), name, "zh-CN", "en-US", *more], stdin=subprocess.DEVNULL, capture_output=True,
                                          text=True, timeout=120)
                    answers = [json.loads(line) for line in done.stdout.splitlines() if line.startswith("{")]
                    if not any(one.get("err") == "missing" for one in answers):
                        break
            found = sorted((one for one in answers if one.get("text")), key=lambda one: -one["sure"])
        if not found:
            text = self.text_of(recording)
            return [text] if text else []
        return [simplified(one["text"]) for one in found if one["sure"] > found[0]["sure"] - 0.3]

    def _detect(self, samples: array.array, sure: float = 0.0) -> str | None:
        """zh or en, by the small model. The large one would need a second pass for it."""
        if not (MODELS / SMALL).exists():
            return None
        out = self._run(MODELS / SMALL, samples, "-dl", "-l", "auto", "-t", "4")
        found = re.search(r"auto-detected language: (\w+) \(p = ([\d.]+)\)", out)
        if not found or float(found.group(2)) < sure:
            return None
        return "zh" if found.group(1) in ("zh", "yue", "ja", "ko", "jw") else "en"

    def listen_early(self, recording: Recording) -> None:
        """Finds out the language while somebody still speaks."""
        if recording.early or recording.seconds < EARLY or recording.is_silent():
            return
        samples = recording.samples[:]

        def look() -> None:
            try:
                recording.language = self._detect(samples, sure=0.8)
            except (OSError, RuntimeError, subprocess.SubprocessError):
                pass

        recording.early = threading.Thread(target=look, daemon=True)
        recording.early.start()

    def text_of(self, recording: Recording) -> str:
        """An empty text means that nothing was said."""
        model = self.model
        if not model:
            raise LookupError("no speech model")
        if recording.is_silent():
            return ""
        if recording.early:
            recording.early.join()
        language = recording.language or self._detect(recording.samples)
        options = ["-np", "-t", str(THREADS), "-l", language or "auto", "--prompt", PROMPTS.get(language or "zh", WORDS)]
        context = 0
        if recording.seconds < 25:
            context = min(CONTEXT_ALL, max(CONTEXT_LEAST, int(recording.seconds * 50) + 200))
        text = joined(self._run(model, recording.samples, *options, "-ac", str(context)))
        if context and repeats(text):
            text = joined(self._run(model, recording.samples, *options))
        for loop in LOOPS:
            text = loop.sub(r"\1", text)
        return cleaned(text)
