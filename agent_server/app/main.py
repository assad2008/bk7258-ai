"""FastAPI app: Beken WebSocket audio -> self-hosted ASR/LLM/TTS agent."""
from __future__ import annotations

import hmac
import io
import logging
import wave
from contextlib import asynccontextmanager
from datetime import datetime, timezone
from pathlib import Path

from fastapi import Depends, FastAPI, Header, HTTPException, Query, Request, WebSocket
from fastapi.responses import HTMLResponse, JSONResponse, Response

from .asr import AlibabaASR, MockASR
from .llm import MockLLM, OpenAICompatibleLLM
from .nls_token import NLSTokenProvider
from .pipeline import AgentPipeline, ConnectionSession
from .runtime_settings import (
    VOICE_IDS,
    VOICES,
    RuntimeSettingsError,
    RuntimeSettingsStore,
)
from .settings import Settings
from .store import SessionStore
from .tools import ToolRegistry
from .tts import AlibabaTTS, MockTTS, TTSError

logger = logging.getLogger(__name__)

SERVICE_VERSION = "1.3.0"


def _now_iso() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def _pcm_to_wav(pcm: bytes, sample_rate: int) -> bytes:
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(sample_rate)
        wav.writeframes(pcm)
    return buffer.getvalue()


def _mask(value: str) -> str:
    if not value:
        return ""
    if len(value) <= 8:
        return "***"
    return f"{value[:4]}...{value[-4:]}"


def _token_ok(settings: Settings, token: str) -> bool:
    if not settings.require_device_token or not settings.device_tokens:
        return True
    return any(
        hmac.compare_digest(token.encode("utf-8"), expected.encode("utf-8"))
        for expected in settings.device_tokens
    )


def _extract_token(query_token: str | None, authorization: str | None) -> str:
    if query_token:
        return query_token.strip()
    if authorization and authorization.lower().startswith("bearer "):
        return authorization[7:].strip()
    return ""


