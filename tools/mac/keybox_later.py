"""What the owner wants done or told later: reminders, work at a set time, and waiting for something to happen."""
from __future__ import annotations
import re
import secrets
import subprocess
import threading
import time
from pathlib import Path

import keybox_memory
from keybox_today import CONF_DIR

PLANS = CONF_DIR / "later.json"
MOST = 40
REPEATS = ("once", "daily", "weekdays", "weekly")
STALE_S = 2 * 3600           # work that should have been done while the Mac slept is not worth doing after that
SHORTEST_S, LONGEST_H = 20, 72
LOOK_S = 40                  # for one look whether it has happened
NOTHING = "NOTHING"


def parse_time(given: str, now: float) -> float | None:
    """`07:30` today or tomorrow, or `2027-01-31 07:30`."""
    found = re.fullmatch(r"(?:(\d{4})-(\d\d?)-(\d\d?)[ T])?(\d\d?):(\d\d)", given.strip())
    if not found or int(found[4]) > 23 or int(found[5]) > 59:
        return None
    today = time.localtime(now)
    day = (int(found[1]), int(found[2]), int(found[3])) if found[1] else today[:3]
    when = time.mktime((*day, int(found[4]), int(found[5]), 0, 0, 0, -1))
    if when <= now and not found[1]:
        when = time.mktime((*day[:2], day[2] + 1, int(found[4]), int(found[5]), 0, 0, 0, -1))
    return when if when > now else None


def next_time(plan: dict, now: float) -> float | None:
    """When it is due after `now`. The clock on the wall counts, also over a change to summer time."""
    if plan["repeat"] == "once":
        return None
    at = time.localtime(plan["at"])
    for days in range(1, 400):
        when = time.mktime((at.tm_year, at.tm_mon, at.tm_mday + days, at.tm_hour, at.tm_min, 0, 0, 0, -1))
        weekday = time.localtime(when).tm_wday
        if when > now and (plan["repeat"] == "daily" or plan["repeat"] == "weekdays" and weekday < 5 or plan["repeat"] == "weekly" and weekday == at.tm_wday):
            return when
    return None


class Later:
    """`do` carries out a request and returns the answer, `tell` brings words to the badge."""

    def __init__(self, do, tell, note, environment) -> None:
        self.do, self.tell, self.note, self.environment = do, tell, note, environment
        self.lock = threading.Lock()
        self.plans = [one for one in keybox_memory.read(PLANS) if isinstance(one, dict) and {"id", "kind", "name", "words", "at", "repeat"} <= one.keys()]
        self.busy: set[str] = set()
        self.woken = threading.Event()

    def _save(self) -> None:
        keybox_memory.write(PLANS, self.plans)

    def add(self, **plan) -> dict | None:
        plan = {"id": secrets.token_hex(2), "repeat": "once", "command": "", "every": 0, "until": 0, **plan}
        with self.lock:
            if len(self.plans) >= MOST:
                return None
            self.plans.append(plan)
            self._save()
        self.woken.set()
        return plan

    def drop(self, key: str) -> dict | None:
        with self.lock:
            gone = next((one for one in self.plans if one["id"] == key), None)
            if gone:
                self.plans.remove(gone)
                self._save()
        return gone

    def words(self) -> str:
        with self.lock:
            plans = sorted(self.plans, key=lambda one: one["at"])
        return "\n".join(
            f"{one['id']}: {one['name']}, " + (f"waits for it, looks every {one['every']} s until {stamp(one['until'])}" if one["kind"] == "watch" else
                                             f"{'reminds' if one['kind'] == 'remind' else 'does'} {stamp(one['at'])}{'' if one['repeat'] == 'once' else ', ' + one['repeat']}")
            + f": {one['words'][:120]}" for one in plans) or "Nothing is planned."

    def run(self, stop: threading.Event) -> None:
        while not stop.is_set():
            now = time.time()
            with self.lock:
                due = [dict(one) for one in self.plans if one["at"] <= now and one["id"] not in self.busy]
                self.busy.update(one["id"] for one in due)
            for plan in due:
                threading.Thread(target=self._carry_out, args=(plan, now), daemon=True).start()
            self.woken.wait(1)
            self.woken.clear()

    def _carry_out(self, plan: dict, now: float) -> None:
        over = True
        try:
            over = self._look(plan, now) if plan["kind"] == "watch" else self._due(plan, now)
        except Exception as error:
            self.note(f"Later, {plan['name']}: {type(error).__name__}: {error}")
        finally:
            self._after(plan, over)

    def _after(self, plan: dict, over: bool) -> None:
        """Only now is it taken off or moved on, so that nothing is lost when the hub stops half-way."""
        with self.lock:
            self.busy.discard(plan["id"])
            kept = next((one for one in self.plans if one["id"] == plan["id"]), None)
            if not kept:
                return
            now = time.time()
            when = now + plan["every"] if plan["kind"] == "watch" and not over else next_time(plan, now) if plan["kind"] != "watch" else None
            if when:
                kept["at"] = when
            else:
                self.plans.remove(kept)
            self._save()

    def _due(self, plan: dict, now: float) -> bool:
        late = now - plan["at"]
        if plan["kind"] == "remind":
            self.tell(plan["id"], plan["name"], plan["words"])
        elif late > STALE_S:
            self.note(f"Later, {plan['name']}: skipped, {late / 3600:.0f} h late")
        else:
            self.note(f"Later, {plan['name']}: begins")
            answer = self.do(plan["words"])
            if answer and not answer.strip(" .。“”\"").startswith(NOTHING):
                self.tell(plan["id"], plan["name"], answer)
        return True

    def _look(self, plan: dict, now: float) -> bool:
        if now >= plan["until"]:
            self.tell(plan["id"], plan["name"], plan["give_up"])
            return True
        try:
            done = subprocess.run(["/bin/zsh", "-c", plan["command"]], cwd=Path.home(), env=self.environment(), stdin=subprocess.DEVNULL, capture_output=True, timeout=LOOK_S)
        except subprocess.TimeoutExpired:
            return False
        if done.returncode:
            return False
        self.tell(plan["id"], plan["name"], plan["words"])
        return True


def stamp(when: float) -> str:
    return time.strftime("%Y-%m-%d %H:%M", time.localtime(when))
