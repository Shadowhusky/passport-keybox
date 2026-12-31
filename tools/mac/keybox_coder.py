"""Hands coding work to Claude Code on this Mac: a session of its own in the background, which the badge lists like any other."""
from __future__ import annotations
import json
import os
import re
import shutil
import subprocess
from pathlib import Path

PLACES = ("~/.local/bin", "/opt/homebrew/bin", "/usr/local/bin", "~/.claude/local")
# Without this, a session in the background works on a copy, and the owner would not find the change in their project.
IN_PLACE = json.dumps({"worktree": {"bgIsolation": "none"}})
MANNER = ("The owner gave this task by voice, through an assistant, so a name may be misheard: go by what the project shows. They read your last message on a tiny screen. "
          "Work until the task is finished and checked with the project's own tests or by running it. End with at most three short sentences of plain text in the language of the owner's words: "
          "what is different now, whether it was checked, and what is left for them, if anything.")
MARK = "Workspace not trusted"


def tool(env: dict[str, str]) -> str | None:
    return shutil.which("claude", path=os.pathsep.join([env.get("PATH", ""), *map(os.path.expanduser, PLACES)]))


def projects() -> list[Path]:
    """The folders the owner has used Claude Code in, the latest first, without its own working copies."""
    try:
        known = json.loads((Path.home() / ".claude.json").read_text(encoding="utf-8")).get("projects") or {}
    except (OSError, ValueError, AttributeError):
        return []

    def used(folder: Path) -> float:
        try:
            return (Path.home() / ".claude" / "projects" / re.sub(r"[^A-Za-z0-9]", "-", str(folder))).stat().st_mtime
        except OSError:
            return 0.0

    folders = [Path(one) for one in known if "/." not in one and len(Path(one).parts) > 2 and Path(one) != Path.home() and os.path.isdir(one)]
    return sorted(folders, key=used, reverse=True)


def _run(env: dict[str, str], folder: Path | None, *arguments: str) -> tuple[str, bool]:
    program = tool(env)
    if not program:
        return "Claude Code is not installed on this Mac. Do the work yourself, with run_command.", False
    clean = {name: value for name, value in env.items() if not name.startswith(("CLAUDE", "ANTHROPIC"))}
    done = subprocess.run([program, *arguments], cwd=folder, env=clean, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=40)
    output = done.stdout.decode("utf-8", "replace").strip()
    if MARK in output:
        return (f"Claude Code has not been used in {folder} yet, and only the owner can allow it there: they run `claude` once in that folder and accept. "
                "Tell them so, or do the work yourself with run_command when it is small."), False
    return output, done.returncode == 0


def start(env: dict[str, str], folder: Path, name: str, task: str, is_shared: bool) -> tuple[str, bool]:
    arguments = ["--bg", "--permission-mode", "auto", "--append-system-prompt", MANNER, "-n", name]
    output, is_good = _run(env, folder, *arguments, *([] if is_shared else ["--settings", IN_PLACE]), "--", task)
    if not is_good:
        return output, False
    where = "Another session is at work in this folder, so this one works on a copy of its own (a git worktree)." if is_shared else "It works in the project itself."
    found = re.search(r"backgrounded · ([0-9a-f]{8})", output)
    return f"Started in {folder}{', id ' + found[1] if found else ''}. {where} The badge lists it and tells the owner when it is finished or has a question.", True


def stop(env: dict[str, str], key: str) -> bool:
    return bool(re.fullmatch(r"[0-9a-f-]{36}", key)) and _run(env, None, "stop", key[:8])[1]


def go_on(env: dict[str, str], key: str, folder: Path | None, words: str) -> tuple[str, bool]:
    """Continues a session in the background. One that is still running has to stop first, or Claude Code would continue a copy."""
    if not re.fullmatch(r"[0-9a-f-]{36}", key):
        return "This session cannot be continued.", False
    _run(env, None, "stop", key[:8])
    output, is_good = _run(env, folder, "--bg", "--resume", key, "--", words)
    return ("It goes on with these words. The badge tells the owner when it is finished.", True) if is_good else (output, False)
