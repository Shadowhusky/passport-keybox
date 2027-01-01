"""The assistant's eyes and hands: Claude's computer tools, carried out by KeyBoxEye on this Mac."""
from __future__ import annotations
import json
import os
import queue
import re
import subprocess
import threading
import time
from pathlib import Path

from keybox_guard import is_dangerous

HELPER = Path(os.environ.get("KEYBOX_EYE_HELPER") or Path(__file__).with_name("keyboxeye"))
TOOLSET = {"type": "computer_toolset_20260801"}
NOT_RUN = "Not executed: an earlier computer action in this turn failed."
CLICKS = {"left_click": ("left", 1), "right_click": ("right", 1), "middle_click": ("middle", 1), "double_click": ("left", 2), "triple_click": ("left", 3)}
LOOKS_ONLY = {"may", "look", "zoom", "settle", "under", "focus", "begin", "words", "end"}
LOOKS = {"screenshot", "zoom", "cursor_position", "wait"}

# Buttons that change something for other people, cost money or cannot be undone. The owner presses these on the badge.
WEIGHTY = re.compile(
    r"\b(send|publish|tweet|repost|reply all|delete|erase|don.t save|empty (trash|bin)|uninstall|buy|purchase|pay|place (your )?order|order now|check ?out|donate|transfer|withdraw|book now|"
    r"allow|authori[sz]e|grant|shut ?down|deploy|revoke|deactivate|factory reset|cancel (subscription|order|booking))\b|"
    r"发送|发布|发表|删除|抹掉|清倒|清空|卸载|购买|支付|付款|下单|结算|捐|转账|提现|预订|允许|授权|注销|关机|部署|不存储", re.I)
# Buttons that can mean much or little. Claude has a second look at these.
UNCLEAR = re.compile(
    r"\b(submit|post|remove|discard|empty|trash|reset|format|order|subscribe|unsubscribe|confirm|accept|agree|sign out|log out|restart|merge|release|invite|share|call|overwrite|replace)\b|"
    r"提交|移除|清除|废纸篓|重置|格式化|订阅|退订|确认|同意|退出登录|重新启动|合并|邀请|分享|呼叫|覆盖|替换", re.I)
FIELDS = {"AXTextField", "AXTextArea", "AXComboBox"}
CHATS = re.compile(r"messages|信息|wechat|微信|slack|telegram|whatsapp|discord|lark|feishu|飞书|dingtalk|钉钉|\bqq\b|signal|teams|messenger|line\b", re.I)
AGENTS = re.compile(r"claude|chatgpt|codex", re.I)
TERMINALS = re.compile(r"term|终端|tron|ghostty|warp|kitty|alacritty|hyper|visual studio code|cursor|zed|xcode|脚本编辑器|script editor", re.I)


class Taken(Exception):
    """The owner moved the mouse or pressed Esc twice."""


class NotAllowed(Exception):
    """macOS does not let this Mac's hub see the screen, or press things."""

    def __init__(self, can_see: bool) -> None:
        super().__init__()
        self.can_see = can_see


class Helper:
    """KeyBoxEye as a child process: one question, one answer."""

    def __init__(self, command: list[str] | None = None) -> None:
        self.command = command or [str(HELPER)]
        self.proc: subprocess.Popen | None = None
        self.lock = threading.Lock()
        self.answers: queue.Queue = queue.Queue()
        self.taken = threading.Event()
        self.number = 0

    def _read(self, proc: subprocess.Popen, answers: queue.Queue) -> None:
        for line in proc.stdout:
            try:
                message = json.loads(line)
            except ValueError:
                continue
            if message.get("event") == "taken":
                self.taken.set()
            else:
                answers.put(message)
        answers.put(None)

    def ask(self, what: str, seconds: float = 12, **given) -> dict:
        """A helper that died is started again. What it was doing is only repeated when that presses nothing."""
        try:
            return self._ask(what, seconds, given)
        except OSError:
            if what not in LOOKS_ONLY:
                raise
            time.sleep(0.4)
            return self._ask(what, seconds, given)

    def _ask(self, what: str, seconds: float, given: dict) -> dict:
        with self.lock:
            if not self.proc or self.proc.poll() is not None:
                self.answers = queue.Queue()
                self.proc = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
                threading.Thread(target=self._read, args=(self.proc, self.answers), daemon=True).start()
            self.number += 1
            self.proc.stdin.write(json.dumps({"n": self.number, "do": what, **given}).encode() + b"\n")
            self.proc.stdin.flush()
            end = time.monotonic() + seconds
            while True:
                try:
                    answer = self.answers.get(timeout=max(0.01, end - time.monotonic()))
                except queue.Empty:
                    answer = None
                if answer is None:
                    self.proc.kill()
                    raise OSError("The screen helper stopped answering.")
                if answer.get("n") == self.number:
                    return answer

    def close(self) -> None:
        with self.lock:
            if self.proc and self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait()


