#!/usr/bin/env python3
"""Compact, complete Passport KeyBox host CLI (macOS)."""
import argparse
import getpass
import json
import os
import plistlib
import secrets
import socket
import re
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
PYBIN = sys.executable
ESP_TOOL = str(Path(sys.executable).parent / "esptool")
BRIDGE_HTTP = 53420
TOKEN_FILE = Path.home() / ".config" / "keybox" / "bridge.token"
HUB_LABEL = "uk.keybox.hub"
HUB_PLIST = Path.home() / "Library" / "LaunchAgents" / f"{HUB_LABEL}.plist"
HUB_LOG = Path.home() / "Library" / "Logs" / "keybox-hub.log"
PASS_LIMITS = {"name": 40, "line": 60, "link": 200}


def read_token() -> str:
    return TOKEN_FILE.read_text(encoding="utf-8").strip() if TOKEN_FILE.exists() else ""


def ensure_token() -> str:
    if not read_token():
        TOKEN_FILE.parent.mkdir(parents=True, exist_ok=True)
        fd = os.open(str(TOKEN_FILE), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(secrets.token_urlsafe(32))
    return read_token()


def agent_serial_alive() -> bool:
    try:
        req = urllib.request.Request(
            f"http://127.0.0.1:{BRIDGE_HTTP}/status",
            headers={"Authorization": f"Bearer {read_token()}"},
        )
        with urllib.request.urlopen(req, timeout=0.6) as r:
            return bool(json.loads(r.read().decode("utf-8")).get("serial_connected"))
    except Exception:
        return False


def call_agent_command(cmd_dict: dict, timeout_s: float = 8.0) -> dict:
    body = json.dumps({"command": cmd_dict, "timeout": timeout_s}).encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{BRIDGE_HTTP}/api/cmd",
        data=body,
        method="POST",
        headers={"Content-Type": "application/json",
                 "Authorization": f"Bearer {read_token()}",
                 "X-KeyBox-Token": read_token()},
    )
    with urllib.request.urlopen(req, timeout=timeout_s + 4.0) as r:
        return json.loads(r.read().decode("utf-8"))


def find_vid_port() -> str | None:
    from serial.tools.list_ports import comports
    found = sorted(p.device for p in comports() if getattr(p, "vid", None) == 0x303A)
    return found[0] if found else None


