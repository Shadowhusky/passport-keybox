"""What the badge shows about money: the holdings at Trading 212, and prices of a watchlist. It only ever reads."""
from __future__ import annotations
import base64
import json
import os
import re
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from pathlib import Path

from keybox_link import cut, fit
from keybox_today import CONF_DIR, load_config

KEY_FILE = CONF_DIR / "trading212.json"
T212 = os.environ.get("KEYBOX_T212_URL", "https://live.trading212.com")
YAHOO = os.environ.get("KEYBOX_YAHOO_URL", "https://query1.finance.yahoo.com")
QUOTES = f"{YAHOO}/v8/finance/spark"
POSITIONS_S, SUMMARY_S, QUOTES_S = 1.8, 6.0, 5.0      # Trading 212 allows one request per 1 s and per 5 s
RECORD_S = 60
FOLLOW_S = 12 * 3600                                  # the watchlist is followed this long after somebody looked
OLD_S = 20 * 60                                       # without a newer price a market counts as closed
MOST, BATCH, SPARK, LINE = 40, 6, 20, 96
SIGNS = {"USD": "$", "GBP": "£", "EUR": "€", "GBX": "", "GBp": ""}
# These are the markets behind the popular CFDs. The prices are of the exchange, not the broker's own quotes.
KNOWN = {
    "gold": ("GC=F", "Gold", "黄金"), "silver": ("SI=F", "Silver", "白银"), "oil": ("CL=F", "Oil", "原油"),
    "brent": ("BZ=F", "Brent oil", "布伦特原油"), "gas": ("NG=F", "Natural gas", "天然气"),
    "us100": ("NQ=F", "US 100", "纳指 100"), "us500": ("ES=F", "US 500", "标普 500"), "us30": ("YM=F", "US 30", "道指 30"),
    "uk100": ("^FTSE", "UK 100", "富时 100"), "ger40": ("^GDAXI", "Germany 40", "德国 40"),
    "eurusd": ("EURUSD=X", "EUR/USD", "欧元/美元"), "gbpusd": ("GBPUSD=X", "GBP/USD", "英镑/美元"), "usdjpy": ("JPY=X", "USD/JPY", "美元/日元"),
    "btc": ("BTC-USD", "Bitcoin", "比特币"), "eth": ("ETH-USD", "Ethereum", "以太坊"),
}
DEFAULT = ["gold", "us100", "us500", "oil", "eurusd", "btc"]
SYMBOL = re.compile(r"[A-Za-z0-9.^=-]{1,15}")


class Refused(Exception):
    pass


class _Stay(urllib.request.HTTPRedirectHandler):
    """A redirect would carry the key to another address."""

    def redirect_request(self, *_):
        return None


_open = urllib.request.build_opener(_Stay).open


def load_key() -> tuple[str, str] | None:
    try:
        found = json.loads(KEY_FILE.read_text(encoding="utf-8"))
        return (found["key"], found["secret"]) if found.get("key") and found.get("secret") else None
    except (OSError, ValueError, KeyError, AttributeError):
        return None


def ask_t212(path: str, key: tuple[str, str]):
    login = base64.b64encode(":".join(key).encode()).decode()
    request = urllib.request.Request(f"{T212}/api/v0/equity/{path}", headers={"Authorization": f"Basic {login}", "User-Agent": "Mozilla/5.0"})
    try:
        with _open(request, timeout=8) as answer:
            return json.loads(answer.read())
    except urllib.error.HTTPError as error:
        if error.code in (401, 403):
            raise Refused from None
        raise


def ask_quotes(symbols: list[str]) -> dict:
    query = urllib.parse.urlencode({"symbols": ",".join(symbols), "interval": "5m", "range": "1d"})
    with _open(urllib.request.Request(f"{QUOTES}?{query}", headers={"User-Agent": "Mozilla/5.0"}), timeout=8) as answer:
        return json.loads(answer.read())


