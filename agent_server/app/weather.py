"""Weather tool backend.

Two providers are supported:

* QWeather (和风天气) when ``QWEATHER_API_KEY`` is configured.  The API key is
  sent in the ``X-QW-Api-Key`` header and the host can be pointed at a
  dedicated QWeather API host.
* Open-Meteo by default.  It needs no key and is good enough for a toy; QWeather
  is preferred when configured because it is faster and more reliable from
  mainland China.

Both providers are normalised to the same compact JSON shape so the LLM does
not have to care where the data came from.
"""
from __future__ import annotations

import asyncio
import datetime as dt
import logging
import time
from typing import Any

import httpx

from .settings import Settings

logger = logging.getLogger(__name__)

OPEN_METEO_GEOCODE_URL = "https://geocoding-api.open-meteo.com/v1/search"
OPEN_METEO_FORECAST_URL = "https://api.open-meteo.com/v1/forecast"

_WEEKDAY_PREFIX = "一二三四五六日"
_FORECAST_LABELS = ("今天", "明天", "后天")

_WMO_TEXT: dict[int, str] = {
    0: "晴",
    1: "晴朗",
    2: "多云",
    3: "阴",
    45: "雾",
    48: "雾凇",
    51: "小毛毛雨",
    53: "毛毛雨",
    55: "大毛毛雨",
    56: "冻毛毛雨",
    57: "强冻毛毛雨",
    61: "小雨",
    63: "中雨",
    65: "大雨",
    66: "冻雨",
    67: "强冻雨",
    71: "小雪",
    73: "中雪",
    75: "大雪",
    77: "雪粒",
    80: "小阵雨",
    81: "阵雨",
    82: "强阵雨",
    85: "小阵雪",
    86: "强阵雪",
    95: "雷阵雨",
    96: "雷阵雨伴冰雹",
    99: "强雷阵雨伴冰雹",
}


class WeatherError(RuntimeError):
    """A user-safe weather lookup failure."""


def _round_int(value: Any, default: int | None = None) -> int | None:
    if value is None:
        return default
    try:
        return int(round(float(value)))
    except (TypeError, ValueError):
        return default


def _round_float(value: Any, digits: int = 1, default: float | None = None) -> float | None:
    if value is None:
        return default
    try:
        return round(float(value), digits)
    except (TypeError, ValueError):
        return default


def _wind_scale(kmh: Any) -> int | None:
    try:
        speed = float(kmh)
    except (TypeError, ValueError):
        return None
    thresholds = (1, 6, 12, 20, 29, 39, 50, 62, 75, 89, 103, 118)
    for level, limit in enumerate(thresholds):
        if speed < limit:
            return level
    return 12


def _weekday(date_text: str) -> str:
    try:
        date = dt.date.fromisoformat(date_text[:10])
    except ValueError:
        return ""
    return "周" + _WEEKDAY_PREFIX[date.weekday()]


def _weather_text(code: Any) -> str:
    try:
        return _WMO_TEXT.get(int(code), "未知天气")
    except (TypeError, ValueError):
        return "未知天气"


def _format_time(value: Any) -> str:
    text = str(value or "").strip()
    if not text:
        return ""
    # "2026-12-09T23:15+08:00" -> "2026-12-09 23:15"
    if "T" in text:
        text = text.replace("T", " ")
    return text[:16]


def _candidate_names(city: str) -> list[str]:
    city = city.strip()
    candidates = [city]
    for suffix in ("市", "县", "区"):
        if city.endswith(suffix) and len(city) > len(suffix):
            candidates.append(city[: -len(suffix)])
            break
    if not city.endswith(("市", "县", "区")) and len(city) >= 2:
        candidates.append(city + "市")
    seen: set[str] = set()
    result: list[str] = []
    for item in candidates:
        item = item.strip()
        if item and item not in seen:
            seen.add(item)
            result.append(item)
    return result[:2]


def _region_text(*parts: Any) -> str:
    values: list[str] = []
    for part in parts:
        text = str(part or "").strip()
        if text and text not in values:
            values.append(text)
    return "，".join(values)