def direct_serial(command: dict, port_opt: str | None, timeout_s: float = 8.0) -> dict:
    import serial as pyserial
    port = port_opt or find_vid_port()
    if not port:
        raise SystemExit("KeyBox USB-Serial-JTAG not detected over USB. Plug in data cable / exit USB HID mode.")
    ser = pyserial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.dtr = True
    ser.rts = True
    ser.timeout = 0.06
    ser.write_timeout = 1.0
    ser.open()
    # Deliver an untagged RTC clock sync ping first so TOTP works immediately over USB (without Wi-Fi).
    hb = json.dumps({"cmd": "bridge_ping", "id": -1, "epoch": int(time.time())}, separators=(",", ":")) + "\n"
    ser.write(hb.encode("utf-8"))
    ser.flush()
    time.sleep(0.12)
    ser.read(8192)

    pkt = dict(command)
    pkt.setdefault("id", int(time.time() * 1000) % 100000 + 17)
    raw = (json.dumps(pkt, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
    ser.reset_input_buffer()
    ser.write(raw)
    ser.flush()
    buf = bytearray()
    deadline = time.time() + timeout_s
    try:
        while time.time() < deadline:
            part = ser.read(4096)
            if part:
                buf.extend(part)
            while b"\n" in buf:
                k = buf.find(b"\n")
                raw_line = bytes(buf[:k]).decode("utf-8", "ignore").strip("\r\n")
                del buf[:k + 1]
                for cand in (raw_line.split("KBOUT ")[1:] or ([raw_line] if raw_line.lstrip().startswith("{") else [])):
                    s = cand.strip()
                    if s.startswith("{") and s.endswith("}"):
                        try:
                            obj = json.loads(s)
                        except Exception:
                            continue
                        if isinstance(obj, dict) and obj.get("id") == pkt["id"]:
                            return obj
    finally:
        ser.close()
    raise TimeoutError(f"No JSON reply ({pkt['cmd']}) before timeout.")


def send(command: dict, port_opt: str | None = None, timeout_s: float = 8.0) -> dict:
    if agent_serial_alive():
        return call_agent_command(command, timeout_s)
    return direct_serial(command, port_opt, timeout_s)


def bridge_status() -> dict:
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{BRIDGE_HTTP}/status", timeout=2) as r:
            return json.loads(r.read().decode("utf-8"))
    except (OSError, ValueError):
        return {}


def release_port(seconds: float) -> None:
    """Asks a running hub to leave the USB port alone, for tools that open it themselves."""
    if "hub" not in bridge_status():
        return
    req = urllib.request.Request(f"http://127.0.0.1:{BRIDGE_HTTP}/api/release", data=json.dumps({"seconds": seconds}).encode("utf-8"),
                                 method="POST", headers={"Authorization": f"Bearer {read_token()}"})
    try:
        urllib.request.urlopen(req, timeout=3).close()
    except OSError:
        return
    if seconds:
        time.sleep(0.6)


def run_hub(port_opt: str | None) -> None:
    if sys.stdin.isatty():
        import keybox_setup
        if keybox_setup.is_new():
            keybox_setup.run(is_hub_next=True)
            if bridge_status():
                return
    cmd = [PYBIN, str(HERE / "keybox_hub.py")]
    os.execv(cmd[0], cmd + (["--port", port_opt] if port_opt else []))


def set_ai_key(given: str) -> None:
    import keybox_models
    import keybox_setup
    if given not in ("", "off"):
        raise SystemExit("Leave the key out of the command, so that it stays out of your shell history: keybox ai")
    keybox_setup.ai_command(["off" if given else keybox_models.chosen()])


def set_t212_key(given: str) -> None:
    import keybox_markets as markets
    if given == "off":
        markets.KEY_FILE.unlink(missing_ok=True)
        print("Trading 212 is off, its key is deleted from this Mac")
        return
    if given:
        raise SystemExit("Leave the key out of the command, so that it stays out of your shell history: keybox hub-set --t212-key")
    ask = getpass.getpass if sys.stdin.isatty() else lambda _: sys.stdin.readline()
    key = ask("Trading 212 API key ID (not shown): ").strip(), ask("Secret key (not shown): ").strip()
    if not all(key):
        raise SystemExit("Both parts are needed: the key ID and the secret key")
    try:
        held = len(markets.ask_t212("positions", key))
    except markets.Refused:
        raise SystemExit("Trading 212 refuses this key. It needs a live Invest or ISA account and the permissions Account data and Portfolio.") from None
    except (OSError, ValueError) as error:
        raise SystemExit(f"Trading 212 did not answer ({type(error).__name__}), nothing is saved") from None
    markets.KEY_FILE.parent.mkdir(parents=True, exist_ok=True)
    markets.KEY_FILE.unlink(missing_ok=True)
    with os.fdopen(os.open(markets.KEY_FILE, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as file:
        json.dump({"key": key[0], "secret": key[1]}, file)
    print(f"Trading 212 is on, holdings: {held}. On the badge: Tools, Investments")


def set_watch(given: str, config: dict) -> None:
    import keybox_markets as markets
    if given == "default":
        config.pop("watch", None)
        print("Watching: " + ", ".join(markets.DEFAULT))
        return
    names = [] if given == "off" else [name for name in given.replace(",", " ").split() if name]
    if wrong := [name for name in names if not markets.SYMBOL.fullmatch(name)]:
        raise SystemExit(f"Not a symbol: {wrong[0]}")
    symbols = {name: markets.KNOWN.get(name.lower(), (name,))[0] for name in names}
    try:
        found = markets.ask_quotes(list(symbols.values())) if names else {}
    except (OSError, ValueError):
        found = {}
    if lost := [name for name, symbol in symbols.items() if not (found.get(symbol) or {}).get("fulldayPrice") and not (found.get(symbol) or {}).get("close")]:
        raise SystemExit(f"No price found for {', '.join(lost)}. Known names: {', '.join(markets.KNOWN)}; anything else as Yahoo Finance writes it, such as TSLA")
    config["watch"] = names
    print("Watching: " + (", ".join(names) or "nothing"))


def set_calendar(is_on: bool, config: dict) -> None:
    import keybox_today as today
    if is_on:
        app = today.CALENDAR_APP
        source = HERE / "KeyBoxCalendar.swift"
        # macOS asks again after every rebuild, so it is only built when it has to be.
        if not app.exists() or app.stat().st_mtime < source.stat().st_mtime:
            built = subprocess.run([str(today.BUILD_CALENDAR), str(app.parent)], capture_output=True, text=True)
            if built.returncode:
                raise SystemExit(f"The calendar helper could not be built:\n{built.stderr}")
    today.CALENDAR_JSON.unlink(missing_ok=True)
    config["calendar"] = is_on
    today.save_config(config)
    if is_on:
        today.open_calendar_app()
        print("Calendar is on. macOS now asks whether KeyBox Calendar may read your calendars: choose Allow Full Access.")
    else:
        print("Calendar is off")


def hub_set(a: argparse.Namespace) -> None:
    import keybox_today as today
    config = today.load_config()
    if a.city is None and a.calendar is None and a.notes is None and a.ai_key is None and a.ai_model is None and a.t212_key is None and a.watch is None and a.manner is None:
        raise SystemExit("Usage: keybox hub-set [--city CITY|off] [--calendar on|off] [--notes FILE] [--ai-key [off]] [--ai-model fast|strong|MODEL] [--t212-key [off]] [--watch NAMES|default|off] [--manner WORDS|off]")
    if a.ai_key is not None:
        set_ai_key(a.ai_key)
        config = today.load_config()
    if a.ai_model is not None:
        import keybox_setup
        keybox_setup.ai_command(["model", a.ai_model])
        config = today.load_config()
    if a.t212_key is not None:
        set_t212_key(a.t212_key)
    if a.watch is not None:
        set_watch(a.watch, config)
    if a.calendar not in (None, "on", "off"):
        raise SystemExit("--calendar is on or off")
    if a.city is not None:
        for key in ("city", "place", "lat", "lon"):
            config.pop(key, None)
        if a.city.strip().lower() not in ("off", ""):
            try:
                found = today.find_city(a.city.strip())
            except OSError as error:
                raise SystemExit(f"The weather service did not answer: {error}")
            if not found:
                raise SystemExit(f"No city found with the name {a.city}")
            config.update(found)
            print(f"Weather for {found['place']}")
        else:
            print("Weather is off")
    if a.notes is not None:
        config["notes"] = str(Path(a.notes).expanduser().absolute())
        print(f"Notes go to {config['notes']}")
    if a.manner is not None:
        config.pop("manner", None)
        if a.manner.strip().lower() not in ("off", ""):
            config["manner"] = " ".join(a.manner.split())[:200]
        print(f"The assistant speaks like this: {config.get('manner', 'as usual')}")
    today.save_config(config)
    if a.calendar is not None:
        set_calendar(a.calendar == "on", config)


def memory_command(words: list[str]) -> None:
    import keybox_memory as memory
    what, number = words[0] if words else "", int(words[1]) if len(words) > 1 and words[1].isdigit() else 0
    if what == "forget" and number:
        gone = memory.forget(number)
        print(f"Forgotten: {gone}" if gone else "There is no such number.")
    elif what == "ask-again":
        print(f"{memory.ask_again(number)} taken back. The badge asks about them again.")
    elif what:
        raise SystemExit("Usage: keybox memory [forget NUMBER | ask-again [NUMBER]]")
    else:
        rules = [f"{one['what']}{'  in ' + one['folder'] if one['folder'] else ''}" for one in memory.rules()]
        print("What the assistant remembers about you:\n" + (memory.numbered(memory.facts()) or "nothing"))
        print("\nCommands it runs without asking:\n" + (memory.numbered(rules) or "only the harmless ones"))


def hub_status() -> None:
    status = bridge_status()
    hub = status.get("hub")
    if not hub:
        print("A keybox bridge is running, not the hub." if status else "The hub is not running. Start it with: keybox hub")
        raise SystemExit(1)
    links = [name for name, is_on in (("USB", hub["usb_link"]), ("Wi-Fi", hub["wifi_link"])) if is_on]
    cable = ", cable plugged in, but the badge's firmware does not answer the hub" if hub["usb"] and not hub["usb_link"] else ""
    agents = hub["agents"]
    calendar = {"ok": "on", "off": "off", "denied": "not allowed (System Settings, Privacy & Security, Calendars)"}[hub["calendar"]]
    weather = "on" if hub["weather"] else (f"no answer yet {hub['weather_error']}".strip() if hub["city"] else "off")
    print(f"Badge:    {' and '.join(links) or 'not connected'}{cable}")
    print(f"Agents:   {agents['work']} working, {agents['ask']} waiting for you, {agents['done']} done, {agents['limit']} out of quota, {agents['idle']} idle")
    print(f"Answers:  {'from the badge too' if hub.get('answers') else 'on the Mac only (keybox agents on)'}")
    print(f"Typing:   {'allowed' if hub['can_type'] else 'not allowed (System Settings, Privacy & Security, Accessibility)'}")
    print(f"Speech:   {hub['speech_model'] or 'off, no model found'}")
    print(f"Assist:   {hub.get('assistant') or 'types what you say, no assistant (keybox ai)'}")
    if hub.get("assistant"):
        print(f"Voice:    {hub.get('voice') or 'restart the hub'}{' (a natural one: keybox voice install)' if hub.get('voice') == 'macOS' else ''}")
        print(f"Screen:   {'the assistant can see it' if hub.get('sees_screen') else 'not allowed (System Settings, Privacy & Security, Screen & System Audio Recording)'}")
    print(f"Calendar: {calendar}")
    print(f"Weather:  {weather}")


def agents_command(a: argparse.Namespace) -> None:
    import keybox_settings
    wanted = a.rest[0] if a.rest else ""
    if wanted not in ("", "on", "off"):
        raise SystemExit("Usage: keybox agents [on|off]")
    if wanted:
        try:
            is_new = keybox_settings.switch(wanted == "on")
        except (OSError, ValueError) as error:
            raise SystemExit(f"{keybox_settings.SETTINGS} was not changed: {error}")
        if is_new and keybox_settings.BACKUP.exists():
            print(f"The settings as they were: {keybox_settings.BACKUP}")
    if keybox_settings.is_on():
        print("The badge can answer Claude Code. `keybox agents off` takes this out of its settings again.")
    else:
        print("The badge shows what Claude Code asks, and you answer on the Mac. `keybox agents on` lets the badge answer.")


def hub_plist() -> bytes:
    return plistlib.dumps({
        "Label": HUB_LABEL,
        "ProgramArguments": [PYBIN, str(HERE / "keybox_hub.py")],
        "RunAtLoad": True,
        "KeepAlive": {"SuccessfulExit": False},
        "ThrottleInterval": 10,
        "ProcessType": "Interactive",
        "EnvironmentVariables": {"LANG": "en_US.UTF-8"},
        "StandardOutPath": str(HUB_LOG),
        "StandardErrorPath": str(HUB_LOG),
    })


def hub_install(dry_run: bool) -> None:
    import keybox_today
    domain = f"gui/{os.getuid()}"
    if dry_run:
        print(hub_plist().decode("utf-8"), end="")
        print(f"Would write this to {HUB_PLIST} and run: launchctl bootstrap {domain} {HUB_PLIST}", file=sys.stderr)
        return
    if bridge_status() and not HUB_PLIST.exists():
        raise SystemExit("Stop the running `keybox hub` or `keybox bridge` first.")
    HUB_PLIST.parent.mkdir(parents=True, exist_ok=True)
    HUB_LOG.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["launchctl", "bootout", f"{domain}/{HUB_LABEL}"], capture_output=True)
    HUB_PLIST.write_bytes(hub_plist())
    for _ in range(10):         # an old one may still be ending
        done = subprocess.run(["launchctl", "bootstrap", domain, str(HUB_PLIST)], capture_output=True, text=True)
        if not done.returncode:
            break
        time.sleep(0.5)
    else:
        raise SystemExit(f"macOS did not start the hub: {done.stderr.strip()}")
    print("The hub runs now, and starts by itself when you log in.")
    print(f"Log: {HUB_LOG}")
    print("To let the badge type, add this program in System Settings, Privacy & Security, Accessibility:")
    print(f"   {keybox_today.program_to_allow(PYBIN)}")


def hub_uninstall(dry_run: bool) -> None:
    domain = f"gui/{os.getuid()}"
    if dry_run:
        print(f"Would run: launchctl bootout {domain}/{HUB_LABEL}, and remove {HUB_PLIST}")
        return
    subprocess.run(["launchctl", "bootout", f"{domain}/{HUB_LABEL}"], capture_output=True)
    was_there = HUB_PLIST.exists()
    HUB_PLIST.unlink(missing_ok=True)
    print("The hub does not start by itself any more." if was_there else "The hub was not installed.")


def pass_command(a: argparse.Namespace) -> dict:
    if a.clear:
        return {"cmd": "pass_set", "name": "", "line": "", "link": ""}
    if not a.name:
        raise SystemExit("Usage: keybox pass --name NAME [--line LINE] [--link URL]   or   keybox pass --clear")
    given = {"name": a.name, "line": a.line or "", "link": a.link or ""}
    for key, limit in PASS_LIMITS.items():
        size = len(given[key].encode("utf-8"))
        if size > limit:
            raise SystemExit(f"--{key} is too long: {size} bytes, at most {limit}. A Chinese character takes 3.")
    return {"cmd": "pass_set", **given}


def detect_lan_ip() -> str:
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("10.255.255.1", 1))
        ip = s.getsockname()[0]
        s.close()
        if ip and not ip.startswith("127."):
            return ip
    except Exception:
        pass
    return "192.168.1.2"


def build_command(a: argparse.Namespace) -> dict:
    v = a.verb
    r = a.rest

    def req_nth(pos: int, prompt: str = "") -> str:
        if len(r) >= pos and r[pos - 1] != "":
            return r[pos - 1]
        if prompt:
            return input(prompt).strip()
        raise SystemExit(f"Missing argument {pos} for verb {v}")

    if v == "status":
        return {"cmd": "status"}
    if v == "pass":
        return pass_command(a)
    if v == "reboot":
        return {"cmd": "reboot"}
    if v == "stock":
        if "--yes" not in a.flag_freebies and not a.yes:
            raise SystemExit("Switching to stock factory firmware: pass --yes and return anytime using: keybox toolbox")
        return {"cmd": "swap_stock"}
    if v == "pair-reset":
        print("Clearing badge pairing store. Also Forget keybox on macOS Bluetooth, then pair again.")
        return {"cmd": "forget_bonds"}
    if v == "wifi":
        ssid = req_nth(1)
        pw = a.password if a.password is not None else (r[1] if len(r) > 1 else getpass.getpass("Wi-Fi password (hidden): "))
        return {"cmd": "wifi_set", "ssid": ssid, "pass": pw, "apply": bool(a.apply)}
    if v == "totp-add":
        lbl = req_nth(1)
        sec = a.secret if a.secret else (r[1] if len(r) > 1 else input("Base32 secret: ").strip())
        import keybox_import
        try:
            sec = keybox_import.fit(sec, "SHA256" if a.sha256 else "SHA1")
        except ValueError:
            raise SystemExit("That is not a setup key: it has only the letters A to Z and the digits 2 to 7.")
        if len(sec) > 95:
            raise SystemExit("That setup key is too long for the badge.")
        return {"cmd": "totp_add", "label": lbl, "secret": sec, "digits": a.digits,
                "period": a.period, "algo": (1 if a.sha256 else 0)}
    if v == "totp-del":
        return {"cmd": "totp_del", "index": int(req_nth(1))}
    if v == "vault-add":
        lbl = req_nth(1)
        user = a.username if a.username is not None else (r[1] if len(r) > 1 else input("Username: "))
        pw = a.password if a.password is not None else (r[2] if len(r) > 2 else getpass.getpass("Password (hidden): "))
        body = {"cmd": "vault_add", "label": lbl, "username": user, "password": pw, "auto_enter": not a.no_enter}
        if a.slot is not None:
            body["index"] = a.slot
        return body
    if v == "vault-del":
        return {"cmd": "vault_del", "index": int(req_nth(1))}
    if v == "macro-add":
        lbl = req_nth(1)
        spec = a.spec if a.spec else (r[1] if len(r) > 1 else input("Spec (cmd+space | c:play | text:hello): "))
        body = {"cmd": "macro_add", "label": lbl, "spec": spec}
        if a.slot is not None:
            body["index"] = a.slot
        return body
    if v == "macro-del":
        return {"cmd": "macro_del", "index": int(req_nth(1))}
    if v == "http-set":
        index = int(req_nth(1))
        words = r[1:]
        url = a.url_opt or next((w for w in words if "://" in w), None) or input("URL: ").strip()
        method = a.method_opt or next((w for w in words if w.upper() in ("GET", "POST")), "GET")
        names = [w for w in words if "://" not in w and w.upper() not in ("GET", "POST")]
        lbl = a.label_opt or (names[0] if names else f"HTTP {index + 1}")
        return {"cmd": "skey_set", "index": index, "label": lbl, "method": method.upper(), "url": url,
                "header": a.header, "body": a.body}
    if v == "http-del":
        return {"cmd": "skey_del", "index": int(req_nth(1))}
    if v == "wol-set":
        words = r[1:]
        mac = next((w for w in words if re.fullmatch(r"([0-9A-Fa-f]{2}[:-]?){5}[0-9A-Fa-f]{2}", w)), None)
        if not mac:
            raise SystemExit('Usage: keybox wol-set SLOT "Gaming PC" AA:BB:CC:DD:EE:FF')
        names = [w for w in words if w != mac]
        return {"cmd": "wol_set", "index": int(req_nth(1)), "label": a.label_opt or (names[0] if names else "PC"), "mac": mac}
    if v == "wol del" or v == "wol-del":
        return {"cmd": "wol_del", "index": int(req_nth(1))}
    if v == "type":
        return {"cmd": "type_text", "text": req_nth(1), "pre_ms": 2200}
    if v == "ap" or v == "ap-setup":
        return {"cmd": "ap_wifi"}
    if v == "ui-qa":
        return {"cmd": "ui_page", "page": int(req_nth(1)), "p": int(r[1]) if len(r) > 1 else 0}
    if v == "switch-radio":
        mode = req_nth(1).lower()
        return {"cmd": "switch_wifi" if mode.startswith("w") else "switch_ble"}
    if v == "lang":
        lang = {"zh": "zh", "cn": "zh", "chinese": "zh", "中文": "zh", "en": "en", "english": "en"}.get(req_nth(1).lower())
        if not lang:
            raise SystemExit("Usage: keybox lang zh   or   keybox lang en")
        return {"cmd": "config", "lang": lang}
    if v == "set-bridge":
        ip = r[0] if r else detect_lan_ip()
        url = ip if ip.startswith("http") else f"http://{ip}:{BRIDGE_HTTP}"
        return {"cmd": "config", "bridge_url": url, "bridge_token": ensure_token()}
    if v == "config":
        if len(r) % 2 != 0 or not r:
            raise SystemExit("Usage: keybox config KEY VALUE [KEY VALUE...], e.g. keybox config brightness 90 sleep_sec 0")
        b = {"cmd": "config"}
        ints = {"brightness": "bl", "volume": "vol", "sleep": "sleep_sec", "sleep_sec": "sleep_sec", "tz_min": "tz_min", "route": "route"}
        for i in range(0, len(r), 2):
            k, val = r[i], r[i + 1]
            if k in ints:
                b[ints[k]] = int(val)
            elif k == "lang":
                b[k] = val
            elif k == "btname":
                b[k] = val
                print("The new Bluetooth name shows after Bluetooth restarts: keybox reboot", file=sys.stderr)
            else:
                raise SystemExit(f"Unknown config field {k}")
        return b
    raise SystemExit(f"Unknown verb '{v}'")


def make_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="keybox",
        description="Passport KeyBox host CLI. New here? keybox setup. Verbs: setup, ai, status, wifi, totp-add, totp-import, totp-del, vault-add, vault-del, macro-add, macro-del, http-set, http-del, wol-set, wol-del, type, lang, config, link-mac, hub, agents, ssh, hub-set, hub-status, hub-install, hub-uninstall, voice, memory, pass, bridge (the old name of hub), backup, restore, ap, switch-radio, pair-reset, snap, reboot, stock, toolbox, install, uninstall",
    )
    p.add_argument("verb", help="Action verb")
    p.add_argument("rest", nargs="*", help="Positional arguments for that verb")
    p.add_argument("--port", default=None)
    p.add_argument("--password", default=None)
    p.add_argument("--username", default=None)
    p.add_argument("--secret", default=None)
    p.add_argument("--spec", default=None)
    p.add_argument("--label", dest="label_opt", default=None)
    p.add_argument("--method", dest="method_opt", default=None)
    p.add_argument("--url", dest="url_opt", default=None)
    p.add_argument("--header", default="")
    p.add_argument("--body", default="")
    p.add_argument("--slot", type=int, default=None)
    p.add_argument("--digits", type=int, default=6)
    p.add_argument("--period", type=int, default=30)
    p.add_argument("--sha256", action="store_true")
    p.add_argument("--apply", action="store_true")
    p.add_argument("--no-enter", action="store_true")
    p.add_argument("--lan", action="store_true", help="not needed any more: the hub always serves Wi-Fi")
    p.add_argument("--yes", action="store_true")
    p.add_argument("--city", default=None)
    p.add_argument("--calendar", default=None)
    p.add_argument("--notes", default=None)
    p.add_argument("--ai-model", help="the same as: keybox ai fast, strong, or model NAME")
    p.add_argument("--ai-key", nargs="?", const="", default=None, help="asks for a new key of the assistant's provider; off removes it. Another provider: keybox ai")
    p.add_argument("--t212-key", nargs="?", const="", default=None, help="shows your Trading 212 holdings on the badge: asks for an API key; off removes it")
    p.add_argument("--watch", default=None, help="the markets on the badge, such as gold,us100,btc,TSLA")
    p.add_argument("--manner", default=None, help="how the assistant speaks, in your own words; off for its usual way")
    p.add_argument("--name", default=None)
    p.add_argument("--line", default=None)
    p.add_argument("--link", default=None)
    p.add_argument("--clear", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("-o", "--out", default=None)
    # Positional --yes avoidance so argparse doesn't reject loose switches after rest:
    p.set_defaults(flag_freebies=[])
    return p


def pair(port_opt: str | None) -> bool:
    url = f"http://{detect_lan_ip()}:{BRIDGE_HTTP}"
    return bool(send({"cmd": "config", "bridge_url": url, "bridge_token": ensure_token()}, port_opt).get("ok"))


def change_badge(what: str, port_opt: str | None, folder: str | None, is_clearing: bool) -> None:
    import keybox_install
    port = port_opt or find_vid_port()
    if not port:
        raise SystemExit("No badge found. Plug it in with a cable that carries data and wake it up.")
    release_port(180)
    try:
        if what == "install":
            keybox_install.install(ESP_TOOL, port, folder)
        else:
            keybox_install.uninstall(ESP_TOOL, port, is_clearing)
    finally:
        release_port(0)


def handle_extra(args: argparse.Namespace) -> str | None:
    cmd = args.verb
    if cmd == "bridge":
        print("`keybox bridge` is now `keybox hub`, which does all of it and more. Starting the hub.", flush=True)
        run_hub(args.port)
        return "done"
    if cmd == "hub":
        run_hub(args.port)
        return "done"
    if cmd in ("setup", "ai"):
        import keybox_setup
        keybox_setup.run() if cmd == "setup" else keybox_setup.ai_command(args.rest)
        return "done"
    if cmd == "agents":
        agents_command(args)
        return "done"
    if cmd == "ssh":
        import keybox_ssh
        keybox_ssh.command(args.rest)
        return "done"
    if cmd == "hub-set":
        hub_set(args)
        return "done"
    if cmd == "memory":
        memory_command(args.rest)
        return "done"
    if cmd == "voice":
        import keybox_voice_install
        keybox_voice_install.run(args.rest)
        return "done"
    if cmd == "hub-status":
        hub_status()
        return "done"
    if cmd == "hub-install":
        hub_install(args.dry_run)
        return "done"
    if cmd == "hub-uninstall":
        hub_uninstall(args.dry_run)
        return "done"
    if cmd == "totp-import":
        import keybox_import
        keybox_import.run(args.rest, args.dry_run, lambda body: send(body, args.port))
        return "done"
    if cmd == "link-mac":
        if not pair(args.port):
            raise SystemExit("The badge did not accept it.")
        print("The badge now knows this Mac.")
        print("Keep this running on the Mac:")
        print("   keybox hub")
        print("The badge finds it by itself, over USB or over Wi-Fi.")
        return "done"
    elif cmd == "backup":
        data, cursor = {}, 0
        while cursor >= 0:
            ans = send({"cmd": "backup", "cursor": cursor}, args.port, timeout_s=25.0)
            if not ans.get("ok") or "data" not in ans:
                raise SystemExit(f"Backup failed: {ans}")
            for key, part in ans["data"].items():
                if isinstance(part, list):
                    data.setdefault(key, []).extend(part)
                else:
                    data[key] = part
            following = ans.get("next", -1)          # firmware 1.0 sends everything at once
            if following >= 0 and following <= cursor:
                raise SystemExit("Backup failed: the badge repeated a page")
            cursor = following
        out = Path(args.out or str(Path.home() / "Desktop" / f"keybox-backup-{time.strftime('%Y%m%d-%H%M%S')}.json")).expanduser()
        fd = os.open(str(out), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(json.dumps(data, ensure_ascii=False, indent=2))
        os.chmod(str(out), 0o600)
        print(f"Saved KeyBox backup (chmod 0600, contains active account secrets) to {out}")
        print("Items: " + ", ".join(f"{k}={len(v)}" for k, v in data.items() if isinstance(v, list)))
    elif cmd == "restore":
        fpath = Path(pc_read_value(args)).expanduser()
        data = json.loads(fpath.read_text(encoding="utf-8"))
        # Files from firmware 1.0 have no slot numbers: add those items to free places.
        jobs = []
        wifi = data.get("wifi") or {}
        if wifi.get("ssid"):
            jobs.append(("Wi-Fi", wifi["ssid"], {"cmd": "wifi_set", "ssid": wifi["ssid"], "pass": wifi.get("pass", ""), "apply": False}))
        for it in data.get("totp") or []:
            jobs.append(("2FA code", it["label"], {"cmd": "totp_add", "label": it["label"], "secret": it["secret"], "digits": it.get("digits", 6),
                                                   "period": it.get("period", 30), "algo": it.get("algo", 0), "index": it.get("slot")}))
        for it in data.get("vault") or []:
            jobs.append(("password", it["label"], {"cmd": "vault_add", "label": it["label"], "username": it["username"], "password": it["password"],
                                                   "auto_enter": bool(it.get("auto_enter", 1)), "index": it.get("slot")}))
        for it in data.get("macros") or []:
            jobs.append(("shortcut", it["label"], {"cmd": "macro_add", "label": it["label"], "spec": it["spec"], "index": it.get("slot")}))
        for i, it in enumerate(data.get("http_keys") or []):
            if it.get("url"):
                jobs.append(("HTTP key", it.get("label"), {"cmd": "skey_set", "index": it.get("slot", i), "label": it.get("label", "HTTP"), "method": it.get("method", "GET"),
                                                           "url": it["url"], "header": it.get("header", ""), "body": it.get("body", "")}))
        for i, it in enumerate(data.get("wol") or []):
            if it.get("mac"):
                jobs.append(("computer", it.get("label"), {"cmd": "wol_set", "index": it.get("slot", i), "label": it.get("label", "PC"), "mac": it["mac"]}))
        failed = 0
        for kind, name, body in jobs:
            ans = send({k: v for k, v in body.items() if v is not None}, args.port)
            failed += not ans.get("ok")
            print(f"{'restored' if ans.get('ok') else 'FAILED  '} {kind}: {name}" + ("" if ans.get("ok") else f" ({ans.get('err') or ans})"))
            time.sleep(0.08)
        print(f"{len(jobs) - failed} of {len(jobs)} items restored")
        if failed:
            raise SystemExit(1)
    elif cmd in ("install", "uninstall"):
        change_badge(cmd, args.port, args.rest[0] if args.rest else None, args.clear)
    elif cmd == "toolbox":
        port = args.port or find_vid_port()
        release_port(60)
        if not port:
            raise SystemExit("No badge found. Plug it in with a cable that carries data and wake it up.")
        import keybox_install
        keybox_install.choose_keybox(ESP_TOOL, port)
        print("The badge starts KeyBox.")
    else:
        return None
    return "done"


def pc_read_value(args: argparse.Namespace) -> str:
    if not args.rest:
        raise SystemExit("Usage: keybox restore BACKUP_FILE.json")
    return args.rest[0]


def main() -> None:
    parser = make_parser()
    a, leftovers = parser.parse_known_args()
    a.flag_freebies = list(leftovers)
    if a.verb == "snap":
        out_path = a.out or "/tmp/keybox_screen.png"
        snap_args = [PYBIN, str(HERE.parent / "capture_screen.py"), "--out", out_path]
        if a.port:
            snap_args += ["--port", a.port]
        release_port(60)
        try:
            subprocess.run(snap_args, check=True)
        finally:
            release_port(0)
        return

    ans_state = handle_extra(a)
    if ans_state == "done":
        return
    payload = build_command(a)
    ans = send(payload, a.port, timeout_s=25.0 if a.verb in ("pair-reset", "stock") else 8.0)
    slim = {k: v for k, v in ans.items() if k != "id"}
    print(json.dumps(slim, ensure_ascii=False, indent=2))
    if not ans.get("ok", True):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
