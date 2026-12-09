from __future__ import annotations

import asyncio
import json

from app.asr import MockASR
from app.llm import MockLLM
from app.pipeline import AgentPipeline, ConnectionSession
from app.runtime_settings import RuntimeSettingsStore
from app.settings import Settings
from app.tts import MockTTS


class FakeWebSocket:
    async def send_text(self, _text: str) -> None:
        return None

    async def send_bytes(self, _data: bytes) -> None:
        return None


def test_agent_config_message_applies_runtime_settings(tmp_path) -> None:
    settings = Settings()
    runtime = RuntimeSettingsStore(tmp_path / "agent_settings.json")
    pipeline = AgentPipeline(
        settings,
        MockASR(),
        MockLLM(),
        MockTTS(settings.sample_rate),
        runtime=runtime,
        runtime_defaults=runtime.defaults(settings),
    )
    session = ConnectionSession(websocket=FakeWebSocket(), pipeline=pipeline)

    config = {
        "voice": "sitong",
        "speech_rate": -100,
        "volume": 65,
        "system_prompt": "你是小艾，一个温柔的中文儿童玩具助手。",
        "llm_model": "deepseek-flash",
        "thinking": False,
    }
    asyncio.run(
        session.on_text(json.dumps({"type": "agent.config", "config": config}))
    )

    assert settings.nls_tts_voice == "sitong"
    assert settings.nls_tts_speed == -100
    assert settings.nls_tts_volume == 65
    assert settings.system_prompt == config["system_prompt"]
    assert settings.llm_model == "deepseek-flash"
    assert settings.llm_thinking is False
    assert session.history[0]["content"] == config["system_prompt"]
    assert (tmp_path / "agent_settings.json").exists()
