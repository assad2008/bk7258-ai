"""Service metadata and health endpoints."""
from __future__ import annotations

from datetime import datetime, timezone

from fastapi import APIRouter, Depends, Request

from ...core.settings import Settings
from ...core.store import SessionStore
from ...core.version import SERVICE_VERSION
from ..dependencies import get_settings, get_store

router = APIRouter()


def _now_iso() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


@router.get("/")
async def root(settings: Settings = Depends(get_settings)):
    return {
        "service": settings.service_name,
        "version": SERVICE_VERSION,
        "configured": settings.configured(),
        "mock_pipeline": settings.mock_pipeline,
        "endpoints": {
            "websocket": "/ws?token=<device-token>",
            "device_compat": "POST /device",
            "device_voice_test": "POST /device/voice-test",
            "health": "GET /healthz",
            "admin_ui": "GET /admin/overview",
            "admin_status": "GET /admin/auth/status",
            "admin_login": "POST /admin/auth/login",
            "admin_setup": "POST /admin/auth/setup",
            "admin_me": "GET /admin/auth/me",
            "admin_sessions": "GET /admin/api/sessions",
            "admin_session_detail": "GET /admin/api/sessions/{id}",
            "admin_dashboard": "GET /admin/api/dashboard",
            "admin_audit": "GET /admin/api/audit",
            "admin_settings": "GET/POST /admin/api/settings",
        },
    }


@router.get("/healthz")
async def healthz(
    request: Request,
    settings: Settings = Depends(get_settings),
    store: SessionStore = Depends(get_store),
):
    state = request.app.state
    return {
        "ok": store.ping(),
        "configured": settings.configured(),
        "mock_pipeline": settings.mock_pipeline,
        "nls_configured": settings.nls_configured(),
        "llm_configured": settings.llm_configured(),
        "active_sessions": getattr(state, "active_sessions", 0),
        "sessions": store.count(),
        "runtime": {
            "voice": settings.nls_tts_voice,
            "speech_rate": settings.nls_tts_speed,
            "volume": settings.nls_tts_volume,
            "thinking": settings.llm_thinking,
            "model": settings.llm_model,
        },
        "tools": {
            "enabled": bool(getattr(state.pipeline, "tools", None)),
            "web_search": settings.web_search_configured(),
            "weather": "qweather" if settings.qweather_enabled else "open-meteo",
        },
        "idle_timeout_s": settings.idle_timeout_s,
        "time": _now_iso(),
    }
