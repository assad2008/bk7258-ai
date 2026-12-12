"""FastAPI app: Beken WebSocket audio -> self-hosted ASR/LLM/TTS agent."""
from __future__ import annotations

import logging
import mimetypes
from contextlib import asynccontextmanager

from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse
from fastapi.staticfiles import StaticFiles

from .agent.tools import ToolRegistry
from .api.routes import admin as admin_routes
from .api.routes import device as device_routes
from .api.routes import health as health_routes
from .api.routes import websocket as websocket_routes
from .core.paths import WEB_DIR
from .core.runtime_settings import RuntimeSettingsStore
from .core.settings import Settings
from .core.store import SessionStore
from .core.version import SERVICE_VERSION
from .services.asr import AlibabaASR, MockASR
from .services.llm import MockLLM, OpenAICompatibleLLM
from .services.nls_token import NLSTokenProvider
from .services.pipeline import AgentPipeline
from .services.tts import AlibabaTTS, MockTTS

logger = logging.getLogger(__name__)

# ES modules are rejected when the server sends a non-JavaScript MIME type.
# Windows maps .js from the registry and can report text/plain, so pin the
# types used by the admin UI.
mimetypes.add_type("text/javascript", ".js")
mimetypes.add_type("text/css", ".css")
mimetypes.add_type("image/svg+xml", ".svg")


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

    # Static assets for the admin page. The page itself stays behind the
    # token prompt at /admin; these files only contain HTML/CSS/JS.
    app.mount(
        "/admin/assets",
        StaticFiles(directory=WEB_DIR / "assets"),
        name="admin-assets",
    )

    @app.middleware("http")
    async def access_log(request: Request, call_next):
        response = await call_next(request)
        if request.url.path.startswith("/admin"):
            response.headers.setdefault("Cache-Control", "no-store")
        logger.info("%s %s -> %s", request.method, request.url.path, response.status_code)
        return response

    app.include_router(health_routes.router)
    app.include_router(device_routes.router)
    app.include_router(admin_routes.router)
    app.include_router(websocket_routes.router)

    @app.exception_handler(Exception)
    async def unhandled_exception(request: Request, exc: Exception):
        logger.exception("unhandled error on %s", request.url.path)
        return JSONResponse(status_code=500, content={"detail": "internal server error"})

    return app


app = create_app()
