#!/usr/bin/env python3
"""Builds the badge UI for this Mac, draws every page in both languages and checks the frames.

  python3 tools/sim/run.py            pages.txt in English and Chinese -> build-host/sim/{en,zh}/*.png
  python3 tools/sim/run.py a.txt b.txt   other scripts, side by side -> build-host/sim/<script>/{en,zh}/*.png
"""
import os, pathlib, re, struct, subprocess, sys, zlib
from concurrent.futures import ThreadPoolExecutor

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
OUT = ROOT / "build-host/sim"
LV = ROOT / "managed_components/lvgl__lvgl"         # downloaded by the firmware build
if not LV.exists():
    LV = ROOT / "build-host/lvgl"
FLAGS = ["-O1", "-g", "-DLV_CONF_INCLUDE_SIMPLE", "-I", HERE / "stubs", "-I", LV, "-I", LV / "src", "-I", ROOT / "main",
         "-I", ROOT / "main/ui", "-I", ROOT / "main/core", "-I", ROOT / "main/services", "-I", ROOT / "components/bsp/include"]


def compile_one(job):
    src, obj, extra = job
    dep = obj.with_suffix(".d")
    if obj.exists() and dep.exists():
        needs = dep.read_text().split(":", 1)[1].replace("\\\n", " ").replace("\\ ", "\0").split()
        if all(os.path.getmtime(p.replace("\0", " ")) <= obj.stat().st_mtime for p in needs if os.path.exists(p.replace("\0", " "))):
            return
    subprocess.run(["clang", *map(str, FLAGS), *extra, "-MMD", "-c", str(src), "-o", str(obj)], check=True)


def fetch_lvgl():
    """The version that the firmware uses, for a copy of the project where it was never built."""
    if LV.exists():
        return
    lock = (ROOT / "dependencies.lock").read_text().split("\n  lvgl/lvgl:", 1)[1]
    version = re.search(r"\n    version: ([\d.]+)", lock).group(1)
    LV.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["git", "clone", "--quiet", "--depth", "1", "-c", "advice.detachedHead=false", "-b", f"v{version}", "https://github.com/lvgl/lvgl.git", str(LV)], check=True)


def build():
    fetch_lvgl()
    objs = OUT / "obj"
    objs.mkdir(parents=True, exist_ok=True)
    jobs = [(s, objs / ("lv_" + str(s.relative_to(LV)).replace("/", "_") + ".o"), ["-w"]) for s in (LV / "src").rglob("*.c")]
    mine = [s for s in (ROOT / "main/ui").rglob("*.c") if s.name not in ("ui_kit.c", "assistant.c")]
    mine += [ROOT / "main/core" / n for n in ("totp.c", "hid_defs.c", "crypto_hash.c", "rec_fmt.c", "spectrum.c", "ssh_ask.c", "wake_time.c", "batt_log.c", "sonar.c")] + [HERE / "sim.c"]
    jobs += [(s, objs / (s.stem + ".o"), ["-Wall", "-Wno-#warnings", "-Wno-#pragma-messages", "-fsanitize=address,undefined"]) for s in mine]
    with ThreadPoolExecutor() as pool:
        list(pool.map(compile_one, jobs))
    exe = OUT / "sim"
    rsp = OUT / "objs.txt"
    rsp.write_text("\n".join(f'"{o}"' for _, o, _ in jobs))
    subprocess.run(["clang", "-fsanitize=address,undefined", f"@{rsp}", "-o", str(exe)], check=True)
    return exe


def png(ppm):
    data = ppm.read_bytes()
    head, w, h, _, body = data.split(None, 4) if False else (None, 240, 320, None, data[-240 * 320 * 3:])
    rows = b"".join(b"\0" + body[y * w * 3:(y + 1) * w * 3] for y in range(h))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    ppm.with_suffix(".png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                                        chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))
    ppm.unlink()


def run(exe, path, i, lang):
    out = OUT / lang if path.stem == "pages" else OUT / path.stem / lang
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("*.p[np][gm]"):
        old.unlink()
    r = subprocess.run([str(exe), str(out)], input=f"lang {i}\n{path.read_text()}", text=True, capture_output=True)
    for p in out.glob("*.ppm"):
        png(p)
    return r.returncode, f"== {path.stem} {lang}\n{r.stdout}{r.stderr}"


def main():
    exe = build()
    paths = [pathlib.Path(a) for a in sys.argv[1:]] or [HERE / "pages.txt"]
    with ThreadPoolExecutor() as pool:
        done = list(pool.map(lambda j: run(exe, *j), [(p, i, l) for p in paths for i, l in enumerate(("en", "zh"))]))
    for _, text in done:
        print(text)
    sys.exit(any(code for code, _ in done))


if __name__ == "__main__":
    main()
