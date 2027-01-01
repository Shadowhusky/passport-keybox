"""`keybox voice`: gets the natural voice onto this Mac, and lets its owner choose one."""
from __future__ import annotations
import hashlib
import os
import platform
import re
import shutil
import subprocess
import tarfile
import tempfile
import threading
import wave
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import keybox_today
from keybox_speech import RATE
from keybox_voice import ENGINE, FASTEST, FOLDER, MODEL, SLOWEST, STEP, VOICES, Voice, chosen, language, speed

MODEL_URL = "https://huggingface.co/Qwen/Qwen3-TTS-12Hz-0.6B-CustomVoice/resolve/85e237c12c027371202489a0ec509ded67b5e4b5/"
FILES = {      # sha256, bytes
    "config.json": ("81aca2b6fac304944d8acf345272d8a9a727d5fc2e2e66b222ab4729340c7455", 4908),
    "generation_config.json": ("f1b90b4513f3b34c62851049e2492d7b4c5940daf1276f89c82b8ef04127f3aa", 245),
    "merges.txt": ("599bab54075088774b1733fde865d5bd747cbcc7a547c5bc12610e874e26f5e3", 1671839),
    "tokenizer_config.json": ("dc3c31c3bdaedd5016382bb3cbe07323026775ad51f5a4fb564505992ae4a670", 7344),
    "vocab.json": ("ca10d7e9fb3ed18575dd1e277a2579c16d108e32f27439684afa0e10b1440910", 2776833),
    "model.safetensors": ("bc3c7e785eb961179c25450d1acff03f839e0002f2f3a5aeb67b5735c0fa2adb", 1811626576),
    "speech_tokenizer/config.json": ("ee65bb901c876664ab8707c487157aa1a6ee57c65969b28fb5ec9dc211e68167", 2336),
    "speech_tokenizer/model.safetensors": ("836b7b357f5ea43e889936a3709af68dfe3751881acefe4ecf0dbd30ba571258", 682293092),
}
SOURCE_URL = "https://github.com/gabriele-mastrapasqua/qwen3-tts/archive/ef339be58a778b062e1c14382347964552eae007.tar.gz"
SOURCE_DIGEST = "d766db6778d3dc1bb0777d2c53a572c67d98dd2b58f8063cfd69a86b1b420b49"          # over the files that are used: GitHub may pack the same files differently one day
SOURCES = [f"qwen_tts{part}.c" for part in ("", *(f"_{name}" for name in (
    "kleidi", "q8repack", "q4export", "gguf", "talker", "code_predictor", "speech_decoder", "kernels", "dispatch", "costmap", "sd_gemm", "thread",
    "kernels_generic", "kernels_neon", "kernels_avx", "audio", "emotion", "compose", "sampling", "tokenizer", "voice_clone", "speech_encoder")))]
SOURCES += ["qwen_json.c", "vendor/lz4.c"]
FLAGS = ["-O3", "-mcpu=apple-m1", "-ffast-math", "-w", '-DQWEN_SIMD_PROFILE="native"', "-DUSE_BLAS", "-DACCELERATE_NEW_LAPACK",
         "-Dpthread_create=keybox_thread_create",          # so that our file sets the priority of its threads
         "-I.", "-Ivendor", "-Ithird_party/ingot/include"]
OLD = ("venv", "model", "ready")          # of the voice before this one


