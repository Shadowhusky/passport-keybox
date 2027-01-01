"""The models that can do the thinking of the voice assistant: Claude, and every service that speaks the chat format of OpenAI.

A conversation is kept in Claude's form. `Compatible` translates it on the way out and back."""
from __future__ import annotations
import ipaddress
import json
import os
import re
import time
from dataclasses import dataclass, field
from pathlib import Path
from types import SimpleNamespace
from urllib.parse import urlsplit

from keybox_today import CONF_DIR, load_config

MAX_TOKENS = 16000
SHORT_TOKENS = 2000          # of a one-word answer: some models always think first
WAIT_S = 60
WARM_S = 50 * 60             # Claude forgets instructions that nobody used for an hour
LOAD_S = 300                 # a model on this Mac may have to be read from the disk first
OWN = "other"                # a service or a program of the owner's choice


@dataclass(frozen=True)
class Provider:
    name: str
    fast: str
    strong: str
    bases: tuple[str, ...] = ()          # international first, then China: a key works at one of them only
    pages: tuple[str, ...] = ()          # where its owner makes a key, likewise
    easy: dict = field(default_factory=dict)
    hard: dict = field(default_factory=dict)
    short: dict = field(default_factory=dict)
    limit: str = "max_tokens"
    blind: tuple[str, ...] = ()          # models that take no pictures


PROVIDERS = {
    "anthropic": Provider("Claude", "claude-haiku-5-5", "claude-sonnet-5-6", pages=("https://platform.claude.com/settings/keys",)),
    "deepseek": Provider("DeepSeek", "deepseek-flash", "deepseek-v4-pro", ("https://api.deepseek.com",), ("https://platform.deepseek.com/api_keys",),
                         {"reasoning_effort": "low"}, {"reasoning_effort": "high"}, {"thinking": {"type": "disabled"}}, blind=("deepseek-v4-pro",)),
    "kimi": Provider("Kimi", "kimi-k3.2-flash", "kimi-k3.1-pro", ("https://api.moonshot.ai/v1", "https://api.moonshot.cn/v1"),
                     ("https://platform.kimi.ai/console/api-keys", "https://platform.kimi.com/console/api-keys"),
                     {"reasoning_effort": "low"}, {"reasoning_effort": "high"}, {"reasoning_effort": "low"}, "max_completion_tokens"),
    "qwen": Provider("Qwen", "qwen3.8-flash", "qwen4-max", ("https://dashscope-intl.aliyuncs.com/compatible-mode/v1", "https://dashscope.aliyuncs.com/compatible-mode/v1"),
                     ("https://modelstudio.console.alibabacloud.com/model/settings/api-key", "https://bailian.console.aliyun.com/?tab=model#/api-key"),
                     {"enable_thinking": False}, {"enable_thinking": True}, {"enable_thinking": False}),
    "glm": Provider("GLM", "glm-5.3-flash", "glm-5.4", ("https://api.z.ai/api/paas/v4", "https://open.bigmodel.cn/api/paas/v4"),
                    ("https://z.ai/manage-apikey/apikey-list", "https://bigmodel.cn/usercenter/proj-mgmt/apikeys")),
    "openai": Provider("OpenAI", "gpt-6-luna", "gpt-6.1-terra", ("https://api.openai.com/v1",), ("https://platform.openai.com/settings/organization/api-keys",),
                       {"reasoning_effort": "low"}, {"reasoning_effort": "medium"}, {"reasoning_effort": "none"}, "max_completion_tokens"),
    "gemini": Provider("Gemini", "gemini-3.5-flash-lite", "gemini-helium", ("https://generativelanguage.googleapis.com/v1beta/openai",), ("https://aistudio.google.com/apikey",),
                       {"reasoning_effort": "low"}, {"reasoning_effort": "medium"}, {"reasoning_effort": "low"}),
    OWN: Provider("your own", "", ""),
}
NAMES = {"claude": "anthropic", "moonshot": "kimi", "dashscope": "qwen", "aliyun": "qwen", "tongyi": "qwen", "千问": "qwen", "通义千问": "qwen", "zhipu": "glm", "zai": "glm", "z.ai": "glm", "智谱": "glm",
         "gpt": "openai", "chatgpt": "openai", "google": "gemini", "own": OWN, "local": OWN, "ollama": OWN, "lmstudio": OWN}


