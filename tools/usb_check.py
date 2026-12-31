#!/usr/bin/env python3
"""Checks the badge against a real `keybox hub` over the cable, with Bluetooth on, in under a minute.
Nothing is typed, copied or played: see link_check.py. Stop your own hub first and leave the buttons alone.

  .venv/bin/python tools/usb_check.py
"""
import sys, time

import device_check as d
from device_check import HOLD, OK, check
from link_check import RELEASE, Hub

sys.path.insert(0, str(d.HERE / "mac"))
import keybox_cli as cli


def wait_for(ready, sec):
    end = time.time() + sec
    while time.time() < end:
        try:
            if ready():
                return True
        except (OSError, KeyError):
            pass
        time.sleep(0.3)
    return False


def linked():
    return cli.bridge_status()["hub"]["usb_link"]


def ask(cmd, **more):
    return cli.send({"cmd": cmd, **more})


def main():
    b = d.Badge()
    first = b.ask("status")
    b.ask("switch_ble")
    d.settle(b, lambda s: s["radio"] == "ble" and s["bt_on"])
    b.s.close()
    hub = Hub(usb=True)
    try:
        # The port was in use a moment ago, as it is when a hub is restarted.
        check("links over the cable", wait_for(linked, 20))
        s = ask("status")
        check("badge knows it", s["hub"] == 2 and s["radio"] == "ble", f"free {s['free_heap']}")
        ask("type_text", text="Hi 100%", pre_ms=0)
        time.sleep(1.5)
        keys = [l.split()[2] for l in hub.lines if l.startswith("dry key") and " down " in l]
        check("keys arrive in order", keys == ["4", "34", "49", "18", "29", "29", "23"], str(keys))
        ask("ui_page", page=0)
        time.sleep(0.5)
        ask("ui_key", btn=OK, kind=HOLD)
        time.sleep(2.2)
        check("talk page opens", ask("status")["page"] == 54)
        ask("ui_key", btn=OK, kind=RELEASE)
        check("speech reaches the Mac", wait_for(lambda: any("Speech:" in l for l in hub.lines), 45))
        ask("ui_page", page=0)
        cli.release_port(20)
        check("the hub lets go of the port", not cli.bridge_status()["hub"]["usb"])
        cli.release_port(0)
        check("and takes it back", wait_for(linked, 12))
        check("no restart during the test", ask("status")["uptime_sec"] > first["uptime_sec"])
    finally:
        hub.close()
        time.sleep(1)
        b.open()
        b.ask("ui_page", page=0)
        if first["radio"] == "wifi":
            b.ask("switch_wifi")
    print("ALL GOOD" if not d.failed else f"{len(d.failed)} FAILED: {d.failed}")
    sys.exit(bool(d.failed))


if __name__ == "__main__":
    main()
