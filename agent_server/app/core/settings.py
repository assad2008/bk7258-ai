"""Runtime configuration for the self-hosted WebSocket agent."""
from __future__ import annotations

import os
from dataclasses import dataclass, field
from pathlib import Path

try:
    from dotenv import load_dotenv
except ImportError:  # pragma: no cover
    load_dotenv = None


def _env(name: str, default: str = "") -> str:
    value = os.getenv(name)
    if value is None:
        return default
    return value.strip()


def _env_int(name: str, default: int) -> int:
    raw = _env(name, "")
    if raw == "":
        return default
    return int(raw)


def _env_float(name: str, default: float) -> float:
    raw = _env(name, "")
    if raw == "":
        return default
    return float(raw)


def _env_bool(name: str, default: bool = False) -> bool:
    raw = _env(name, "")
    if raw == "":
        return default
    return raw.lower() in {"1", "true", "yes", "on"}


def _env_list(name: str) -> tuple[str, ...]:
    return tuple(item.strip() for item in _env(name, "").split(",") if item.strip())


DEFAULT_SYSTEM_PROMPT = (
    "你是“小艾”，一个陪伴儿童的中文语音玩具助手。"
    "回答要简短、温和、口语化，通常不超过三句话；"
    "不要使用 Markdown、表情符号或复杂列表；"
    "遇到危险、医疗、法律等严肃问题，要建议询问家长。"
)


