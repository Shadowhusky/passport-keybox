"""`keybox voice`: gets the natural voice onto this Mac, and lets its owner choose one."""
from __future__ import annotations
import hashlib
import shutil
import subprocess
import sys
import tempfile
import threading
import wave
from pathlib import Path

import keybox_today
from keybox_speech import RATE
from keybox_voice import FOLDER, MODEL, PYTHON, READY, VOICES, Voice, chosen, language

PACKAGES = ["numpy==2.6.0", "onnxruntime==1.32.0", "sentencepiece==0.2.3"]
SOURCES = {
    "moss_audio": "https://huggingface.co/OpenMOSS-Team/MOSS-Audio-Tokenizer-Nano-ONNX/resolve/ceff0d0749bfb3fa2d61149794ec6feef0d1e1ae/",
    "codec": "https://huggingface.co/OpenMOSS-Team/MOSS-Audio-Tokenizer-Nano-ONNX/resolve/ceff0d0749bfb3fa2d61149794ec6feef0d1e1ae/",
    "": "https://huggingface.co/OpenMOSS-Team/MOSS-TTS-Nano-100M-ONNX/resolve/1a901c370ea95b087bb36ed0b6e227c51c9801ef/",
}
FILES = {      # sha256, bytes
    "browser_poc_manifest.json": ("097d80e993dc29f0bae427590b4f77084a161cb578b50d82c29f455d5faa9eee", 503354),
    "tts_browser_onnx_meta.json": ("3edf25232dcd0af3d061c837e9a968a39e2f8592e06777d740503c4f2244f95c", 4487),
    "tokenizer.model": ("c353ee1479b536bf414c1b247f5542b6607fb8ae91320e5af1781fee200fddff", 470897),
    "moss_tts_prefill.onnx": ("d56126dcd0574c2f15d98fc6b35eda68d0386b5bd9c5e38e28548d6f2ea8f3db", 283305),
    "moss_tts_decode_step.onnx": ("698cbc2fc1c2feca16e5895614ed52bbb32ded10f236c076f477b2e69abf32d8", 291483),
    "moss_tts_local_fixed_sampled_frame.onnx": ("40cdb00efc171c450cf91468e01429caa41b0252222cd308e978f58fe354afa8", 471262),
    "moss_tts_global_shared.data": ("bce8312c3df6a44545302cae229b61054fe0672e0b252ba59cba47adeed831dc", 440813568),
    "moss_tts_local_shared.data": ("bae7782032c0fb12490ab42afe009f87ae6c75a0f0596fc7b5c08e4d5ee93916", 229678080),
    "codec_browser_onnx_meta.json": ("3e291c883bb7d11ff2fe8e964e3e495519760358859f35c951254c7741592731", 17036),
    "moss_audio_tokenizer_decode_step.onnx": ("9527c86a29e1837edec1f74db57d5eeaadb3a715af3382703566460afed25855", 351400),
    "moss_audio_tokenizer_decode_shared.data": ("e69d52e0f4e84ca27850557ee54face46632d3a5a16c89bd246c7c408466dcad", 44198912),
}


def is_good(path: Path, digest: str, size: int) -> bool:
    if not path.exists() or path.stat().st_size != size:
        return False
    with open(path, "rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest() == digest


def fetch(name: str, digest: str, size: int) -> None:
    path = MODEL / name
    if is_good(path, digest, size):
        return
    base = next(url for start, url in SOURCES.items() if name.startswith(start))
    part = path.with_name(name + ".part")
    if part.exists() and part.stat().st_size >= size:
        part.unlink()
    print(f"{name}, {max(1, size // 1_000_000)} MB", flush=True)
    done = subprocess.run(["/usr/bin/curl", "-fL", "--progress-bar", "--retry", "3", "-C", "-", "-o", str(part), base + name])
    if done.returncode or not is_good(part, digest, size):
        if part.exists() and part.stat().st_size >= size:
            part.unlink()
        raise SystemExit("The download did not arrive whole. Run `keybox voice install` again: it goes on from here.")
    part.rename(path)


def install() -> None:
    need = sum(size for name, (digest, size) in FILES.items() if not (MODEL / name).exists())
    FOLDER.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(FOLDER).free < need + 1_000_000_000:
        raise SystemExit(f"Not enough free space: this needs {(need + 1_000_000_000) / 1e9:.1f} GB.")
    print(f"The voice is MOSS-TTS-Nano (Apache 2.0). It runs on this Mac only. To download: {need // 1_000_000} MB from huggingface.co, and three Python packages.")
    READY.unlink(missing_ok=True)
    MODEL.mkdir(exist_ok=True)
    if not PYTHON.exists():
        subprocess.run([sys.executable, "-m", "venv", str(FOLDER / "venv")], check=True)
    subprocess.run([str(PYTHON), "-m", "pip", "install", "--quiet", "--disable-pip-version-check", "--only-binary", ":all:", *PACKAGES], check=True)
    for name, (digest, size) in FILES.items():
        fetch(name, digest, size)
    READY.write_text("1\n")
    print("Ready. The badge speaks its answers with this voice from now on.")
    print("Hear one: keybox voice try    Choose another: keybox voice " + " | ".join(VOICES["zh"][:3] + VOICES["en"][:2]))


def remove() -> None:
    shutil.rmtree(FOLDER, ignore_errors=True)
    print("The voice is gone from this Mac. Answers are spoken by macOS again, or not at all: Settings, Speak answers, on the badge.")


def hear(text: str) -> None:
    voice = Voice(print)
    try:
        sound = b"".join(voice.sound(text, threading.Event()))
    finally:
        voice.close()
    with tempfile.TemporaryDirectory() as folder:
        path = str(Path(folder) / "voice.wav")
        with wave.open(path, "wb") as file:
            file.setnchannels(1)
            file.setsampwidth(2)
            file.setframerate(RATE)
            file.writeframes(sound)
        subprocess.run(["/usr/bin/afplay", path], check=True)


def run(rest: list[str]) -> None:
    config = keybox_today.load_config()
    names = {name.lower(): (tongue, name) for tongue, all_names in VOICES.items() for name in all_names}
    what = rest[0].lower() if rest else ""
    if what == "install":
        install()
    elif what == "remove":
        remove()
    elif what == "try":
        for text in [" ".join(rest[1:])] if rest[1:] else ["好了，日历打开了。你下一个会是下午三点。", "Done. Your next meeting is at three, and it looks like rain."]:
            print(f"{chosen(config, language(text)) if READY.exists() else 'macOS'}: {text}", flush=True)
            hear(text)
    elif what in names:
        tongue, name = names[what]
        config[f"voice_{tongue}"] = name
        keybox_today.save_config(config)
        print(f"{'Chinese' if tongue == 'zh' else 'English'} answers are spoken by {name} now.")
    elif what:
        raise SystemExit("Usage: keybox voice [install | remove | try [TEXT] | NAME]")
    else:
        print("Voice: " + (f"{chosen(config, 'zh')} for Chinese, {chosen(config, 'en')} for English" if READY.exists() else "macOS. A natural one: keybox voice install"))
        for tongue, all_names in VOICES.items():
            print(f"  {'Chinese' if tongue == 'zh' else 'English'}: {', '.join(all_names)}")
