"""Settings of the hub, and what the badge shows about today: calendar and weather."""
from __future__ import annotations
import json
import os
import subprocess
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from keybox_link import cut

CONF_DIR = Path.home() / ".config" / "keybox"
CONFIG = CONF_DIR / "hub.json"
CALENDAR_APP = CONF_DIR / "KeyBox Calendar.app"
CALENDAR_JSON = CONF_DIR / "calendar.json"
BUILD_CALENDAR = Path(__file__).resolve().parent / "build_calendar_app.sh"
CALENDAR_EVERY = 120
WEATHER_EVERY = 20 * 60
WEATHER_RETRY = 60
WEATHER_OLD = 3 * 3600
RAIN_AHEAD = 12 * 3600

SKY = {0: "clear", 1: "mostly clear", 2: "partly cloudy", 3: "overcast", 45: "fog", 48: "freezing fog", 51: "light drizzle", 53: "drizzle", 55: "heavy drizzle", 56: "freezing drizzle", 57: "freezing drizzle",
       61: "light rain", 63: "rain", 65: "heavy rain", 66: "freezing rain", 67: "freezing rain", 71: "light snow", 73: "snow", 75: "heavy snow", 77: "snow grains",
       80: "light showers", 81: "showers", 82: "heavy showers", 85: "snow showers", 86: "heavy snow showers", 95: "thunderstorm", 96: "thunderstorm with hail", 99: "thunderstorm with hail"}


def load_config() -> dict:
    try:
        config = json.loads(CONFIG.read_text(encoding="utf-8"))
        return config if isinstance(config, dict) else {}
    except (OSError, ValueError):
        return {}


