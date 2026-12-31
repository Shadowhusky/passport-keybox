"""Answers from the badge to the coding agents: who waits for one, what the badge shows, and how it gets there."""
from __future__ import annotations
import json
import os
import re
import secrets
import shutil
import socket
import subprocess
import threading
import time
from pathlib import Path

from keybox_agents import one_line, plain
from keybox_hook import SOCKET
from keybox_link import MAX_JSON, cut, hides_something, pack

SHOWN = 600             # bytes of a command, on one screen of the badge
LONGEST_REQUEST = 16 * 1024 * 1024
STARTS_WITHIN = 8.0
SETTLE = {True: 15.0, False: 3.0}       # by is_stop: how long the state of a session may lag behind its hook
CODEX_PLACES = ("~/.local/bin", "/opt/homebrew/bin", "/usr/local/bin", "~/.npm-global/bin", "~/.bun/bin")
SPOKEN = "spoken, so a word may be misheard"


def shown_call(tool: str, given: dict) -> tuple[str, str]:
    """What for, and everything that would run."""
    left = dict(given)
    purpose, lines = tool, []
    if tool == "Bash":
        purpose = one_line(str(left.pop("description", ""))) or tool
        lines.append(str(left.pop("command", "")))
        for harmless in ("timeout", "run_in_background"):
            left.pop(harmless, None)
    lines += [f"{key}: {value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)}" for key, value in left.items()]
    return cut(purpose, 160, "…"), "\n".join(lines)


class Waiting:
    """A session of Claude Code whose hook waits for an answer."""

    def __init__(self, sock: socket.socket, given: dict) -> None:
        self.sock = sock
        self.sid = str(given["session_id"])
        self.id = self.sid[-8:]
        self.at = time.time()
        self.number = 0
        self.is_stop = given["hook_event_name"] == "Stop"
        self.whose = None if self.is_stop else (self.sid, given.get("agent_id"))
        self.tool = str(given.get("tool_name") or "")
        self.input = given.get("tool_input") if isinstance(given.get("tool_input"), dict) else {}
        asked = self.input.get("questions") if self.tool == "AskUserQuestion" else None
        self.asked = [q for q in asked or [] if isinstance(q, dict) and q.get("question")]
        self.answers: dict[str, str] = {}
        self.place = 0
        self.is_shown_whole = False         # the badge has all of the command, so that a yes counts
        self.lock = threading.Lock()
        self.is_open = True

    def close(self, answer: str = "") -> bool:
        """Ends the hook, with an answer or without. False when it is gone already."""
        with self.lock:
            if not self.is_open:
                return False
            self.is_open = False
            try:
                self.sock.settimeout(3)
                self.sock.sendall(answer.encode("utf-8"))
                self.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                return False
            return True

    @property
    def options(self) -> list[str]:
        if not self.asked:
            return []
        return [str(o["label"]) for o in self.asked[self.place].get("options") or [] if isinstance(o, dict) and o.get("label")][:4]

    def summary(self) -> str:
        """For the red page. The badge asks for the rest."""
        if self.asked:
            return str(self.asked[self.place]["question"])
        purpose, call = shown_call(self.tool, self.input)
        return str(self.input.get("plan") or "") or f"{purpose}\n{call}"

    def shows(self) -> dict:
        if self.is_stop:
            return {"k": "say"}
        if self.asked:
            text = cut(plain(str(self.asked[self.place]["question"])), 400, "…")
            options = [cut(one_line(label), 56, "…") for label in self.options]
            return {"k": "pick", "ask": "", "text": text, "o": options} if options else {"k": "say", "ask": "", "text": text}
        purpose, call = shown_call(self.tool, self.input)
        if self.tool == "ExitPlanMode" or len(call.encode("utf-8")) > SHOWN or hides_something(call):
            return {"k": "say", "long": True, "ask": "", "text": cut(plain(self.summary()), SHOWN, "…")}
        return {"k": "may", "ask": purpose, "text": call}

    def _decide(self, **decision) -> bool:
        return self.close(json.dumps({"hookSpecificOutput": {"hookEventName": "PermissionRequest", "decision": decision}}, ensure_ascii=False))

    def pick(self, choice: int) -> bool:
        if self.asked:
            return 0 <= choice < len(self.options) and self._answer_question(self.options[choice])
        if self.is_stop or choice not in (0, 1) or not self.is_shown_whole:
            return False
        return self._decide(behavior="allow") if choice else self._decide(behavior="deny", message="The owner refused this on their KeyBox badge.")

    def say(self, words: str) -> bool:
        if self.asked:
            return self._answer_question(words)
        if self.is_stop:
            return self.close(f"The owner of this session answers from their KeyBox badge ({SPOKEN}). Take it as their next message:\n{words}\n")
        return self._decide(behavior="deny", message=f"The owner did not allow this. They say from their KeyBox badge ({SPOKEN}): {words}")

    def _answer_question(self, words: str) -> bool:
        self.answers[str(self.asked[self.place]["question"])] = words
        if self.place + 1 < len(self.asked):
            self.place += 1
            return self.is_open
        return self._decide(behavior="allow", updatedInput={**self.input, "answers": self.answers})


