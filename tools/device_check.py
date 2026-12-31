#!/usr/bin/env python3
"""Checks the connected badge in under two minutes, then puts everything back.

It adds one test item of each kind, uses them through the real button code, reads the keystrokes the badge
sends over USB (nothing is typed on this Mac), switches the radios and removes the test items again.
Stop `keybox hub` first and leave the buttons alone while it runs.

  .venv/bin/python tools/device_check.py [--shots DIR]
"""
import base64, hashlib, hmac, http.server, json, pathlib, socket, struct, subprocess, sys, threading, time

import serial
from serial.tools.list_ports import comports

HERE = pathlib.Path(__file__).resolve().parent
UP, DOWN, OK = 0, 1, 2
TAP, HOLD = 1, 2
SHIFTED = dict(zip("!@#$%^&*()_+", "1234567890-="))
failed = []


class Badge:
    def __init__(self):
        self.port = sorted(c.device for c in comports() if c.vid == 0x303A)[0]
        self.open()
        self.keys, self.n, self.pinged = [], int(time.time()) % 100000, 0

    def open(self):
        self.s = serial.Serial()
        self.s.port, self.s.baudrate, self.s.dtr, self.s.rts, self.s.timeout = self.port, 115200, True, True, 0.03
        self.s.open()
        self.buf = b""

    def pump(self):
        out = []
        if time.time() - self.pinged > 1.5:         # the badge types over USB only while a bridge keeps pinging
            self.pinged = time.time()
            self.s.write(b'{"id":0,"cmd":"bridge_ping"}\n')
        self.buf += self.s.read(4096)
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            text = line.decode("utf-8", "replace").strip()
            if "KBHID " in text:
                self.keys.append(text.split("KBHID ")[1])
            elif "KBOUT {" in text:
                out.append(json.loads(text.split("KBOUT ")[1]))
        return out

    def ask(self, cmd, timeout=8.0, **args):
        self.n += 1
        self.s.write((json.dumps({"id": self.n, "cmd": cmd, **args}) + "\n").encode())
        end = time.time() + timeout
        while time.time() < end:
            for r in self.pump():
                if r.get("id") == self.n:
                    return r
        return {"ok": False, "err": "timeout"}

    def wait(self, sec):
        end = time.time() + sec
        while time.time() < end:
            self.pump()

    def press(self, btn, kind=TAP):
        self.ask("ui_key", btn=btn, kind=kind)
        self.wait(0.25)

    def page(self, page, p=0):
        self.ask("ui_page", page=0)
        self.wait(0.1)
        self.ask("ui_page", page=page, p=p)
        self.wait(0.45)

    def where(self):
        return self.ask("status").get("page")

    def typed(self):
        """Text and special keys the badge sent since the last call."""
        out = ""
        for line in self.keys:
            part = line.split()
            if part[0] != "K":
                out += f"<{line}>"
                continue
            mod, key = int(part[1]), int(part[2])
            if not key:
                continue
            if 4 <= key <= 29 and mod in (0, 2):
                out += chr(key + (61 if mod else 93))
            elif 30 <= key <= 39 or key in (45, 46):
                c = "1234567890"[key - 30] if key < 45 else "-="[key - 45]
                out += next(k for k, v in SHIFTED.items() if v == c) if mod == 2 else c
            else:
                out += {40: "\n", 43: "\t", 44: " " if not mod else f"<{mod}+space>", 55: "."}.get(key, f"<{mod}+{key}>")
        self.keys.clear()
        return out


def check(name, good, info=""):
    print(f"{'ok  ' if good else 'FAIL'} {name} {info}", flush=True)
    if not good:
        failed.append(name)


