"""Runtime-adjustable agent settings (voice, speed, persona, thinking).

`.env` provides the initial defaults; the admin page can override them at
runtime.  Overrides are persisted to `data/agent_settings.json` so they survive
a service restart, and they are applied to the shared `Settings` object, which
the TTS/LLM clients read on every request.
"""
from __future__ import annotations

import json
import logging
import re
import threading
from pathlib import Path
from typing import Any

from .settings import Settings

logger = logging.getLogger(__name__)

# Curated voices from the Alibaba Cloud NLS voice list.  All of them support
# 16 kHz PCM, which is what the device plays.  Keep the ids in sync with the
# `voice` parameter of the TTS REST API.
VOICES: tuple[dict[str, str], ...] = (
    {"id": "zhixiaobai", "name": "知小白", "desc": "普通话女声 · 对话数字人（默认）"},
    {"id": "zhixiaoxia", "name": "知小夏", "desc": "普通话女声 · 对话数字人"},
    {"id": "aixia", "name": "艾夏", "desc": "亲和女声 · 客服数字人"},
    {"id": "aimei", "name": "艾美", "desc": "甜美女声"},
    {"id": "aiqi", "name": "艾琪", "desc": "温柔女声"},
    {"id": "siqi", "name": "思琪", "desc": "温柔女声"},
    {"id": "sijia", "name": "思佳", "desc": "标准女声"},
    {"id": "siyue", "name": "思悦", "desc": "温柔女声"},
    {"id": "ruoxi", "name": "若兮", "desc": "温柔女声"},
    {"id": "sitong", "name": "思彤", "desc": "儿童音 · 童声场景"},
    {"id": "aitong", "name": "艾彤", "desc": "儿童音 · 童声场景"},
    {"id": "xiaobei", "name": "小北", "desc": "萝莉女声 · 童声场景"},
    {"id": "aibao", "name": "艾宝", "desc": "萝莉女声 · 童声场景"},
    {"id": "aiying", "name": "艾颖", "desc": "软萌童声 · 精品版"},
    {"id": "jielidou", "name": "杰力豆", "desc": "治愈童声"},
    {"id": "sicheng", "name": "思诚", "desc": "标准男声"},
    {"id": "aida", "name": "艾达", "desc": "标准男声"},
    {"id": "zhishuo", "name": "知硕", "desc": "普通话男声 · 客服数字人"},
)
VOICE_IDS = frozenset(item["id"] for item in VOICES)

FIELD_MAP = {
    "voice": "nls_tts_voice",
    "speech_rate": "nls_tts_speed",
    "volume": "nls_tts_volume",
    "system_prompt": "system_prompt",
    "llm_model": "llm_model",
    "thinking": "llm_thinking",
}

_MODEL_RE = re.compile(r"^[A-Za-z0-9._:/-]{1,80}$")


class RuntimeSettingsError(ValueError):
    pass


def _snapshot(settings: Settings) -> dict[str, Any]:
    return {
        "voice": settings.nls_tts_voice,
        "speech_rate": int(settings.nls_tts_speed),
        "volume": int(settings.nls_tts_volume),
        "system_prompt": settings.system_prompt,
        "llm_model": settings.llm_model,
        "thinking": bool(settings.llm_thinking),
    }


def _validate(config: dict[str, Any]) -> dict[str, Any]:
    voice = str(config.get("voice", "")).strip()
    if voice not in VOICE_IDS:
        raise RuntimeSettingsError(f"unknown voice: {voice!r}")

    try:
        speech_rate = int(config.get("speech_rate"))
    except (TypeError, ValueError) as exc:
        raise RuntimeSettingsError("speech_rate must be an integer") from exc
    if not -500 <= speech_rate <= 500:
        raise RuntimeSettingsError("speech_rate must be between -500 and 500")

    try:
        volume = int(config.get("volume"))
    except (TypeError, ValueError) as exc:
        raise RuntimeSettingsError("volume must be an integer") from exc
    if not 0 <= volume <= 100:
        raise RuntimeSettingsError("volume must be between 0 and 100")

    system_prompt = str(config.get("system_prompt", "")).strip()
    if not system_prompt:
        raise RuntimeSettingsError("system_prompt must not be empty")
    if len(system_prompt) > 4000:
        raise RuntimeSettingsError("system_prompt is too long (max 4000 chars)")

    llm_model = str(config.get("llm_model", "")).strip()
    if not _MODEL_RE.match(llm_model):
        raise RuntimeSettingsError(
            "llm_model must be 1-80 chars of letters, digits, . _ : / -"
        )

    thinking = config.get("thinking")
    if not isinstance(thinking, bool):
        raise RuntimeSettingsError("thinking must be a boolean")

    return {
        "voice": voice,
        "speech_rate": speech_rate,
        "volume": volume,
        "system_prompt": system_prompt,
        "llm_model": llm_model,
        "thinking": thinking,
    }


def _apply(settings: Settings, config: dict[str, Any]) -> None:
    for key, attr in FIELD_MAP.items():
        setattr(settings, attr, config[key])


class RuntimeSettingsStore:
    """Load/save overrides and apply them to the live `Settings` object."""

    def __init__(self, path: Path):
        self.path = Path(path)
        self._lock = threading.Lock()

    def defaults(self, settings: Settings) -> dict[str, Any]:
        return _snapshot(settings)

    def load(self, settings: Settings) -> dict[str, Any]:
        """Apply persisted overrides if the file exists. Invalid files are ignored."""
        if not self.path.exists():
            return _snapshot(settings)
        try:
            raw = json.loads(self.path.read_text(encoding="utf-8"))
            if not isinstance(raw, dict):
                raise ValueError("root is not an object")
            merged = _snapshot(settings)
            merged.update({key: raw[key] for key in FIELD_MAP if key in raw})
            config = _validate(merged)
        except (OSError, ValueError, TypeError, RuntimeSettingsError) as exc:
            logger.warning("ignoring invalid runtime settings %s: %s", self.path, exc)
            return _snapshot(settings)

        _apply(settings, config)
        logger.info(
            "runtime settings loaded: voice=%s rate=%d volume=%d thinking=%s model=%s",
            config["voice"],
            config["speech_rate"],
            config["volume"],
            config["thinking"],
            config["llm_model"],
        )
        return config

    def update(
        self,
        settings: Settings,
        payload: dict[str, Any],
        *,
        defaults: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        """Validate and persist a partial update (or reset to defaults)."""
        with self._lock:
            if payload.get("reset"):
                if defaults is None:
                    raise RuntimeSettingsError("defaults are not available")
                config = _validate({**_snapshot(settings), **defaults})
            else:
                merged = _snapshot(settings)
                merged.update({key: payload[key] for key in FIELD_MAP if key in payload})
                config = _validate(merged)

            _apply(settings, config)
            self.path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self.path.with_name(self.path.name + ".tmp")
            tmp.write_text(
                json.dumps(config, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            tmp.replace(self.path)
        logger.info(
            "runtime settings updated: voice=%s rate=%d volume=%d thinking=%s model=%s",
            config["voice"],
            config["speech_rate"],
            config["volume"],
            config["thinking"],
            config["llm_model"],
        )
        return config

    def snapshot(self, settings: Settings) -> dict[str, Any]:
        return _snapshot(settings)
