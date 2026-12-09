"""Function-calling tools exposed to the LLM.

The tools are deliberately small and return compact JSON.  The model sees the
results, not the user directly; the pipeline still stores only the final
assistant answer in the conversation history.
"""
from __future__ import annotations

import datetime as dt
import json
import logging
from functools import lru_cache
from typing import Any, Awaitable, Callable
from zoneinfo import ZoneInfo

from .lunar import LunarError, lunar_info
from .settings import Settings
from .weather import WeatherError, WeatherService
from .web_search import DeepSeekWebSearch, WebSearchError

logger = logging.getLogger(__name__)

_WEEKDAYS = ("星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日")

TOOL_HINT = (
    "你可以调用工具获取实时信息：当前日期时间、农历、天气和联网搜索。"
    "用户问今天几号、现在几点、农历、天气、新闻或最新信息时，先调用相应工具，不要凭记忆编造。"
    "工具结果只用于回答，不要朗读网址、工具名或 Markdown 列表。"
)

Handler = Callable[[dict[str, Any]], Awaitable[Any]]


@lru_cache(maxsize=8)
def _resolve_timezone(name: str) -> dt.tzinfo:
    try:
        return ZoneInfo(name)
    except Exception:
        logger.warning("timezone %r is not available, using UTC+8", name)
        return dt.timezone(dt.timedelta(hours=8), "UTC+08:00")


def _weekday_text(date: dt.date) -> str:
    return _WEEKDAYS[date.weekday()]


def _parse_date(value: Any, today: dt.date) -> dt.date:
    text = str(value or "").strip()
    if not text or text.lower() in {"today", "今天", "今日"}:
        return today
    if text.lower() in {"tomorrow", "明天"}:
        return today + dt.timedelta(days=1)
    if text.lower() in {"yesterday", "昨天"}:
        return today - dt.timedelta(days=1)

    for fmt in ("%Y-%m-%d", "%Y/%m/%d", "%Y年%m月%d日", "%m月%d日", "%m/%d"):
        try:
            parsed = dt.datetime.strptime(text, fmt).date()
        except ValueError:
            continue
        if fmt in ("%m月%d日", "%m/%d"):
            parsed = parsed.replace(year=today.year)
        return parsed
    raise LunarError("日期格式不对，请使用 YYYY-MM-DD")


def _error_json(message: str) -> str:
    return json.dumps({"error": message}, ensure_ascii=False)


