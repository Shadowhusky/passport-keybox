#!/usr/bin/env python3
"""Checks the badge against a real `keybox hub` over Wi-Fi in about a minute. Nothing is typed, copied or played:
the hub runs dry, in a home folder of its own that only looks at this Mac's agent sessions.
Stop your own hub first and leave the buttons alone while it runs. It records two seconds of the room and deletes them.

  .venv/bin/python tools/link_check.py [--shots DIR]
"""
import os, pathlib, shutil, subprocess, sys, tempfile, threading, time

import device_check as d
from device_check import DOWN, HOLD, OK, TAP, check

RELEASE = 4
HOME = pathlib.Path.home()


class Hub:
    def __init__(self, usb=False):
        self.home = pathlib.Path(tempfile.mkdtemp(prefix="keybox-hub-"))
        (self.home / ".config/keybox").mkdir(parents=True)
        shutil.copy(HOME / ".config/keybox/bridge.token", self.home / ".config/keybox/bridge.token")
        for name in (".claude", ".codex", ".cache"):
            if (HOME / name).exists():
                (self.home / name).symlink_to(HOME / name)
        env = {**os.environ, "HOME": str(self.home), "KEYBOX_DRY_RUN": "1", "PYTHONUNBUFFERED": "1"}
        self.lines = []
        self.p = subprocess.Popen([sys.executable, str(d.HERE / "mac/keybox_hub.py")] + ([] if usb else ["--no-serial"]), env=env, text=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        threading.Thread(target=lambda: self.lines.extend(l.rstrip() for l in self.p.stdout), daemon=True).start()

    def close(self):
        self.p.terminate()
        self.p.wait(8)
        shutil.rmtree(self.home)


def main():
    b = d.Badge()
    b.pinged = time.time() + 1e9                      # no USB bridge: the badge has to use Wi-Fi
    first = b.ask("status")
    if first["radio"] != "wifi" or not first["wifi_ip"]:
        b.ask("switch_wifi")
        d.settle(b, lambda s: s["wifi_ip"], 20)
    b.wait(7)                                         # lets an earlier USB bridge run out
    b.ask("ui_page", page=0)
    hub = Hub()
    try:
        began = time.time()
        s = d.settle(b, lambda s: s["hub"] == 1, 25)
        check("finds the hub and links", s["hub"] == 1, f"{time.time() - began:.1f} s, free {s['free_heap']}, largest {s['max_free_block']}")
        check("keys go over Wi-Fi", s["link"] == 3, f"link {s['link']}")
        b.wait(2.5)
        if "--shots" in sys.argv:
            d.shot(b, "agents")
        b.page(16)
        b.wait(0.5)
        if "--shots" in sys.argv:
            d.shot(b, "agent-list")
        b.press(OK)
        b.wait(1.5)
        if "--shots" in sys.argv:
            d.shot(b, "agent")
        b.ask("ui_page", page=0)
        b.wait(0.3)

        b.ask("type_text", text="Hi 100%", delay_ms=0)
        b.wait(1.2)
        b.page(15)
        b.press(OK)
        b.wait(1)
        b.ask("ui_page", page=0)
        b.wait(0.3)
        pressed = [l for l in hub.lines if "dry" in l.lower()]
        print("     hub:", pressed[:3], len(pressed), "lines")
        check("the hub got the keys", len(pressed) >= 7)

        b.press(DOWN)
        before = b.ask("status")["free_heap"]
        b.press(OK, HOLD)
        b.wait(0.8)
        low = b.ask("status")
        check("talk page opens", low["page"] == 54, f"free {low['free_heap']}, largest {low['max_free_block']}")
        b.wait(1.5)
        b.press(OK, RELEASE)
        spoke = []
        end = time.time() + 45
        while time.time() < end and not spoke:
            b.wait(0.3)
            spoke = [l for l in hub.lines if "Speech:" in l]
        check("speech reaches the Mac", bool(spoke), str(spoke[:1]))
        b.wait(0.6)
        check("the answer comes back", b.ask("status")["hub"] == 1)
        b.ask("ui_page", page=0)
        b.wait(0.5)
        s = b.ask("status")
        check("speech gives its memory back", s["free_heap"] > before - 1500, f"{before} -> {s['free_heap']}")
        hub.p.kill()
        gone = d.settle(b, lambda s: s["hub"] == 0, 8)
        check("notices when the hub stops", gone["hub"] == 0)
        check("no restart during the test", b.ask("status")["uptime_sec"] > first["uptime_sec"])
    finally:
        hub.close()
        b.ask("ui_page", page=0)
        if first["radio"] == "ble":
            b.ask("switch_ble")
    print("ALL GOOD" if not d.failed else f"{len(d.failed)} FAILED: {d.failed}")
    sys.exit(bool(d.failed))


if __name__ == "__main__":
    main()
