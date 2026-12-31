"""Reads 2FA accounts out of QR codes and text, on this Mac only: normal setup codes and Google Authenticator's export."""
from __future__ import annotations

import base64
import hashlib
import re
import subprocess
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

HERE = Path(__file__).resolve().parent
HELPER = HERE / "keyboxqr"
LINK = re.compile(r"otpauth(?:-migration)?://[^\s\"'<>,]+")
LABEL_MAX = 39
PLACES = 20


def helper(*args: str) -> str:
    source = HERE / "KeyBoxQR.swift"
    if not HELPER.exists() or HELPER.stat().st_mtime < source.stat().st_mtime:
        built = subprocess.run(["swiftc", "-O", str(source), "-o", str(HELPER)], capture_output=True, text=True)
        if built.returncode:
            raise SystemExit(f"The QR reader could not be built:\n{built.stderr}")
    done = subprocess.run([str(HELPER), *args], capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(done.stderr.strip())
    return done.stdout


def read(files: list[str]) -> str:
    if not files:
        return helper()
    out = []
    for name in files:
        path = Path(name).expanduser()
        if not path.is_file():
            raise SystemExit(f"No such file: {path}")
        is_text = path.suffix.lower() in (".txt", ".csv", ".json")
        out.append(path.read_text(encoding="utf-8", errors="ignore") if is_text else helper(str(path)))
    return "\n".join(out)


def fields(data: bytes):
    """Protocol buffer fields: (number, whole number or bytes)."""
    at = 0

    def number() -> int:
        nonlocal at
        value = shift = 0
        while True:
            byte = data[at]
            at += 1
            value |= (byte & 127) << shift
            shift += 7
            if byte < 128:
                return value

    while at < len(data):
        tag = number()
        if tag & 7 == 0:
            yield tag >> 3, number()
        elif tag & 7 == 2:
            size = number()
            if at + size > len(data):
                raise ValueError("cut short")
            yield tag >> 3, data[at:at + size]
            at += size
        else:
            raise ValueError("unknown field")


def fit(secret: str, algo: str) -> str:
    """HMAC itself swaps a key of more than 64 bytes for its hash, so the short one makes the same codes. The badge holds 59 bytes."""
    secret = re.sub(r"[\s=-]", "", secret).upper()
    raw = base64.b32decode(secret + "=" * (-len(secret) % 8))
    if len(raw) > 64 and algo in ("SHA1", "SHA256"):
        return base64.b32encode(hashlib.new(algo.lower(), raw).digest()).decode().rstrip("=")
    return secret


def account(name: str, issuer: str, secret: str, kind: str, algo: str, digits: int, period: int) -> dict:
    head, _, tail = name.partition(":")
    issuer, name = (issuer or (head if tail else "")).strip(), (tail or head).strip()
    problem, secret = "", fit(secret, algo)
    if kind != "totp":
        problem = "it counts presses instead of time"
    elif algo not in ("SHA1", "SHA256"):
        problem = f"it uses {algo}"
    elif not 6 <= digits <= 8:
        problem = f"it has {digits} digits"
    elif len(secret) > 95:
        problem = "its key is too long"
    return {"name": name, "issuer": issuer, "secret": secret, "algo": int(algo == "SHA256"),
            "digits": digits, "period": period, "problem": problem}


def google(link: str) -> tuple[list[dict], tuple[int, int]]:
    found, size, index = [], 1, 0
    # A plain + in the link is part of the base64, not a space.
    data = parse_qs(urlsplit(link).query.replace("+", "%2B"))["data"][0]
    for number, value in fields(base64.b64decode(data + "=" * (-len(data) % 4))):
        if number == 1:
            one = dict(fields(value))
            found.append(account(one.get(2, b"").decode("utf-8", "ignore"), one.get(3, b"").decode("utf-8", "ignore"),
                                 base64.b32encode(one[1]).decode(), {1: "hotp"}.get(one.get(6, 2), "totp"),
                                 {2: "SHA256", 3: "SHA512", 4: "MD5"}.get(one.get(4, 1), "SHA1"), 8 if one.get(5) == 2 else 6, 30))
        elif number == 3:
            size = value
        elif number == 4:
            index = value
    return found, (index + 1, size)


def parse(text: str) -> tuple[list[dict], list[tuple[int, int]]]:
    found, parts = [], []
    for link in LINK.findall(text):
        try:
            if link.startswith("otpauth-migration"):
                more, part = google(link)
                found += more
                parts.append(part)
            else:
                url = urlsplit(link)
                q = {k: v[0] for k, v in parse_qs(url.query).items()}
                found.append(account(unquote(url.path.lstrip("/")), q.get("issuer", ""), q["secret"], url.netloc.lower(),
                                     q.get("algorithm", "SHA1").upper().replace("-", ""), int(q.get("digits", 6)), int(q.get("period", 30))))
        except (KeyError, ValueError, IndexError, AttributeError):
            raise SystemExit("One of the codes could not be read. Take the picture again, straight and sharp.")
    return found, parts


def short(text: str) -> str:
    return text.encode("utf-8")[:LABEL_MAX].decode("utf-8", "ignore").strip()


def label(one: dict, taken: list[str]) -> str:
    simple = short(one["issuer"] or one["name"] or "2FA")
    if simple not in taken:
        return simple
    full, n = short(f"{one['issuer']} {one['name']}"), 1
    unique = full
    while unique in taken:
        n += 1
        unique = full.encode("utf-8")[:LABEL_MAX - 3].decode("utf-8", "ignore").strip() + f" {n}"
    return unique


def run(files: list[str], dry_run: bool, send) -> None:
    found, parts = parse(read(files))
    if not found:
        raise SystemExit("No 2FA code found. Show the whole QR code, or see: keybox totp-add NAME SETUP_KEY")
    saved, cursor = [], 0
    while not dry_run and cursor >= 0:
        ans = send({"cmd": "backup", "cursor": cursor})
        if not ans.get("ok") or "data" not in ans:
            raise SystemExit("The badge did not answer. Plug it in and try again.")
        saved += ans["data"].get("totp") or []
        cursor = ans.get("next", -1)
    have, taken = {s["secret"].rstrip("=") for s in saved}, [s["label"] for s in saved]
    issuers = [o["issuer"] for o in found if o["issuer"]]
    taken += {i for i in issuers if issuers.count(i) > 1}
    added = missed = 0
    for one in found:
        name = label(one, taken)
        if one["problem"]:
            print(f"left out  {name}: {one['problem']}, which the badge cannot do. Keep it on your phone.")
            missed += 1
            continue
        if one["secret"] in have:
            print(f"there     {name}")
            continue
        if len(have) >= PLACES:
            print(f"left out  {name}: the badge is full ({PLACES} accounts)")
            missed += 1
            continue
        ans = {"ok": True} if dry_run else send({"cmd": "totp_add", "label": name, "secret": one["secret"], "digits": one["digits"],
                                                 "period": one["period"], "algo": one["algo"]})
        if ans.get("ok"):
            have.add(one["secret"])
            taken.append(name)
            added += 1
            print(f"{'would add' if dry_run else 'added    '} {name}")
        else:
            missed += 1
            print(f"FAILED    {name}: {ans.get('err')}")
    seen = {p for p, _ in parts}
    size = max((n for _, n in parts), default=1)
    if parts and len(seen) < size:
        print(f"The phone shows {size} codes in a row; this was number {', '.join(map(str, sorted(seen)))}. Do the others too.")
    print(f"{added} {'would be added' if dry_run else 'added'}, {missed} left out.")
    if not dry_run and not files and not missed:
        helper("--clear")
        print("The clipboard is empty again.")
    if not dry_run:
        print("Check one code against your phone, and delete the picture: it can make all these codes.")
