"""OpenAI-compatible LLM client (Alibaba DashScope Qwen / DeepSeek / Ollama)."""
from __future__ import annotations

import logging

import httpx

from .settings import Settings

logger = logging.getLogger(__name__)


class LLMError(RuntimeError):
    pass


def _request_body(settings: Settings, messages: list[dict]) -> dict:
    body = {
        "model": settings.llm_model,
        "messages": messages,
        "temperature": settings.llm_temperature,
        "max_tokens": settings.llm_max_tokens,
        "stream": False,
    }
    model = settings.llm_model.lower()
    # DeepSeek enables thinking by default for deepseek-flash / deepseek-v4-pro.
    # Send the explicit toggle so the default is "off" and the admin page can
    # turn it back on without changing models.
    if settings.llm_provider == "deepseek" and model.startswith("deepseek"):
        body["thinking"] = {"type": "enabled" if settings.llm_thinking else "disabled"}
    elif settings.llm_provider == "dashscope" and model.startswith(("qwen3", "qwen-3")):
        body["enable_thinking"] = bool(settings.llm_thinking)
    return body


class OpenAICompatibleLLM:
    def __init__(self, settings: Settings):
        self._settings = settings
        self._client = httpx.AsyncClient(timeout=settings.llm_timeout)

    async def chat(self, messages: list[dict]) -> str:
        headers = {"Content-Type": "application/json"}
        if self._settings.llm_api_key:
            headers["Authorization"] = f"Bearer {self._settings.llm_api_key}"

        body = _request_body(self._settings, messages)

        for attempt in range(2):
            try:
                response = await self._client.post(
                    self._settings.llm_base_url, json=body, headers=headers
                )
            except httpx.HTTPError as exc:
                if attempt == 0:
                    logger.warning("LLM network error, retrying: %s", exc)
                    continue
                raise LLMError(f"LLM network error: {exc}") from exc

            if response.status_code >= 500 and attempt == 0:
                logger.warning("LLM HTTP %s, retrying", response.status_code)
                continue

            if response.status_code != 200:
                raise LLMError(
                    f"LLM HTTP {response.status_code}: {response.text[:300]}"
                )

            try:
                data = response.json()
                message = data["choices"][0]["message"]
                content = message["content"]
            except (ValueError, KeyError, IndexError, TypeError) as exc:
                raise LLMError(f"LLM response format invalid: {response.text[:300]}") from exc

            reasoning = message.get("reasoning_content")
            if reasoning:
                logger.info(
                    "LLM thinking enabled (%d chars of reasoning), "
                    "disable it in the admin page for lower latency",
                    len(str(reasoning)),
                )

            text = str(content).strip()
            if not text:
                raise LLMError("LLM returned empty content")
            logger.info("LLM ok: %r", text[:80])
            return text

        raise LLMError("LLM request failed")

    async def aclose(self) -> None:
        await self._client.aclose()


class MockLLM:
    async def chat(self, messages: list[dict]) -> str:
        last = ""
        for message in reversed(messages):
            if message.get("role") == "user":
                last = str(message.get("content", ""))
                break
        if last:
            return f"我听到你说“{last}”。这是本地 Mock 回复。"
        return "你好呀，我是小艾。这是本地 Mock 回复。"

    async def aclose(self) -> None:
        return None
