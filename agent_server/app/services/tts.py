"""Alibaba Cloud TTS (REST /stream/v1/tts, raw 16 kHz PCM)."""
from __future__ import annotations

import logging
import math
import struct

import httpx

from .nls_token import NLSTokenProvider
from ..core.settings import Settings

logger = logging.getLogger(__name__)

MAX_TTS_CHARS = 300


class TTSError(RuntimeError):
    pass


def _split_text(text: str, limit: int = MAX_TTS_CHARS) -> list[str]:
    text = text.strip()
    if not text:
        return []
    chunks: list[str] = []
    current = ""
    for char in text:
        current += char
        if len(current) >= limit:
            chunks.append(current)
            current = ""
        elif char in "。！？；\n" and len(current) >= 40:
            chunks.append(current)
            current = ""
    if current:
        chunks.append(current)
    return chunks


class AlibabaTTS:
    def __init__(self, settings: Settings, token_provider: NLSTokenProvider):
        self._settings = settings
        self._tokens = token_provider
        self._client = httpx.AsyncClient(timeout=settings.nls_timeout)

    async def synthesize(
        self,
        text: str,
        *,
        voice: str | None = None,
        speech_rate: int | None = None,
        volume: int | None = None,
    ) -> bytes:
        pcm = bytearray()
        for chunk in _split_text(text):
            pcm.extend(
                await self._synthesize_chunk(
                    chunk,
                    voice=voice,
                    speech_rate=speech_rate,
                    volume=volume,
                )
            )
        return bytes(pcm)

    async def _synthesize_chunk(
        self,
        text: str,
        *,
        voice: str | None = None,
        speech_rate: int | None = None,
        volume: int | None = None,
    ) -> bytes:
        settings = self._settings
        body = {
            "appkey": settings.nls_app_key,
            "token": "",
            "text": text,
            "format": "pcm",
            "sample_rate": settings.sample_rate,
            "voice": voice or settings.nls_tts_voice,
            "volume": (
                settings.nls_tts_volume
                if volume is None
                else max(0, min(100, int(volume)))
            ),
            "speech_rate": (
                settings.nls_tts_speed
                if speech_rate is None
                else max(-500, min(500, int(speech_rate)))
            ),
            "pitch_rate": settings.nls_tts_pitch,
        }

        for attempt in range(2):
            body["token"] = await self._tokens.get_token()
            try:
                response = await self._client.post(
                    self._settings.nls_tts_url,
                    json=body,
                    headers={"Content-Type": "application/json"},
                )
            except httpx.HTTPError as exc:
                raise TTSError(f"TTS network error: {exc}") from exc

            content_type = response.headers.get("content-type", "").lower()
            if response.status_code != 200 or "json" in content_type:
                try:
                    error = response.json()
                except ValueError:
                    error = response.text[:300]
                message = str(error)
                if "token" in message.lower() and attempt == 0:
                    logger.warning("TTS token invalid, refreshing: %s", message)
                    self._tokens.invalidate()
                    continue
                raise TTSError(f"TTS failed: HTTP {response.status_code} {message}")

            if not response.content:
                raise TTSError("TTS returned empty audio")

            data = response.content
            if data[:4] == b"RIFF" and data[8:12] == b"WAVE":
                # Alibaba sometimes returns a WAV container even for format=pcm.
                data = data[44:]
            if data[:3] == b"ID3" or data[:2] == b"\xff\xfb":
                raise TTSError("TTS returned MP3 despite format=pcm")
            if not data:
                raise TTSError("TTS returned empty PCM after header strip")

            logger.info("TTS ok: text=%r audio=%d bytes", text[:40], len(data))
            return data

        return b""

    async def aclose(self) -> None:
        await self._client.aclose()


class MockTTS:
    """Generate a short beep so the protocol/playback path can be tested."""

    def __init__(self, sample_rate: int = 16000):
        self._rate = sample_rate

    async def synthesize(self, text: str, **_kwargs) -> bytes:
        # 0.5 s 660 Hz + 0.2 s silence; enough to verify speaker playback.
        duration = 0.5 + 0.2
        total = int(self._rate * duration)
        samples = bytearray()
        beep_samples = int(self._rate * 0.5)
        for index in range(total):
            if index < beep_samples:
                value = int(8000 * math.sin(2 * math.pi * 660 * index / self._rate))
            else:
                value = 0
            samples.extend(struct.pack("<h", value))
        return bytes(samples)

    async def aclose(self) -> None:
        return None