def ask_yahoo(path: str, **query) -> dict:
    with _open(urllib.request.Request(f"{YAHOO}/{path}?{urllib.parse.urlencode(query)}", headers={"User-Agent": "Mozilla/5.0"}), timeout=8) as answer:
        return json.loads(answer.read())


def ask_price(symbol: str) -> dict | None:
    """What is known about one symbol today, nothing when there is no such symbol."""
    try:
        return ask_yahoo(f"v8/finance/chart/{urllib.parse.quote(symbol)}", interval="5m", range="1d")["chart"]["result"][0]["meta"]
    except urllib.error.HTTPError as error:
        if error.code in (400, 404, 422):
            return None
        raise
    except (KeyError, IndexError, TypeError):
        return None


def find_symbols(name: str) -> list[str]:
    found = ask_yahoo("v1/finance/search", q=name, quotesCount=5, newsCount=0).get("quotes") or []
    return [one["symbol"] for one in found if one.get("symbol") and one.get("quoteType") in ("EQUITY", "ETF", "INDEX", "CRYPTOCURRENCY", "CURRENCY", "FUTURE", "MUTUALFUND")]


def price_words(meta: dict) -> str:
    """One line for the assistant, such as: Tesla, Inc. (TSLA, NasdaqGS): $389.99, +0.63% ..."""
    currency, now = meta.get("currency") or "", time.time()
    price, before = meta["regularMarketPrice"], meta.get("previousClose") or meta.get("chartPreviousClose")
    words = [f"{meta.get('longName') or meta.get('shortName') or meta['symbol']} ({meta['symbol']}, {meta.get('fullExchangeName') or '?'}): {money(price, currency)}"]
    if before:
        words.append(f"{percent(price, before):+.2f}% against the close before, {money(before, currency)}")
    for what, low, high in (("today", "regularMarketDayLow", "regularMarketDayHigh"), ("in 52 weeks", "fiftyTwoWeekLow", "fiftyTwoWeekHigh")):
        if meta.get(low) and meta.get(high):
            words.append(f"{what} {money(meta[low], currency)} to {money(meta[high], currency)}")
    hours = (meta.get("currentTradingPeriod") or {}).get("regular") or {}
    is_open = hours.get("start", 0) <= now < hours.get("end", now + 1)
    words.append(f"price of {time.strftime('%a %H:%M', time.localtime(meta.get('regularMarketTime') or now))}, the market is {'open' if is_open else 'closed'}")
    after = meta.get("fulldayPrice")
    if not is_open and after and after != price:
        words.append(f"outside trading hours {money(after, currency)}")
    return "; ".join(words)


def watched(config: dict) -> list[tuple[str, str, str]]:
    names = config.get("watch")
    return [KNOWN.get(str(name).lower()) or (str(name), str(name), str(name)) for name in (DEFAULT if names is None else names)][:MOST]


def number(value: float) -> str:
    size = abs(value)
    return f"{value:,.{2 if size >= 10 else 4 if size >= 0.1 else 6}f}"


def money(value: float, currency: str, places: int | None = None) -> str:
    sign = SIGNS.get(currency, currency + " ")
    words = f"{abs(value):,.{places}f}" if places is not None else f"{abs(value):,.2f}" if abs(value) >= 1 else number(abs(value))
    return ("-" if value < 0 else "") + sign + words + ("p" if currency in ("GBX", "GBp") else "")


def signed(value: float, currency: str) -> str:
    return ("+" if value > 0 else "") + money(value, currency, 2)


def percent(now: float, before: float) -> float:
    return round((now / before - 1) * 100, 2) if before else 0.0


def curve(values: list[float], count: int, mark: float | None = None) -> tuple[str, int]:
    """The values as `count` bytes of 0..100, and where `mark` lies among them, -1 = far away."""
    if len(values) < 2:
        return "", -1
    low, high = min(values), max(values)
    near = mark is not None and low - (high - low) <= mark <= high + (high - low)
    if near:
        low, high = min(low, mark), max(high, mark)
    span = high - low

    def place(value: float) -> int:
        return round((value - low) / span * 100) if span else 50

    last = len(values) - 1
    return base64.b64encode(bytes(place(values[round(i * last / (count - 1))]) for i in range(count))).decode(), place(mark) if near else -1


