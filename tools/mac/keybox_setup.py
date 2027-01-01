"""`keybox setup` asks for everything once, step by step. `keybox ai` is its part about the model of the voice assistant."""
from __future__ import annotations
import base64
import contextlib
import getpass
import io
import os
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

import keybox_cli as cli
import keybox_models as models
import keybox_today as today
from keybox_models import OWN, PROVIDERS, Refused

STEPS = 5
TRIES = 3
BOOT_S = 25
ACCESSIBILITY = "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"
CALLED = {"anthropic": "Claude (Anthropic)", "deepseek": "DeepSeek", "kimi": "Kimi (Moonshot AI)", "qwen": "Qwen 通义千问 (Alibaba)", "glm": "GLM 智谱 (Z.ai)", "openai": "OpenAI", "gemini": "Gemini (Google)"}
ORDER = {"en": ["anthropic", "openai", "gemini", "deepseek", "kimi", "qwen", "glm", OWN], "zh": ["deepseek", "kimi", "qwen", "glm", "anthropic", "openai", "gemini", OWN]}
is_chinese = False


def t(english: str, chinese: str) -> str:
    return chinese if is_chinese else english


def styled(text: str, code: str) -> str:
    return f"\033[{code}m{text}\033[0m" if sys.stdout.isatty() and "NO_COLOR" not in os.environ else text


def good(text: str) -> None:
    print(styled("✓ ", "32") + text)


def bad(text: str) -> None:
    print(styled("✗ ", "31") + text)


def step(number: int, title: str, about: str = "") -> None:
    print("\n" + styled(f"{number}/{STEPS}  {title}", "1") + (f"\n{about}" if about else ""))


def ask(question: str, usual: str = "") -> str:
    try:
        return input(f"{question} ").strip() or usual
    except EOFError:
        raise SystemExit(t("\nNothing more to read, so this stops here.", "\n没有更多输入，先到这里。")) from None


def ask_secret(question: str) -> str:
    if sys.stdin.isatty():
        return getpass.getpass(f"{question} ").strip()
    line = sys.stdin.readline()
    if not line:
        raise SystemExit(t("No key given.", "没有收到密钥。"))
    return line.strip()


def yes(question: str, usual: bool = True) -> bool:
    while True:
        answer = ask(f"{question} {'[Y/n]' if usual else '[y/N]'}").lower()
        if not answer:
            return usual
        if answer in ("y", "yes", "是", "好", "要"):
            return True
        if answer in ("n", "no", "否", "不", "不要"):
            return False


def choose(question: str, options: list[str], usual: int = 1) -> int:
    for number, option in enumerate(options, 1):
        print(f"  {number}  {option}")
    while True:
        answer = ask(f"{question} [{usual}]", str(usual))
        if answer.isdigit() and 1 <= int(answer) <= len(options):
            return int(answer)


def quietly(what, *given) -> str:
    """Runs a command of `keybox` without its own words. Returns what went wrong, if anything."""
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            what(*given)
    except SystemExit as stopped:
        return str(stopped.code or "") if stopped.code else ""
    except (OSError, ValueError) as error:
        return f"{type(error).__name__}: {error}"
    return ""


def system_is_chinese() -> bool:
    found = subprocess.run(["/usr/bin/defaults", "read", "-g", "AppleLanguages"], capture_output=True, text=True).stdout
    first = re.search(r"[A-Za-z]{2}[\w-]*", found)
    return bool(first and first[0].startswith("zh"))


def use_language(config: dict) -> None:
    global is_chinese
    is_chinese = config["lang"] == "zh" if config.get("lang") in ("en", "zh") else system_is_chinese()


# The model of the assistant

def why(refused: Refused, name: str) -> str:
    words = {"key": t(f"{name} does not accept this key.", f"{name} 不接受这个密钥。"),
             "credit": t(f"The key works, but the {name} account has no credit.", f"密钥没问题，但 {name} 账户余额不足。"),
             "busy": t(f"{name} is busy right now.", f"{name} 现在太忙。"),
             "net": t(f"{name} could not be reached. Is this Mac online?", f"连不上 {name}。这台 Mac 联网了吗？")}
    return words.get(refused.problem) or t(f"{name} refused the test: {refused}", f"{name} 拒绝了测试：{refused}")


def try_out(config: dict, key: str) -> None:
    """One short question, asked the way the assistant asks. Raises Refused."""
    brain = models.connect(config, key)
    brain.ask("You are being tested. Answer with one word: ready.", [], [{"role": "user", "content": "Are you ready?"}], False, lambda: None)


