"""What the assistant keeps between conversations: facts the owner told it, and what it need not ask about any more."""
from __future__ import annotations
import json
import os
import tempfile
import threading
from pathlib import Path

from keybox_today import CONF_DIR

FACTS, RULES = CONF_DIR / "memory.json", CONF_DIR / "allowed.json"
MOST, LONGEST = 80, 300
lock = threading.Lock()


def read(path: Path) -> list:
    try:
        kept = json.loads(path.read_text(encoding="utf-8"))
        return kept if isinstance(kept, list) else []
    except (OSError, ValueError):
        return []


def write(path: Path, kept: list) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    handle, name = tempfile.mkstemp(dir=path.parent, prefix=path.name)
    with os.fdopen(handle, "w", encoding="utf-8") as out:
        json.dump(kept, out, ensure_ascii=False, indent=1)
    os.replace(name, path)


def facts() -> list[str]:
    return [one for one in read(FACTS) if isinstance(one, str)]


def remember(fact: str) -> bool:
    fact = " ".join(fact.split())[:LONGEST]
    with lock:
        kept = facts()
        if not fact or len(kept) >= MOST and fact not in kept:
            return False
        write(FACTS, [*(one for one in kept if one != fact), fact])
    return True


def forget(number: int) -> str | None:
    """Takes out the fact with this number, counted from 1."""
    with lock:
        kept = facts()
        if not 1 <= number <= len(kept):
            return None
        gone = kept.pop(number - 1)
        write(FACTS, kept)
    return gone


def numbered(lines: list[str]) -> str:
    return "\n".join(f"{n}. {one}" for n, one in enumerate(lines, 1))


def rules() -> list[dict]:
    return [one for one in read(RULES) if isinstance(one, dict) and isinstance(one.get("what"), str) and isinstance(one.get("folder"), str)]


def allow(rule: dict) -> None:
    with lock:
        write(RULES, [*(one for one in rules() if one != rule), rule])


def ask_again(number: int = 0) -> int:
    """Drops one rule, or all of them with 0. Returns how many went."""
    with lock:
        kept = rules()
        left = [] if not number else [one for n, one in enumerate(kept, 1) if n != number]
        write(RULES, left)
    return len(kept) - len(left)
