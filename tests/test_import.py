#!/usr/bin/env python3
"""2FA import: made-up accounts only. Run: python3 tests/test_import.py"""
import base64, hmac, pathlib, sys
from urllib.parse import quote

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools/mac"))
import keybox_import as k


def field(n, v):
    if isinstance(v, int):
        return bytes([n << 3, v])
    return bytes([n << 3 | 2, len(v)]) + v


def export(*accounts, size=1, index=0):
    body = b"".join(field(1, b"".join(field(n, v) for n, v in a.items())) for a in accounts) + field(2, 1) + field(3, size) + field(4, index)
    return "otpauth-migration://offline?data=" + quote(base64.b64encode(body).decode(), safe="")


KEY = b"Hello!\xde\xad\xbe\xef"
bank = {1: b"12345678901234567890", 2: "me@example.com".encode(), 3: "招商银行".encode(), 4: 2, 5: 2, 6: 2}
found, parts = k.parse(export({1: KEY, 2: b"Example:alice", 3: b"Example", 4: 1, 5: 1, 6: 2}, bank, {1: KEY, 2: b"x", 4: 3, 5: 1, 6: 2},
                              {1: KEY, 2: b"y", 4: 1, 5: 1, 6: 1}, size=2))
assert parts == [(1, 2)]
assert (found[0]["secret"], found[0]["issuer"], found[0]["name"], found[0]["digits"], found[0]["algo"]) == ("JBSWY3DPEHPK3PXP", "Example", "alice", 6, 0)
assert (found[1]["issuer"], found[1]["digits"], found[1]["algo"]) == ("招商银行", 8, 1)
assert "SHA512" in found[2]["problem"] and found[3]["problem"]
one = k.parse('Title,"otpauth://totp/GitHub:sam?secret=jbsw%20y3dp ehpk&issuer=GitHub"\notpauth://totp/A%3Ab?secret=JBSWY3DPEHPK3PXP&period=60')[0]
assert one[0]["secret"] == "JBSWY3DP" and one[1]["issuer"] == "A" and one[1]["name"] == "b" and one[1]["period"] == 60

sent, badge = [], [{"label": "Old", "secret": "JBSWY3DPEHPK3PXP"}]


def send(body):
    if body["cmd"] == "backup":
        return {"ok": True, "data": {"totp": badge}, "next": -1}
    sent.append(body)
    return {"ok": True}


k.read = lambda files: "\n".join(f"otpauth://totp/Mail:{n}?secret={s}&issuer=Mail" for n, s in (("a", "JBSWY3DPEHPK3PXP"), ("b", "GEZDGNBV"), ("c", "MFRGGZDF")))
k.run(["x"], False, send)
assert [s["label"] for s in sent] == ["Mail b", "Mail c"] and all("algo" in s for s in sent)
long = bytes(range(80))
short = base64.b32decode(k.fit(base64.b32encode(long).decode(), "SHA1"))
assert len(short) == 20 and hmac.digest(long, b"12345678", "sha1") == hmac.digest(short, b"12345678", "sha1")
twins = [k.account("a@x.com", "Mail", "", "totp", "SHA1", 6, 30)] * 2
assert k.label(twins[0], ["Mail", "Mail a@x.com"]) == "Mail a@x.com 2"
print("ALL GOOD")