def allowed() -> tuple[bool, bool]:
    """Whether macOS lets the hub see the screen, and press things. Asks nobody."""
    try:
        done = subprocess.run([str(HELPER), "--may"], capture_output=True, timeout=5)
        answer = json.loads(done.stdout)
        return bool(answer.get("see")), bool(answer.get("touch"))
    except (OSError, ValueError, subprocess.SubprocessError):
        return False, False


class Eye:
    """Carries out Claude's computer calls. `may(purpose, detail)` asks the owner, `is_fine(what)` has it judged first, `show(message)` reaches the badge."""

    def __init__(self, may, is_fine, show, say, helper: Helper | None = None) -> None:
        self.may, self.is_fine, self.show, self.say = may, is_fine, show, say
        self.helper = helper or Helper()
        self.is_driving = False
        self.place = ""
        self.scale = 1.0
        self.steps = 0
        self.typed = ""
        self.app = ""

    def _do(self, what: str, seconds: float = 12, **given) -> dict:
        answer = self.helper.ask(what, seconds, **given)
        if answer.get("ok"):
            return answer
        problem = answer.get("err", "")
        if problem == "taken" or self.helper.taken.is_set():
            raise Taken
        if problem == "no-permission":
            raise NotAllowed(what not in ("look", "zoom", "settle"))
        raise ValueError(problem or "It did not work.")

    def ask_macos(self) -> None:
        """Makes macOS ask the owner. Only a helper started afterwards sees the answer."""
        self.helper.ask("may", ask=True)
        time.sleep(0.5)
        self.helper.close()

    def begin(self) -> None:
        """Once per request, before the first press."""
        if not self.is_driving:
            self.helper.taken.clear()
            self._do("begin", words=self.say("KeyBox is working", "KeyBox 正在操作"), hint=self.say("Move the mouse or press Esc twice to stop", "动一下鼠标，或连按两次 Esc 就停"))
            self.is_driving = True

    def end(self) -> None:
        if self.is_driving:
            self.is_driving = False
            self.helper.ask("end")
        self.typed = ""

    # Pictures

    def look(self, screen: int | None = None) -> list[dict]:
        found = self._do("look", **({"screen": screen} if screen else {}))
        self.app = found["app"]
        self.place = " · ".join(filter(None, (found["app"], found["title"][:80])))
        self.scale = found["tw"] / found["w"]
        message = {"t": "eye", "w": found["tw"], "h": found["th"], "d": found["tiny"]}
        if "cursor" in found:
            message["x"], message["y"] = (int(one * self.scale) for one in found["cursor"])
        self.show(message)
        facts = [f"In front: {found['app']}" + (f", window \"{found['title'][:120]}\"" if found["title"] else "") + f". The picture has {found['w']} x {found['h']} pixels."]
        if found["displays"] > 1:
            facts.append(f"This is display {found['display']} of {found['displays']}.")
        if found.get("hidden"):
            facts.append("The app in front is a password manager. It is left out of the picture and cannot be operated.")
        if found["controls"]:
            facts.append("Controls of that window, with their middle:\n" + "\n".join(found["controls"]))
        return [{"type": "image", "source": {"type": "base64", "media_type": "image/jpeg", "data": found["jpg"]}}, {"type": "text", "text": "\n".join(facts)}]

    def after(self) -> list[dict]:
        """The screen once it has stopped moving."""
        self._do("settle", most=2.5, grace=0.7, calm=0.16)
        return self.look()

    # One call

    def use(self, name: str, given: dict) -> tuple[list[dict] | str, bool]:
        """What the call gives back, and whether it worked."""
        if name == "screenshot":
            return self.look(), True
        if name == "zoom":
            return [{"type": "image", "source": {"type": "base64", "media_type": "image/jpeg", "data": self._do("zoom", region=given["region"])["jpg"]}}], True
        if name == "wait":
            most = max(0.3, min(20.0, float(given.get("duration", 1))))
            self._do("settle", seconds=most + 5, most=most, grace=most, calm=0.5)
            return "OK", True
        if name == "cursor_position":
            at = self._do("cursor")
            return f"X={at['x']}, Y={at['y']}", True
        self.begin()
        if self.helper.taken.is_set():
            raise Taken
        refusal = getattr(self, f"_{'click' if name in CLICKS else name}")(name, given)
        if refusal:
            return refusal, False
        self.steps += 1
        return "OK", True

    def _step(self, words: str) -> None:
        self.show({"t": "said", "how": "step", "text": words, "i": self.steps + 1})
        self._do("words", words=words, hint=self.say("Move the mouse or press Esc twice to stop", "动一下鼠标，或连按两次 Esc 就停"))

    def _aim(self, at: list | None) -> dict:
        if not at:
            return {}
        self.show({"t": "eye", "x": int(at[0] * self.scale), "y": int(at[1] * self.scale)})
        return {"x": at[0], "y": at[1]}

    def _click(self, name: str, given: dict) -> str | None:
        place = self._aim(given.get("coordinate"))
        button, count = CLICKS[name]
        under = self._do("under", **place)
        if under.get("hidden"):
            return "That is a password manager. Only the owner uses it."
        if under.get("guard"):
            return "macOS is asking the owner for a permission or a password. Only they may answer that. Tell them what it asks, and stop."
        label = under.get("label") or under.get("words") or ""
        short = re.sub(r"\s+", " ", label).strip()[:40]
        self._step(self.say(f"Clicking “{short}”", f"点击“{short}”") if short else self.say("Clicking", "点击"))
        if button == "left" and under.get("role") not in FIELDS and len(label) < 60 and (
                WEIGHTY.search(label) or UNCLEAR.search(label) and not self.is_fine(f"press “{label}” in: {self.place or under.get('app')}")):
            if not self.may(self.say(f"Press “{short}”", f"按下“{short}”"), self.place or under.get("app") or ""):
                return "The owner did not allow this. Do not try another way to do the same."
        self._do("click", **place, button=button, count=count, mods=given.get("text") or "")
        return None

    def _type(self, name: str, given: dict) -> str | None:
        text = given["text"]
        focus = self._do("focus")
        if focus.get("hidden"):
            return "That is a password manager. Only the owner uses it."
        if focus.get("secure"):
            return "This is a password field. The owner fills it in: with show_secret the badge can type a saved login once they press OK."
        lines = text.rstrip("\n")
        ends = text.endswith("\n")
        if "\n" in lines and any(kind.search(focus.get("app", "")) for kind in (TERMINALS, CHATS, AGENTS)):
            return "Several lines would be sent or run one by one here. Type one line at a time."
        self._step(self.say("Typing", "正在输入") + f": {re.sub(chr(10), ' ', text)[:60]}")
        self._do("type", text=lines)
        self.typed = (self.typed + lines)[-400:]
        return self._enter(focus, "Return") if ends else None

    def _enter(self, focus: dict, keys: str) -> str | None:
        app = focus.get("app", "")
        if CHATS.search(app) or not self._is_fine_to_enter(app, keys):
            if not self.may(self.say(f"Press {keys} in {app}", f"在 {app} 里按 {keys}"), self.typed or self.say("What is on the screen", "屏幕上现有的内容")):
                return "The owner did not allow this. Do not try another way to do the same."
        self._do("key", text=keys)
        self.typed = ""
        return None

    def _is_fine_to_enter(self, app: str, keys: str) -> bool:
        if TERMINALS.search(app):
            return bool(self.typed) and not is_dangerous(self.typed) and self.is_fine(f"run this line in {app}: {self.typed}")
        if AGENTS.search(app) or not re.search(r"cmd|super|command|ctrl|meta", keys, re.I):
            return True
        return self.is_fine(f"press {keys} in: {self.place or app}, after typing: {self.typed or 'nothing'}")

    def _key(self, name: str, given: dict) -> str | None:
        keys = given["text"]
        focus = self._do("focus")
        if focus.get("hidden"):
            return "That is a password manager. Only the owner uses it."
        plain = keys.lower().replace(" ", "")
        if re.search(r"(^|\+)(return|enter|kp_enter)$", plain):
            self._step(self.say("Pressing", "按下") + f" {keys}")
            return self._enter(focus, keys)
        self._step(self.say("Pressing", "按下") + f" {keys}")
        if re.search(r"^(?=.*(cmd|super|command|meta))(?=.*shift).*\+(backspace|delete|q)$", plain):
            if not self.may(self.say(f"Press {keys}", f"按下 {keys}"), self.place or focus.get("app") or ""):
                return "The owner did not allow this. Do not try another way to do the same."
        self._do("key", text=keys, times=given.get("repeat") or 1)
        return None

    def _hold_key(self, name: str, given: dict) -> str | None:
        self._step(self.say("Holding", "按住") + f" {given['text']}")
        self._do("key", text=given["text"], hold=min(8.0, float(given.get("duration", 1))))
        return None

    def _scroll(self, name: str, given: dict) -> str | None:
        self._step(self.say("Scrolling", "滚动"))
        self._do("scroll", **self._aim(given.get("coordinate")), way=given["scroll_direction"], amount=given.get("scroll_amount") or 3, mods=given.get("text") or "")
        return None

    def _left_click_drag(self, name: str, given: dict) -> str | None:
        start, end = given["start_coordinate"], given["coordinate"]
        under = self._do("under", x=end[0], y=end[1])
        if re.search(r"废纸篓|trash|bin\b", under.get("label") or "", re.I) and not self.may(self.say("Drag to the Trash", "拖到废纸篓"), self.app):
            return "The owner did not allow this. Do not try another way to do the same."
        self._step(self.say("Dragging", "拖动"))
        self._aim(end)
        self._do("drag", x0=start[0], y0=start[1], x=end[0], y=end[1], mods=given.get("text") or "")
        return None

    def _mouse_move(self, name: str, given: dict) -> str | None:
        self._do("move", **self._aim(given["coordinate"]))
        return None

    def _left_mouse_down(self, name: str, given: dict) -> str | None:
        self._do("down")
        return None

    def _left_mouse_up(self, name: str, given: dict) -> str | None:
        self._do("up")
        return None

    def point_out(self, x: int, y: int, note: str) -> None:
        self._aim([x, y])
        self._do("point", x=x, y=y, note=note[:60], **{"for": 9})