def create_app(settings: Settings | None = None) -> FastAPI:
    settings = settings or Settings.from_env()
    logging.basicConfig(
        level=getattr(logging, settings.log_level.upper(), logging.INFO),
        format="%(asctime)s %(levelname)s %(name)s: %(message)s",
    )

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        settings.ensure_dirs()
        runtime = RuntimeSettingsStore(settings.data_dir / "agent_settings.json")
        app.state.runtime_defaults = runtime.defaults(settings)
        runtime.load(settings)
        app.state.runtime = runtime

        store = SessionStore(settings.db_path)
        store.init()

        if settings.mock_pipeline:
            asr = MockASR()
            llm = MockLLM()
            tts = MockTTS(settings.sample_rate)
            logger.warning("MOCK_PIPELINE=1: ASR/LLM/TTS are local fakes")
        else:
            token_provider = NLSTokenProvider(settings)
            asr = AlibabaASR(settings, token_provider)
            tts = AlibabaTTS(settings, token_provider)
            if settings.llm_provider == "mock":
                llm = MockLLM()
                logger.warning("LLM_PROVIDER=mock: real ASR/TTS + mock LLM")
            else:
                llm = OpenAICompatibleLLM(settings)

        tools = None
        if (
            settings.tools_enabled
            and not settings.mock_pipeline
            and settings.llm_provider != "mock"
        ):
            tools = ToolRegistry(settings)
            logger.info(
                "agent tools enabled: %s",
                ", ".join(spec["function"]["name"] for spec in tools.specs()),
            )

        app.state.settings = settings
        app.state.store = store
        app.state.pipeline = AgentPipeline(
            settings,
            asr,
            llm,
            tts,
            store,
            runtime=runtime,
            runtime_defaults=app.state.runtime_defaults,
            tools=tools,
        )
        app.state.active_sessions = 0

        if not settings.configured():
            logger.warning(
                "service is not fully configured: nls=%s llm=%s",
                settings.nls_configured(),
                settings.llm_configured(),
            )
        logger.info(
            "wss agent started: mock=%s nls_region=%s llm=%s/%s thinking=%s "
            "voice=%s rate=%s volume=%s tools=%s",
            settings.mock_pipeline,
            settings.nls_region,
            settings.llm_provider,
            settings.llm_model,
            settings.llm_thinking,
            settings.nls_tts_voice,
            settings.nls_tts_speed,
            settings.nls_tts_volume,
            bool(tools),
        )
        try:
            yield
        finally:
            if tools is not None:
                await tools.aclose()
            await asr.aclose()
            await tts.aclose()
            await llm.aclose()

    app = FastAPI(
        title="BK7258 Self-hosted Voice Agent",
        version=SERVICE_VERSION,
        description="Beken WebSocket PCM -> Alibaba ASR -> LLM -> Alibaba TTS.",
        lifespan=lifespan,
    )

    def get_settings(request: Request) -> Settings:
        return request.app.state.settings

    def get_store(request: Request) -> SessionStore:
        return request.app.state.store

    async def require_device_http(
        request: Request,
        authorization: str | None = Header(default=None),
        token: str | None = Query(default=None),
    ) -> None:
        settings = request.app.state.settings
        if not _token_ok(settings, _extract_token(token, authorization)):
            raise HTTPException(status_code=401, detail="invalid device token")

    async def require_admin(
        request: Request,
        x_admin_token: str | None = Header(default=None),
    ) -> None:
        settings = request.app.state.settings
        if not settings.admin_token:
            raise HTTPException(status_code=403, detail="admin API is disabled")
        if not x_admin_token or not hmac.compare_digest(
            x_admin_token.encode("utf-8"), settings.admin_token.encode("utf-8")
        ):
            raise HTTPException(status_code=401, detail="invalid admin token")

    @app.middleware("http")
    async def access_log(request: Request, call_next):
        response = await call_next(request)
        if request.url.path.startswith("/admin"):
            response.headers.setdefault("Cache-Control", "no-store")
        logger.info("%s %s -> %s", request.method, request.url.path, response.status_code)
        return response

    @app.get("/")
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
                "admin_ui": "GET /admin",
                "admin_settings": "GET/POST /admin/settings",
                "admin_sessions": "GET /admin/sessions",
            },
        }

    @app.get("/healthz")
    async def healthz(
        settings: Settings = Depends(get_settings),
        store: SessionStore = Depends(get_store),
    ):
        return {
            "ok": store.ping(),
            "configured": settings.configured(),
            "mock_pipeline": settings.mock_pipeline,
            "nls_configured": settings.nls_configured(),
            "llm_configured": settings.llm_configured(),
            "active_sessions": getattr(app.state, "active_sessions", 0),
            "sessions": store.count(),
            "runtime": {
                "voice": settings.nls_tts_voice,
                "speech_rate": settings.nls_tts_speed,
                "volume": settings.nls_tts_volume,
                "thinking": settings.llm_thinking,
                "model": settings.llm_model,
            },
            "tools": {
                "enabled": bool(getattr(app.state.pipeline, "tools", None)),
                "web_search": settings.web_search_configured(),
                "weather": "qweather" if settings.qweather_api_key else "open-meteo",
            },
            "idle_timeout_s": settings.idle_timeout_s,
            "time": _now_iso(),
        }

    @app.post("/device")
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

    @app.post("/device/voice-test")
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

        tts = app.state.pipeline.tts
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
        wav = _pcm_to_wav(pcm, settings.sample_rate)
        return Response(
            content=wav,
            media_type="audio/wav",
            headers={"Cache-Control": "no-store"},
        )

    @app.post("/agent/start")
    async def agent_start_compat(_: None = Depends(require_device_http)):
        return {"agent_id": "wss-session", "status": "RUNNING", "channel": "wss"}

    @app.post("/agent/stop")
    async def agent_stop_compat(_: None = Depends(require_device_http)):
        return {"ok": True}

    @app.get("/firmware/update")
    async def firmware_update_compat(_: None = Depends(require_device_http)):
        # The old Agora OTA check may still run; keep it harmless.
        return {
            "code": "404",
            "msg": "no firmware configured",
            "data": {"firmwareId": "", "url": ""},
        }

    @app.post("/firmware/install-result")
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

    @app.get("/admin/config")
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
                "weather": "qweather" if settings.qweather_api_key else "open-meteo",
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

    @app.get("/admin/settings")
    async def admin_settings_get(
        settings: Settings = Depends(get_settings),
        _: None = Depends(require_admin),
    ):
        runtime: RuntimeSettingsStore = app.state.runtime
        return {
            "ok": True,
            "settings": runtime.snapshot(settings),
            "defaults": app.state.runtime_defaults,
            "voices": VOICES,
            "provider": settings.llm_provider,
        }

    @app.post("/admin/settings")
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

        runtime: RuntimeSettingsStore = app.state.runtime
        try:
            updated = runtime.update(
                settings,
                payload,
                defaults=app.state.runtime_defaults,
            )
        except RuntimeSettingsError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        except OSError as exc:
            logger.exception("failed to persist runtime settings")
            raise HTTPException(status_code=500, detail="failed to save settings") from exc
        return {"ok": True, "settings": updated}

    @app.post("/admin/tts/preview")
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

        tts = app.state.pipeline.tts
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

        wav = _pcm_to_wav(pcm, settings.sample_rate)
        return Response(
            content=wav,
            media_type="audio/wav",
            headers={"Cache-Control": "no-store"},
        )

    @app.get("/admin", response_class=HTMLResponse, include_in_schema=False)
    async def admin_page():
        page = Path(__file__).resolve().parent / "web" / "admin.html"
        try:
            html = page.read_text(encoding="utf-8")
        except OSError:
            logger.exception("admin page is missing: %s", page)
            raise HTTPException(status_code=500, detail="admin page is missing")
        return HTMLResponse(html, headers={"Cache-Control": "no-store"})

    @app.get("/admin/sessions")
    async def admin_sessions(
        limit: int = Query(default=50, ge=1, le=500),
        store: SessionStore = Depends(get_store),
        _: None = Depends(require_admin),
    ):
        sessions = store.list(limit)
        return {"ok": True, "count": len(sessions), "sessions": sessions}

    @app.websocket("/ws")
    async def websocket_endpoint(websocket: WebSocket):
        settings = websocket.app.state.settings
        token = _extract_token(
            websocket.query_params.get("token"),
            websocket.headers.get("authorization"),
        )
        if not _token_ok(settings, token):
            await websocket.close(code=1008, reason="invalid token")
            return

        await websocket.accept()
        app.state.active_sessions = getattr(app.state, "active_sessions", 0) + 1
        client = websocket.client
        device_id = f"{client.host}:{client.port}" if client else "unknown"
        session = ConnectionSession(
            websocket=websocket,
            pipeline=app.state.pipeline,
            device_id=device_id,
        )
        try:
            await session.run()
        finally:
            app.state.active_sessions = max(0, getattr(app.state, "active_sessions", 0) - 1)

    @app.exception_handler(Exception)
    async def unhandled_exception(request: Request, exc: Exception):
        logger.exception("unhandled error on %s", request.url.path)
        return JSONResponse(status_code=500, content={"detail": "internal server error"})

    return app


app = create_app()