class Refused(Exception):
    """No answer came. `problem` is a word the badge knows: key, credit, busy, net or failed."""

    def __init__(self, problem: str, detail: str = "") -> None:
        super().__init__(detail or problem)
        self.problem = problem


def key_file(provider: str) -> Path:
    return CONF_DIR / f"{provider}.key"


def read_key(provider: str) -> str:
    try:
        return key_file(provider).read_text(encoding="utf-8").strip()
    except OSError:
        return ""


def save_key(provider: str, key: str) -> None:
    file = key_file(provider)
    file.parent.mkdir(parents=True, exist_ok=True)
    file.unlink(missing_ok=True)
    with os.fdopen(os.open(file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as out:
        out.write(key + "\n")


def chosen(config: dict | None = None) -> str:
    provider = (load_config() if config is None else config).get("ai_provider", "anthropic")
    return provider if provider in PROVIDERS else "anthropic"


def is_private(url: str) -> bool:
    """Whether an address is this computer or one at home, so that a key may go there without encryption."""
    host = urlsplit(url).hostname or ""
    try:
        return ipaddress.ip_address(host).is_private
    except ValueError:
        return host == "localhost" or host.endswith((".local", ".lan"))


def label(config: dict) -> str:
    about = PROVIDERS[chosen(config)]
    return f"{about.name}, {config.get('ai_model') or about.fast}" if about.fast else str(config.get("ai_model"))


def connect(config: dict, key: str = ""):
    """The model that the settings name, or nothing without a key."""
    provider = chosen(config)
    key = key or read_key(provider)
    if not key:
        return None
    known, model = PROVIDERS[provider], config.get("ai_model") or ""
    if provider == "anthropic":
        return Claude(key, model)
    base = config.get("ai_base") or (known.bases[0] if known.bases else "")
    return Compatible(known, key, base, model, config.get("ai_sees", True)) if base and (model or known.fast) else None


class Claude:
    def __init__(self, key: str, model: str = "") -> None:
        import anthropic
        self.about = PROVIDERS["anthropic"]
        self.name, self.model = self.about.name, model or self.about.fast
        self.client = anthropic.Anthropic(api_key=key, timeout=30.0, max_retries=1)
        self.warm_at = -WARM_S

    def _refused(self, error: Exception) -> Refused:
        import anthropic
        detail = f"{getattr(error, 'status_code', '')} {str(error)[:200]}".strip()
        if isinstance(error, (anthropic.AuthenticationError, anthropic.PermissionDeniedError)):
            return Refused("key", detail)
        if isinstance(error, (anthropic.RateLimitError, anthropic.InternalServerError)):
            return Refused("busy", detail)
        if isinstance(error, anthropic.APIConnectionError):
            return Refused("net", detail)
        return Refused("credit" if "credit" in str(error).lower() else "failed", detail)

    def judge(self, system: str, words: str) -> str:
        import anthropic
        try:
            reply = self.client.messages.create(model=self.about.fast, max_tokens=10, system=system, thinking={"type": "disabled"}, messages=[{"role": "user", "content": words}])
        except anthropic.APIError as error:
            raise self._refused(error) from error
        return "".join(block.text for block in reply.content if block.type == "text")

    @staticmethod
    def _kept(system: str) -> list[dict]:
        """Instructions and tools stay with Claude for an hour, so that it need not read them again for every conversation."""
        return [{"type": "text", "text": system, "cache_control": {"type": "ephemeral", "ttl": "1h"}}]

    def warm(self, system: str, tools: list[dict]) -> None:
        """Gives Claude the instructions while the owner still speaks."""
        import anthropic
        if time.monotonic() - self.warm_at < WARM_S:
            return
        self.warm_at = time.monotonic()
        try:
            self.client.messages.create(model=self.model, max_tokens=0, system=self._kept(system), tools=tools, messages=[{"role": "user", "content": "Hello"}])
        except anthropic.APIError:
            pass

    def ask(self, system: str, tools: list[dict], messages: list, is_hard: bool, watch, words=None) -> tuple:
        """One answer, and how many tokens the conversation has now. `watch` runs all the while, and ends it by raising. `words` gets the text as it grows."""
        import anthropic
        self.warm_at = time.monotonic()
        model = self.about.strong if is_hard and self.model == self.about.fast else self.model
        try:
            with self.client.messages.stream(model=model, max_tokens=MAX_TOKENS, system=self._kept(system), tools=tools, cache_control={"type": "ephemeral"},
                                             output_config={"effort": "medium" if is_hard else "low"}, messages=messages) as stream:
                for event in stream:
                    watch()
                    if words and event.type == "text":
                        words(event.snapshot)
                reply = stream.get_final_message()
        except anthropic.APIError as error:
            raise self._refused(error) from error
        used = reply.usage
        return reply, used.input_tokens + (used.cache_read_input_tokens or 0) + (used.cache_creation_input_tokens or 0) + used.output_tokens


def _function(name: str, description: str, needs: dict, may: dict | None = None) -> dict:
    return {"type": "function", "function": {"name": name, "description": description, "parameters": {"type": "object", "properties": {**needs, **(may or {})}, "required": list(needs)}}}


_POINT = {"type": "array", "items": {"type": "integer"}, "minItems": 2, "maxItems": 2, "description": "[x, y] in pixels of the last picture"}
_HELD = {"text": {"type": "string", "description": "Keys held meanwhile, such as shift or cmd"}}
# What Claude gets as one ready-made toolset, with the same names and fields.
COMPUTER = [
    _function("screenshot", "Takes a picture of the screen, and lists the controls of the front window with their middles.", {}),
    _function("zoom", "Shows a part of the screen larger, to read small text.", {"region": {**_POINT, "minItems": 4, "maxItems": 4, "description": "[left, top, right, bottom] in pixels of the last picture"}}),
    *(_function(name, f"{words} at a point of the screen.", {"coordinate": _POINT}, _HELD) for name, words in (
        ("left_click", "Clicks"), ("right_click", "Clicks with the right button"), ("double_click", "Clicks twice"), ("triple_click", "Clicks three times, which marks a paragraph,"))),
    _function("type", "Types text where the cursor is. End it with a line break to press Return.", {"text": {"type": "string"}}),
    _function("key", "Presses a key or a combination, such as Return, cmd+l or cmd+shift+t.", {"text": {"type": "string"}}, {"repeat": {"type": "integer"}}),
    _function("scroll", "Scrolls at a point of the screen.", {"coordinate": _POINT, "scroll_direction": {"type": "string", "enum": ["up", "down", "left", "right"]}, "scroll_amount": {"type": "integer", "description": "Lines, mostly 3 to 10"}}),
    _function("left_click_drag", "Drags from one point of the screen to another.", {"start_coordinate": _POINT, "coordinate": _POINT}),
    _function("mouse_move", "Moves the pointer, for menus that open under it.", {"coordinate": _POINT}),
]
_HANDS = {one["function"]["name"] for one in COMPUTER}
NO_SEARCH = """
There is no web_search tool here. For something current, open a web search in the browser and read it from the screen, or fetch a page with curl.
Points on the screen are whole pixels of the last picture, whose size is given with it: never fractions, never a scale of 1000. When a control is in the list, use the middle that stands there.
"""
NO_EYES = "You cannot see pictures. A screenshot gives you the names and places of the front window's controls, and nothing else. When that is not enough, say that this model cannot see the screen.\n"
LEFT_OUT = "[There was a picture here, which this model cannot see.]"
EMPTY = re.compile(r"balance|quota|credit|insufficient|arrear|overdue|billing|suspended|欠费|余额|充值", re.I)
THOUGHTS = re.compile(r"^\s*<think>.*?</think>", re.S)
THINKS = re.compile(r"^\s*<(?:think>.*?(?:</think>|$)|t?h?i?n?k?$)", re.S)          # also while it still goes on


def problem_of(status: int, words: str) -> str:
    if status in (401, 403) or re.search(r"api.?key", words, re.I) and status == 400:
        return "credit" if status == 403 and EMPTY.search(words) else "key"
    if status == 402 or status in (400, 429) and EMPTY.search(words):
        return "credit"
    return "busy" if status in (408, 429) or status >= 500 else "failed"


def _merge(whole: dict, part: dict) -> None:
    """Adds a piece of a streamed message. Fields nobody here knows are kept too: some services want them back."""
    for name, value in part.items():
        if value is None or name == "index":
            continue
        if name in ("role", "id", "type", "name"):
            whole[name] = whole.get(name) or value
        elif isinstance(value, str) and isinstance(whole.get(name), str):
            whole[name] += value
        elif isinstance(value, dict) and isinstance(whole.get(name), dict):
            _merge(whole[name], value)
        elif isinstance(value, list) and isinstance(whole.get(name), list):
            whole[name] += value
        else:
            whole[name] = dict(value) if isinstance(value, dict) else list(value) if isinstance(value, list) else value


class Pieces:
    """Puts a streamed answer together."""

    def __init__(self) -> None:
        self.message: dict = {"role": "assistant", "content": ""}
        self.calls: list[dict] = []
        self.places: dict[int, dict] = {}
        self.tokens = 0

    def add(self, chunk: dict) -> None:
        if used := chunk.get("usage"):
            self.tokens = (used.get("prompt_tokens") or 0) + (used.get("completion_tokens") or 0)
        for choice in chunk.get("choices") or []:
            delta = dict(choice.get("delta") or {})
            for part in delta.pop("tool_calls", None) or []:
                place = part.get("index") or 0
                call = self.places.get(place)
                if call is None or part.get("id") and call.get("id") and part["id"] != call["id"]:          # some number every call 0
                    call = self.places[place] = {"type": "function", "function": {"name": "", "arguments": ""}}
                    self.calls.append(call)
                _merge(call, part)
            _merge(self.message, delta)


class Compatible:
    def __init__(self, about: Provider, key: str, base: str, model: str = "", sees: bool = True) -> None:
        import httpx2
        self.about, self.name, self.key, self.sees = about, about.name, key, sees
        self.base, self.model = base.rstrip("/"), model or about.fast
        self.client = httpx2.Client(timeout=httpx2.Timeout(LOAD_S if is_private(base) else WAIT_S, connect=15), limits=httpx2.Limits(keepalive_expiry=90), headers={"Authorization": f"Bearer {key}"})

    def _refused(self, status: int, words: str) -> Refused:
        return Refused(problem_of(status, words), f"{status} {' '.join(words.split())[:200]}".replace(self.key, "…"))

    def warm(self, system: str, tools: list[dict]) -> None:
        """These services remember instructions by themselves."""

    def stream(self, body: dict, watch, words=None) -> Pieces:
        import httpx2
        body = {**body, "stream": True, "stream_options": {"include_usage": True}}
        for is_last in (False, True):
            pieces, has_begun = Pieces(), False
            try:
                with self.client.stream("POST", f"{self.base}/chat/completions", json=body) as answer:
                    if answer.status_code != 200:
                        raise self._refused(answer.status_code, answer.read().decode("utf-8", "replace"))
                    for line in answer.iter_lines():
                        watch()
                        if not line.startswith("data:") or (data := line[5:].strip()) == "[DONE]":
                            continue
                        chunk = json.loads(data)
                        if error := chunk.get("error"):
                            code = error.get("code") if isinstance(error, dict) else None
                            raise self._refused(code if isinstance(code, int) else 500, json.dumps(error, ensure_ascii=False))
                        has_begun = True
                        pieces.add(chunk)
                        if words and (said := THINKS.sub("", pieces.message["content"]).strip()):
                            words(said)
                return pieces
            except Refused as refused:
                if is_last or has_begun or refused.problem != "busy":
                    raise
            except (httpx2.TransportError, ValueError) as error:
                if is_last or has_begun:
                    raise Refused("net", type(error).__name__) from error
            watch()
            time.sleep(1)
        raise AssertionError

    def judge(self, system: str, words: str) -> str:
        body = {"model": self.about.fast or self.model, self.about.limit: SHORT_TOKENS, **self.about.short, "messages": [{"role": "system", "content": system}, {"role": "user", "content": words}]}
        return THOUGHTS.sub("", self.stream(body, lambda: None).message["content"])

    def _model(self, messages: list, is_hard: bool) -> str:
        if not is_hard or self.model != self.about.fast:
            return self.model
        return self.model if self.about.strong in self.about.blind and has_pictures(messages) else self.about.strong

    def ask(self, system: str, tools: list[dict], messages: list, is_hard: bool, watch, words=None) -> tuple:
        """One answer in Claude's form, and how many tokens the conversation has now."""
        model = self._model(messages, is_hard)
        sees = self.sees and model not in self.about.blind
        functions = [{"type": "function", "function": {"name": one["name"], "description": one["description"], "parameters": one["input_schema"]}} for one in tools if "input_schema" in one]
        functions += COMPUTER if any(one.get("type", "").startswith("computer") for one in tools) else []
        body = {"model": model, self.about.limit: MAX_TOKENS, **(self.about.hard if is_hard else self.about.easy), "tools": functions,
                "messages": [{"role": "system", "content": system + NO_SEARCH + ("" if sees else NO_EYES)}, *translated(messages, sees)]}
        pieces = self.stream(body, watch, words)
        needs = {one["function"]["name"]: one["function"]["parameters"].get("required", []) for one in functions}
        content = [read_call(call, needs) for call in pieces.calls]
        words = THOUGHTS.sub("", pieces.message["content"]).strip()
        raw = {**pieces.message, **({"tool_calls": pieces.calls} if pieces.calls else {})}
        content = [SimpleNamespace(type="raw", message=raw), *([SimpleNamespace(type="text", text=words)] if words else []), *content]
        return SimpleNamespace(content=content, stop_reason="tool_use" if pieces.calls else "end_turn"), pieces.tokens


def read_call(call: dict, needs: dict[str, list[str]]) -> SimpleNamespace:
    """A call of a tool in Claude's form. One that cannot be carried out as it stands has a `problem`."""
    name, problem = call["function"]["name"], ""
    call["id"] = call.get("id") or f"call_{time.monotonic_ns()}"
    try:
        given = json.loads(call["function"]["arguments"] or "{}")
        if not isinstance(given, dict):
            raise ValueError
    except ValueError:
        given, problem = {}, "The arguments were not valid JSON. Nothing was done. Call it again."
        call["function"]["arguments"] = "{}"          # some services read it again when it comes back
    if name not in needs:
        problem = f"There is no tool {name}."
    elif lost := [one for one in needs[name] if one not in given and one != "then"]:
        problem = problem or f"Nothing was done. Missing: {', '.join(lost)}"
    elif any(not is_point(given[one]) for one in ("coordinate", "start_coordinate") if one in given):
        problem = problem or "Nothing was done. A point is two whole numbers, [x, y], in pixels of the last picture."
    given["then"] = given["then"] if isinstance(given.get("then"), str) else ""
    return SimpleNamespace(type="tool_use", id=call["id"], name=name, input=given, toolset_name="computer" if name in _HANDS else None, problem=problem)


def is_point(given) -> bool:
    return isinstance(given, list) and len(given) == 2 and all(isinstance(one, (int, float)) and one == int(one) for one in given)


def has_pictures(messages: list) -> bool:
    return any(part["type"] == "image" for message in messages if message["role"] == "user" and isinstance(message["content"], list)
               for result in message["content"] if isinstance(result.get("content"), list) for part in result["content"])


def translated(messages: list, sees: bool) -> list[dict]:
    """A conversation in the chat format. Pictures follow the results they belong to, in a message of their own: few services take them inside a result."""
    out: list[dict] = []
    for message in messages:
        content = message["content"]
        if message["role"] == "assistant":
            raw = None if isinstance(content, str) else next(block.message for block in content if block.type == "raw")
            if raw and (raw["content"] or raw.get("tool_calls")):          # a bare string only repeats the `then` of a call
                out.append(raw)
            continue
        if isinstance(content, str):
            out.append({"role": "user", "content": content})
            continue
        rest: list[dict] = []
        for part in content:
            if part["type"] == "text":
                rest.append(part)
                continue
            inner = part["content"] if isinstance(part["content"], list) else [{"type": "text", "text": part["content"]}]
            words = [one["text"] if one["type"] == "text" else LEFT_OUT for one in inner if one["type"] == "text" or not sees]
            pictures = [one["source"] for one in inner if one["type"] == "image"] if sees else []
            out.append({"role": "tool", "tool_call_id": part["tool_use_id"], "content": ("[It did not work] " if part["is_error"] else "") + ("\n".join(words) or "The picture follows.")})
            rest += [{"type": "image_url", "image_url": {"url": f"data:{one['media_type']};base64,{one['data']}"}} for one in pictures]
        if rest:
            out.append({"role": "user", "content": rest})
    return out
