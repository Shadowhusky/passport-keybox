#!/usr/bin/env python3
"""Films the real UI for the README: plays short scripts in the simulator, one frame every 60 ms.

  python3 tools/readme/clips.py [CLIP...]     -> build-host/readme/{en,zh}/<clip>/*.png
"""
import pathlib, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/sim"))
import run as sim

OUT = ROOT / "build-host/readme"
CLIPS = {
    "agents": """
face 0
wait 2500
film f
wait 2600
tap 2
wait 1500
tap 1
wait 1500
tap 2
wait 2600
tap 2
wait 1500
alert 0 200
wait 3400
""",
    "assistant": """
ai 1
face 0
wait 2500
film f
wait 600
hold 2
wait 2400
release 2
wait 400
ask heard|{Make the text on my screen bigger|把屏幕上的字调大一点}
wait 1400
ask step|{Looking at your screen|正在看你的屏幕}
wait 500
eye 0 60 36
wait 1500
ask step|{Open Displays in System Settings|打开“系统设置”里的“显示器”}
eye 1 66 41
wait 1700
ask step|{Choose Larger Text|点“更大字体”}
eye 1 30 20
wait 1700
ask done|{Done. Everything on your screen is one size bigger.|好了，屏幕上的字都大了一号。}
wait 3400
""",
    "today": "face 1\nwait 3000\nfilm f\nwait 5400\n",
    "pass": "face 2\nwait 1000\nfilm f\nwait 60\n",
    "codes": "link 1\nopen 30 0\nwait 600\nfilm f\nwait 1500\ntap 2\nwait 4800\n",
    "speed": "open 56 0\nwait 300\nfilm f\nwait 500\ntap 2\nwait 12500\n",
    "snake": "open 41 0\nwait 300\nfilm f\ntap 2\nwait 900\npress 1\nwait 800\npress 1\nwait 2150\n",
    "meter": "radio 2 1\nopen 35 0\nwait 1000\nfilm f\nwait 3600\n",
    "finder": "open 10 0\nwait 1500\nhold 1\ntap 0\ntap 0\ntap 0\ntap 2\nwait 2500\nfilm f\nwait 4500\n",
    "status": "open 59 0\nwait 60000\nfilm f\nwait 4500\n",
    "ssh": "mac 1\nradio 2 1\nsshkey 1\nface 0\nwait 2500\nfilm f\nwait 900\nsign 1 git github.com git_push,_Claude_Code\nwait 3600\ntap 2\nwait 2600\n",
    "guard": "quiet 1\nradio 2 1\nopen 62 0\ntap 2\nwait 30000\nfilm f\nwait 2600\nstir 70\nwait 700\nstir 0\nwait 6500\n",
    "sunrise": "radio 2 1\nsleep 60\nopen 60 0\ntap 0\ntap 2\ntap 2\ntap 0\ntap 0\nhold 2\nface 0\nlater 3500\nlater 240\nwait 600\npace 1000\nfilm f\n" + "later 2\n" * 90 + "pace 60\nwait 1800\n",
    "sonar": "wall 262\nopen 66 0\nwait 1500\nfilm f\nwait 60\n",
    "menu": "face 3\nfilm f\nwait 4000\n",
    "ask": "ai 1\nface 0\nhold 2\nwait 900\nrelease 2\nask may|{Delete the old installers in Downloads|删除“下载”里的旧安装包}|find ~/Downloads -name \"*.dmg\" -mtime +30 -delete\nwait 400\nfilm f\nwait 60\n",
}


def in_language(text, i):
    out = ""
    while "{" in text:
        head, rest = text.split("{", 1)
        both, text = rest.split("}", 1)
        out += head + both.split("|")[i]
    return out + text


def film(exe, name, i, lang):
    out = OUT / lang / name
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("*.p[np][gm]"):
        old.unlink()
    r = subprocess.run([str(exe), str(out)], input=f"lang {i}\n{in_language(CLIPS[name], i)}cut\n", text=True, capture_output=True)
    for p in out.glob("*.ppm"):
        sim.png(p)
    (out / "00-boot.png").unlink(missing_ok=True)
    return f"{name} {lang}: {len(list(out.glob('*.png')))} frames, code {r.returncode}"


if __name__ == "__main__":
    exe = sim.build()
    jobs = [(n, i, l) for n in sys.argv[1:] or CLIPS for i, l in enumerate(("en", "zh"))]
    with ThreadPoolExecutor(8) as pool:
        print("\n".join(pool.map(lambda j: film(exe, *j), jobs)))
