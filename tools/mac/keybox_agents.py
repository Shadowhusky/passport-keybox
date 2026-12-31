"""What the coding agents on this Mac are doing, read from the files of Claude Code and Codex."""
from __future__ import annotations
import datetime
import json
import os
import re
import subprocess
import time
from pathlib import Path

from keybox_link import cut

PIECE = 256 * 1024
MOST = 32 * 1024 * 1024
CATCH_UP = 8 * 1024 * 1024
LONG_LINE = 64 * 1024
DAY = 86400
IDLE_AFTER = 30 * 60
SILENT_CODEX = 30 * 60
UNKNOWN_LIMIT = 5 * 3600
SETTLE = 1.0
ORDER = {"ask": 0, "work": 1, "limit": 2, "done": 3, "idle": 4}
LIST_MAX = 8

QUESTION_TOOLS = {"AskUserQuestion", "ExitPlanMode"}
LIST_ITEM = re.compile(r"^(?:[-*•]|\d{1,2}[.)、]|[A-Ha-h][.)、])\s*\S")
PICTOGRAPHS = re.compile("[\U0001f000-\U0001faff\u2600-\u27bf\ufe0f\u200d\u20e3]")


def plain(text: str) -> str:
    """Words without Markdown and pictographs, with their line breaks."""
    text = re.sub(r"```[^\n]*\n?", "", text)
    text = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", text)
    text = re.sub(r"^\s{0,3}(?:#{1,6}|>)\s+", "", text, flags=re.M)
    text = re.sub(r"(\*\*|__|`)", "", text)
    text = re.sub(r"(?<![\w*])\*(?=\S)([^*\n]+?)(?<=\S)\*(?![\w*])", r"\1", text)
    text = PICTOGRAPHS.sub("", text)
    text = re.sub(r"[\x00-\x09\x0b-\x1f\x7f]+", " ", text)
    text = re.sub(r"[ \u00a0]{2,}", " ", text)
    return re.sub(r"\s*\n\s*", "\n", text).strip()


def one_line(text: str) -> str:
    return re.sub(r"\s+", " ", plain(text)).strip()


def is_question(text: str) -> bool:
    lines = [line for line in plain(text).split("\n") if line]
    while len(lines) > 1 and LIST_ITEM.match(lines[-1]) and not lines[-1].endswith(("?", "？")):
        lines.pop()
    if not lines:
        return False
    last = re.sub(r"\s*[(（][^()（）]*[)）]\s*$", "", lines[-1])
    return last.rstrip(" *_\"'”’」』)）]】").endswith(("?", "？"))


