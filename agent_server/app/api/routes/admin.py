"""Admin UI, runtime settings and TTS preview endpoints."""
from __future__ import annotations

import logging

from fastapi import APIRouter, Depends, HTTPException, Query, Request
from fastapi.responses import HTMLResponse, Response

from ...core.audio import pcm_to_wav
from ...core.paths import WEB_DIR
from ...core.runtime_settings import (
    VOICE_IDS,
    VOICES,
    RuntimeSettingsError,
    RuntimeSettingsStore,
)
from ...core.settings import Settings
from ...core.store import SessionStore
from ...services.tts import TTSError
from ..dependencies import get_settings, get_store, require_admin

logger = logging.getLogger(__name__)

router = APIRouter()


def _mask(value: str) -> str:
    if not value:
        return ""
    if len(value) <= 8:
        return "***"
    return f"{value[:4]}...{value[-4:]}"


@router.get("/admin/config")
async def admin_config(
    settings: Settings = Depends(get_settings),
    _: None = Depends(require_admin),
):
    return {
        "ok": True,
        "service": settings.service_name,
        "mock_pipeline": settings.mock_pipeline,
        "nls": {
            "region": settings.nls_region,
            "app_key": _mask(settings.nls_app_key),
            "access_key_set": bool(settings.aliyun_access_key_id),
            "access_secret_set": bool(settings.aliyun_access_key_secret),
            "asr_url": settings.nls_asr_url,
            "tts_url": settings.nls_tts_url,
            "voice": settings.nls_tts_voice,
            "speech_rate": settings.nls_tts_speed,
            "volume": settings.nls_tts_volume,
        },
        "llm": {
            "provider": settings.llm_provider,
            "base_url": settings.llm_base_url,
            "model": settings.llm_model,
            "thinking": settings.llm_thinking,
            "api_key_set": bool(settings.llm_api_key),
        },
        "tools": {
            "enabled": settings.tools_enabled,
            "timezone": settings.timezone,
            "default_city": settings.default_city,
            "web_search": settings.web_search_configured(),
            "weather": "qweather" if settings.qweather_enabled else "open-meteo",
        },
        "vad": {
            "provider": settings.vad_provider,
            "energy_threshold": settings.vad_energy_threshold,
            "start_ms": settings.vad_start_ms,
            "end_ms": settings.vad_end_ms,
        },
        "device": {
            "tokens_configured": len(settings.device_tokens),
            "require_token": settings.require_device_token,
        },
    }


@router.get("/admin/settings")
async def admin_settings_get(
    request: Request,
    settings: Settings = Depends(get_settings),
    _: None = Depends(require_admin),
):
    runtime: RuntimeSettingsStore = request.app.state.runtime
    return {
        "ok": True,
        "settings": runtime.snapshot(settings),
        "defaults": request.app.state.runtime_defaults,
        "voices": VOICES,
        "provider": settings.llm_provider,
    }


@router.post("/admin/settings")
async def admin_settings_post(
    request: Request,
    settings: Settings = Depends(get_settings),
    _: None = Depends(require_admin),
):
    try:
        payload = await request.json()
    except Exception:
        raise HTTPException(status_code=400, detail="invalid JSON body")
    if not isinstance(payload, dict):
        raise HTTPException(status_code=400, detail="body must be a JSON object")
    reset = payload.get("reset")
    if reset is not None and not isinstance(reset, bool):
        raise HTTPException(status_code=400, detail="reset must be a boolean")

    runtime: RuntimeSettingsStore = request.app.state.runtime
    try:
        updated = runtime.update(
            settings,
            payload,
            defaults=request.app.state.runtime_defaults,
        )
    except RuntimeSettingsError as exc:
        raise HTTPException(status_code=400, detail=str(exc)) from exc
    except OSError as exc:
        logger.exception("failed to persist runtime settings")
        raise HTTPException(status_code=500, detail="failed to save settings") from exc
    return {"ok": True, "settings": updated}


@router.post("/admin/tts/preview")
async def admin_tts_preview(
    request: Request,
    settings: Settings = Depends(get_settings),
    _: None = Depends(require_admin),
):
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    if not isinstance(payload, dict):
        payload = {}

    text = str(payload.get("text") or "你好呀，我是小艾，很高兴见到你。").strip()
    if not text:
        raise HTTPException(status_code=400, detail="text must not be empty")
    text = text[:100]

    voice = str(payload.get("voice") or settings.nls_tts_voice)
    if voice not in VOICE_IDS:
        raise HTTPException(status_code=400, detail=f"unknown voice: {voice}")
    try:
        speech_rate = int(payload.get("speech_rate", settings.nls_tts_speed))
        volume = int(payload.get("volume", settings.nls_tts_volume))
    except (TypeError, ValueError):
        raise HTTPException(
            status_code=400,
            detail="speech_rate and volume must be integers",
        )
    if not -500 <= speech_rate <= 500:
        raise HTTPException(status_code=400, detail="speech_rate out of range")
    if not 0 <= volume <= 100:
        raise HTTPException(status_code=400, detail="volume out of range")

    tts = request.app.state.pipeline.tts
    try:
        pcm = await tts.synthesize(
            text,
            voice=voice,
            speech_rate=speech_rate,
            volume=volume,
        )
    except TTSError as exc:
        raise HTTPException(status_code=502, detail=str(exc)) from exc
    except Exception as exc:
        logger.exception("TTS preview failed")
        raise HTTPException(status_code=502, detail="TTS preview failed") from exc
    if not pcm:
        raise HTTPException(status_code=502, detail="TTS returned empty audio")

    wav = pcm_to_wav(pcm, settings.sample_rate)
    return Response(
        content=wav,
        media_type="audio/wav",
        headers={"Cache-Control": "no-store"},
    )


@router.get("/admin", response_class=HTMLResponse, include_in_schema=False)
async def admin_page():
    page = WEB_DIR / "index.html"
    try:
        html = page.read_text(encoding="utf-8")
    except OSError:
        logger.exception("admin page is missing: %s", page)
        raise HTTPException(status_code=500, detail="admin page is missing")
    return HTMLResponse(html, headers={"Cache-Control": "no-store"})


@router.get("/admin/sessions")
async def admin_sessions(
    limit: int = Query(default=50, ge=1, le=500),
    store: SessionStore = Depends(get_store),
    _: None = Depends(require_admin),
):
    sessions = store.list(limit)
    return {"ok": True, "count": len(sessions), "sessions": sessions}
