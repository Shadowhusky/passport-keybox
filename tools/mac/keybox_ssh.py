"""The SSH agent of the hub: it offers the badge's key, and every signature waits for a press on the badge.

Keys of the agent that was there before keep working; their requests are passed on unread.
"""
from __future__ import annotations
import base64
import binascii
import hashlib
import hmac
import os
import re
import select
import socket
import struct
import subprocess
import threading
import time
from pathlib import Path

FOLDER = Path.home() / ".config" / "keybox"
SOCKET = FOLDER / "ssh.sock"
PUBLIC = FOLDER / "ssh.pub"
EARLIER = FOLDER / "ssh-agent-before"
CONFIG = Path.home() / ".ssh" / "config"
BACKUP = FOLDER / "ssh-config.before"
KNOWN = (Path.home() / ".ssh" / "known_hosts", Path.home() / ".ssh" / "known_hosts2", Path("/etc/ssh/ssh_known_hosts"))
BEGIN, END = "# KeyBox: the SSH key in the badge", "# KeyBox end"

FAILURE, SUCCESS, LIST, KEYS, SIGN, SIGNED, EXTENSION = 5, 6, 11, 12, 13, 14, 27
BIND = b"session-bind@openssh.com"
KIND = b"ecdsa-sha2-nistp256"
LONGEST = 256 * 1024
MOST = 840              # what the badge has room for
WAIT_S = 32.0           # the badge gives up after 30
PEER_PID = 2            # LOCAL_PEERPID of sys/un.h


