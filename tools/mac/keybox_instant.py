"""Short orders that leave nothing to think about. They are carried out at once, without asking a model."""
from __future__ import annotations
import re

DIGITS = {"零": 0, "〇": 0, "一": 1, "二": 2, "两": 2, "三": 3, "四": 4, "五": 5, "六": 6, "七": 7, "八": 8, "九": 9}
WORDS = {name: n for n, name in enumerate("zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen".split())}
WORDS |= {name: n * 10 for n, name in enumerate("twenty thirty forty fifty sixty seventy eighty ninety".split(), 2)} | {"a": 1, "an": 1, "hundred": 100}
ZH_N = r"(?:\d+|[零〇一二两三四五六七八九十百]+)"
EN_N = rf"(?:\d+|(?:{'|'.join(sorted(WORDS, key=len, reverse=True))})(?:[ -](?:one|two|three|four|five|six|seven|eight|nine))?)"
ZH_TIME = rf"(?:(?P<h>{ZH_N}|半)个?(?P<hh>半)?小时)?(?:(?P<m>{ZH_N}|半)分(?:钟(?P<mh>半)?|(?P<mh2>半))?)?(?:(?P<s>{ZH_N})秒钟?)?"
EN_TIME = rf"(?:(?P<h>{EN_N}|half an) hours?(?P<hh> and a half)?)?(?: and | )?(?:(?P<m>{EN_N}|half a) minutes?(?P<mh> and a half)?)?(?: and | )?(?:(?P<s>{EN_N}) seconds?)?"
TIMERS = [re.compile(one) for one in (
    rf"(?:设置?|设定|定|开始?|来)?(?:一个(?!半)|个)?{ZH_TIME}的?(?:倒计时|计时器?|定时器?)", rf"(?:设置?|设定|开始?)?(?:一?个)?(?:倒计时|计时器?|定时器?){ZH_TIME}",
    rf"(?:set |start )?(?:a |the )?timer (?:for |of )?{EN_TIME}", rf"(?:set |start )?(?:a |an )?{EN_TIME} timer")]
VOLUME = [re.compile(one) for one in (rf"(?:把)?(?:电脑|mac)?的?(?:声音|音量)(?:调|设|开)?(?:到|成|为|至)?(?:百分之)?(?P<n>{ZH_N})%?", rf"(?:set |turn )?(?:the )?(?:mac )?volume (?:to |at )?(?P<n>{EN_N})(?: ?%| percent)?")]
SIMPLE = [(re.compile(what), do) for what, do in (
    (r"(?:播放?|放|听|切到?|换)?下一?[首曲](?:歌曲?|音乐)?|切歌|换一?首歌?|(?:play )?(?:the )?next (?:song|track)|skip(?: this)?(?: song| track)?", ("next", 1, "下一首", "Next song")),
    (r"(?:播放?|放|听|切到?|换)?上一?[首曲](?:歌曲?|音乐)?|(?:play )?(?:the )?(?:previous|last) (?:song|track)", ("prev", 1, "上一首", "Previous song")),
    (r"(?:电脑|mac)?的?(?:声音|音量)(?:调|开)?(?:再)?(?:大|高)一?点儿?|(?:调|开)?大声一?点|(?:turn (?:it|the volume) up|(?:make it )?louder|volume up)(?: a (?:bit|little))?", ("vol_up", 2, "大声了一点", "A little louder")),
    (r"(?:电脑|mac)?的?(?:声音|音量)(?:调|开)?(?:再)?(?:小|低)一?点儿?|(?:调)?小声一?点|(?:turn (?:it|the volume) down|(?:make it )?(?:quieter|softer)|volume down)(?: a (?:bit|little))?", ("vol_down", 2, "小声了一点", "A little quieter")),
    (r"(?:把?(?:电脑|屏幕|mac))?锁(?:屏|定|上|起来|电脑|屏幕|mac)|锁定(?:电脑|屏幕|mac)|lock (?:my |the )?(?:mac|screen|computer)", ("lock", 1, "锁好了", "Locked")),
)]
PAGES = {"torch": "手电筒|手电|flashlight|torch", "sonar_distance": "声呐|声呐测距|测距|sonar", "air_organ": "隔空琴|air organ", "investments": "投资|投资行情|持仓|investments|my investments",
         "markets": "行情|自选|markets", "mac_status": "mac状态|电脑状态|mac status", "badge_vitals": "胸牌状态|vitals|badge vitals", "name_card": "名片|我的名片|name card|my name card",
         "timer": "计时器|秒表|timer|stopwatch", "alarm": "闹钟|alarm", "games": "游戏|games", "settings": "胸牌设置|badge settings", "scoreboard": "记分牌|scoreboard", "login_codes": "验证码|login codes"}