def ending(text: str, limit: int) -> str:
    """The end of a long text, from a line or a sentence on."""
    raw = text.encode("utf-8")
    if len(raw) <= limit:
        return text
    kept = raw[-(limit - 3):].decode("utf-8", "ignore")
    starts = [m.end() for m in re.finditer(r"\n|[.!?] |[。！？]", kept[:len(kept) // 2])]
    return "…" + (kept[starts[0]:] if starts else kept).lstrip()


def seconds(stamp) -> float:
    try:
        return datetime.datetime.fromisoformat(str(stamp).replace("Z", "+00:00")).timestamp()
    except ValueError:
        return 0.0


def words(content) -> str:
    if isinstance(content, str):
        return content
    return "\n".join(b.get("text") or "" for b in content or [] if isinstance(b, dict) and b.get("type") == "text")


def doing(tool: str, given: dict) -> tuple[str, str]:
    """A step of a session in two parts: the kind of work, and on what."""
    def value(key: str) -> str:
        return one_line(str(given.get(key) or ""))
    if tool == "Bash":
        return "run", value("description") or one_line(str(given.get("command") or "").strip().split("\n")[0])
    if tool in ("Edit", "Write", "NotebookEdit"):
        return "edit", os.path.basename(value("file_path") or value("notebook_path"))
    if tool == "Read":
        return "read", os.path.basename(value("file_path"))
    if tool in ("Grep", "Glob"):
        return "find", value("pattern")
    if tool == "WebSearch":
        return "web", value("query")
    if tool == "WebFetch":
        return "web", re.sub(r"^https?://(?:www\.)?([^/]+).*$", r"\1", value("url"))
    if tool in ("Agent", "Task"):
        return "help", value("description")
    return "use", re.sub(r"[_-]+", " ", tool.rpartition("__")[2])


class ClaudeTalk:
    """The last turn of a Claude Code conversation. Feed it lines from any point on."""

    def __init__(self) -> None:
        self.ask = self.text = self.error = self.title = ""
        self.ask_at = self.text_at = 0.0
        self.message = None
        self.limit = None
        self.stopped = False
        self.step, self.steps = ("", ""), 0
        self.pending: dict[str, tuple[float, str]] = {}

    @property
    def enough(self) -> bool:
        return bool(self.ask and (self.text or self.error or self.pending))

    @staticmethod
    def is_of_use(line: bytes) -> bool:
        head = line[:2048]
        if head.startswith(b'{"type":"') and not re.match(rb'\{"type":"(?:user|assistant|attachment|custom-title|ai-title)"', head):
            return False
        if len(line) > LONG_LINE and b'"type":"tool_result"' in head:
            return False
        return any(kind in line for kind in (b'"type":"user"', b'"type":"assistant"', b'"queued_command"', b'-title"'))

    def feed(self, entry: dict) -> None:
        kind = entry.get("type")
        if kind in ("custom-title", "ai-title"):
            self.title = entry.get("customTitle") or (self.title or entry.get("aiTitle") or "")
        if entry.get("isSidechain"):
            return
        at = seconds(entry.get("timestamp"))
        if kind == "user":
            self._user(entry, at)
        elif kind == "assistant":
            self._assistant(entry, at)
        elif kind == "attachment":
            sent = entry.get("attachment") or {}
            if (sent.get("type") == "queued_command" and sent.get("commandMode") == "prompt" and not sent.get("isMeta")
                    and (sent.get("origin") or {}).get("kind", "human") == "human"):
                self._asked(words(sent.get("prompt")), at)

    def _new_turn(self) -> None:
        self.text = self.error = ""
        self.message = self.limit = None
        self.stopped = False
        self.step, self.steps = ("", ""), 0
        self.pending.clear()

    def _asked(self, text: str, at: float) -> None:
        text = re.sub(r"</?pasted_content\b[^>]*>\n?", "", text).strip()
        if text:
            self._new_turn()
            self.ask, self.ask_at = text, at

    def _user(self, entry: dict, at: float) -> None:
        content = (entry.get("message") or {}).get("content")
        if isinstance(content, list):
            results = [b.get("tool_use_id") for b in content if isinstance(b, dict) and b.get("type") == "tool_result"]
            for one in results:
                self.pending.pop(one, None)
            if results:
                return
        if entry.get("isMeta") or entry.get("isCompactSummary"):
            return
        text = words(content).strip()
        if text.startswith("[Request interrupted"):
            self.stopped = True
            self.pending.clear()
            return
        tag = re.match(r"<([a-z][\w-]*)>", text)
        tag = tag.group(1) if tag else ""
        planned = re.match(r'<scheduled-task\b[^>]*?\bname="([^"]+)"', text)
        if planned:
            self._asked(re.sub(r"[-_]+", " ", planned.group(1)), at)
        elif tag == "task-notification" or (entry.get("origin") or {}).get("kind") == "task-notification":
            self._new_turn()
        elif tag.startswith("command-"):
            name = re.search(r"<command-name>\s*([^<]+?)\s*</command-name>", text)
            rest = re.search(r"<command-args>(.*?)</command-args>", text, re.S)
            if name and entry.get("rowSource") != "local":
                self._asked(f"{name.group(1)} {rest.group(1) if rest else ''}", at)
        elif not re.match(r"(?:local-command|system-reminder|artifact-content|bash-)", tag):
            self._asked(text, at)

    def _assistant(self, entry: dict, at: float) -> None:
        message = entry.get("message") or {}
        if entry.get("isApiErrorMessage"):
            self.error, self.text_at = words(message.get("content")).strip() or "Error", at
            if entry.get("error") == "rate_limit":
                self.limit = int((entry.get("quotaLimits") or {}).get("resetsAt") or 0)
            return
        if message.get("model") == "<synthetic>":
            return
        self.error, self.limit, self.stopped = "", None, False
        for block in message.get("content") or []:
            if not isinstance(block, dict):
                continue
            if block.get("type") == "text" and (block.get("text") or "").strip():
                same = message.get("id") and message.get("id") == self.message
                self.text = f"{self.text}\n{block['text']}" if same and self.text else block["text"]
                self.message, self.text_at = message.get("id"), at
            elif block.get("type") == "tool_use" and block.get("name") in QUESTION_TOOLS:
                self.pending[block.get("id")] = (at, self._question(block.get("input") or {}))
            elif block.get("type") == "tool_use":
                given = block.get("input")
                self.step, self.steps = doing(str(block.get("name") or ""), given if isinstance(given, dict) else {}), self.steps + 1

    @staticmethod
    def _question(given: dict) -> str:
        asked = [str(q.get("question") or "") for q in given.get("questions") or [] if isinstance(q, dict)]
        return "\n".join(filter(None, asked)) or str(given.get("plan") or "") or "Is this plan all right?"


class CodexTalk:
    """The last turn of a Codex conversation."""

    USE = re.compile(rb'"type":"(?:task_started|task_complete|turn_aborted|token_count|UserMessage|AgentMessage|user_message|agent_message)"|request_user_input')
    OWN = re.compile(r"\s*(?:<(?:environment_context|user_instructions|permissions|collaboration_mode)\b|# AGENTS\.md instructions)")

    def __init__(self) -> None:
        self.ask = self.text = self.error = ""
        self.working: bool | None = None
        self.stopped = False
        self.began = self.ended = 0.0
        self.limit = None
        self.back_at = 0
        self.pending: dict[str, tuple[float, str]] = {}

    @property
    def enough(self) -> bool:
        return self.working is not None and bool(self.ask and (self.text or self.error))

    @classmethod
    def is_of_use(cls, line: bytes) -> bool:
        return bool(cls.USE.search(line, 0, 2048)) or (len(line) < LONG_LINE and b'"function_call_output"' in line[:400])

    def feed(self, entry: dict) -> None:
        at = seconds(entry.get("timestamp"))
        payload = entry.get("payload") or {}
        kind = payload.get("type")
        if entry.get("type") == "response_item":
            if kind == "function_call" and payload.get("name") == "request_user_input":
                self.pending[payload.get("call_id")] = (at, self._question(payload.get("arguments")))
            elif kind == "function_call_output":
                self.pending.pop(payload.get("call_id"), None)
            return
        if entry.get("type") != "event_msg":
            return
        if kind == "task_started":
            self.working, self.stopped, self.limit = True, False, None
            self.began, self.text, self.error = float(payload.get("started_at") or at), "", ""
            self.pending.clear()
        elif kind in ("task_complete", "turn_aborted"):
            self.working, self.stopped = False, kind == "turn_aborted"
            self.ended = float(payload.get("completed_at") or at)
            self.began = float(payload.get("started_at") or self.began or self.ended)
            self.text = payload.get("last_agent_message") or self.text
            self.pending.clear()
            error = payload.get("error") or {}
            if error:
                self.error = str(error.get("message") or "Error")
                if re.search(r"usage_?limit", json.dumps(error.get("codex_error_info") or ""), re.I):
                    self.limit = self.back_at
        elif kind == "token_count":
            rates = payload.get("rate_limits") or {}
            full = [r["resets_at"] for r in (rates.get("primary"), rates.get("secondary")) if r and (r.get("used_percent") or 0) >= 100 and r.get("resets_at")]
            self.back_at = int(max(full, default=0))
        elif kind == "item_completed":
            item = payload.get("item") or {}
            text = "\n".join(part.get("text") or "" for part in item.get("content") or [] if isinstance(part, dict)).strip()
            if item.get("type") == "UserMessage":
                self._asked(text)
            elif item.get("type") == "AgentMessage" and text:
                self.text = text
        elif kind == "user_message":
            self._asked(payload.get("message") or "")
        elif kind == "agent_message":
            self.text = payload.get("message") or self.text

    def _asked(self, text: str) -> None:
        if text.strip() and not self.OWN.match(text):
            self.ask = text.strip()

    @staticmethod
    def _question(given) -> str:
        try:
            asked = [str(q.get("question") or "") for q in json.loads(given or "{}").get("questions") or []]
        except (ValueError, AttributeError):
            asked = []
        return "\n".join(filter(None, asked)) or "Codex has a question"


class Tail:
    """Keeps a talk up to date with a file that only grows. It is read from its end."""

    def __init__(self, path: Path, kind) -> None:
        self.path, self.kind = path, kind
        self.talk = kind()
        self.mark = None
        self.place = 0
        self.busy = 0              # 0..9, how much was written since the last look; fades within seconds

    def update(self) -> None:
        stat = self.path.stat()
        mark = (stat.st_ino, stat.st_size, stat.st_mtime_ns)
        grown = max(0, stat.st_size - self.mark[1]) if self.mark and self.mark[0] == stat.st_ino else 0
        self.busy = max(self.busy - 1, min(9, max(1, (grown // 128).bit_length())) if grown else 0)
        if mark == self.mark:
            return
        follows = self.mark and self.mark[0] == stat.st_ino and self.place <= stat.st_size and stat.st_size - self.place < CATCH_UP
        with open(self.path, "rb") as file:
            if follows:
                file.seek(self.place)
                self._feed(file.read(stat.st_size - self.place), self.place)
            else:
                self._load(file, stat.st_size)
        self.mark = mark

    def _load(self, file, size: int) -> None:
        piece = PIECE
        while True:
            start = max(0, size - piece)
            file.seek(start)
            data = file.read(size - start)
            first = data.find(b"\n") + 1 if start else 0
            self.talk = self.kind()
            self.place = start
            if not start or first:
                self._feed(data[first:], start + first)
            if self.talk.enough or not start or piece >= MOST:
                return
            piece *= 4

    def _feed(self, data: bytes, start: int) -> None:
        whole = data.rfind(b"\n") + 1
        for line in data[:whole].split(b"\n"):
            if not line or not self.talk.is_of_use(line):
                continue
            try:
                entry = json.loads(line)
                if isinstance(entry, dict):
                    self.talk.feed(entry)
            except (ValueError, TypeError, AttributeError, KeyError):
                continue
        self.place = start + whole


class Agent:
    def __init__(self, key: str, app: str, name: str) -> None:
        self.key, self.id = key, key[-8:]
        self.app, self.name = app, name
        self.st = ""
        self.at = self.began = 0.0
        self.ask = self.text = ""
        self.busy = 0
        self.step, self.steps = ("", ""), 0
        self.folder = ""
        self.pid = 0
        self.is_job = False        # it runs in the background, without a window
        self.is_open = False       # it waits inside of its turn, so the question does not age

    def finish(self, at: float, text: str, error: str, limit, stopped: bool, now: float) -> None:
        self.at, self.text = at, text or error
        if limit is not None:
            back = limit or at + UNKNOWN_LIMIT
            self.text = error or text
            self.st, self.at = ("limit", limit) if back > now else ("idle", at)
        elif stopped or not self.text:
            self.st = "idle"
        else:
            self.st = "ask" if not error and is_question(text) else "done"


class AgentWatch:
    def __init__(self, home: Path) -> None:
        self.sessions = home / ".claude" / "sessions"
        self.projects = home / ".claude" / "projects"
        self.codex = home / ".codex" / "sessions"
        self.codex_index = home / ".codex" / "session_index.jsonl"
        self.agents: dict[str, Agent] = {}
        self.events: list[dict] = []
        self.asking: dict[str, str] = {}        # what sessions want to do and may not yet, by id. Their files do not say it
        self.seen: dict[str, float] = {}
        self._infos: dict[Path, tuple] = {}
        self._pids: dict[tuple, bool] = {}
        self._tails: dict[str, Tail] = {}
        self._places: dict[str, tuple[float, Path | None]] = {}
        self._rollouts: dict[Path, dict | None] = {}
        self._recent: set[Path] = set()
        self._all_at = self._new_at = 0.0
        self._titles: dict[str, str] = {}
        self._titles_mark = None

    # Claude Code

    def _claude_infos(self) -> list[dict]:
        found, kept = {}, {}
        try:
            entries = [e for e in os.scandir(self.sessions) if e.name.endswith(".json")]
        except OSError:
            return []
        for entry in entries:
            try:
                stat = entry.stat()
                mark = (stat.st_mtime_ns, stat.st_size)
                path = Path(entry.path)
                known = self._infos.get(path)
                info = known[1] if known and known[0] == mark else json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            kept[path] = (mark, info)
            if not isinstance(info, dict) or not self._counts(info) or not self._is_alive(info):
                continue
            key = str(info["sessionId"])
            if key not in found or (info.get("startedAt") or 0) > (found[key].get("startedAt") or 0):
                found[key] = info
        self._infos = kept
        return list(found.values())

    @staticmethod
    def _counts(info: dict) -> bool:
        if not info.get("sessionId") or info.get("spare") or info.get("kind") not in ("interactive", "bg"):
            return False
        return not str(info.get("entrypoint") or "").startswith("sdk-") or bool(info.get("bridgeSessionId"))

    def _is_alive(self, info: dict) -> bool:
        try:
            pid = int(info.get("pid") or 0)
            if pid <= 0:
                return False
            os.kill(pid, 0)
        except PermissionError:
            return False
        except (OSError, ValueError):
            return False
        began = str(info.get("procStart") or "")
        if not began:
            return True
        # After a restart of the Mac another program can have the same number.
        if (pid, began) not in self._pids:
            env = {**os.environ, "LC_ALL": "C"}
            if len(began) > 5 and not re.search(r"[A-Z][a-z]{2} +\d+ \d\d:\d\d:\d\d \d{4}", began):
                return True
            now = subprocess.run(["/bin/ps", "-o", "lstart=", "-p", str(pid)], capture_output=True, text=True, env=env).stdout
            self._pids[(pid, began)] = self._same_moment(began, now)
        return self._pids[(pid, began)]

    @staticmethod
    def _same_moment(a: str, b: str) -> bool:
        try:
            a, b = (time.mktime(time.strptime(" ".join(x.split()), "%a %b %d %H:%M:%S %Y")) for x in (a, b))
        except ValueError:
            return True
        # The file may give the time in UTC.
        return abs(a - b) % 900 < 3 or 900 - abs(a - b) % 900 < 3

    def _transcript(self, key: str, now: float) -> Path | None:
        at, path = self._places.get(key, (0.0, None))
        if now - at > (60 if path else 5):
            found = []
            for folder in os.scandir(self.projects) if self.projects.is_dir() else []:
                one = Path(folder.path) / f"{key}.jsonl"
                try:
                    found.append((one.stat().st_mtime, one))
                except OSError:
                    continue
            path = max(found)[1] if found else None
            self._places[key] = (now, path)
        return path

    def _claude(self, now: float) -> list[Agent]:
        agents = []
        folders: dict[str, int] = {}
        for info in self._claude_infos():
            key = str(info["sessionId"])
            path = self._transcript(key, now)
            talk = ClaudeTalk()
            if path:
                tail = self._tails.get(key)
                if not tail or tail.path != path:
                    tail = self._tails[key] = Tail(path, ClaudeTalk)
                try:
                    tail.update()
                except OSError:
                    self._places.pop(key, None)
                talk = tail.talk
            agent = Agent(key, "claude", self._claude_name(info, talk))
            if not agent.name:
                agent.name = one_line(os.path.basename(str(info.get("cwd") or ""))) or "Claude"
                folders[agent.name] = folders.get(agent.name, 0) + 1
                agent.tag = str(info.get("name") or "").rpartition("-")[2]
            agent.folder, agent.is_job = str(info.get("cwd") or ""), info.get("kind") == "bg"
            self._claude_state(agent, info, talk, now)
            agent.pid = int(info.get("pid") or 0)
            agent.ask, agent.step, agent.steps = talk.ask, talk.step, talk.steps
            agent.busy = tail.busy if path else 0
            agents.append(agent)
        for agent in agents:
            if folders.get(agent.name, 0) > 1 and getattr(agent, "tag", ""):
                agent.name = f"{cut(agent.name, 50)} {agent.tag[:8]}"
        return agents

    @staticmethod
    def _claude_name(info: dict, talk: ClaudeTalk) -> str:
        name = "" if info.get("nameSource") == "derived" else str(info.get("name") or "")
        return one_line(name) or one_line(talk.title)

    def _claude_state(self, agent: Agent, info: dict, talk: ClaudeTalk, now: float) -> None:
        status = str(info.get("status") or "idle")
        changed = float(info.get("statusUpdatedAt") or info.get("startedAt") or 0) / 1000
        before = self.agents.get(agent.id)
        last = max(talk.text_at, talk.ask_at) if talk.text or talk.error else talk.ask_at
        permission = self.asking.get(agent.id, "")
        if "wait" in status and not talk.pending and not permission and before and before.st == "work" and now - changed < SETTLE:
            status = ""             # its hook tells within a moment what it wants
        if status == "busy" or "wait" in status:
            if talk.pending or "wait" in status:
                asked, question = max(talk.pending.values()) if talk.pending else (changed, "")
                agent.st, agent.at, agent.is_open = "ask", asked or changed, True
                agent.text = question or permission or talk.text
                agent.began = before.began if before else changed
            else:
                agent.st, agent.at, agent.text = "work", changed or now, talk.text
                if before and before.st == "work":
                    agent.at = max(before.at, changed)
                elif before and before.is_open:
                    agent.at = now
                agent.began = agent.at
        elif before and before.st == "work" and now - changed < SETTLE:
            agent.st, agent.at, agent.began, agent.text = "work", before.at, before.began, talk.text
        else:
            text = talk.text
            if talk.pending:
                text = max(talk.pending.values())[1]
            agent.finish(last, text, talk.error, talk.limit, talk.stopped, now)
            if talk.pending and agent.st == "done":
                agent.st = "ask"

    # Codex

    def _codex_files(self, now: float) -> set[Path]:
        if now - self._all_at > 30:
            self._all_at = self._new_at = now
            self._recent = set(self._rollouts_in(self.codex, 3, now))
        elif now - self._new_at > 2:
            self._new_at = now
            for days in (0, 1):
                day = self.codex / time.strftime("%Y/%m/%d", time.localtime(now - days * DAY))
                self._recent.update(self._rollouts_in(day, 0, now))
        return self._recent

    def _rollouts_in(self, folder: Path | str, depth: int, now: float):
        try:
            entries = list(os.scandir(folder))
        except OSError:
            return
        for entry in entries:
            if depth and entry.is_dir():
                yield from self._rollouts_in(entry.path, depth - 1, now)
            elif not depth and entry.name.startswith("rollout-") and entry.name.endswith(".jsonl"):
                try:
                    if now - entry.stat().st_mtime < DAY:
                        yield Path(entry.path)
                except OSError:
                    continue

    def _codex_head(self, path: Path) -> dict | None:
        """Who started this conversation. None when it is not one of the person."""
        if path not in self._rollouts:
            head = None
            try:
                with open(path, "rb") as file:
                    line = file.readline(4 * 1024 * 1024)
                if not line.endswith(b"\n"):
                    return None
                meta = json.loads(line).get("payload") or {}
                source = meta.get("source")
                if (meta.get("originator") != "codex_exec" and isinstance(source, str) and source != "exec"
                        and meta.get("thread_source", "user") in ("user", None) and meta.get("id")):
                    head = {"id": str(meta["id"]), "cwd": str(meta.get("cwd") or "")}
            except (OSError, ValueError, AttributeError):
                pass
            self._rollouts[path] = head
        return self._rollouts[path]

    def _codex_titles(self) -> dict[str, str]:
        try:
            stat = self.codex_index.stat()
            if (stat.st_mtime_ns, stat.st_size) != self._titles_mark:
                self._titles_mark = (stat.st_mtime_ns, stat.st_size)
                titles = {}
                for line in self.codex_index.read_text(encoding="utf-8", errors="ignore").splitlines():
                    try:
                        one = json.loads(line)
                        titles[one["id"]] = one.get("thread_name") or ""
                    except (ValueError, KeyError, TypeError):
                        continue
                self._titles = titles
        except OSError:
            pass
        return self._titles

    def _codex(self, now: float) -> list[Agent]:
        agents = []
        for path in list(self._codex_files(now)):
            head = self._codex_head(path)
            if not head:
                continue
            tail = self._tails.setdefault(head["id"], Tail(path, CodexTalk))
            try:
                tail.update()
            except OSError:
                self._recent.discard(path)
                continue
            talk = tail.talk
            name = one_line(self._codex_titles().get(head["id"], "")) or one_line(os.path.basename(head["cwd"])) or "Codex"
            agent = Agent(head["id"], "codex", name)
            agent.folder = str(head["cwd"] or "")
            agent.ask, agent.began, agent.busy = talk.ask, talk.began, tail.busy
            touched = tail.mark[2] / 1e9
            if talk.pending and talk.working:
                agent.at, agent.text = max(talk.pending.values())
                agent.st, agent.is_open = "ask", True
            elif talk.working:
                stale = now - touched > SILENT_CODEX
                agent.st, agent.at, agent.text = "idle" if stale else "work", touched if stale else talk.began, talk.text
            elif talk.working is False:
                agent.finish(talk.ended, talk.text, talk.error, talk.limit, talk.stopped, now)
            else:
                continue
            agents.append(agent)
        return agents

    # Both

    def poll(self, now: float | None = None) -> None:
        now = now or time.time()
        current = {}
        for agent in self._claude(now) + self._codex(now):
            finished = agent.st in ("ask", "done") and not agent.is_open
            if finished and (now - agent.at > IDLE_AFTER or self.seen.get(agent.id) == agent.at):
                agent.st = "idle"
            if agent.st == "idle" and now - agent.at > DAY:
                continue
            before = self.agents.get(agent.id)
            is_new = agent.st == "limit" or agent.at >= before.began - 2 if before else False
            asks_again = agent.is_open and bool(before) and (not before.is_open or agent.at > before.at)
            if is_new and (before.st == "work" and agent.st in ("ask", "done", "limit") or asks_again):
                end = now if agent.st == "limit" else agent.at
                self.events.append({
                    "t": "event", "id": agent.id, "name": cut(agent.name, 60), "st": agent.st,
                    "secs": max(0, int(end - (agent.began or before.began or end))), "text": self._shown(agent, 240),
                })
            current[agent.id] = agent
        self.agents = current
        self.seen = {k: v for k, v in self.seen.items() if k in current}

    @staticmethod
    def _shown(agent: Agent, limit: int) -> str:
        text = plain(agent.text)
        return ending(text, limit) if agent.st == "ask" else cut(text, limit, "…")

    def report(self) -> str:
        return "\n\n".join(f"{a.name} ({a.app}, id {a.id}{', in ' + a.folder if a.folder else ''}): {a.st} since {time.strftime('%H:%M', time.localtime(a.at))}\nasked: {cut(one_line(a.ask), 200, '…')}\n"
                           f"last words: {self._shown(a, 500)}" for a in sorted(self.agents.values(), key=lambda a: (ORDER[a.st], -a.at))[:LIST_MAX])

    def take_events(self) -> list[dict]:
        events, self.events = self.events, []
        return events

    def counts(self) -> dict[str, int]:
        return {st: sum(a.st == st for a in self.agents.values()) for st in ORDER}

    def list_message(self) -> dict:
        ordered = sorted(self.agents.values(), key=lambda a: (ORDER[a.st], -a.at))
        return {"t": "agents", "work": self.counts()["work"], "list": [
            {"id": a.id, "app": a.app, "name": cut(a.name, 60), "st": a.st, "at": int(a.at),
             **({"v": a.busy} if a.busy and a.st == "work" else {})} for a in ordered[:LIST_MAX]]}

    def detail_message(self, key: str, is_read: bool = True) -> dict | None:
        agent = self.agents.get(key)
        if not agent:
            return None
        message = {"t": "agent", "id": agent.id, "name": cut(agent.name, 60), "st": agent.st, "at": int(agent.at),
                   "ask": cut(one_line(agent.ask), 160, "…"), "text": self._shown(agent, 640)}
        if agent.st == "work" and agent.step[0]:
            message |= {"do": agent.step[0], "on": cut(agent.step[1], 60, "…"), "i": agent.steps}
        if is_read and agent.st in ("done", "ask") and not agent.is_open:
            self.seen[agent.id] = agent.at
        return message