def packed(data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + data


def cut_off(data: bytes) -> tuple[bytes, bytes]:
    """The first string of an SSH message, and the rest."""
    size = struct.unpack_from(">I", data)[0]
    if size > len(data) - 4:
        raise ValueError("cut short")
    return data[4:4 + size], data[4 + size:]


def number(raw: bytes) -> bytes:
    raw = raw.lstrip(b"\0")
    return packed((b"\0" if raw[:1] > b"\x7f" else b"") + raw)


def blob_of(point: bytes) -> bytes:
    return packed(KIND) + packed(b"nistp256") + packed(point)


def public_line(point: bytes) -> str:
    return f"{KIND.decode()} {base64.b64encode(blob_of(point)).decode()} keybox"


def read_message(sock: socket.socket) -> bytes | None:
    def exactly(n: int) -> bytes | None:
        data = b""
        while len(data) < n:
            part = sock.recv(n - len(data))
            if not part:
                return None
            data += part
        return data

    head = exactly(4)
    if not head or not 0 < (size := struct.unpack(">I", head)[0]) <= LONGEST:
        return None
    return exactly(size)


# Who asks, and for which host

def host_key_in(data: bytes) -> bytes:
    """The host key that a login names, when it names one."""
    try:
        session, rest = cut_off(data)
        if rest[:1] != b"\x32" or not session:
            return b""
        rest = rest[1:]
        for _ in range(2):
            _, rest = cut_off(rest)
        method, rest = cut_off(rest)
        if method != b"publickey-hostbound-v00@openssh.com":
            return b""
        rest = rest[1:]
        for _ in range(2):
            _, rest = cut_off(rest)
        return cut_off(rest)[0]
    except (ValueError, struct.error):
        return b""


def fits_name(pattern: str, name: str) -> bool:
    if not pattern.startswith("|1|"):
        return pattern == name
    try:
        _, _, salt, digest = pattern.split("|")
        return hmac.compare_digest(hmac.new(base64.b64decode(salt), name.encode(), hashlib.sha1).digest(), base64.b64decode(digest))
    except (ValueError, binascii.Error):
        return False


def host_of(key: bytes, words: list[str], files=KNOWN) -> str:
    """The name this Mac knows a host key by. Hashed names are tried with the words of the command."""
    wanted, hashed = base64.b64encode(key).decode(), []
    for path in files if key else ():
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        for line in lines:
            parts = line.split()
            if len(parts) < 3 or parts[0].startswith(("#", "@")) or parts[2] != wanted:
                continue
            for name in parts[0].split(","):
                if name.startswith("|1|"):
                    hashed.append(name)
                elif not re.search(r"[*?!]", name):
                    return name
    tries = {word.rsplit("@", 1)[-1] for word in words}
    return next((name for name in tries for each in hashed if fits_name(each, name)), "")


def process(pid: int) -> tuple[int, list[str]]:
    out = subprocess.run(["/bin/ps", "-ww", "-o", "ppid=,args=", "-p", str(pid)], capture_output=True, text=True, errors="replace", timeout=3).stdout.split()
    return (int(out[0]), out[1:]) if out else (0, [])


def asked_by(line: list[list[str]]) -> str:
    """What to show for a chain of commands, the nearest first: "git push, Claude Code"."""
    names = [os.path.basename(args[0]).lstrip("-") for args in line if args]
    agent = next((shown for name in names for key, shown in (("claude", "Claude Code"), ("codex", "Codex")) if name == key), "")
    what = names[0] if names else ""
    for name, args in zip(names, [a for a in line if a]):
        if name == "git" and not (len(args) > 1 and args[1].startswith("remote-")):
            rest, skip = args[1:], False
            for word in rest:
                if skip or word.startswith("-"):
                    skip = not skip and word in ("-c", "-C")
                    continue
                what = f"git {word}"
                break
            break
    return f"{what}, {agent}" if agent else what


class Peer:
    def __init__(self, sock: socket.socket) -> None:
        self.line: list[list[str]] = []
        try:
            pid = struct.unpack("i", sock.getsockopt(0, PEER_PID, 4))[0]
            while pid > 1 and len(self.line) < 12:
                pid, args = process(pid)
                self.line.append(args)
        except (OSError, ValueError, subprocess.SubprocessError):
            pass

    @property
    def words(self) -> list[str]:
        return self.line[0] if self.line else []


class SshAgent:
    def __init__(self, send, say) -> None:
        self.send, self.say = send, say             # send: False when no badge is there
        self.point = b""
        self.lock = threading.Lock()                # one question on the badge at a time
        self.number = 0
        self.answer: dict | None = None
        self.answered = threading.Event()

    # From the badge

    def on_key(self, given: dict) -> None:
        try:
            point = base64.b64decode(str(given.get("d") or ""), validate=True)
        except (ValueError, binascii.Error):
            return
        if point and (len(point) != 65 or point[0] != 4):
            return
        if point == self.point:
            return
        self.point = point
        if point:
            FOLDER.mkdir(parents=True, exist_ok=True)
            PUBLIC.write_text(public_line(point) + "\n", encoding="utf-8")
            self.say("The badge has an SSH key. `keybox ssh` shows it")

    def on_signature(self, given: dict) -> None:
        if given.get("n") == self.number:
            self.answer = given
            self.answered.set()

    def lost(self) -> None:
        """No badge any more: its key must not be offered."""
        self.point = b""
        self.answer = {"err": "gone"}
        self.answered.set()

    # From ssh

    def listen(self) -> socket.socket:
        FOLDER.mkdir(parents=True, exist_ok=True)
        SOCKET.unlink(missing_ok=True)
        server = socket.socket(socket.AF_UNIX)
        before = os.umask(0o177)
        try:
            server.bind(str(SOCKET))
        finally:
            os.umask(before)
        server.listen(16)
        return server

    def accept(self, server: socket.socket) -> None:
        while True:
            try:
                sock, _ = server.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(sock,), daemon=True).start()

    def _serve(self, sock: socket.socket) -> None:
        host_key, earlier = b"", None
        with sock:
            try:
                while message := read_message(sock):
                    kind, body = message[0], message[1:]
                    if kind == SIGN and self.point and cut_off(body)[0] == blob_of(self.point):
                        reply = self._sign(sock, cut_off(cut_off(body)[1])[0], host_key)
                    else:
                        earlier = earlier or self._earlier()
                        reply = self._pass_on(earlier, message)
                        if kind == LIST:
                            reply = self._with_ours(reply)
                        elif kind == EXTENSION and cut_off(body)[0] == BIND:
                            host_key, reply = cut_off(cut_off(body)[1])[0], bytes([SUCCESS])
                    sock.sendall(packed(reply))
            except (OSError, ValueError, struct.error):
                pass
            finally:
                if earlier:
                    earlier.close()

    def _with_ours(self, reply: bytes) -> bytes:
        count, rest = (struct.unpack_from(">I", reply, 1)[0], reply[5:]) if reply[:1] == bytes([KEYS]) and len(reply) >= 5 else (0, b"")
        if self.point:
            count, rest = count + 1, packed(blob_of(self.point)) + packed(b"KeyBox") + rest
        return bytes([KEYS]) + struct.pack(">I", count) + rest

    def _earlier(self) -> socket.socket | None:
        try:
            path = EARLIER.read_text(encoding="utf-8").strip()
        except OSError:
            path = ""
        for each in (path, os.environ.get("SSH_AUTH_SOCK", "")):
            if each and os.path.realpath(os.path.expanduser(each)) != os.path.realpath(SOCKET):
                sock = socket.socket(socket.AF_UNIX)
                try:
                    sock.connect(os.path.expanduser(each))
                    return sock
                except OSError:
                    sock.close()
        return None

    @staticmethod
    def _pass_on(earlier: socket.socket | None, message: bytes) -> bytes:
        if not earlier:
            return bytes([FAILURE])
        earlier.sendall(packed(message))
        return read_message(earlier) or bytes([FAILURE])

    def _sign(self, sock: socket.socket, data: bytes, bound: bytes) -> bytes:
        peer = Peer(sock)
        host = host_of(host_key_in(data) or bound, peer.words)
        who = asked_by(peer.line)
        if len(data) > MOST:
            self.say(f"SSH, asked by {who or 'a program'}: {len(data)} bytes are too many for the badge")
            return bytes([FAILURE])
        while not self.lock.acquire(timeout=0.2):   # another question is on the badge
            if self._hung_up(sock):
                return bytes([FAILURE])
        try:
            self.number += 1
            self.answer = None
            self.answered.clear()
            if len(host) > 47:
                host = "..." + host[-44:]           # the end of a host name is what counts
            if not self.send({"t": "sign", "n": self.number, "d": base64.b64encode(data).decode(), "host": host, "by": who[:27]}):
                return bytes([FAILURE])
            end = time.monotonic() + WAIT_S
            while not self.answered.wait(0.1):
                if time.monotonic() > end or self._hung_up(sock):
                    self.send({"t": "sign", "n": self.number, "off": True})
                    self.say(f"SSH for {host or 'an unknown host'}: nobody waits any more")
                    return bytes([FAILURE])
            answer = self.answer or {}
        finally:
            self.lock.release()
        try:
            raw = base64.b64decode(str(answer.get("s") or ""), validate=True)
        except (ValueError, binascii.Error):
            raw = b""
        self.say(f"SSH for {host or 'an unknown host'}, asked by {who or 'a program'}: {'signed' if len(raw) == 64 else 'not signed'}")
        if len(raw) != 64:
            return bytes([FAILURE])
        return bytes([SIGNED]) + packed(packed(KIND) + packed(number(raw[:32]) + number(raw[32:])))

    @staticmethod
    def _hung_up(sock: socket.socket) -> bool:
        ready, _, _ = select.select([sock], [], [], 0)
        return bool(ready) and not sock.recv(1, socket.MSG_PEEK)