def red_square() -> str:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    size = 64
    rows = (b"\0" + b"\xff\0\0" * size) * size
    return base64.b64encode(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")).decode()


def can_see(config: dict, key: str) -> bool:
    brain = models.connect(config, key)
    body = {"model": brain.model, "max_tokens": models.SHORT_TOKENS, "messages": [{"role": "user", "content": [
        {"type": "text", "text": "Which colour is this picture? Answer with one English word."}, {"type": "image_url", "image_url": {"url": "data:image/png;base64," + red_square()}}]}]}
    try:
        return "red" in brain.stream(body, lambda: None).message["content"].lower()
    except Refused:
        return False


def set_up_own(config: dict) -> bool:
    """A service or a program that speaks the chat format of OpenAI."""
    import httpx2
    print(t("It has to speak the chat format of OpenAI. Ollama and LM Studio do, and so do most services.", "它要兼容 OpenAI 的接口。Ollama、LM Studio 和大多数服务都可以。"))
    base = ask(t("Address? [http://localhost:11434/v1]", "地址？[http://localhost:11434/v1]"), "http://localhost:11434/v1").rstrip("/").removesuffix("/chat/completions")
    if not re.match(r"https?://[^\s/]", base):
        bad(t("An address starts with http:// or https://", "地址要以 http:// 或 https:// 开头"))
        return False
    if base.startswith("http://") and not models.is_private(base):
        bad(t("Outside your home it has to be https, or others could read your key.", "外网地址必须用 https，否则别人能看到你的密钥。"))
        return False
    key = ask_secret(t("Key, not shown (Enter when it needs none):", "密钥，不会显示（不需要就直接回车）：")) or "none"
    try:
        found = httpx2.get(f"{base}/models", headers={"Authorization": f"Bearer {key}"}, timeout=10).json()
        names = sorted(str(one["id"]) for one in found.get("data") or [])
    except (httpx2.HTTPError, ValueError, KeyError, TypeError, AttributeError):
        names = []
    if 0 < len(names) <= 20:
        model = names[choose(t("Which model?", "用哪个模型？"), names) - 1]
    else:
        model = ask(t("Name of the model?", "模型的名字？"))
    if not model:
        return False
    wanted = {**config, "ai_provider": OWN, "ai_base": base, "ai_model": model}
    print(t("Trying it. A model on this Mac may have to load first...", "正在测试。本机的模型可能要先加载……"))
    try:
        try_out(wanted, key)
    except Refused as refused:
        bad(why(refused, model))
        return False
    wanted["ai_sees"] = can_see(wanted, key)
    models.save_key(OWN, key)
    config.update(wanted)
    today.save_config(config)
    good(t(f"The assistant thinks with {model}.", f"语音助手现在用 {model}。"))
    if not wanted["ai_sees"]:
        print(t("It cannot see pictures, so it works on the screen only by the names of buttons.", "它看不了图片，操作屏幕时只能靠按钮的名字。"))
    return True


def set_up(provider: str, config: dict) -> bool:
    """Asks for a key, tries it, and keeps it when it works."""
    if provider == OWN:
        return set_up_own(config)
    about, order = PROVIDERS[provider], -1 if is_chinese else 1
    bases, page = about.bases[::order] or ("",), about.pages[::order][0]
    old = models.read_key(provider)
    print(t(f"Make a key here, and copy it: {page}", f"在这里创建密钥，然后复制：{page}"))
    for _ in range(TRIES):
        key = ask_secret(t("Paste the key (not shown). ", "粘贴密钥（不会显示）。") + (t("Enter keeps the one you have:", "直接回车就用现有的：") if old else t("Enter opens the page:", "直接回车会打开网页：")))
        key = key.removeprefix("Bearer ").strip("\"' ") or old
        if not key:
            subprocess.run(["/usr/bin/open", page])
            key = ask_secret(t("Now paste the key (not shown):", "现在粘贴密钥（不会显示）：")).strip("\"' ")
        if not key:
            continue
        print(t("Trying it...", "正在测试……"), flush=True)
        refused = None
        for base in bases:
            wanted = {**config, "ai_provider": provider, **({"ai_base": base} if len(bases) > 1 else {})}
            for name in ("ai_model", "ai_sees", *(() if len(bases) > 1 else ("ai_base",))):
                wanted.pop(name, None)
            try:
                try_out(wanted, key)
                refused = None
                break
            except Refused as problem:
                refused = problem
                if problem.problem != "key":
                    break
        if refused:
            bad(why(refused, about.name))
        if refused and (refused.problem in ("key", "failed") or refused.problem == "net" and not yes(t("Keep the key anyway?", "还是先保存密钥？"), False)):
            old = ""
            continue
        models.save_key(provider, key)
        config.clear()
        config.update(wanted)
        today.save_config(config)
        good(t(f"The assistant thinks with {about.name}. Hold OK on the badge's home screen and say what to do.", f"语音助手现在用 {about.name}。在胸牌主屏按住确定键，说出要做的事。"))
        return True
    return False


def choose_provider(config: dict) -> bool:
    order = ORDER["zh" if is_chinese else "en"]
    options = [CALLED.get(one) or t("Another one, or a model on this Mac (Ollama, LM Studio)", "其他服务，或者本机的模型（Ollama、LM Studio）") for one in order]
    none = t("None for now: holding OK types what you say", "先不用：按住说话就是语音打字")
    now = order.index(models.chosen(config)) + 1 if models.read_key(models.chosen(config)) else 1
    while True:
        number = choose(t("Which one?", "用哪个？"), [*options, none], now)
        if number > len(order):
            return False
        if set_up(order[number - 1], config):
            return True
        print(t("Nothing was changed. Choose again, or take the last one to go on without.", "没有改动。可以重新选，或者选最后一项跳过。"))


def set_model(config: dict, name: str) -> None:
    """`fast`, `strong`, or a name as its maker writes it."""
    provider = models.chosen(config)
    about, key = PROVIDERS[provider], models.read_key(provider)
    model = {"fast": about.fast, "strong": about.strong}.get(name.lower(), name) or config.get("ai_model", "")
    wanted = {**config, "ai_model": model}
    if model == about.fast:
        wanted.pop("ai_model")
    if key:
        try:
            try_out(wanted, key)
        except Refused as refused:
            if refused.problem in ("key", "failed"):
                raise SystemExit(why(refused, about.name)) from None
            print(why(refused, about.name))
    config.clear()
    config.update(wanted)
    today.save_config(config)
    good(t(f"The assistant thinks with {models.label(config)}.", f"语音助手现在用 {models.label(config)}。"))


def switch_off(config: dict) -> None:
    models.key_file(models.chosen(config)).unlink(missing_ok=True)
    good(t("The voice assistant is off and its key is deleted. Holding OK on the badge types what you say.", "语音助手已关闭，密钥也删掉了。按住确定键就是语音打字。"))


def ai_command(rest: list[str]) -> None:
    config = today.load_config()
    use_language(config)
    what = rest[0].lower() if rest else ""
    provider = models.NAMES.get(what, what)
    if not what:
        is_on = models.read_key(models.chosen(config))
        print(t(f"Now: {models.label(config)}" if is_on else "Now: no assistant", f"现在：{models.label(config)}" if is_on else "现在：没有开启语音助手"))
        choose_provider(config)
    elif what == "off":
        switch_off(config)
    elif what in ("fast", "strong") or what == "model" and len(rest) == 2:
        set_model(config, rest[-1])
    elif provider in PROVIDERS and len(rest) == 1:
        if not set_up(provider, config):
            raise SystemExit(1)
    else:
        raise SystemExit(f"Usage: keybox ai [{' | '.join(one.replace('anthropic', 'claude') for one in PROVIDERS)} | fast | strong | model NAME | off]")


# The steps

def status() -> dict | None:
    """What a badge with KeyBox on the cable says. Nothing when there is none, or when it does not answer."""
    if not cli.find_vid_port():
        return None
    try:
        answer = cli.send({"cmd": "status"}, timeout_s=4)
        return answer if answer.get("ok") else None
    except (OSError, ValueError, SystemExit):
        return None


def wait_for(what, seconds: float):
    end = time.monotonic() + seconds
    while not (found := what()) and time.monotonic() < end:
        time.sleep(1)
    return found


def badge_step() -> bool:
    step(1, t("The badge", "胸牌"))
    if cli.bridge_status().get("hub", {}).get("wifi_link") and not cli.find_vid_port():
        good(t("It is connected over Wi-Fi.", "已经通过 Wi-Fi 连上了。"))
        return False
    while not cli.find_vid_port():
        if ask(t("Plug it into this Mac with a USB-C cable and wake it up. Enter: look again. s: skip.", "用 USB-C 数据线把胸牌接到这台 Mac，并按键唤醒。回车：再找一次；s：跳过。")).lower() == "s":
            return False
    found = status()
    while not found:
        print(t("KeyBox does not answer on this badge, so it has to be put on. The whole badge is copied to this Mac first, and its original firmware stays.",
                "这块胸牌上没有 KeyBox 的回应，需要先装上。安装前会把整块胸牌备份到这台 Mac，原厂系统也会保留。"))
        if not yes(t("Install KeyBox on it?", "现在安装 KeyBox？")):
            return False
        try:
            cli.change_badge("install", None, None, False)
        except SystemExit as stopped:
            bad(str(stopped))
            if not yes(t("Try again?", "再试一次？")):
                return False
        else:
            print(t("The badge starts...", "胸牌正在启动……"), flush=True)
            time.sleep(4)
            found = wait_for(status, BOOT_S)
    good(f"KeyBox {found.get('version', '')}")
    language = "zh" if is_chinese else "en"
    if found.get("lang") != language:
        cli.send({"cmd": "config", "lang": language})
    if not cli.pair(None):
        bad(t("The badge did not accept the pairing. Run keybox link-mac later.", "配对没有成功，稍后可以运行 keybox link-mac。"))
    else:
        good(t("Paired with this Mac.", "已和这台 Mac 配对。"))
    return True


def wifi_step(has_cable: bool) -> None:
    step(2, "Wi-Fi", t("With Wi-Fi the badge works without the cable. It needs the same network as this Mac, on 2.4 GHz.", "连上 Wi-Fi，胸牌就不用插线。要和这台 Mac 在同一个网络，并且是 2.4 GHz。"))
    if not has_cable:
        print(t("Later, on the badge: Wi-Fi, Set up by phone.", "以后可以在胸牌上设置：Wi-Fi → 手机配网。"))
        return
    if (status() or {}).get("wifi_ip"):
        good(t("The badge is on your Wi-Fi.", "胸牌已经连上 Wi-Fi。"))
        if not yes(t("Change the network?", "要换一个网络吗？"), False):
            return
    while name := ask(t("Name of the network? (Enter: skip)", "Wi-Fi 名称？（直接回车跳过）")):
        password = ask_secret(t("Its password, not shown:", "密码，不会显示："))
        cli.send({"cmd": "wifi_set", "ssid": name, "pass": password, "apply": True})
        print(t("Connecting...", "正在连接……"), flush=True)
        time.sleep(2)
        if wait_for(lambda: (status() or {}).get("wifi_ip"), BOOT_S):
            good(t("The badge is on your Wi-Fi.", "胸牌已经连上 Wi-Fi。"))
            return
        bad(t("It did not connect. Check the name and the password, and that the network has 2.4 GHz.", "没有连上。检查一下名称和密码，并确认这个网络有 2.4 GHz。"))


def assistant_step(config: dict) -> None:
    step(3, t("Voice assistant", "语音助手"), t("Hold OK, say what you want, and it does it on this Mac. It thinks with a model of your choice, with your own key. "
                                              "What you say, results of commands and screenshots it needs go to that company; recordings, codes and passwords do not.",
                                              "按住确定键说话，它就在这台 Mac 上把事办了。用哪家的模型由你选，密钥用你自己的。你说的话、命令结果和需要的截图会发给那家公司；录音、验证码和密码不会。"))
    provider = models.chosen(config)
    if models.read_key(provider):
        good(t(f"It is on: {models.label(config)}", f"已经开启：{models.label(config)}"))
        if not yes(t("Change it?", "要换吗？"), False):
            return
    if choose_provider(config):
        from keybox_speech import HEAR, WHISPER
        if not HEAR.exists() and not WHISPER.exists():
            print(t("To understand speech this Mac needs macOS 26, or: brew install whisper-cpp (see docs/guide.md)", "要听懂你说的话，需要 macOS 26，或者运行 brew install whisper-cpp（见 docs/guide.zh-CN.md）"))


def extras_step(config: dict) -> None:
    step(4, t("Your day and your agents", "日程、天气和 Agent"))
    if config.get("place"):
        good(t(f"Weather for {config['place']}", f"天气：{config['place']}"))
    else:
        while name := ask(t("Your city, for the weather? (Enter: skip)", "你在哪个城市？用来显示天气（直接回车跳过）")):
            try:
                found = today.find_city(name)
            except (OSError, ValueError):
                bad(t("The weather service did not answer. Later: keybox hub-set --city " + name, "天气服务没有回应。以后可以运行 keybox hub-set --city " + name))
                break
            if found:
                config.update(found)
                today.save_config(config)
                good(t(f"Weather for {found['place']}", f"天气：{found['place']}"))
                break
            bad(t("There is no city with that name. Try it in English.", "没有找到这个城市，可以试试英文或拼音。"))
    if config.get("calendar"):
        good(t("Your calendar is on the badge.", "日程已经显示在胸牌上。"))
    elif yes(t("Show your next meetings on the badge? macOS then asks for access to your calendar.", "在胸牌上显示接下来的日程？macOS 会请你允许读取日历。")):
        if problem := quietly(cli.set_calendar, True, config):
            bad(problem)
        else:
            good(t("Choose Allow Full Access when macOS asks.", "macOS 询问时，选“允许完全访问”。"))
    if (Path.home() / ".claude").is_dir():
        import keybox_settings
        if keybox_settings.is_on():
            good(t("The badge can answer Claude Code.", "可以在胸牌上回答 Claude Code。"))
        elif yes(t("Answer Claude Code from the badge? This adds two hooks to ~/.claude/settings.json; keybox agents off takes them out.", "在胸牌上回答 Claude Code？会在 ~/.claude/settings.json 里加两个 hook，用 keybox agents off 可以去掉。")):
            problem = quietly(keybox_settings.switch, True)
            bad(problem) if problem else good(t("The badge can answer Claude Code.", "可以在胸牌上回答 Claude Code。"))


def hub_step(is_hub_next: bool) -> None:
    step(5, t("The hub", "hub"), t("A small program on this Mac that the badge talks to.", "在这台 Mac 上运行的小程序，胸牌靠它工作。"))
    if cli.bridge_status().get("hub"):
        good(t("It is running.", "正在运行。"))
    elif yes(t("Start it now and at every login?", "现在启动，并且每次登录自动启动？")):
        if problem := quietly(cli.hub_install, False):
            bad(problem)
            return
        good(t("It runs now, and starts by itself when you log in.", "已经启动，以后登录时会自动运行。"))
    else:
        print(t("It starts in this window now.", "接下来会在这个窗口里启动。") if is_hub_next else t("Start it with: keybox hub", "启动它：keybox hub"))
        return
    hub = wait_for(lambda: cli.bridge_status().get("hub"), 10) or {}
    if hub and not hub.get("can_type"):
        program = today.program_to_allow(sys.executable) if cli.HUB_PLIST.exists() else t("the app you started the hub in", "启动 hub 的那个 App")
        print(t(f"So that the badge can type, allow this under Accessibility: {program}", f"要让胸牌打字，请在“辅助功能”里允许：{program}"))
        if ask(t("Enter opens that page of the settings. s: skip.", "回车打开这一页设置；s：跳过。")).lower() != "s":
            subprocess.run(["/usr/bin/open", ACCESSIBILITY])


def is_new() -> bool:
    return not cli.TOKEN_FILE.exists() and not today.CONFIG.exists()


def run(is_hub_next: bool = False) -> None:
    config = today.load_config()
    use_language(config)
    print(styled("KeyBox", "1;31") + t("  Five short steps. Enter takes the suggestion, and you can run this again at any time: keybox setup", "  一共五步。直接回车就用建议的选项。以后随时可以重新运行：keybox setup"))
    print()
    try:
        config["lang"] = ["en", "zh"][choose("Language / 语言", ["English", "中文"], 2 if is_chinese else 1) - 1]
        use_language(config)
        today.save_config(config)
        has_cable = badge_step()
        wifi_step(has_cable)
        assistant_step(config)
        extras_step(config)
        hub_step(is_hub_next)
    except KeyboardInterrupt:
        raise SystemExit(t("\nStopped. What is done stays. Go on with: keybox setup", "\n已停止，做完的步骤都保留。继续设置：keybox setup")) from None
    print("\n" + styled(t("Ready.", "好了。"), "1") + " " + (t("Hold OK on the badge and say: open GitHub and start a five minute timer.", "按住胸牌的确定键，说：打开 GitHub，再倒计时五分钟。")
                                                          if models.read_key(models.chosen(config)) else t("Hold OK on the badge and speak: it types what you say.", "按住胸牌的确定键说话，它会帮你打字。")))
    print(t("More: keybox voice install (a natural voice, 2.5 GB), keybox hub-set --t212-key (your investments), docs/guide.md",
            "还可以：keybox voice install（更自然的声音，2.5 GB）、keybox hub-set --t212-key（你的投资）、docs/guide.zh-CN.md"))
