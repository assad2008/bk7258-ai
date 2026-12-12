"""Device-facing endpoints used by the BK7258 firmware."""
from __future__ import annotations

import logging

from fastapi import APIRouter, Depends, HTTPException, Request
from fastapi.responses import Response

from ...core.audio import pcm_to_wav
from ...core.runtime_settings import VOICE_IDS
from ...core.settings import Settings
from ...services.tts import TTSError
from ..dependencies import get_settings, require_device_http

logger = logging.getLogger(__name__)

router = APIRouter()


@router.post("/device")
async def device_compat(
    settings: Settings = Depends(get_settings),
    _: None = Depends(require_device_http),
):
    # The old web UI's "测试连接" only checks HTTP 200 + these fields.
    # Actual AI traffic uses /ws.
    return {
        "app_id": "wss-agent",
        "token": "wss-token",
        "token_enable": True,
        "expires_in": 0,
        "configured": settings.configured(),
        "nls_configured": settings.nls_configured(),
        "llm_configured": settings.llm_configured(),
        "voice": settings.nls_tts_voice,
        "thinking": settings.llm_thinking,
        "model": settings.llm_model,
    }


@router.post("/device/voice-test")
async def device_voice_test(
    request: Request,
    settings: Settings = Depends(get_settings),
    _: None = Depends(require_device_http),
):
    # The device downloads this WAV and plays it through its speaker.
    # The body carries the settings saved on the board, so the test works
    # even before the next wake-up syncs agent.config.
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    if not isinstance(payload, dict):
        payload = {}

    voice = payload.get("voice")
    if voice is not None and (not isinstance(voice, str) or voice not in VOICE_IDS):
        raise HTTPException(status_code=400, detail=f"unknown voice: {voice}")
    try:
        speech_rate = payload.get("speech_rate")
        if speech_rate is not None:
            speech_rate = int(speech_rate)
        volume = payload.get("volume")
        if volume is not None:
            volume = int(volume)
    except (TypeError, ValueError):
        raise HTTPException(
            status_code=400,
            detail="speech_rate and volume must be integers",
        )
    if speech_rate is not None and not -500 <= speech_rate <= 500:
        raise HTTPException(status_code=400, detail="speech_rate out of range")
    if volume is not None and not 0 <= volume <= 100:
        raise HTTPException(status_code=400, detail="volume out of range")

    tts = request.app.state.pipeline.tts
    try:
        pcm = await tts.synthesize(
            "你好，我是小艾，语音测试正常。",
            voice=voice,
            speech_rate=speech_rate,
            volume=volume,
        )
    except TTSError as exc:
        raise HTTPException(status_code=502, detail=str(exc)) from exc
    except Exception as exc:
        logger.exception("device voice test failed")
        raise HTTPException(status_code=502, detail="TTS failed") from exc
    if not pcm:
        raise HTTPException(status_code=502, detail="TTS returned empty audio")
    wav = pcm_to_wav(pcm, settings.sample_rate)
    return Response(
        content=wav,
        media_type="audio/wav",
        headers={"Cache-Control": "no-store"},
    )


@router.post("/agent/start")
async def agent_start_compat(_: None = Depends(require_device_http)):
    return {"agent_id": "wss-session", "status": "RUNNING", "channel": "wss"}


@router.post("/agent/stop")
async def agent_stop_compat(_: None = Depends(require_device_http)):
    return {"ok": True}


@router.get("/firmware/update")
async def firmware_update_compat(_: None = Depends(require_device_http)):
    # The old Agora OTA check may still run; keep it harmless.
    return {
        "code": "404",
        "msg": "no firmware configured",
        "data": {"firmwareId": "", "url": ""},
    }


@router.post("/firmware/install-result")
async def firmware_result_compat(
    request: Request, _: None = Depends(require_device_http)
):
    try:
        body = await request.json()
    except Exception:
        body = {}
    logger.info(
        "firmware install result: firmware_id=%r success=%r",
        body.get("firmware_id"),
        body.get("is_install_success"),
    )
    return {"code": "200", "msg": "ok"}