def is_good(path: Path, digest: str, size: int) -> bool:
    if not path.exists() or path.stat().st_size != size:
        return False
    with open(path, "rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest() == digest


def fetch(name: str, digest: str, size: int) -> None:
    path = MODEL / name
    if is_good(path, digest, size):
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    part = path.with_name(path.name + ".part")
    if part.exists() and part.stat().st_size >= size:
        part.unlink()
    print(f"{name}, {max(1, size // 1_000_000)} MB", flush=True)
    done = subprocess.run(["/usr/bin/curl", "-fL", "--progress-bar", "--retry", "3", "-C", "-", "-o", str(part), MODEL_URL + name])
    if done.returncode or not is_good(part, digest, size):
        if part.exists() and part.stat().st_size >= size:
            part.unlink()
        raise SystemExit("The download did not arrive whole. Run `keybox voice install` again: it goes on from here.")
    part.rename(path)


def unpack(archive: Path, folder: Path) -> str:
    """Takes the C files out of the archive. Returns their digest."""
    digest = hashlib.sha256()
    with tarfile.open(archive) as tar:
        found = {one.name.split("/", 1)[1]: one for one in tar if one.isfile() and one.name.endswith((".c", ".h", ".inc")) and "/" in one.name}
        for name in sorted(found):
            data = tar.extractfile(found[name]).read()
            digest.update(f"{name}\0{len(data)}\0".encode() + data)
            path = (folder / name).resolve()
            if not path.is_relative_to(folder.resolve()):
                raise SystemExit("The archive of the engine is not what it should be.")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    return digest.hexdigest()


def build() -> None:
    """The engine is built here, from its source and ours. It takes some seconds."""
    if subprocess.run(["/usr/bin/xcode-select", "-p"], capture_output=True).returncode:
        raise SystemExit("The engine is built on this Mac, and that needs Apple's command line tools: xcode-select --install")
    print("The engine, 59 MB", flush=True)
    with tempfile.TemporaryDirectory(prefix="keybox-voice-") as name:
        work, source = Path(name), Path(name) / "source"
        source.mkdir()
        if subprocess.run(["/usr/bin/curl", "-fsSL", "--retry", "3", "-o", str(work / "engine.tar.gz"), SOURCE_URL]).returncode:
            raise SystemExit("The download did not arrive. Run `keybox voice install` again: it goes on from here.")
        if unpack(work / "engine.tar.gz", source) != SOURCE_DIGEST:
            raise SystemExit("The engine that arrived is not the one this was tested with, so it is not used.")
        (source / "qwen_build_id.h").write_text("".join(f'#define QWEN_BUILD_{key} "keybox"\n' for key in ("GIT_REV", "SOURCE_FP", "SIMD")))
        files = [*SOURCES, *sorted(str(path.relative_to(source)) for path in (source / "third_party/ingot/src").glob("*.c")),
                 str(Path(__file__).resolve().with_name("keybox_voice_engine.c"))]

        def compiled(number: int) -> subprocess.CompletedProcess:
            return subprocess.run(["/usr/bin/clang", *FLAGS, "-c", files[number], "-o", str(work / f"{number}.o")], cwd=source, capture_output=True, text=True)

        with ThreadPoolExecutor(os.cpu_count()) as pool:
            results = list(pool.map(compiled, range(len(files))))
        results.append(subprocess.run(["/usr/bin/clang", "-o", str(work / "engine"), *(str(work / f"{number}.o") for number in range(len(files))),
                                       "-framework", "Accelerate"], capture_output=True, text=True))
        if bad := next((one for one in results if one.returncode), None):
            raise SystemExit("The engine could not be built:\n" + bad.stderr[-1500:])
        shutil.copy2(work / "engine", ENGINE.with_suffix(".new"))
        ENGINE.with_suffix(".new").rename(ENGINE)


def install() -> None:
    if platform.machine() != "arm64":
        raise SystemExit("The natural voice needs a Mac with Apple silicon. Answers are spoken by macOS here.")
    need = sum(size for name, (digest, size) in FILES.items() if not (MODEL / name).exists())
    FOLDER.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(FOLDER).free < need + 1_000_000_000:
        raise SystemExit(f"Not enough free space: this needs {(need + 1_000_000_000) / 1e9:.1f} GB.")
    print(f"The voice is Qwen3-TTS (Apache 2.0). It runs on this Mac only. To download: {need / 1e9:.1f} GB from huggingface.co, and the engine from github.com.")
    for name, (digest, size) in FILES.items():
        fetch(name, digest, size)
    build()
    for name in OLD:
        path = FOLDER / name
        shutil.rmtree(path, ignore_errors=True) if path.is_dir() else path.unlink(missing_ok=True)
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
            print(f"{chosen(config, language(text)) if ENGINE.exists() else 'macOS'}: {text}", flush=True)
            hear(text)
    elif what in names:
        tongue, name = names[what]
        config[f"voice_{tongue}"] = name
        keybox_today.save_config(config)
        print(f"{'Chinese' if tongue == 'zh' else 'English'} answers are spoken by {name} now.")
    elif what in ("faster", "slower", "normal") or re.fullmatch(r"\d(\.\d+)?", what):
        now = speed(config)
        wanted = {"faster": now + STEP, "slower": now - STEP, "normal": 1.0}.get(what) or float(what)
        config["voice_speed"] = round(min(FASTEST, max(SLOWEST, wanted)), 2)
        keybox_today.save_config(config)
        print(f"Answers are spoken at {config['voice_speed']:g} times the normal speed now ({SLOWEST:g} to {FASTEST:g}).")
    elif what:
        raise SystemExit("Usage: keybox voice [install | remove | try [TEXT] | NAME | faster | slower | normal | 1.2]")
    else:
        print("Voice: " + (f"{chosen(config, 'zh')} for Chinese, {chosen(config, 'en')} for English" if ENGINE.exists() else "macOS. A natural one: keybox voice install") + f". Speed {speed(config):g}")
        for tongue, all_names in VOICES.items():
            print(f"  {'Chinese' if tongue == 'zh' else 'English'}: {', '.join(all_names)}")
