"""VAD and the voice pipeline: VAD -> ASR -> LLM -> TTS -> PCM frames."""
from __future__ import annotations

import asyncio
import logging
import struct
import time
from dataclasses import dataclass, field
from uuid import uuid4

from ..agent.intent import INTENT_END, INTENT_SHOW_DISPLAY, detect_intent
from ..agent.tools import ToolContext
from ..core.protocol import (
    FRAME_BYTES,
    agent_activity,
    agent_command,
    chunk_pcm,
    hello_response,
    pack_frame,
    reply_text,
    request_text,
    response_audio_done,
)
from ..core.runtime_settings import RuntimeSettingsError
from ..core.settings import Settings

logger = logging.getLogger(__name__)


@dataclass(slots=True)
class VADResult:
    event: str | None = None  # "start" | "end"
    utterance: bytes | None = None


class EnergyVAD:
    """Simple RMS VAD with pre-roll and hangover.

    Good enough for a quiet toy in a room; `webrtcvad` can be added later
    without changing the pipeline interface.
    """

    def __init__(self, settings: Settings):
        self._settings = settings
        self._frame_ms = settings.frame_ms
        self._threshold = settings.vad_energy_threshold
        self._start_frames = max(1, settings.vad_start_ms // self._frame_ms)
        self._end_frames = max(1, settings.vad_end_ms // self._frame_ms)
        self._min_frames = max(1, settings.vad_min_speech_ms // self._frame_ms)
        self._max_bytes = settings.vad_max_speech_ms * settings.sample_rate * 2 // 1000
        self._pre_roll_frames = max(1, 200 // self._frame_ms)

        self._pre: list[bytes] = []
        self._buffer = bytearray()
        self._in_speech = False
        self._speech_frames = 0
        self._silence_frames = 0

    def _is_speech(self, frame: bytes) -> bool:
        if len(frame) < 2:
            return False
        count = len(frame) // 2
        samples = struct.unpack_from(f"<{count}h", frame)
        energy = sum(sample * sample for sample in samples) / count
        return energy >= self._threshold

    def process(self, frame: bytes) -> VADResult:
        speech = self._is_speech(frame)

        if not self._in_speech:
            if speech:
                self._pre.append(frame)
                if len(self._pre) > self._pre_roll_frames:
                    self._pre.pop(0)
                self._speech_frames += 1
                if self._speech_frames >= self._start_frames:
                    self._in_speech = True
                    self._buffer = bytearray(b"".join(self._pre))
                    self._pre.clear()
                    self._speech_frames = 0
                    self._silence_frames = 0
                    return VADResult("start")
            else:
                self._pre.clear()
                self._speech_frames = 0
            return VADResult()

        self._buffer.extend(frame)
        if speech:
            self._silence_frames = 0
        else:
            self._silence_frames += 1

        if self._silence_frames >= self._end_frames:
            return self._finish()
        if len(self._buffer) >= self._max_bytes:
            logger.info("VAD max utterance length reached, cutting")
            return self._finish()
        return VADResult()

    def _finish(self) -> VADResult:
        utterance = bytes(self._buffer)
        self._buffer = bytearray()
        self._in_speech = False
        self._speech_frames = 0
        self._silence_frames = 0
        self._pre.clear()
        if len(utterance) < self._settings.sample_rate * 2 * self._min_frames // 1000:
            return VADResult()
        logger.info("VAD utterance: %.2f s", len(utterance) / (self._settings.sample_rate * 2))
        return VADResult("end", utterance)


class AgentPipeline:
    def __init__(
        self,
        settings: Settings,
        asr,
        llm,
        tts,
        store=None,
        runtime=None,
        runtime_defaults=None,
        tools=None,
    ):
        self.settings = settings
        self.asr = asr
        self.llm = llm
        self.tts = tts
        self.store = store
        self.runtime = runtime
        self.runtime_defaults = runtime_defaults
        self.tools = tools

    def new_vad(self) -> EnergyVAD:
        return EnergyVAD(self.settings)

    def refresh_runtime(self) -> None:
        """Apply settings that tool registries cache at construction time."""
        tools = self.tools
        if tools is not None:
            refresh = getattr(tools, "refresh_runtime", None)
            if refresh is not None:
                refresh()


@dataclass
class ConnectionSession:
    websocket: object
    pipeline: AgentPipeline
    device_id: str = "unknown"
    session_key: str = field(default_factory=lambda: uuid4().hex)
    vad: object = None
    history: list[dict] = field(default_factory=list)
    sequence: int = 0
    _send_lock: asyncio.Lock = field(default_factory=asyncio.Lock)
    _tts_task: asyncio.Task | None = None
    _process_task: asyncio.Task | None = None
    _idle_task: asyncio.Task | None = None
    _close_task: asyncio.Task | None = None
    _closed: bool = False
    _ending: bool = False
    _processing: bool = False
    _last_activity: float = 0.0
    _session_row: int | None = None

    def __post_init__(self):
        if self.vad is None:
            self.vad = self.pipeline.new_vad()
        self.history = [
            {"role": "system", "content": self.pipeline.settings.system_prompt}
        ]

    async def run(self) -> None:
        from ..core import protocol

        settings = self.pipeline.settings
        if self.pipeline.store is not None:
            try:
                self._session_row = self.pipeline.store.start(self.device_id)
            except Exception:
                logger.exception("failed to record session start")

        try:
            first = await self.websocket.receive_text()
            hello = protocol.parse_hello(first)
            logger.info(
                "device hello: format=%s rate=%s channels=%s frame=%sms",
                hello.encoding,
                hello.sample_rate,
                hello.channels,
                hello.frame_duration,
            )
            if hello.sample_rate != settings.sample_rate or hello.frame_duration != settings.frame_ms:
                logger.warning(
                    "device audio is %s Hz/%s ms, server expects %s Hz/%s ms",
                    hello.sample_rate,
                    hello.frame_duration,
                    settings.sample_rate,
                    settings.frame_ms,
                )
            await self.send_text(protocol.hello_response())
            self.touch()

            if settings.send_greeting and settings.greeting_text:
                self._tts_task = asyncio.create_task(
                    self.speak(settings.greeting_text, add_to_history=False)
                )

            if settings.idle_timeout_s > 0:
                self._idle_task = asyncio.create_task(self.idle_watch())

            while not self._closed:
                message = await self.websocket.receive()
                if message["type"] == "websocket.disconnect":
                    break
                if message.get("bytes") is not None:
                    await self.on_audio(message["bytes"])
                elif message.get("text") is not None:
                    await self.on_text(message["text"])
        except asyncio.CancelledError:
            raise
        except Exception:
            logger.exception("websocket session error")
        finally:
            self._closed = True
            await self.cancel_tasks()
            if self.pipeline.tools is not None:
                clear = getattr(self.pipeline.tools, "clear_session", None)
                if clear is not None:
                    clear(self.session_key)
            if self.pipeline.store is not None and self._session_row is not None:
                try:
                    self.pipeline.store.end(self._session_row)
                except Exception:
                    logger.exception("failed to record session end")

    async def send_text(self, text: str) -> None:
        async with self._send_lock:
            await self.websocket.send_text(text)

    async def send_bytes(self, data: bytes) -> None:
        async with self._send_lock:
            await self.websocket.send_bytes(data)

    async def send_pcm(self, pcm: bytes) -> None:
        """Stream PCM to the device without starving its 20 ms playback timer.

        The device already buffers audio and plays it from its own 20 ms timer,
        so the server only has to keep a few hundred milliseconds queued.  A
        fixed ``sleep(0.02)`` per frame does *not* work on Windows: the default
        timer granularity is 15.6 ms, so a 20 ms sleep really takes ~31 ms and
        playback runs at ~0.65x with a gap after every frame.

        Instead, send a pre-roll, then refill in bursts whenever the estimated
        device buffer drops below a low-water mark.  The estimate is
        ``audio sent - wall time since the first frame``; it naturally tracks
        the device's consumption and tolerates jitter and clock drift.
        """
        settings = self.pipeline.settings
        frames = list(chunk_pcm(pcm, FRAME_BYTES))
        if not frames:
            return

        frame_ms = settings.frame_ms
        pre_roll = max(1, settings.tts_prebuffer_ms // frame_ms)
        pre_roll = min(pre_roll, len(frames))
        burst = max(1, settings.tts_burst_ms // frame_ms)
        tick = settings.tts_send_tick_ms / 1000.0

        async def send_slice(start: int, end: int) -> None:
            for chunk in frames[start:end]:
                if self._closed or self._ending:
                    return
                self.sequence = (self.sequence + 1) & 0xFFFF
                await self.send_bytes(pack_frame(chunk, self.sequence))

        loop = asyncio.get_running_loop()
        started = loop.time()
        await send_slice(0, pre_roll)
        sent_ms = pre_roll * frame_ms
        index = pre_roll

        while index < len(frames):
            if self._closed or self._ending:
                return
            buffered_ms = sent_ms - (loop.time() - started) * 1000.0
            if buffered_ms <= settings.tts_buffer_low_ms:
                end = min(index + burst, len(frames))
                await send_slice(index, end)
                sent_ms += (end - index) * frame_ms
                index = end
            else:
                await asyncio.sleep(tick)

    def touch(self) -> None:
        """Mark the conversation as active (new utterance / reply)."""
        self._last_activity = time.monotonic()

    async def ping_activity(self) -> None:
        """Reset the firmware's local idle fallback while a tool is running."""
        try:
            await self.send_text(agent_activity())
        except Exception:
            logger.exception("failed to send activity ping")

    async def idle_watch(self) -> None:
        """End the conversation after ``idle_timeout_s`` seconds of silence."""
        settings = self.pipeline.settings
        while not self._closed and not self._ending:
            await asyncio.sleep(0.5)
            if self._closed or self._ending:
                return
            # An utterance, ASR/LLM call or TTS stream is in progress.
            if self._processing:
                continue
            if self._tts_task and not self._tts_task.done():
                continue
            if time.monotonic() - self._last_activity >= settings.idle_timeout_s:
                logger.info(
                    "conversation idle for %.1f s, ending session",
                    settings.idle_timeout_s,
                )
                await self.end_session("idle_timeout", silent=True)
                return

    async def end_session(
        self,
        reason: str,
        silent: bool,
        action: str = "end_session",
    ) -> None:
        """Tell the firmware to leave the conversation and stop the stream."""
        if self._ending:
            return
        self._ending = True
        logger.info("end conversation: reason=%s action=%s silent=%s", reason, action, silent)

        await self.barge_in()
        try:
            await self.send_text(
                agent_command(action, reason=reason, silent=silent)
            )
        except Exception:
            logger.exception("failed to send %s command", action)

        # Do not close the socket immediately.  The firmware stops the session
        # and closes its side first; closing first would make it report a
        # "connection lost" event (and play the error prompt).
        self._close_task = asyncio.create_task(self._close_after(5.0))

    async def _close_after(self, delay: float) -> None:
        await asyncio.sleep(delay)
        if self._closed:
            return
        self._closed = True
        try:
            await self.websocket.close()
        except Exception:
            pass

    async def on_text(self, text: str) -> None:
        import json

        try:
            root = json.loads(text)
        except json.JSONDecodeError:
            logger.warning("ignoring non-JSON text message")
            return
        msg_type = root.get("type")
        if msg_type == "hello":
            await self.send_text(hello_response())
        elif msg_type in {"input_audio_buffer.commit", "input_audio_buffer.clear"}:
            # The PSRAM build uses cloud VAD and usually doesn't send these;
            # acknowledge them for the NOPSRAM variant.
            if msg_type.endswith("commit"):
                await self.send_text(
                    json.dumps({"type": "input_audio_buffer.committed"})
                )
        elif msg_type == "response.create":
            await self.send_text(json.dumps({"type": "response.created"}))
        elif msg_type == "agent.config":
            await self.apply_agent_config(root.get("config"))
        elif msg_type == "interrupt":
            await self.barge_in()
        elif msg_type == "ping":
            await self.send_text(json.dumps({"type": "pong"}))

    async def apply_agent_config(self, config) -> None:
        """Apply the sound/persona settings sent by the device at wake-up.

        The device web UI is the primary place to edit these values; the
        service persists them so a later restart keeps the same defaults.
        """
        if not isinstance(config, dict):
            logger.warning("ignoring agent.config without an object")
            return
        runtime = self.pipeline.runtime
        if runtime is None:
            logger.warning("agent.config received but runtime store is disabled")
            return
        try:
            updated = runtime.update(
                self.pipeline.settings,
                config,
                defaults=self.pipeline.runtime_defaults,
            )
        except (RuntimeSettingsError, OSError):
            logger.exception("invalid agent.config from device")
            return

        self.pipeline.refresh_runtime()
        if self.history:
            self.history[0]["content"] = updated["system_prompt"]
        logger.info(
            "device agent config applied: voice=%s rate=%s volume=%s thinking=%s model=%s",
            updated["voice"],
            updated["speech_rate"],
            updated["volume"],
            updated["thinking"],
            updated["llm_model"],
        )

    async def on_audio(self, data: bytes) -> None:
        from ..core import protocol

        if self._ending:
            return

        try:
            frames = protocol.unpack_frames(data)
        except protocol.ProtocolError as exc:
            logger.warning("bad audio frame: %s", exc)
            return

        for frame in frames:
            result = self.vad.process(frame.payload)
            if result.event == "start":
                self.touch()
                try:
                    await self.send_text(agent_activity())
                except Exception:
                    logger.exception("failed to send activity message")
                await self.barge_in()
            elif result.event == "end" and result.utterance:
                self.touch()
                if self._process_task and not self._process_task.done():
                    logger.info("previous utterance still processing, dropping new one")
                    continue
                self._process_task = asyncio.create_task(
                    self.process_utterance(result.utterance)
                )

    async def process_utterance(self, pcm: bytes) -> None:
        settings = self.pipeline.settings
        self._processing = True
        try:
            try:
                text = await self.pipeline.asr.transcribe(pcm)
            except Exception:
                logger.exception("ASR failed")
                await self.send_text(reply_text("抱歉，我刚才没听清。"))
                return

            if not text:
                logger.info("ASR returned empty text")
                return

            logger.info("user: %s", text)
            await self.send_text(request_text(text))
            if self.pipeline.store is not None and self._session_row is not None:
                try:
                    self.pipeline.store.add_message(
                        self._session_row, "user", text
                    )
                except Exception:
                    logger.exception("failed to record turn")

            intent = detect_intent(text)
            if intent == INTENT_END:
                logger.info("voice command: end conversation")
                await self.end_session("user_end", silent=False)
                return
            if intent == INTENT_SHOW_DISPLAY:
                logger.info("voice command: show weather/clock page")
                await self.end_session(
                    "user_show_display",
                    silent=True,
                    action="show_weather",
                )
                return

            self.history.append({"role": "user", "content": text})
            if len(self.history) > 1 + settings.max_history * 2:
                self.history = [self.history[0]] + self.history[-(settings.max_history * 2):]

            # Pick up persona changes from the admin page without reconnecting.
            if self.history:
                self.history[0]["content"] = settings.system_prompt

            tools = self.pipeline.tools if settings.tools_enabled else None
            tool_specs = tools.specs() if tools is not None else []
            messages = self.history
            if tool_specs:
                # The date in the hint is rebuilt every turn so answers and
                # searches stay correct across midnight; it is not persisted.
                messages = [
                    {
                        "role": "system",
                        "content": f"{self.history[0]['content']}\n{tools.system_hint()}",
                    },
                    *self.history[1:],
                ]

            reasoning: str | None = None
            try:
                if tool_specs:
                    async def run_tool(name: str, arguments: str | dict | None):
                        return await tools.execute(
                            name,
                            arguments,
                            ToolContext(session_key=self.session_key),
                        )

                    answer = await self.pipeline.llm.chat_with_tools(
                        messages,
                        tool_specs,
                        run_tool,
                        activity_callback=self.ping_activity,
                    )
                    reply = answer.text
                    reasoning = answer.reasoning_content
                else:
                    reply = await self.pipeline.llm.chat(messages)
            except Exception:
                logger.exception("LLM failed")
                reply = "抱歉，我刚才走神了，可以再说一遍吗？"
                reasoning = None

            logger.info("assistant: %s", reply)
            if self.pipeline.store is not None and self._session_row is not None:
                try:
                    self.pipeline.store.add_message(
                        self._session_row, "assistant", reply
                    )
                except Exception:
                    logger.exception("failed to record assistant reply")
            assistant_message: dict = {"role": "assistant", "content": reply}
            if tool_specs and reasoning:
                # DeepSeek/Qwen with tools require the previous turn's reasoning
                # content to be passed back on later requests.
                assistant_message["reasoning_content"] = reasoning
            self.history.append(assistant_message)

            # Run TTS as a cancellable task so a new speech start can barge in.
            self._tts_task = asyncio.create_task(self.speak(reply))
            try:
                await self._tts_task
            except asyncio.CancelledError:
                return
            finally:
                self._tts_task = None
        finally:
            self._processing = False
            self.touch()

    async def speak(self, text: str, add_to_history: bool = True) -> None:
        self.touch()
        try:
            pcm = await self.pipeline.tts.synthesize(text)
        except Exception:
            logger.exception("TTS failed")
            return

        if not pcm:
            return
        if self._ending:
            return
        await self.send_text(reply_text(text))
        await self.send_pcm(pcm)
        if self._ending:
            return
        await self.send_text(response_audio_done())
        self.touch()

    async def barge_in(self) -> None:
        if self._tts_task and not self._tts_task.done():
            logger.info("barge-in: cancel current TTS")
            self._tts_task.cancel()
            self._tts_task = None

    async def cancel_tasks(self) -> None:
        tasks = (self._tts_task, self._process_task, self._idle_task, self._close_task)
        for task in tasks:
            if task and not task.done():
                task.cancel()
        for task in tasks:
            if task:
                try:
                    await task
                except (asyncio.CancelledError, Exception):
                    pass