def clock(at: float) -> str:
    return time.strftime("%H:%M", time.localtime(at))


class Markets:
    def __init__(self, say=lambda _: None) -> None:
        self.say = say
        self.lock = threading.Lock()
        self.key: tuple[str, str] | None = None
        self.positions: list[dict] | None = None
        self.summary: dict | None = None
        self.quotes: dict = {}
        self.order: list[str] = []
        self.past: dict[str, list[tuple[float, float]]] = {}
        self.moves: dict[str, tuple[float, float]] = {}           # the price, and since when it is that
        self.day = ""
        self.looked = float("-inf")
        self.next = {"positions": 0.0, "summary": 0.0, "quotes": 0.0}
        self.state = {"positions": "", "quotes": ""}
        self.priced = {"positions": 0.0, "quotes": 0.0}
        self.asked = 0.0
        self.symbols: list[str] = []

    # Getting

    def _due(self, what: str, every: float) -> bool:
        if time.monotonic() < self.next[what]:
            return False
        self.next[what] = time.monotonic() + every
        return True

    def _failed(self, what: str, error: Exception) -> None:
        state = "refused" if isinstance(error, Refused) else "net"
        if self.state.get(what) != state:
            self.say(f"Prices ({'Trading 212' if what == 'positions' else 'markets'}): "
                     f"{'the key is refused' if state == 'refused' else 'no answer'}")
        self.state[what] = state
        self.next[what] = time.monotonic() + (60 if state == "refused" else 10)

    def _holdings(self) -> None:
        key = load_key()
        if key != self.key:
            self.key, self.positions, self.summary, self.past = key, None, None, {}
            self.next["positions"] = self.next["summary"] = 0.0
        if not key:
            return
        if self._due("positions", POSITIONS_S):
            try:
                self.positions = ask_t212("positions", key)
                self.state["positions"], self.priced["positions"] = "", time.time()
                self._remember({one["instrument"]["ticker"]: float(one["currentPrice"]) for one in self.positions})
            except (Refused, OSError, ValueError) as error:
                self._failed("positions", error)
        if self.state["positions"] != "refused" and self._due("summary", SUMMARY_S):
            try:
                self.summary = ask_t212("account/summary", key)
            except (Refused, OSError, ValueError):
                self.next["summary"] = time.monotonic() + 30      # the list alone is still of use

    def _remember(self, prices: dict[str, float]) -> None:
        now, today = time.time(), time.strftime("%F")
        if today != self.day:
            self.day, self.past = today, {}
        for name, price in prices.items():
            past, point = self.past.setdefault(name, []), (now, price)
            if self.moves.get(name, (None,))[0] != price:
                self.moves[name] = point
            if past and now - past[-1][0] < RECORD_S / 2 and len(past) > 1:
                past[-1] = (past[-1][0], point[1])
            elif len(past) == 1 and past[0][1] == point[1]:
                past[0] = point                                   # the line begins where the price begins to move
            else:
                past.append(point)

    def _prices(self) -> None:
        symbols = [one[0] for one in watched(load_config())]
        if symbols != self.symbols:
            self.symbols, self.next["quotes"] = symbols, 0.0
        if symbols and self._due("quotes", QUOTES_S):
            try:
                got = ask_quotes(symbols)
                for symbol, quote in got.items():
                    if not quote.get("close"):                    # between two sessions there is no line: the last one stays
                        old = self.quotes.get(symbol) or {}
                        quote = {**quote, "close": old.get("close") or [], "timestamp": old.get("timestamp") or []}
                    self.quotes[symbol] = quote
                self._remember({symbol: quote["fulldayPrice"] for symbol, quote in got.items() if quote.get("fulldayPrice")})
                self.state["quotes"], self.priced["quotes"] = "", time.time()
            except (OSError, ValueError, AttributeError) as error:
                self._failed("quotes", error)

    def run(self, stop: threading.Event) -> None:
        """Remembers the prices of the holdings, for the charts of the day. Nobody else is told what is held."""
        while not stop.wait(RECORD_S):
            try:
                with self.lock:
                    self._holdings()
                    if time.monotonic() - self.looked < FOLLOW_S:
                        self._prices()
            except Exception as error:
                self.say(f"Prices: {type(error).__name__}")

    # Telling

    def _line(self, symbol: str) -> list[tuple[float, float]]:
        quote = self.quotes.get(symbol) or {}
        line = [(at, value) for at, value in zip(quote.get("timestamp") or [], quote.get("close") or []) if value is not None]
        return line or self.past.get(symbol, [])                  # futures come without a line at times: then our own

    def _held(self) -> list[dict]:
        if time.monotonic() - self.asked > 10:                    # the rows keep their places while somebody looks
            self.order = []
        self.asked = time.monotonic()
        rank = {ticker: i for i, ticker in enumerate(self.order)}
        rows = sorted(self.positions or [], key=lambda one: (rank.get(one["instrument"]["ticker"], len(rank)), -(one["walletImpact"]["currentValue"] or 0)))
        self.order = [one["instrument"]["ticker"] for one in rows]
        return rows

    def _held_row(self, one: dict) -> dict:
        impact, thing = one["walletImpact"], one["instrument"]
        cost = impact["totalCost"] or 0
        return {"k": zlib.crc32(thing["ticker"].encode()), "n": cut(thing["name"], 44), "s": f"{one['quantity']:,.4f}".rstrip("0").rstrip("."),
                "p": money(one["currentPrice"], thing["currency"]), "c": round((impact["unrealizedProfitLoss"] or 0) / cost * 100, 2) if cost else 0.0}

    def _watched_row(self, symbol: str, name: str) -> dict | None:
        quote, line = self.quotes.get(symbol) or {}, self._line(symbol)
        price = quote.get("fulldayPrice") or (line[-1][1] if line else None)
        before = quote.get("previousClose") or quote.get("chartPreviousClose")
        if price is None:
            return None
        last = line[-1][0] if quote.get("close") else self.moves.get(symbol, (0, time.time()))[1]
        closed = time.time() - last > OLD_S
        return {"k": zlib.crc32(symbol.encode()), "n": cut(name, 44), "s": "late" if symbol.endswith("=F") else "", "p": number(price), "c": percent(price, before) if before else 0.0,
                "l": curve([value for _, value in line], SPARK)[0], **({"z": True} if closed else {})}

    def _head(self, tab: int, what: str, rows: int) -> dict:
        ready = bool(self.positions is not None if tab == 0 else self.quotes)
        state = "key" if tab == 0 and not self.key else "off" if tab and not self.symbols else self.state[what]
        head = {"t": "mkt", "tab": tab, "st": state, "has": ready and state not in ("key", "off", "refused"), "n": rows}
        if state == "net" and self.priced[what]:
            head["at"] = clock(self.priced[what])
        return head

    def _list(self, tab: int, chinese: bool) -> list[dict]:
        if tab == 0:
            held = self._held()
            rows = [self._held_row(one) for one in held[:MOST]]
            if len(held) > MOST:
                rest = held[MOST - 1:]
                value, gain = (sum(one["walletImpact"][key] or 0 for one in rest) for key in ("currentValue", "unrealizedProfitLoss"))
                rows[-1] = {"k": 0, "n": f"另外 {len(rest)} 只" if chinese else f"{len(rest)} smaller ones", "s": "",
                            "p": money(value, rest[0]["walletImpact"]["currency"]), "c": round(gain / (value - gain) * 100, 2) if value != gain else 0.0}
        else:
            rows = [row for symbol, name, local in watched(load_config()) if (row := self._watched_row(symbol, local if chinese else name))]
        head = self._head(tab, "quotes" if tab else "positions", len(rows))
        if tab == 0 and head["has"]:
            total = (self.summary or {}).get("totalValue")
            part = (self.summary or {}).get("investments") or {}
            currency = (self.summary or {}).get("currency") or (self.positions[0]["walletImpact"]["currency"] if self.positions else "GBP")
            gain = part.get("unrealizedProfitLoss", sum(one["walletImpact"]["unrealizedProfitLoss"] or 0 for one in self.positions))
            cost = part.get("totalCost", sum(one["walletImpact"]["totalCost"] or 0 for one in self.positions))
            value = total if total is not None else cost + gain
            head |= {"sum": money(value, currency, 2), "g": signed(gain, currency), "c": round(gain / cost * 100, 2) if cost else 0.0}
        return [{**head, "i": at, "r": rows[at:at + BATCH]} for at in range(0, max(len(rows), 1), BATCH)]

    def _detail(self, tab: int, key: int, chinese: bool) -> dict | None:
        if tab == 0:
            for one in self.positions or []:
                if zlib.crc32(one["instrument"]["ticker"].encode()) == key:
                    row, line = self._held_row(one), self.past.get(one["instrument"]["ticker"], [])
                    impact, mark = one["walletImpact"], one["averagePricePaid"]
                    facts = [row["s"], money(impact["currentValue"] or 0, impact["currency"], 2), money(mark, one["instrument"]["currency"])]
                    extra = {"g": signed(impact["unrealizedProfitLoss"] or 0, impact["currency"])}
                    break
            else:
                return None
        else:
            for symbol, name, local in watched(load_config()):
                if zlib.crc32(symbol.encode()) == key and (row := self._watched_row(symbol, local if chinese else name)):
                    line, quote = self._line(symbol), self.quotes[symbol]
                    values, mark = [value for _, value in line], quote.get("previousClose") or quote.get("chartPreviousClose")
                    facts = [number(min(values)) if values else "", number(max(values)) if values else "", number(mark) if mark else ""]
                    extra = {"z": True} if row.get("z") else {}
                    break
            else:
                return None
        drawn, place = curve([value for _, value in line], LINE, mark)
        message = {"t": "mkt1", "tab": tab, "k": key, "n": row["n"], "p": row["p"], "c": row["c"], "f": facts, "l": drawn, "m": place, **extra}
        if drawn:
            message |= {"from": clock(line[0][0]), "to": clock(line[-1][0])}
        return message

    # For the assistant, in words

    def _held_words(self, one: dict, is_hidden: bool) -> str:
        impact, thing, paid = one["walletImpact"], one["instrument"], one["averagePricePaid"]
        cost, gain, past = impact["totalCost"] or 0, impact["unrealizedProfitLoss"] or 0, self.past.get(thing["ticker"]) or []
        words = [f"{thing['name']} ({thing['ticker'].split('_')[0]}): now {money(one['currentPrice'], thing['currency'])}"]
        if not is_hidden:
            words.append(f"{one['quantity']:,.4f}".rstrip("0").rstrip(".") + f" shares worth {money(impact['currentValue'] or 0, impact['currency'], 2)}, bought at {money(paid, thing['currency'])} on average")
        words.append(f"{gain / cost * 100 if cost else 0:+.2f}% since bought" + ("" if is_hidden else f" ({signed(gain, impact['currency'])})"))
        if len(past) > 1:
            words.append(f"{percent(one['currentPrice'], past[0][1]):+.2f}% since {clock(past[0][0])} today")
        return ", ".join(words)

    def _no_holdings(self) -> str:
        if not self.key:
            return "No Trading 212 key is set on this Mac. The owner turns it on in Terminal with: keybox hub-set --t212-key"
        if self.state["positions"] == "refused":
            return "Trading 212 refuses the key. It needs a live Invest or ISA account and the permissions Account data and Portfolio."
        return "Trading 212 does not answer now." if self.positions is None else ""

    def tell_holdings(self, is_hidden: bool) -> tuple[str, bool]:
        with self.lock:
            self._holdings()
            if problem := self._no_holdings():
                return problem, False
            rows = sorted(self.positions, key=lambda one: -(one["walletImpact"]["currentValue"] or 0))
            account, part = self.summary or {}, (self.summary or {}).get("investments") or {}
            currency = account.get("currency") or (rows[0]["walletImpact"]["currency"] if rows else "GBP")
            gain, cost = (part.get(name) if part.get(name) is not None else sum(one["walletImpact"][name] or 0 for one in rows) for name in ("unrealizedProfitLoss", "totalCost"))
            head = [f"Trading 212, {len(rows)} holdings, prices of {clock(self.priced['positions'])}", f"all together {gain / cost * 100 if cost else 0:+.2f}% since bought"]
            if not is_hidden:
                head[1] += f" ({signed(gain, currency)})"
                head.append(f"account worth {money(account['totalValue'], currency, 2)}" if account.get("totalValue") is not None else f"worth {money(cost + gain, currency, 2)}")
                cash = (account.get("cash") or {}).get("availableToTrade")
                head += [f"of it free cash {money(cash, currency, 2)}"] if cash is not None else []
            return "; ".join(head) + "\n" + "\n".join(self._held_words(one, is_hidden) for one in rows), True

    def _held_as(self, name: str, symbol: str) -> list[dict]:
        """Trading 212 writes TSLA_US_EQ and VODl_EQ for what Yahoo calls TSLA and VOD.L."""
        def is_it(one: dict) -> bool:
            ticker, called = one["instrument"]["ticker"], one["instrument"]["name"]
            same = re.sub(r"[a-z]$", "", ticker.split("_")[0]) == symbol.split(".")[0].upper() and ("_US_" in ticker) == ("." not in symbol)
            return same or len(name) > 2 and bool(re.search(rf"\b{re.escape(name)}\b", called, re.I))

        return [one for one in self.positions or [] if is_it(one)]

    def tell_price(self, name: str, symbol: str, is_hidden: bool) -> tuple[str, bool]:
        """Yahoo is asked about what the owner asked about. It is not told whether they hold it."""
        known = KNOWN.get(symbol.lower()) or KNOWN.get(name.lower())
        symbol = known[0] if known else symbol
        lines, problem = [], f"No price found for {name} ({symbol}). Check the symbol with web_search, as Yahoo Finance writes it."
        try:
            meta = ask_price(symbol) if re.fullmatch(r"[A-Za-z0-9.^=-]{1,20}", symbol) else None
            if not meta:
                found = find_symbols(name)
                meta = ask_price(found[0]) if found else None
            if meta and meta.get("regularMarketPrice") is not None:
                symbol = meta["symbol"]
                lines.append(price_words(meta) + ("; futures, about 10 minutes late" if symbol.endswith("=F") else ""))
        except (OSError, ValueError):
            problem = "Yahoo Finance does not answer now."
        if not known:
            with self.lock:
                self._holdings()
                lines += ["The owner holds it at Trading 212: " + self._held_words(one, is_hidden) for one in self._held_as(name, symbol)]
        return ("\n".join(lines), True) if lines else (problem, False)

    def tell_watched(self) -> tuple[str, bool]:
        with self.lock:
            self.looked = time.monotonic()
            self._prices()
            if not self.symbols:
                return "The owner follows no markets.", True
            rows = [(name, symbol, row) for symbol, name, _ in watched(load_config()) if (row := self._watched_row(symbol, name))]
            if not rows:
                return "Yahoo Finance does not answer now.", False
            return "\n".join(f"{name} ({symbol}): {row['p']}, {row['c']:+.2f}% against the close before{', closed' if row.get('z') else ''}{', about 10 minutes late' if row['s'] else ''}" for name, symbol, row in rows), True

    def answer(self, given: dict) -> list[dict]:
        tab, chinese = 1 if given.get("tab") == 1 else 0, given.get("l") == "zh"
        with self.lock:
            if tab:
                self.looked = time.monotonic()
                self._prices()
            else:
                self._holdings()
            messages = self._list(tab, chinese)
            if isinstance(given.get("k"), int) and (one := self._detail(tab, given["k"], chinese)):
                messages.append(one)
        return [fit(message) for message in messages]