class Replies:
    def __init__(self, is_known) -> None:
        self.is_known = is_known            # whether a session, by the end of its id, is one that the badge lists
        self.waiting: list[Waiting] = []
        self.lock = threading.RLock()
        self.next = secrets.randbelow(1_000_000)
        self.codex_numbers: dict[str, tuple[int, float]] = {}
        self.words: tuple[int, str] = (0, "")

    def _number(self) -> int:
        self.next += 1
        return self.next

    # The hooks

    def listen(self) -> socket.socket:
        path = Path(SOCKET)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.unlink(missing_ok=True)
        server = socket.socket(socket.AF_UNIX)
        before = os.umask(0o177)
        try:
            server.bind(str(path))
        finally:
            os.umask(before)
        server.listen(32)
        return server

    def accept(self, server: socket.socket) -> None:
        while True:
            try:
                sock, _ = server.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(sock,), daemon=True).start()

    def _serve(self, sock: socket.socket) -> None:
        with sock:
            try:
                sock.settimeout(5)
                data = bytearray()
                while not data.endswith(b"\n"):
                    part = sock.recv(65536)
                    if not part or len(data) > LONGEST_REQUEST:
                        return
                    data += part
                one = Waiting(sock, json.loads(data))
                if not self.is_known(one.id):       # `claude -p` would not end before its hook does
                    return
                sock.settimeout(None)
                self._add(one)
                try:
                    sock.recv(1)
                finally:
                    self._remove(one)
            except (OSError, ValueError, KeyError, TypeError):
                return

    def _add(self, one: Waiting) -> None:
        with self.lock:
            older = [w for w in self.waiting if w.sid == one.sid and (one.is_stop or w.is_stop or w.whose == one.whose)]
            one.number = self._number()
            self.waiting.append(one)
        for each in older:
            each.close()

    def _remove(self, one: Waiting) -> None:
        with self.lock:
            one.is_open = False
            if one in self.waiting:
                self.waiting.remove(one)

    def sweep(self, agents: dict) -> None:
        """Lets go of the hooks whose question was answered in the terminal: Claude Code does not tell them."""
        with self.lock:
            waiting = list(self.waiting)
        for one in waiting:
            agent = agents.get(one.id)
            if time.time() - one.at > SETTLE[one.is_stop] and (not agent or (agent.st == "work" if one.is_stop else agent.st != "ask")):
                one.close()

    def questions(self) -> dict[str, str]:
        with self.lock:
            return {one.id: one.summary() for one in reversed(self.waiting) if not one.is_stop and one.is_open}

    # The badge

    def _of(self, agent) -> Waiting | None:
        with self.lock:
            found = [one for one in self.waiting if one.id == agent.id and one.is_open and (not one.is_stop or agent.st != "work")]
        return min(found, key=lambda one: one.is_stop, default=None)

    def offer(self, agent, message: dict) -> dict:
        """What the badge may answer, as fields of the message about this session."""
        if agent.app == "codex":
            if agent.st not in ("ask", "done", "idle") or agent.is_open or not codex_tool():
                return {}
            with self.lock:
                number, at = self.codex_numbers.get(agent.key, (0, 0.0))
                if not number or at != agent.at:
                    number = self._number()
                    self.codex_numbers[agent.key] = (number, agent.at)
            return {"n": number, "k": "say"}
        one = self._of(agent)
        if not one:
            return {}
        fields = {"n": one.number, **one.shows()}
        if fields["k"] == "may" and len(pack({**message, **fields})) > MAX_JSON:
            fields |= {"k": "say", "long": True}
        one.is_shown_whole = fields["k"] == "may"
        return fields

    def _find(self, number: int) -> Waiting | str | None:
        with self.lock:
            return next((one for one in self.waiting if one.number == number and one.is_open), None) or \
                next((key for key, (n, _) in self.codex_numbers.items() if n == number), None)

    def hear(self, number: int, words: str) -> bool:
        """Keeps what was said until the owner has read it. False when nobody waits for it any more."""
        self.words = (number, words)
        return self._find(number) is not None

    def send_words(self, number: int, has_begun) -> str:
        """`sent`, `later` when the session is not open right now, or `gone`."""
        for_whom, words = self.words
        self.words = (0, "")
        one = self._find(number)
        if one is None or for_whom != number or not words:
            return "gone"
        if isinstance(one, Waiting):
            with self.lock:
                is_sent = one.say(words)
                one.number = self._number()
            return "sent" if is_sent else "gone"
        with self.lock:
            self.codex_numbers.pop(one, None)
        if not queue_for_codex(one, words):
            return "failed"
        end = time.monotonic() + STARTS_WITHIN
        while time.monotonic() < end:
            if has_begun(one[-8:]):
                return "sent"
            time.sleep(0.5)
        return "later"

    def tell(self, agent, words: str) -> bool | None:
        """Passes on what the assistant was asked to tell a session. Nothing when the session does not listen right now."""
        if agent.app == "codex":
            return queue_for_codex(agent.key, words) if agent.st != "work" and not agent.is_open else None
        one = self._of(agent)
        if not one or not (one.is_stop or one.asked):
            return None
        with self.lock:
            is_sent = one.say(words)
            one.number = self._number()
        return is_sent

    def pick(self, number: int, choice: int) -> bool:
        one = self._find(number)
        if not isinstance(one, Waiting):
            return False
        with self.lock:
            is_sent = one.pick(choice)
            if is_sent:
                one.number = self._number()
        return is_sent


