"""The Wi-Fi side of docs/link-protocol.md: keys, frames and message size."""
from __future__ import annotations
import hashlib
import hmac
import json
import re
import struct
import unicodedata

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

LINK_PORT = 53421
MAX_JSON = 1100
MAX_FRAME = 2048
TAG = 16
TO_BADGE, TO_HUB = 1, 2


def derive_key(token: str, hs: bytes, cs: bytes) -> bytes:
    return hmac.new(token.encode("utf-8"), b"keybox-link" + hs + cs, hashlib.sha256).digest()


class Cipher:
    """One end of a connection. `sends` is the direction of what this end writes."""

    def __init__(self, key: bytes, sends: int) -> None:
        self.aes = AESGCM(key)
        self.sends, self.receives = sends, TO_BADGE + TO_HUB - sends
        self.sent = self.received = 0

    @staticmethod
    def nonce(direction: int, counter: int) -> bytes:
        return bytes([direction, 0, 0, 0]) + struct.pack(">Q", counter)

    def seal(self, plain: bytes) -> bytes:
        body = self.aes.encrypt(self.nonce(self.sends, self.sent), plain, None)
        self.sent += 1
        return struct.pack(">H", len(body)) + body

    def open(self, body: bytes) -> bytes:
        plain = self.aes.decrypt(self.nonce(self.receives, self.received), body, None)
        self.received += 1
        return plain


def take_frame(buffer: bytearray) -> bytes | None:
    """Removes the first whole frame from the buffer. ValueError when its length makes no sense."""
    if len(buffer) < 2:
        return None
    n = struct.unpack_from(">H", buffer)[0]
    if not TAG < n <= MAX_FRAME:
        raise ValueError("frame length")
    if len(buffer) < 2 + n:
        return None
    body = bytes(buffer[2:2 + n])
    del buffer[:2 + n]
    return body


def cut(text: str, limit: int, mark: str = "") -> str:
    """At most `limit` bytes of UTF-8, cut between characters."""
    raw = text.encode("utf-8")
    if len(raw) <= limit:
        return text
    kept = raw[:limit - len(mark.encode("utf-8"))].decode("utf-8", "ignore")
    return re.sub("[\u200d\ufe0f]+$", "", kept).rstrip() + mark


def hides_something(text: str) -> bool:
    """Whether it has characters that a screen does not show."""
    return any(unicodedata.category(letter) in ("Cc", "Cf") and letter != "\n" for letter in text)


def pack(message: dict) -> bytes:
    return json.dumps(message, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def fit(message: dict) -> dict:
    """The same message in at most MAX_JSON bytes. Its longest texts lose their ends."""
    message = json.loads(pack(message))
    while (over := len(pack(message)) - MAX_JSON) > 0:
        texts = []

        def collect(node):
            for key, value in node.items() if isinstance(node, dict) else enumerate(node):
                if isinstance(value, str):
                    texts.append((len(value.encode("utf-8")), node, key))
                elif isinstance(value, (dict, list)):
                    collect(value)

        collect(message)
        size, node, key = max(texts, key=lambda one: one[0])
        node[key] = cut(node[key], max(0, size - max(4, over // len(texts))))
    return message


__all__ = ["Cipher", "InvalidTag", "LINK_PORT", "MAX_JSON", "TO_BADGE", "TO_HUB", "cut", "derive_key", "fit", "pack", "take_frame"]