def code(secret, digits, sha, period=30, at=None):
    d = hmac.new(base64.b32decode(secret), struct.pack(">Q", int(at or time.time()) // period), sha).digest()
    o = d[-1] & 15
    return str((struct.unpack(">I", d[o:o + 4])[0] & 0x7FFFFFFF) % 10 ** digits).zfill(digits)


def backup(b):
    data, cur = {}, 0
    while cur >= 0:
        r = b.ask("backup", cursor=cur)
        if not r.get("ok"):
            return None
        for k, v in r["data"].items():
            data[k] = data.get(k, []) + v if isinstance(v, list) else v
        cur = r["next"]
    return data


def settle(b, want, sec=12):
    end = time.time() + sec
    while time.time() < end:
        s = b.ask("status")
        if want(s):
            return s
        b.wait(0.4)
    return b.ask("status")


def network(b, before, ip):
    """HTTP key, Wake-on-LAN, clock and web page on the saved Wi-Fi. Needs no items of these kinds on the badge."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    probe.connect((ip, 80))
    me = probe.getsockname()[0]
    probe.close()
    got = []

    class Catch(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            body = self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode()
            got.append((self.path, self.headers.get("X-Test"), body))
            self.send_response(200)
            self.send_header("Content-Length", "2")
            self.end_headers()
            self.wfile.write(b"ok")

        def log_message(self, *a):
            pass

    web = http.server.ThreadingHTTPServer(("0.0.0.0", 0), Catch)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    wake = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    wake.settimeout(0.1)
    wake.bind(("", 9))
    mac = bytes.fromhex("020000000001")
    try:
        if not before.get("http_keys"):
            b.ask("skey_set", index=7, label="Test", method="POST", url=f"http://{me}:{web.server_port}/lamp",
                  header="X-Test: yes", body='{"on":true}')
            b.page(6)
            b.press(OK)
            b.wait(3)
            check("HTTP key reaches a server", got == [("/lamp", "yes", '{"on":true}')], str(got))
            if "--shots" in sys.argv:
                shot(b, "http")
            b.ask("skey_del", index=7)
        if not before.get("wol"):
            b.ask("wol_set", index=3, label="Test", mac="02:00:00:00:00:01")
            b.page(9)
            b.press(OK)
            data, end = b"", time.time() + 4
            while time.time() < end and not data:
                b.pump()
                try:
                    data = wake.recv(200)
                except TimeoutError:
                    pass
            check("Wake-on-LAN packet arrives", data[:102] == b"\xff" * 6 + mac * 16, f"{len(data)} bytes")
            b.ask("wol_del", index=3)
        b.ask("sync_time")
        b.wait(4)
        check("network clock is right", abs(b.ask("status")["epoch"] - time.time()) <= 2)
        import urllib.request, urllib.error
        page = urllib.request.urlopen(f"http://{ip}/", timeout=8).read()
        check("web page served", page == (HERE.parent / "main/web/index.html").read_bytes(), f"{len(page)} bytes")
        for body in ("{}", '{"pin":"000000"}'):
            req = urllib.request.Request(f"http://{ip}/api/list", body.encode(), {"Content-Type": "application/json"})
            try:
                answer = json.loads(urllib.request.urlopen(req, timeout=8).read())
            except urllib.error.HTTPError as e:
                answer = json.loads(e.read())
            check("web page refuses a wrong PIN", answer.get("ok") is False and "keys" not in answer)
        b.wait(0.5)
    finally:
        web.shutdown()
        wake.close()
        b.ask("ui_page", page=0)


def main():
    with socket.socket() as hub:
        if hub.connect_ex(("127.0.0.1", 53420)) == 0:
            sys.exit("Stop keybox hub first: the test keys would be typed on this Mac.")
    b = Badge()
    b.ask("bridge_ping", epoch=int(time.time()))
    first = b.ask("status")
    if first["radio"] == "wifi":
        b.ask("switch_ble")
        settle(b, lambda s: s["radio"] == "ble" and s["bt_on"])
    before = backup(b)
    print(f"badge {first.get('version')}, {first.get('lang')}, free {first.get('free_heap')}, largest {first.get('max_free_block')}")
    check("clock follows the Mac", abs(first["epoch"] - time.time()) <= 2)
    check("backup reads every page", before is not None)
    slots = {}
    try:
        name = "测试账号 Test"
        secret = "JBSWY3DPEHPK3PXP"
        slots["totp"] = b.ask("totp_add", label=name, secret=secret, digits=8, period=30, algo=1).get("slot", -1)
        slots["vault"] = b.ask("vault_add", label=name, username="alia-7", password="pQ7!x_9", auto_enter=True).get("slot", -1)
        slots["macro"] = b.ask("macro_add", label=name, spec="text:Hi 100%").get("slot", -1)
        used = [x["slot"] for x in before.get("http_keys", [])], [x["slot"] for x in before.get("wol", [])]
        slots["skey"] = next((i for i in range(8) if i not in used[0]), -1)
        slots["wol"] = next((i for i in range(4) if i not in used[1]), -1)
        if slots["skey"] >= 0:
            b.ask("skey_set", index=slots["skey"], label=name, method="GET", url="http://192.0.2.1/x")
        if slots["wol"] >= 0:
            b.ask("wol_set", index=slots["wol"], label=name, mac="02:00:00:00:00:01")
        now = backup(b)
        for kind, key in (("totp", "totp"), ("vault", "vault"), ("macro", "macros"), ("skey", "http_keys"), ("wol", "wol")):
            got = [x for x in (now or {}).get(key, []) if x["slot"] == slots[kind]]
            check(f"save and read back: {kind}", bool(got) and got[0]["label"] == name)
        check("too long password is refused", b.ask("vault_add", label="x", username="u", password="p" * 200).get("err") == "too_long")
        check("impossible shortcut is refused", not b.ask("macro_add", label="x", spec="cmd+nothing").get("ok"))

        while time.time() % 30 > 24:
            b.wait(0.2)
        b.page(30, slots["totp"])
        b.typed()
        b.press(OK)
        b.wait(4.2)
        sent = b.typed()
        check("2FA code typed after 3 s", sent in (code(secret, 8, hashlib.sha256), code(secret, 8, hashlib.sha256, at=time.time() - 5)))
        b.press(OK)
        b.press(OK)
        b.wait(3.4)
        check("second OK cancels", b.typed() == "")
        b.press(OK)
        b.press(OK, HOLD)
        b.wait(3.4)
        check("leaving the page cancels", b.typed() == "" and b.where() != 30)

        b.page(31, slots["vault"])
        b.press(OK)
        b.wait(4.6)
        check("login typed: name, Tab, password, Enter", b.typed() == "alia-7\tpQ7!x_9\n")
        b.ask("run_macro", index=slots["macro"])
        b.wait(0.8)
        check("text shortcut", b.typed() == "Hi 100%")
        b.page(32)
        b.press(OK)
        media = b.typed()
        check("media key", "<C 205>" in media, media)
        b.page(33)
        b.press(DOWN)
        slide = b.typed()
        check("slides: next", "<0+79>" in slide, slide)
        b.page(34)
        b.press(DOWN)
        b.wait(0.2)
        check("mouse moves", "<M 0 0 " in b.typed())

        for page in (2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 15, 16, 17, 18, 55, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 48, 49, 50):
            b.page(page, 1 if page in (48, 50) else 0)
            at = b.where()
            b.press(OK, HOLD)
            if at != page or b.where() != 1:
                check(f"page {page} opens and goes back", False, f"{at}")
        check("every page opened and went back", not any("opens and goes back" in f for f in failed))
        b.typed()
        check("screen light restored after torch and brightness", b.ask("status")["bl"] == first["bl"])
        lang = "en" if first["lang"] == "zh" else "zh"
        b.ask("config", lang=lang)
        check("language switches", b.ask("status")["lang"] == lang)
        b.ask("config", lang=first["lang"])

        b.page(10)
        b.wait(3)
        heap = b.ask("status")
        b.ask("switch_wifi")
        s = settle(b, lambda s: s["radio"] == "wifi")
        check("Wi-Fi on, Bluetooth off", s["radio"] == "wifi" and not s["bt_on"], f"free {s['free_heap']}, largest {s['max_free_block']}")
        if before.get("wifi"):
            s = settle(b, lambda s: s["wifi_ip"], 16)
            check("joins the saved Wi-Fi", bool(s["wifi_ip"]), f"free {s['free_heap']}, largest {s['max_free_block']}")
            for kind in ("skey", "wol"):
                b.ask(f"{kind}_del", index=slots.pop(kind))
            if s["wifi_ip"]:
                network(b, before, s["wifi_ip"])
        b.page(14)
        b.wait(5)
        check("Wi-Fi list open", b.where() == 14)
        if "--shots" in sys.argv:
            shot(b, "nearby")
        b.page(35)
        b.wait(1.5)
        b.ask("ap_wifi")
        b.wait(3)
        s = b.ask("status")
        check("phone setup page with hotspot", s["page"] == 51, f"free {s['free_heap']}, largest {s['max_free_block']}")
        if "--shots" in sys.argv:
            shot(b, "phone")
        b.press(OK, HOLD)
        s = settle(b, lambda s: s["radio"] == "ble" and s["bt_on"])
        s = settle(b, lambda s: s["free_heap"] > heap["free_heap"] - 2500, 14)   # the network worker rests after 10 s
        check("leaving it brings Bluetooth back", s["radio"] == "ble" and s["bt_on"], f"free {s['free_heap']}")
        check("no memory lost", s["free_heap"] > heap["free_heap"] - 2500, f"{heap['free_heap']} -> {s['free_heap']}")
        check("no restart during the test", s["uptime_sec"] > first["uptime_sec"])
    finally:
        for kind, slot in slots.items():
            if slot is not None and slot >= 0:
                b.ask(f"{kind}_del", index=slot)
        b.ask("config", lang=first["lang"], bl=first["bl"], vol=first["vol"])
        b.ask("switch_wifi" if first["radio"] == "wifi" else "switch_ble")
        b.ask("ui_page", page=0)
        check("test items removed, saved data unchanged", backup(b) == before)
    print("ALL GOOD" if not failed else f"{len(failed)} FAILED: {failed}")
    sys.exit(bool(failed))


def shot(b, name):
    folder = pathlib.Path(sys.argv[sys.argv.index("--shots") + 1])
    b.s.close()
    subprocess.run([sys.executable, str(HERE / "capture_screen.py"), "--out", str(folder / f"live-{name}.png")], check=False, stdout=subprocess.DEVNULL)
    b.open()


if __name__ == "__main__":
    main()
