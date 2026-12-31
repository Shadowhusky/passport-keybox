"""Puts keybox_hook.py into the settings of Claude Code, and takes it out again. Nothing else in the file changes."""
from __future__ import annotations
import json
import os
import re
import sys
import tempfile
from pathlib import Path

HOOK = Path(__file__).resolve().parent / "keybox_hook.py"
SETTINGS = Path.home() / ".claude" / "settings.json"
BACKUP = Path.home() / ".config" / "keybox" / "claude-settings.before.json"
RUN = '[ -x "$0" ] && [ -f "$1" ] && exec "$0" -IS "$@"; exit 0'       # silent when KeyBox was moved or deleted
LONGEST = 86400


def entries() -> dict[str, dict]:
    def hook(*more: str, **settings) -> dict:
        return {"hooks": [{"type": "command", "command": "/bin/sh", "args": ["-c", RUN, sys.executable, str(HOOK), *more], "timeout": LONGEST, **settings}]}

    return {"PermissionRequest": hook(), "Stop": hook("stop", asyncRewake=True)}


def is_ours(hook) -> bool:
    return isinstance(hook, dict) and any(os.path.basename(str(arg)) == HOOK.name for arg in hook.get("args") or [])


def without_ours(settings: dict) -> dict:
    hooks = {}
    for event, groups in (settings.get("hooks") or {}).items():
        kept = []
        for group in groups if isinstance(groups, list) else []:
            if not isinstance(group, dict) or not any(map(is_ours, group.get("hooks") or [])):
                kept.append(group)
            elif left := [hook for hook in group["hooks"] if not is_ours(hook)]:
                kept.append({**group, "hooks": left})
        if kept or not isinstance(groups, list):
            hooks[event] = kept or groups
    rest = dict(settings)
    if hooks:
        rest["hooks"] = hooks
    else:
        rest.pop("hooks", None)
    return rest


def with_ours(settings: dict) -> dict:
    settings = without_ours(settings)
    hooks = dict(settings.get("hooks") or {})
    for event, group in entries().items():
        hooks[event] = [*(hooks.get(event) or []), group]
    return {**settings, "hooks": hooks}


def read() -> tuple[dict, str]:
    try:
        text = SETTINGS.read_text(encoding="utf-8")
    except FileNotFoundError:
        return {}, ""
    settings = json.loads(text) if text.strip() else {}
    if not isinstance(settings, dict) or not isinstance(settings.get("hooks") or {}, dict):
        raise ValueError("not a settings file")
    return settings, text


def is_on() -> bool:
    try:
        settings, _ = read()
    except (OSError, ValueError):
        return False
    return all(entry in (settings.get("hooks") or {}).get(event, []) for event, entry in entries().items())


def write_private(path: Path, text: str, mode: int) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    number, name = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")
    try:
        with os.fdopen(number, "w", encoding="utf-8") as file:
            file.write(text)
        os.chmod(name, mode)
        os.replace(name, path)
    except BaseException:
        os.unlink(name)
        raise


def switch(on: bool) -> bool:
    """False when it was so already."""
    settings, text = read()
    wanted = with_ours(settings) if on else without_ours(settings)
    if wanted == settings:
        return False
    if text:
        write_private(BACKUP, text, 0o600)
    indent = re.search(r"^\{\r?\n([ \t]+)\"", text)
    target = SETTINGS.resolve()             # it may be a link into somebody's dotfiles
    mode = target.stat().st_mode & 0o777 if target.exists() else 0o600
    write_private(target, json.dumps(wanted, indent=indent.group(1) if indent else 2, ensure_ascii=False) + ("\n" if not text or text.endswith("\n") else ""), mode)
    return True