# `keybox ssh`

def without_ours(text: str) -> str:
    return re.sub(rf"(?ms)^{re.escape(BEGIN)}$.*?^{re.escape(END)}$\n\n?", "", text)


def with_ours(text: str, hosts: list[str]) -> str:
    # The options that follow belong to no host, so the block ends with one that fits all.
    block = f"{BEGIN}\nHost {' '.join(hosts) or '*'}\n    IdentityAgent \"{SOCKET}\"\nMatch all\n{END}\n\n"
    return block + without_ours(text)


def earlier_agent(hosts: list[str]) -> str:
    """What ~/.ssh/config names today, for example the agent of a password manager."""
    name = next((h for h in hosts if not re.search(r"[*?!]", h)), "keybox.invalid")
    out = subprocess.run(["/usr/bin/ssh", "-G", name], capture_output=True, text=True, timeout=10).stdout
    found = re.search(r"(?m)^identityagent (.+)$", out)
    path = found.group(1).strip().strip('"') if found else ""
    return "" if path in ("none", "SSH_AUTH_SOCK", str(SOCKET)) or path.startswith("$") else path


def switch(on: bool, hosts: list[str]) -> bool:
    """False when it was so already."""
    from keybox_settings import write_private
    if any(not re.fullmatch(r"[\w.*?!:\-\[\]]+", host) for host in hosts):
        raise ValueError("that is no host name")
    text = CONFIG.read_text(encoding="utf-8") if CONFIG.exists() else ""
    wanted = with_ours(text, hosts) if on else without_ours(text)
    if on and BEGIN not in text:
        FOLDER.mkdir(parents=True, exist_ok=True)
        EARLIER.write_text(earlier_agent(hosts) + "\n", encoding="utf-8")
    if wanted == text:
        return False
    if text and BEGIN not in text:
        write_private(BACKUP, text, 0o600)
    if not CONFIG.parent.exists():
        CONFIG.parent.mkdir(mode=0o700)
    target = CONFIG.resolve()                       # it may be a link into somebody's dotfiles
    write_private(target, wanted, target.stat().st_mode & 0o777 if target.exists() else 0o600)
    return True


def command(rest: list[str]) -> None:
    wanted, hosts = (rest[0], rest[1:]) if rest else ("", [])
    if wanted not in ("", "on", "off") or (hosts and wanted != "on"):
        raise SystemExit("Usage: keybox ssh [on [HOST...] | off]")
    if wanted:
        try:
            changed = switch(wanted == "on", hosts)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            raise SystemExit(f"{CONFIG} was not changed: {error}")
        if changed and wanted == "on" and BACKUP.exists():
            print(f"{CONFIG} as it was: {BACKUP}")
    is_on = CONFIG.exists() and BEGIN in CONFIG.read_text(encoding="utf-8")
    if not PUBLIC.exists():
        print("There is no key yet. On the badge: Keys, SSH key, Make. `keybox hub` has to be running.")
    else:
        print("The public key of the badge. Add it where you log in, for example on github.com/settings/keys:\n")
        print(PUBLIC.read_text(encoding="utf-8").strip() + "\n")
    print("ssh asks the badge. `keybox ssh off` ends that." if is_on else "ssh does not ask the badge yet. `keybox ssh on` changes that, `keybox ssh on github.com` for one host.")