OPEN = re.compile(r"(?:打开|显示)(?:胸牌的|我的)?(?P<zh>.+?)(?:页面?|界面)?|(?:open|show me|show) (?:the )?(?P<en>.+)")
POLITE = re.compile(r"^(?:请|麻烦|帮我|给我|你|hey |ok |okay |please |can you |could you )+|(?:吧|一下|谢谢|呀|啊| please| thanks| thank you| for me)+$")


def number(word: str | None) -> int:
    """12, 十二, twelve"""
    if not word:
        return 0
    if word.isdigit():
        return int(word)
    if re.fullmatch(r"[a-z -]+", word):
        return sum(WORDS.get(one, 0) for one in re.split(r"[ -]", word))
    total = last = 0
    for one in word:
        if one in "十百":
            total += (last or 1) * (10 if one == "十" else 100)
            last = 0
        else:
            last = DIGITS[one]
    return total + last


def seconds(found: re.Match) -> int:
    part = found.groupdict()
    half = lambda word, unit: unit // 2 if word and ("半" in word or word.startswith("half")) else number(word) * unit
    return half(part["h"], 3600) + (1800 if part["hh"] else 0) + half(part["m"], 60) + (30 if part["mh"] or part.get("mh2") else 0) + number(part["s"])


def spoken_time(total: int, is_chinese: bool) -> str:
    parts = [(total // 3600, "小时", "h"), (total % 3600 // 60, "分钟", "min"), (total % 60, "秒", "s")]
    return " ".join(f"{n} {zh if is_chinese else en}" for n, zh, en in parts if n)


def order(heard: str) -> tuple[str, dict] | None:
    """The tool and what to give it, when the whole sentence is one of these orders."""
    is_chinese = bool(re.search(r"[\u4e00-\u9fff]", heard))
    plain = re.sub(r"[。，、！？,.!?“”\"]+", " ", heard).strip().lower()
    plain = POLITE.sub("", POLITE.sub("", plain)).strip()
    plain = re.sub(r"\s+", "" if is_chinese else " ", plain)
    say = lambda zh, en: zh if is_chinese else en
    for one in TIMERS:
        if (found := one.fullmatch(plain)) and 1 <= (wait := seconds(found)) < 86400:
            return "start_timer", {"seconds": wait, "then": say("倒计时 ", "Timer: ") + spoken_time(wait, is_chinese)}
    for one in VOLUME:
        if (found := one.fullmatch(plain)) and (loud := number(found["n"])) <= 100:
            return "run_command", {"command": f'osascript -e "set volume output volume {loud}"', "purpose": say("调音量", "Setting the volume"), "then": say(f"音量 {loud}%", f"Volume {loud}%")}
    for what, (action, times, zh, en) in SIMPLE:
        if what.fullmatch(plain):
            return "mac_control", {"action": action, "times": times, "then": say(zh, en)}
    if found := OPEN.fullmatch(plain):
        for page, names in PAGES.items():
            if (found["zh"] or found["en"]) in names.split("|"):
                return "open_badge_page", {"page": page, "then": "OK"}
    return None
