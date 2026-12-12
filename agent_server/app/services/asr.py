"""Alibaba Cloud one-sentence ASR (REST /stream/v1/asr)."""
from __future__ import annotations

import logging

import httpx

from .nls_token import NLSTokenProvider
from ..core.settings import Settings

logger = logging.getLogger(__name__)


class ASRError(RuntimeError):
    pass


class AlibabaASR:
    def __init__(self, settings: Settings, token_provider: NLSTokenProvider):
        self._settings = settings
        self._tokens = token_provider
        self._client = httpx.AsyncClient(timeout=settings.nls_timeout)

    async def transcribe(self, pcm: bytes) -> str:
        if len(pcm) < self._settings.sample_rate // 10:  # < 100 ms
            return ""

        params = {
            "appkey": self._settings.nls_app_key,
            "format": "pcm",
            "sample_rate": str(self._settings.sample_rate),
            "enable_punctuation_prediction": "true",
            "enable_inverse_text_normalization": "true",
        }
        headers = {
            "X-NLS-Token": "",
            "Content-Type": "application/octet-stream",
        }

        for attempt in range(2):
            headers["X-NLS-Token"] = await self._tokens.get_token()
            try:
                response = await self._client.post(
                    self._settings.nls_asr_url,
                    params=params,
                    headers=headers,
                    content=pcm,
                )
            except httpx.HTTPError as exc:
                raise ASRError(f"ASR network error: {exc}") from exc

            try:
                data = response.json()
            except ValueError:
                raise ASRError(
                    f"ASR returned non-JSON (HTTP {response.status_code}): "
                    f"{response.text[:200]}"
                )

            status_raw = data.get("status")
            try:
                status = int(status_raw)
            except (TypeError, ValueError):
                status = status_raw

            if status == 20000000:
                text = str(data.get("result") or "").strip()
                logger.info("ASR ok: %r", text[:80])
                return text

            message = str(data.get("message") or "")
            if status == 40000001 and attempt == 0:
                # Token expired/invalid: refresh once.
                logger.warning("ASR token invalid, refreshing: %s", message)
                self._tokens.invalidate()
                continue
            raise ASRError(f"ASR failed: status={status} message={message}")

        return ""

    async def aclose(self) -> None:
        await self._client.aclose()


class MockASR:
    async def transcribe(self, pcm: bytes) -> str:
        if len(pcm) < 16000 // 5:
            return ""
        return "你好小艾"

    async def aclose(self) -> None:
        return None