def window_of(pid: int) -> str:
    """The app in whose window a session runs, as a path. Nothing for a session in the background."""
    try:
        out = subprocess.run(["/bin/ps", "-axo", "pid=,ppid=,comm="], capture_output=True, text=True, timeout=5).stdout
    except subprocess.TimeoutExpired:
        return ""
    known = {int(one[0]): (int(one[1]), one[2]) for line in out.splitlines() if len(one := line.split(None, 2)) == 3}
    program = known.get(pid, (0, ""))[1]
    pid, last = known.get(pid, (0, ""))[0], ""
    while pid > 1 and pid in known:
        pid, last = known[pid]
    app = re.match(r"(/.+?\.app)/Contents/", last)
    return app[1] if app and last != program and os.path.isdir(app[1]) else ""


def codex_tool() -> str | None:
    return shutil.which("codex", path=os.pathsep.join([os.environ.get("PATH", ""), *map(os.path.expanduser, CODEX_PLACES)]))


def queue_for_codex(key: str, words: str) -> bool:
    tool = codex_tool()
    if not tool or not re.fullmatch(r"[\w-]{8,64}", key):
        return False
    env = {**os.environ, "PATH": os.pathsep.join([os.path.dirname(tool), os.environ.get("PATH", ""), *map(os.path.expanduser, CODEX_PLACES)])}
    try:
        done = subprocess.run([tool, "queue", "--thread", key, f"--message={words}"], cwd=Path.home(), env=env, stdin=subprocess.DEVNULL,
                              capture_output=True, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return False
    return done.returncode == 0