def save_config(config: dict) -> None:
    CONF_DIR.mkdir(parents=True, exist_ok=True)
    new = CONFIG.with_suffix(".new")
    fd = os.open(new, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as file:
        json.dump(config, file, ensure_ascii=False, indent=2)
    os.replace(new, CONFIG)


def program_to_allow(python: str) -> Path:
    """What macOS lists under Accessibility. Python of Homebrew runs as an app inside of its framework."""
    real = Path(python).resolve()
    app = real.parent.parent / "Resources" / "Python.app"
    return app if app.exists() else real


def notes_path(config: dict) -> Path:
    return Path(config.get("notes") or Path.home() / "KeyBox Notes.md").expanduser()


def fetch(url: str, **query) -> dict:
    request = urllib.request.Request(f"{url}?{urllib.parse.urlencode(query)}", headers={"User-Agent": "weather-client/1.0"})
    with urllib.request.urlopen(request, timeout=15) as answer:
        return json.loads(answer.read().decode("utf-8"))


def find_city(name: str) -> dict | None:
    found = fetch("https://geocoding-api.open-meteo.com/v1/search", name=name, count=1, language="en", format="json").get("results")
    if not found:
        return None
    one = found[0]
    place = ", ".join(dict.fromkeys(filter(None, (one.get("name"), one.get("admin1"), one.get("country")))))
    return {"city": name, "place": place, "lat": one["latitude"], "lon": one["longitude"]}


def weather_from(answer: dict, now: float) -> dict:
    current, daily, hourly = answer["current"], answer["daily"], answer["hourly"]
    weather = {"temp": round(current["temperature_2m"]), "high": round(daily["temperature_2m_max"][0]),
               "low": round(daily["temperature_2m_min"][0]), "code": int(current["weather_code"]), "rain": 0}
    if (current.get("precipitation") or 0) >= 0.1:
        return weather
    for at, amount, chance in zip(hourly["time"], hourly["precipitation"], hourly["precipitation_probability"]):
        # Each value is the sum of the hour that ends then.
        if at > now and at - 3600 <= now + RAIN_AHEAD and (amount or 0) >= 0.1 and (chance is None or chance >= 40):
            weather["rain"] = int(max(at - 3600, now))
            break
    return weather


def open_calendar_app() -> None:
    """In the background: it never comes to the front, and has no window."""
    subprocess.run(["/usr/bin/open", "-g", "-j", str(CALENDAR_APP), "--args", "--out", str(CALENDAR_JSON)], capture_output=True, timeout=20)


class Today:
    """Call `refresh` now and then. It does what is due."""

    def __init__(self) -> None:
        self.config = load_config()
        self._mark = None
        self._weather: dict | None = None
        self._weather_at = self._weather_next = self._calendar_next = 0.0
        self.weather_error = ""

    def refresh(self) -> None:
        now = time.time()
        self._read_config()
        if self.config.get("calendar") and now >= self._calendar_next:
            self._calendar_next = now + CALENDAR_EVERY
            if CALENDAR_APP.exists():
                try:
                    open_calendar_app()
                except (OSError, subprocess.SubprocessError):
                    pass
        if "lat" in self.config and now >= self._weather_next:
            try:
                answer = fetch(os.environ.get("KEYBOX_WEATHER_URL", "https://api.open-meteo.com/v1/forecast"),
                               latitude=self.config["lat"], longitude=self.config["lon"], timeformat="unixtime", timezone="auto",
                               current="temperature_2m,weather_code,precipitation", hourly="precipitation,precipitation_probability",
                               daily="temperature_2m_max,temperature_2m_min", forecast_days=2)
                self._weather, self._weather_at, self.weather_error = weather_from(answer, now), now, ""
                self._weather_next = now + WEATHER_EVERY
            except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
                self.weather_error = type(error).__name__
                self._weather_next = now + WEATHER_RETRY

    def _read_config(self) -> None:
        try:
            mark = CONFIG.stat().st_mtime_ns
        except OSError:
            mark = 0
        if mark != self._mark:
            before = self.config
            self._mark, self.config = mark, load_config()
            if any(before.get(key) != self.config.get(key) for key in ("lat", "lon")):
                self._weather, self._weather_next = None, 0.0
            if self.config.get("calendar") and not before.get("calendar"):
                self._calendar_next = 0.0

    def calendar(self) -> tuple[str, list[dict]]:
        if not self.config.get("calendar"):
            return "off", []
        try:
            found = json.loads(CALENDAR_JSON.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return "off", []
        if found.get("cal") != "ok":
            return "denied", []
        now = time.time()
        return "ok", [{"at": e["at"], "end": e["end"], "name": cut(" ".join(e["name"].split()), 90, "…"), "where": cut(" ".join(e["where"].split()), 60, "…")}
                      for e in found.get("events", []) if e["end"] > now][:4]

    def words(self) -> str:
        """The same for the assistant."""
        def when(at: float) -> str:
            return time.strftime("%a %H:%M", time.localtime(at))

        state, events = self.calendar()
        lines = {"off": ["The calendar is off. The owner turns it on in Terminal with: keybox hub-set --calendar on"], "denied": ["macOS does not let KeyBox read the calendar (System Settings, Privacy & Security, Calendars)."]}.get(
            state, [f"Calendar, the next events until the end of tomorrow, at most four: {'' if events else 'none'}"])
        lines += [f"- {when(one['at'])} to {when(one['end'])}: {one['name']}{', ' + one['where'] if one['where'] else ''}" for one in events]
        sky = self._weather
        if "lat" not in self.config:
            lines.append("No city is set for the weather.")
        elif not sky or time.time() - self._weather_at > WEATHER_OLD:
            lines.append("The weather service has not answered yet.")
        else:
            lines.append(f"Weather in {self.config.get('place') or self.config.get('city')} at {when(self._weather_at)}: {SKY.get(sky['code'], 'unknown sky')}, {sky['temp']} °C now, {sky['low']} to {sky['high']} °C today, "
                         + (f"rain from {when(sky['rain'])}" if sky["rain"] else "it rains or snows now" if sky["code"] >= 51 else "no rain expected in the next 12 hours"))
        return "\n".join(lines)

    def message(self) -> dict:
        state, events = self.calendar()
        message = {"t": "today", "cal": state, "events": events}
        if self._weather and "lat" in self.config and time.time() - self._weather_at < WEATHER_OLD:
            message["wx"] = self._weather
        if "lat" in self.config:
            message["at"] = [round(self.config["lat"]), round(self.config["lon"])]
        return message