class WeatherService:
    """Async weather lookup with a small in-memory cache."""

    def __init__(self, settings: Settings, client: httpx.AsyncClient | None = None):
        self._settings = settings
        self._client = client or httpx.AsyncClient(
            timeout=settings.tool_timeout,
            headers={"User-Agent": "bk7258-wss-agent/1.3"},
        )
        self._owns_client = client is None
        self._cache: dict[str, tuple[float, dict]] = {}
        self._cache_ttl = 300.0

    async def aclose(self) -> None:
        if self._owns_client:
            await self._client.aclose()

    async def get_weather(self, city: str | None = None, days: int = 2) -> dict:
        city = (city or self._settings.default_city or "西安").strip()
        if not city:
            city = "西安"
        try:
            days = int(days or 2)
        except (TypeError, ValueError):
            days = 2
        days = max(1, min(days, 3))

        cache_key = f"{city.lower()}|{days}"
        cached = self._cache.get(cache_key)
        if cached is not None and time.monotonic() - cached[0] < self._cache_ttl:
            logger.info("weather cache hit: %s", city)
            return cached[1]

        result: dict | None = None
        if self._settings.qweather_api_key:
            try:
                result = await self._fetch_qweather(city, days)
            except Exception as exc:
                logger.warning("QWeather failed, falling back to Open-Meteo: %s", exc)

        if result is None:
            result = await self._fetch_open_meteo(city, days)

        if len(self._cache) >= 64:
            self._cache.clear()
        self._cache[cache_key] = (time.monotonic(), result)
        return result

    # ------------------------------------------------------------------
    # QWeather
    # ------------------------------------------------------------------
    def _qweather_host(self) -> str:
        host = (self._settings.qweather_api_host or "devapi.qweather.com").strip().rstrip("/")
        if not host.startswith(("http://", "https://")):
            host = "https://" + host
        return host

    async def _fetch_qweather(self, city: str, days: int) -> dict:
        host = self._qweather_host()
        headers = {"X-QW-Api-Key": self._settings.qweather_api_key}
        geo = await self._get_json(
            f"{host}/geo/v2/city/lookup",
            params={"location": city, "number": 1, "lang": "zh"},
            headers=headers,
        )
        if str(geo.get("code")) != "200" or not geo.get("location"):
            raise WeatherError(f"没有找到 {city}")

        location = geo["location"][0]
        location_id = str(location.get("id") or "")
        if not location_id:
            raise WeatherError("和风天气没有返回城市编号")

        now_task = self._get_json(
            f"{host}/v7/weather/now",
            params={"location": location_id, "lang": "zh"},
            headers=headers,
        )
        daily_task = self._get_json(
            f"{host}/v7/weather/3d",
            params={"location": location_id, "lang": "zh"},
            headers=headers,
        )
        now_data, daily_data = await asyncio.gather(now_task, daily_task)
        if str(now_data.get("code")) != "200" or str(daily_data.get("code")) != "200":
            raise WeatherError(
                f"和风天气返回错误 {now_data.get('code') or daily_data.get('code')}"
            )

        now = now_data.get("now") or {}
        daily_items = (daily_data.get("daily") or [])[:days]

        current = {
            "weather": str(now.get("text") or "未知天气"),
            "temperature_c": _round_int(now.get("temp")),
            "feels_like_c": _round_int(now.get("feelsLike")),
            "humidity_pct": _round_int(now.get("humidity")),
            "wind": f"{now.get('windDir') or ''}{now.get('windScale') or ''}级",
            "wind_kmh": _round_int(now.get("windSpeed")),
            "precipitation_mm": _round_float(now.get("precip"), 1, 0.0),
        }

        forecast: list[dict] = []
        for index, item in enumerate(daily_items):
            date_text = str(item.get("fxDate") or "")
            forecast.append(
                {
                    "date": date_text,
                    "weekday": _weekday(date_text),
                    "label": _FORECAST_LABELS[index] if index < len(_FORECAST_LABELS) else f"第{index + 1}天",
                    "weather": str(item.get("textDay") or "未知天气"),
                    "min_c": _round_int(item.get("tempMin")),
                    "max_c": _round_int(item.get("tempMax")),
                    "precip_mm": _round_float(item.get("precip"), 1),
                    "uv_index": _round_int(item.get("uvIndex")),
                }
            )

        return {
            "city": str(location.get("name") or city),
            "region": _region_text(location.get("adm1"), location.get("adm2")),
            "country": str(location.get("country") or ""),
            "source": "qweather",
            "timezone": str(location.get("tz") or self._settings.timezone),
            "observed_at": _format_time(now.get("obsTime")),
            "current": current,
            "forecast": forecast,
        }

    # ------------------------------------------------------------------
    # Open-Meteo
    # ------------------------------------------------------------------
    async def _fetch_open_meteo(self, city: str, days: int) -> dict:
        geo = await self._geocode_open_meteo(city)
        latitude = geo.get("latitude")
        longitude = geo.get("longitude")
        if latitude is None or longitude is None:
            raise WeatherError("城市坐标无效")

        data = await self._get_json(
            OPEN_METEO_FORECAST_URL,
            params={
                "latitude": latitude,
                "longitude": longitude,
                "current": (
                    "temperature_2m,apparent_temperature,relative_humidity_2m,"
                    "weather_code,wind_speed_10m,precipitation"
                ),
                "daily": (
                    "weather_code,temperature_2m_max,temperature_2m_min,"
                    "precipitation_probability_max,precipitation_sum"
                ),
                "timezone": "auto",
                "forecast_days": days,
            },
        )

        current_data = data.get("current") or {}
        if not current_data:
            raise WeatherError("天气服务没有返回当前天气")

        wind_kmh = _round_int(current_data.get("wind_speed_10m"))
        wind_level = _wind_scale(current_data.get("wind_speed_10m"))
        current = {
            "weather": _weather_text(current_data.get("weather_code")),
            "temperature_c": _round_int(current_data.get("temperature_2m")),
            "feels_like_c": _round_int(current_data.get("apparent_temperature")),
            "humidity_pct": _round_int(current_data.get("relative_humidity_2m")),
            "wind": f"{wind_level}级" if wind_level is not None else "",
            "wind_kmh": wind_kmh,
            "precipitation_mm": _round_float(current_data.get("precipitation"), 1, 0.0),
        }

        daily = data.get("daily") or {}
        dates = daily.get("time") or []
        codes = daily.get("weather_code") or []
        highs = daily.get("temperature_2m_max") or []
        lows = daily.get("temperature_2m_min") or []
        rain_probs = daily.get("precipitation_probability_max") or []
        rain_sums = daily.get("precipitation_sum") or []

        forecast: list[dict] = []
        for index, date_text in enumerate(dates[:days]):
            forecast.append(
                {
                    "date": date_text,
                    "weekday": _weekday(date_text),
                    "label": _FORECAST_LABELS[index] if index < len(_FORECAST_LABELS) else f"第{index + 1}天",
                    "weather": _weather_text(codes[index] if index < len(codes) else None),
                    "min_c": _round_int(lows[index] if index < len(lows) else None),
                    "max_c": _round_int(highs[index] if index < len(highs) else None),
                    "rain_probability_pct": _round_int(
                        rain_probs[index] if index < len(rain_probs) else None
                    ),
                    "precip_mm": _round_float(
                        rain_sums[index] if index < len(rain_sums) else None, 1
                    ),
                }
            )

        return {
            "city": str(geo.get("name") or city),
            "region": _region_text(geo.get("admin1"), geo.get("admin2")),
            "country": str(geo.get("country") or ""),
            "source": "open-meteo",
            "timezone": str(data.get("timezone") or geo.get("timezone") or self._settings.timezone),
            "observed_at": _format_time(current_data.get("time")),
            "current": current,
            "forecast": forecast,
        }

    async def _geocode_open_meteo(self, city: str) -> dict:
        last_error: Exception | None = None
        for candidate in _candidate_names(city):
            try:
                data = await self._get_json(
                    OPEN_METEO_GEOCODE_URL,
                    params={
                        "name": candidate,
                        "count": 1,
                        "language": "zh",
                        "format": "json",
                    },
                )
            except WeatherError as exc:
                last_error = exc
                continue
            results = data.get("results") or []
            if results:
                return results[0]
        if last_error is not None:
            raise last_error
        raise WeatherError(f"没有找到 {city}，请换一个城市名试试")

    # ------------------------------------------------------------------
    # HTTP helper
    # ------------------------------------------------------------------
    async def _get_json(
        self,
        url: str,
        *,
        params: dict | None = None,
        headers: dict | None = None,
    ) -> dict:
        try:
            response = await self._client.get(url, params=params, headers=headers)
        except httpx.HTTPError as exc:
            raise WeatherError("天气服务网络连接失败") from exc
        if response.status_code != 200:
            raise WeatherError(f"天气服务返回 HTTP {response.status_code}")
        try:
            data = response.json()
        except ValueError as exc:
            raise WeatherError("天气服务返回了无效数据") from exc
        if not isinstance(data, dict):
            raise WeatherError("天气服务返回格式无效")
        return data
