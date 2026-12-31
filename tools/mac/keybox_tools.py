"""What the badge's tool pages ask the Mac for: the speed of its internet connection, the copied text, how busy it is."""
from __future__ import annotations
import json
import os
import pty
import re
import shutil
import subprocess
import threading
import time
from collections import Counter

SPEED_S = 10
CLIP_BYTES = 330          # a code for more than this gets too fine for the badge's screen
SPEED_TOOL = os.environ.get("KEYBOX_SPEED_TOOL", "/usr/bin/networkQuality")

READ_CLIPBOARD = """
ObjC.import('AppKit');
const board = $.NSPasteboard.generalPasteboard;
const types = ObjC.deepUnwrap(board.types) || [];
const text = board.stringForType('public.utf8-plain-text');
JSON.stringify({ hidden: types.includes('org.nspasteboard.ConcealedType'), text: text.isNil() ? '' : text.js });
"""


class SpeedTest:
    """Apple's networkQuality, with the numbers it shows while it runs. One test at a time."""

    def __init__(self, tell) -> None:
        self.tell = tell
        self.lock = threading.Lock()
        self.proc: subprocess.Popen | None = None

    def start(self) -> None:
        with self.lock:
            if self.proc:
                return
            ours, theirs = pty.openpty()             # it shows live numbers only on a terminal
            try:
                self.proc = subprocess.Popen([SPEED_TOOL, "-M", str(SPEED_S)], stdin=subprocess.DEVNULL, stdout=theirs, stderr=theirs)
            except OSError:
                os.close(ours)
                self.tell({"t": "speed", "st": "fail"})
                return
            finally:
                os.close(theirs)
        threading.Thread(target=self._follow, args=(self.proc, ours), daemon=True).start()

    def stop(self) -> None:
        with self.lock:
            if self.proc:
                self.proc.terminate()
                self.proc = None

    def _follow(self, proc: subprocess.Popen, terminal: int) -> None:
        self.tell({"t": "speed", "st": "run", "down": 0, "up": 0})
        killer = threading.Timer(SPEED_S + 15, proc.kill)
        killer.start()
        text, told, seen, used = "", time.monotonic(), time.monotonic(), 0.0
        while True:
            try:
                data = os.read(terminal, 4096)
            except OSError:
                break
            if not data:
                break
            text = (text + data.decode("utf-8", "ignore"))[-4000:]
            now = time.monotonic()
            live = re.findall(r"Downlink: ([\d.]+) Mbps.*?Uplink: ([\d.]+) Mbps", text)
            if live and "SUMMARY" not in text:
                down, up = map(float, live[-1])
                used += (down + up) / 8 * (now - seen)
                if now - told > 0.35 and self.proc is proc:
                    told = now
                    self.tell({"t": "speed", "st": "run", "down": down, "up": up})
            seen = now
        killer.cancel()
        os.close(terminal)
        proc.wait()
        with self.lock:
            is_mine = self.proc is proc
            if is_mine:
                self.proc = None
        if is_mine:
            self.tell(result(text, used))


def result(text: str, used: float) -> dict:
    text = text[text.find("SUMMARY"):]
    down, up = (re.search(rf"{way}link capacity: ([\d.]+) Mbps", text) for way in ("Down", "Up"))
    delay = re.search(r"Idle Latency: ([\d.]+) milliseconds", text)
    if not down or not up or not float(down[1]):
        return {"t": "speed", "st": "fail"}
    return {"t": "speed", "st": "done", "down": float(down[1]), "up": float(up[1]),
            "ms": round(float(delay[1])) if delay else 0, "mb": round(used)}


def clipboard() -> dict:
    """The copied text, unless a password manager marked it as secret."""
    try:
        found = subprocess.run(["/usr/bin/osascript", "-l", "JavaScript", "-e", READ_CLIPBOARD], capture_output=True, text=True, timeout=8)
        board = json.loads(found.stdout)
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return {"t": "clip", "ok": False, "err": "failed"}
    return clip_message(board["text"], board["hidden"])


def clip_message(text: str, hidden: bool) -> dict:
    text = text.strip()
    problem = "hidden" if hidden else "empty" if not text else "long" if len(text.encode("utf-8")) > CLIP_BYTES else ""
    return {"t": "clip", "ok": False, "err": problem} if problem else {"t": "clip", "ok": True, "text": text}


def app_name(path: str) -> str:
    app = re.search(r"/([^/]+)\.app/", path)
    return app[1] if app else path.rsplit("/", 1)[-1]


def stats() -> dict:
    """How busy the Mac is. The share of an app is of the whole computer, not of one core."""
    top = subprocess.run(["/usr/bin/top", "-l", "2", "-s", "1", "-n", "60", "-o", "cpu", "-stats", "pid,cpu"],
                         capture_output=True, text=True, timeout=15).stdout
    last = top[top.rfind("Processes:"):]
    idle = float(re.search(r"([\d.]+)% idle", last)[1])
    busy = {pid: float(cpu) for pid, cpu in re.findall(r"^(\d+)\s+([\d.]+)\s*$", last, re.M)}
    listed = subprocess.run(["/bin/ps", "-o", "pid=,comm=", "-p", ",".join(busy)], capture_output=True, text=True, timeout=5).stdout
    apps: Counter = Counter()
    for line in listed.splitlines():
        pid, _, path = line.strip().partition(" ")
        apps[app_name(path.strip())] += busy.get(pid, 0) / (os.cpu_count() or 1)
    return {"t": "stats", "cpu": round(100 - idle), "mem": memory(), "disk": round(shutil.disk_usage("/System/Volumes/Data").free / 1e9),
            "top": [{"name": name, "cpu": round(share, 1)} for name, share in apps.most_common(3)]}


def memory() -> int:
    """Percent in use, counted like Activity Monitor: files that are only kept around do not count."""
    said = subprocess.run(["/usr/bin/vm_stat"], capture_output=True, text=True, timeout=5).stdout
    size = int(re.search(r"page size of (\d+)", said)[1])
    pages = {name: int(number) for name, number in re.findall(r"^(.+?):\s+(\d+)\.$", said, re.M)}
    used = pages["Anonymous pages"] - pages["Pages purgeable"] + pages["Pages wired down"] + pages["Pages occupied by compressor"]
    return round(100 * used * size / (os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")))
