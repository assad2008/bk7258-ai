from __future__ import annotations

import pytest

from app.services.llm import _request_body
from app.core.runtime_settings import RuntimeSettingsError, RuntimeSettingsStore
from app.core.settings import Settings


def test_runtime_settings_roundtrip(tmp_path) -> None:
    settings = Settings()
    store = RuntimeSettingsStore(tmp_path / "agent_settings.json")
    defaults = store.defaults(settings)

    updated = store.update(
        settings,
        {"voice": "aixia", "speech_rate": -100, "thinking": False},
    )
    assert updated["voice"] == "aixia"
    assert updated["speech_rate"] == -100
    assert (tmp_path / "agent_settings.json").exists()

    reloaded = Settings()
    store.load(reloaded)
    assert reloaded.nls_tts_voice == "aixia"
    assert reloaded.nls_tts_speed == -100
    assert reloaded.llm_thinking is False

    reset = store.update(settings, {"reset": True}, defaults=defaults)
    assert reset == defaults
    assert settings.nls_tts_voice == defaults["voice"]


def test_runtime_settings_validation(tmp_path) -> None:
    settings = Settings()
    store = RuntimeSettingsStore(tmp_path / "agent_settings.json")
    with pytest.raises(RuntimeSettingsError):
        store.update(settings, {"voice": "not-a-voice"})
    with pytest.raises(RuntimeSettingsError):
        store.update(settings, {"speech_rate": 501})
    with pytest.raises(RuntimeSettingsError):
        store.update(settings, {"volume": -1})
    with pytest.raises(RuntimeSettingsError):
        store.update(settings, {"system_prompt": ""})
    with pytest.raises(RuntimeSettingsError):
        store.update(settings, {"llm_model": "bad model"})


def test_deepseek_thinking_toggle() -> None:
    settings = Settings()
    settings.llm_provider = "deepseek"
    settings.llm_model = "deepseek-flash"

    settings.llm_thinking = False
    assert _request_body(settings, [])["thinking"] == {"type": "disabled"}
    settings.llm_thinking = True
    assert _request_body(settings, [])["thinking"] == {"type": "enabled"}


def test_dashscope_qwen3_thinking_toggle() -> None:
    settings = Settings()
    settings.llm_provider = "dashscope"
    settings.llm_model = "qwen3-max"

    settings.llm_thinking = False
    assert _request_body(settings, [])["enable_thinking"] is False
    settings.llm_thinking = True
    assert _request_body(settings, [])["enable_thinking"] is True