@dataclass(slots=True)
class Settings:
    service_name: str = "bk7258-wss-agent"
    host: str = "0.0.0.0"
    port: int = 8000
    log_level: str = "INFO"
    data_dir: Path = field(default_factory=lambda: Path("data"))
    db_path: Path = field(default_factory=lambda: Path("data/sessions.db"))

    # Device authentication. The device appends ?token=<device token> to /ws.
    device_tokens: tuple[str, ...] = field(default_factory=tuple)
    admin_token: str = ""
    require_device_token: bool = True

    # Admin UI accounts.  ADMIN_USERNAME/ADMIN_PASSWORD are only used to create
    # the first superadmin when the user table is empty; afterwards the database
    # is authoritative.  Set both to empty to use the /admin first-run form.
    admin_username: str = ""
    admin_password: str = ""
    admin_session_ttl_s: int = 7 * 24 * 3600
    admin_session_idle_s: int = 24 * 3600
    admin_login_max_failures: int = 5
    admin_login_lock_s: int = 600
    # auto | always | never. "never" is a workaround for proxies that
    # incorrectly report X-Forwarded-Proto: https while the page is HTTP.
    admin_cookie_secure: str = "auto"
    # Extra origins trusted for admin POSTs when a reverse proxy rewrites Host.
    # Entries may be full origins (https://admin.example.com) or bare hostnames.
    admin_allowed_origins: tuple[str, ...] = field(default_factory=tuple)

    # Alibaba Cloud Intelligent Speech Interaction (NLS).
    aliyun_access_key_id: str = ""
    aliyun_access_key_secret: str = ""
    nls_app_key: str = ""
    nls_region: str = "cn-shanghai"
    nls_token_domain: str = "nls-meta.cn-shanghai.aliyuncs.com"
    nls_token_version: str = "2019-07-17"
    nls_asr_url: str = "https://nls-gateway-cn-shanghai.aliyuncs.com/stream/v1/asr"
    nls_tts_url: str = "https://nls-gateway-cn-shanghai.aliyuncs.com/stream/v1/tts"
    nls_tts_voice: str = "zhixiaobai"
    nls_tts_volume: int = 50
    nls_tts_speed: int = 0
    nls_tts_pitch: int = 0
    nls_timeout: float = 20.0

    # LLM: Alibaba DashScope Qwen by default; also supports DeepSeek/OpenAI/Ollama.
    llm_provider: str = "dashscope"
    llm_base_url: str = "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"
    llm_api_key: str = ""
    llm_model: str = "qwen-plus"
    llm_temperature: float = 0.7
    llm_max_tokens: int = 200
    llm_timeout: float = 20.0
    # DeepSeek/Qwen thinking mode costs latency and tokens; off by default.
    llm_thinking: bool = False
    system_prompt: str = DEFAULT_SYSTEM_PROMPT
    max_history: int = 12
    greeting_text: str = "你好呀，我是小艾，很高兴见到你。"
    # End the conversation after this many seconds without a new utterance.
    # 0 disables the server-side idle timer (the firmware still has a fallback).
    idle_timeout_s: float = 30.0

    # Function-calling tools exposed to the LLM.
    tools_enabled: bool = True
    disabled_tools: tuple[str, ...] = field(default_factory=tuple)
    timezone: str = "Asia/Shanghai"
    default_city: str = "西安"
    tool_timeout: float = 12.0
    tool_max_rounds: int = 3

    # Weather: QWeather when credentials are set, Open-Meteo otherwise.
    # Either an API Key or an Ed25519 JWT (kid + ProjectID + private key).
    qweather_api_key: str = ""
    qweather_api_host: str = "devapi.qweather.com"
    qweather_kid: str = ""
    qweather_project_id: str = ""
    qweather_private_key: str = ""
    qweather_token_ttl: int = 3600

    # DeepSeek Search API used by the web_search tool.
    web_search_enabled: bool = True
    web_search_url: str = "https://api.deepseek.com/v1/tools/search"
    web_search_api_key: str = ""
    web_search_timeout: float = 12.0

    # VAD / audio.
    vad_provider: str = "energy"  # energy | webrtcvad
    vad_energy_threshold: float = 450.0
    vad_start_ms: int = 200
    vad_end_ms: int = 600
    vad_min_speech_ms: int = 250
    vad_max_speech_ms: int = 15000
    sample_rate: int = 16000
    frame_ms: int = 20
    send_greeting: bool = True

    # Development / testing.
    mock_pipeline: bool = False

    # Downlink pacing.  The device buffers WSS audio and plays it from a 20 ms
    # timer, so keep a few hundred ms queued instead of pacing each frame.
    tts_prebuffer_ms: int = 300
    tts_buffer_low_ms: int = 400
    tts_burst_ms: int = 120
    tts_send_tick_ms: int = 30

    @property
    def qweather_enabled(self) -> bool:
        """True when either QWeather auth style is fully configured."""
        if self.qweather_api_key:
            return True
        return bool(
            self.qweather_kid
            and self.qweather_project_id
            and self.qweather_private_key
        )

    @classmethod
    def from_env(cls) -> "Settings":
        if load_dotenv is not None:
            load_dotenv()

        data_dir = Path(_env("DATA_DIR", "data")).expanduser()
        db_path = Path(_env("DB_PATH", str(data_dir / "sessions.db"))).expanduser()
        tokens = list(_env_list("DEVICE_TOKENS"))
        single = _env("DEVICE_TOKEN", "")
        if single and single not in tokens:
            tokens.insert(0, single)

        region = _env("NLS_REGION", "cn-shanghai")
        # Mainland China uses the "nls-meta" host; international regions use
        # "nlsmeta". The API version is the same (2019-07-17).
        default_token_domain = (
            f"nls-meta.{region}.aliyuncs.com"
            if region.startswith("cn-")
            else f"nlsmeta.{region}.aliyuncs.com"
        )
        default_token_version = (
            "2019-02-28" if region.startswith("cn-") else "2019-07-17"
        )
        provider = _env("LLM_PROVIDER", "dashscope").lower()
        default_llm_url = {
            "dashscope": "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions",
            "deepseek": "https://api.deepseek.com/chat/completions",
            "openai": "https://api.openai.com/v1/chat/completions",
            "ollama": "http://127.0.0.1:11434/v1/chat/completions",
        }.get(provider, "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions")
        default_model = {
            "dashscope": "qwen-plus",
            "deepseek": "deepseek-flash",
            "openai": "gpt-4o-mini",
            "ollama": "qwen2.5:7b",
        }.get(provider, "qwen-plus")
        llm_api_key = _env("LLM_API_KEY", _env("DASHSCOPE_API_KEY", ""))
        # The standalone DeepSeek Search API uses the same key as the DeepSeek
        # LLM.  When the LLM is proxied or another provider is used, a separate
        # search key can be configured.
        search_key = _env(
            "DEEPSEEK_SEARCH_API_KEY",
            llm_api_key if provider == "deepseek" else "",
        )

        return cls(
            service_name=_env("SERVICE_NAME", "bk7258-wss-agent"),
            host=_env("HOST", "0.0.0.0"),
            port=_env_int("PORT", 8000),
            log_level=_env("LOG_LEVEL", "INFO").upper(),
            data_dir=data_dir,
            db_path=db_path,
            device_tokens=tuple(tokens),
            admin_token=_env("ADMIN_TOKEN", ""),
            require_device_token=_env_bool("REQUIRE_DEVICE_TOKEN", True),
            admin_username=_env("ADMIN_USERNAME", ""),
            admin_password=_env("ADMIN_PASSWORD", ""),
            admin_session_ttl_s=_env_int("ADMIN_SESSION_TTL_HOURS", 168) * 3600,
            admin_session_idle_s=_env_int("ADMIN_SESSION_IDLE_HOURS", 24) * 3600,
            admin_login_max_failures=_env_int("ADMIN_LOGIN_MAX_FAILURES", 5),
            admin_login_lock_s=_env_int("ADMIN_LOGIN_LOCK_SECONDS", 600),
            admin_cookie_secure=_env("ADMIN_COOKIE_SECURE", "auto").lower(),
            admin_allowed_origins=_env_list("ADMIN_ALLOWED_ORIGINS"),
            aliyun_access_key_id=_env("ALIYUN_ACCESS_KEY_ID", ""),
            aliyun_access_key_secret=_env("ALIYUN_ACCESS_KEY_SECRET", ""),
            nls_app_key=_env("NLS_APP_KEY", ""),
            nls_region=region,
            nls_token_domain=_env("NLS_TOKEN_DOMAIN", default_token_domain),
            nls_token_version=_env("NLS_TOKEN_VERSION", default_token_version),
            nls_asr_url=_env(
                "NLS_ASR_URL",
                f"https://nls-gateway-{region}.aliyuncs.com/stream/v1/asr",
            ),
            nls_tts_url=_env(
                "NLS_TTS_URL",
                f"https://nls-gateway-{region}.aliyuncs.com/stream/v1/tts",
            ),
            nls_tts_voice=_env("NLS_TTS_VOICE", "zhixiaobai"),
            nls_tts_volume=_env_int("NLS_TTS_VOLUME", 50),
            nls_tts_speed=_env_int("NLS_TTS_SPEED", 0),
            nls_tts_pitch=_env_int("NLS_TTS_PITCH", 0),
            nls_timeout=_env_float("NLS_TIMEOUT", 20.0),
            llm_provider=provider,
            llm_base_url=_env("LLM_BASE_URL", default_llm_url),
            llm_api_key=llm_api_key,
            llm_model=_env("LLM_MODEL", default_model),
            llm_temperature=_env_float("LLM_TEMPERATURE", 0.7),
            llm_max_tokens=_env_int("LLM_MAX_TOKENS", 200),
            llm_timeout=_env_float("LLM_TIMEOUT", 20.0),
            llm_thinking=_env_bool("LLM_THINKING", False),
            system_prompt=_env("AGENT_SYSTEM_PROMPT", DEFAULT_SYSTEM_PROMPT),
            max_history=_env_int("AGENT_MAX_HISTORY", 12),
            greeting_text=_env("AGENT_GREETING", "你好呀，我是小艾，很高兴见到你。"),
            idle_timeout_s=_env_float("AGENT_IDLE_TIMEOUT", 30.0),
            tools_enabled=_env_bool("AGENT_TOOLS", True),
            disabled_tools=_env_list("AGENT_DISABLED_TOOLS"),
            timezone=_env("AGENT_TIMEZONE", "Asia/Shanghai"),
            default_city=_env("AGENT_DEFAULT_CITY", "西安"),
            tool_timeout=_env_float("AGENT_TOOL_TIMEOUT", 12.0),
            tool_max_rounds=_env_int("AGENT_TOOL_MAX_ROUNDS", 3),
            qweather_api_key=_env("QWEATHER_API_KEY", ""),
            qweather_api_host=_env("QWEATHER_API_HOST", "devapi.qweather.com"),
            qweather_kid=_env("QWEATHER_KID", ""),
            qweather_project_id=_env("QWEATHER_PROJECT_ID", ""),
            qweather_private_key=_env("QWEATHER_PRIVATE_KEY", ""),
            qweather_token_ttl=_env_int("QWEATHER_TOKEN_TTL", 3600),
            web_search_enabled=_env_bool("WEB_SEARCH", True),
            web_search_url=_env(
                "DEEPSEEK_SEARCH_URL", "https://api.deepseek.com/v1/tools/search"
            ),
            web_search_api_key=search_key,
            web_search_timeout=_env_float("WEB_SEARCH_TIMEOUT", 12.0),
            vad_provider=_env("VAD_PROVIDER", "energy").lower(),
            vad_energy_threshold=_env_float("VAD_ENERGY_THRESHOLD", 450.0),
            vad_start_ms=_env_int("VAD_START_MS", 200),
            vad_end_ms=_env_int("VAD_END_MS", 600),
            vad_min_speech_ms=_env_int("VAD_MIN_SPEECH_MS", 250),
            vad_max_speech_ms=_env_int("VAD_MAX_SPEECH_MS", 15000),
            sample_rate=_env_int("SAMPLE_RATE", 16000),
            frame_ms=_env_int("FRAME_MS", 20),
            send_greeting=_env_bool("SEND_GREETING", True),
            mock_pipeline=_env_bool("MOCK_PIPELINE", False),
            tts_prebuffer_ms=_env_int("TTS_PREBUFFER_MS", 300),
            tts_buffer_low_ms=_env_int("TTS_BUFFER_LOW_MS", 400),
            tts_burst_ms=_env_int("TTS_BURST_MS", 120),
            tts_send_tick_ms=_env_int("TTS_SEND_TICK_MS", 30),
        )

    def nls_configured(self) -> bool:
        return bool(
            self.aliyun_access_key_id
            and self.aliyun_access_key_secret
            and self.nls_app_key
        )

    def llm_configured(self) -> bool:
        if self.llm_provider in {"ollama", "mock"}:
            return True
        return bool(self.llm_api_key)

    def web_search_configured(self) -> bool:
        return bool(self.web_search_enabled and self.web_search_api_key)

    def configured(self) -> bool:
        if self.mock_pipeline:
            return True
        return self.nls_configured() and self.llm_configured()

    def ensure_dirs(self) -> None:
        self.data_dir.mkdir(parents=True, exist_ok=True)
        if self.db_path.parent and not self.db_path.parent.exists():
            self.db_path.parent.mkdir(parents=True, exist_ok=True)