class ToolRegistry:
    """Builds the tool specs and executes the model's tool calls."""

    def __init__(
        self,
        settings: Settings,
        *,
        weather: Any | None = None,
        search: Any | None = None,
    ):
        self.settings = settings
        self._tz = _resolve_timezone(settings.timezone)
        self._weather = weather or WeatherService(settings)
        if search is not None:
            self._search = search
        elif settings.web_search_configured():
            self._search = DeepSeekWebSearch(settings)
        else:
            self._search = None

        self._specs: list[dict] = []
        self._handlers: dict[str, Handler] = {}
        self._register_all()

    # ------------------------------------------------------------------
    # Registry API
    # ------------------------------------------------------------------
    def now(self) -> dt.datetime:
        return dt.datetime.now(self._tz)

    def specs(self) -> list[dict]:
        return self._specs

    def system_hint(self) -> str:
        now = self.now()
        return (
            f"{TOOL_HINT} 今天是 {now.year}年{now.month}月{now.day}日，"
            f"{_weekday_text(now.date())}。"
        )

    async def execute(self, name: str, arguments: str | dict | None = None) -> str:
        handler = self._handlers.get(name)
        if handler is None:
            logger.warning("LLM requested unknown tool %r", name)
            return _error_json(f"未知工具：{name}")

        if isinstance(arguments, dict):
            args = arguments
        else:
            raw = str(arguments or "").strip()
            if not raw:
                args = {}
            else:
                try:
                    parsed = json.loads(raw)
                except json.JSONDecodeError as exc:
                    logger.warning("tool %s got invalid JSON: %s", name, exc)
                    return _error_json("工具参数不是有效的 JSON")
                if not isinstance(parsed, dict):
                    return _error_json("工具参数必须是 JSON 对象")
                args = parsed

        try:
            result = await handler(args)
        except (WeatherError, WebSearchError, LunarError, ValueError) as exc:
            logger.info("tool %s failed: %s", name, exc)
            return _error_json(str(exc))
        except Exception:
            logger.exception("tool %s crashed", name)
            return _error_json("工具执行失败，请稍后再试")

        text = json.dumps(result, ensure_ascii=False, separators=(",", ":"))
        logger.info("tool %s ok: %s", name, text[:200])
        return text

    async def aclose(self) -> None:
        for service in (self._weather, self._search):
            close = getattr(service, "aclose", None)
            if close is not None:
                await close()

    # ------------------------------------------------------------------
    # Tools
    # ------------------------------------------------------------------
    def _register(
        self,
        name: str,
        description: str,
        parameters: dict,
        handler: Handler,
    ) -> None:
        self._specs.append(
            {
                "type": "function",
                "function": {
                    "name": name,
                    "description": description,
                    "parameters": parameters,
                },
            }
        )
        self._handlers[name] = handler

    def _register_all(self) -> None:
        self._register(
            "get_current_datetime",
            "获取当前日期、时间、星期和时区。用户问今天几号、现在几点、星期几，"
            "或者需要以今天为基准计算日期时调用。",
            {"type": "object", "properties": {}},
            self._tool_datetime,
        )
        self._register(
            "get_lunar_date",
            "查询公历日期对应的中国农历日期、干支生肖和传统节日。"
            "用户问农历几月几号、今年属什么、农历节日时调用。",
            {
                "type": "object",
                "properties": {
                    "date": {
                        "type": "string",
                        "description": "公历日期，格式 YYYY-MM-DD；不传表示今天",
                    }
                },
            },
            self._tool_lunar,
        )
        self._register(
            "get_weather",
            "查询城市当前天气和未来三天预报，包括温度、体感、湿度、风力和降雨。"
            "用户问天气、气温、会不会下雨、穿什么衣服时调用。不传城市时使用默认城市。",
            {
                "type": "object",
                "properties": {
                    "city": {
                        "type": "string",
                        "description": "城市名，例如 西安、北京、上海；不传表示默认城市",
                    },
                    "days": {
                        "type": "integer",
                        "description": "预报天数，1 到 3，默认 2",
                        "minimum": 1,
                        "maximum": 3,
                    },
                },
            },
            self._tool_weather,
        )
        if self._search is not None:
            self._register(
                "web_search",
                "使用 DeepSeek 联网搜索实时信息，例如新闻、近期事件、价格、赛事结果或需要核实的事实。"
                "用户明确要求搜索、询问最新消息时调用。不要用它查天气。",
                {
                    "type": "object",
                    "properties": {
                        "query": {
                            "type": "string",
                            "description": "搜索关键词或问题，最多 128 个字符",
                        },
                        "count": {
                            "type": "integer",
                            "description": "返回结果数量，1 到 5，默认 3",
                            "minimum": 1,
                            "maximum": 5,
                        },
                    },
                    "required": ["query"],
                },
                self._tool_web_search,
            )

    async def _tool_datetime(self, _args: dict[str, Any]) -> dict:
        now = self.now()
        return {
            "date": now.date().isoformat(),
            "time": now.strftime("%H:%M:%S"),
            "weekday": _weekday_text(now.date()),
            "timezone": self.settings.timezone,
            "iso": now.isoformat(timespec="seconds"),
        }

    async def _tool_lunar(self, args: dict[str, Any]) -> dict:
        today = self.now().date()
        target = _parse_date(args.get("date"), today)
        return lunar_info(target).as_dict()

    async def _tool_weather(self, args: dict[str, Any]) -> dict:
        city = args.get("city")
        if city is not None and not isinstance(city, str):
            city = str(city)
        try:
            days = int(args.get("days") or 2)
        except (TypeError, ValueError):
            days = 2
        return await self._weather.get_weather(city, days)

    async def _tool_web_search(self, args: dict[str, Any]) -> dict:
        if self._search is None:
            raise WebSearchError("联网搜索未配置")
        query = args.get("query")
        if not isinstance(query, str) or not query.strip():
            raise WebSearchError("搜索内容不能为空")
        try:
            count = int(args.get("count") or 3)
        except (TypeError, ValueError):
            count = 3
        return await self._search.search(query, count)
