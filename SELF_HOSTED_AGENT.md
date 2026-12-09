# 完全自研 Agent 方案（Beken WebSocket + 阿里云 ASR/TTS）

> 状态：**已确认并落地**。固件走 Beken WebSocket（`bk_wss`），服务端在
> `agent_server/` 用 Python 实现 VAD → 阿里云 ASR → LLM → 阿里云 TTS；
> 运行时不再依赖 Agora/ConvoAI。
>
> 部署与协议请看 `agent_server/README.md`。本文保留架构决策和固件补丁说明。

## 0. 先说清楚：为什么不能只换一个 HTTP 接口

当前固件的 AI 链路是：

```text
麦克风 PCM → audio_engine → Agora RTC SDK（编码/发送）
扬声器 PCM ← audio_engine ← Agora RTC SDK（接收/解码）
```

`/agent/start` 只是让 Agora 把一个 ConvoAI Agent 拉进同一个 RTC 频道。
只要音频还在 Agora RTC 里，服务端就必须有一个“能加入 Agora RTC 频道”的客户端；
Agora 官方的服务端 RTC SDK 主要是 C++/Go，Python 没有成熟的官方 RTC 客户端。
所以“完全自己的 Agent”有两条现实路线。

---

## 1. 两条路线对比

| | 路线 A：Beken WebSocket（推荐） | 路线 B：保留 Agora RTC，只替换 ConvoAI |
|---|---|---|
| 音频传输 | 固件已有 `bk_wss`，PCM 16 kHz/20 ms | Agora RTC |
| 是否依赖 Agora | **不依赖** | 仍依赖 Agora RTC |
| 服务端语言 | Python 直接处理 PCM，简单 | 需要 C++/Go RTC SDK 或浏览器桥接，Python 很难 |
| 固件改动 | 中等：启用 `CONFIG_BK_WSS_TRANS`、改 URL、改唤醒/关闭调用 | 小：音频不动，但服务端复杂度高 |
| ASR/LLM/TTS | 完全自己选，本地/云端均可 | 完全自己选，但受 RTC 客户端限制 |
| 延迟可控性 | 高（20 ms 帧，服务端 VAD） | 中（受 RTC SDK 缓冲影响） |
| 推荐度 | **推荐** | 仅当坚决不改固件音频链路时考虑 |

**结论：走路线 A。** 复用固件中已经存在的 Beken WebSocket 音频通道，服务端用 Python
实现自己的 Agent。Agora/ConvoAI 在运行时完全不参与。

---

## 2. 现有固件里已经有的东西（不用从零写音频驱动）

关键代码：

- `projects/common_components/network_transfer/bk_wss/bk_wss_main.c`
  - 连接 `wss://ai.aclsemi.com:9015`（硬编码，需要改成自己的服务器）
  - `beken_auto_run()`：启动 WebSocket 音频会话
  - `beken_rtc_stop()`：停止会话
  - 收到 `hello_response` 后设置 `g_connected_flag`，发送 `APP_EVT_AGENT_JOINED`
- `projects/common_components/network_transfer/bk_wss/bk_wss.c`
  - `rtc_websocket_audio_send_data()`：把麦克风 PCM 打包成二进制帧发送
  - `rtc_user_audio_rx_data_handle()`：把收到的 PCM 写入扬声器
  - `rtc_client_transmission_pack/unpack()`：16 字节帧头 + PCM 负载
- `projects/common_components/network_transfer/bk_wss/bk_wss_private.h`
  - `db_trans_head_t` 帧头定义
  - `HEAD_MAGIC_CODE = 0xF0D5`
  - `MsgType`：`hello`、`session.update`、`input_audio_buffer.*`、`response.*`
- 当前音频配置：
  - `CONFIG_AUDIO_ENCODER_TYPE="PCM"`
  - `CONFIG_AUDIO_DECODER_TYPE="PCM"`
  - `CONFIG_AUDIO_ADC_SAMP_RATE=16000`
  - `CONFIG_AUDIO_DAC_SAMP_RATE=16000`
  - `CONFIG_AUDIO_FRAME_DURATION_MS=20`

也就是说：**设备发给你的是 16 kHz、单声道、16-bit、20 ms 一帧的 PCM**，
Python 可以直接用 `numpy`/`audioop` 处理，不需要 Opus/G722 解码器。

---

## 3. 协议（服务端必须实现）

### 3.1 握手

设备连上 WebSocket 后发送：

```json
{
  "type": "hello",
  "config": {
    "version": 2,
    "audio": {
      "to_server": {
        "format": "pcm",
        "sample_rate": 16000,
        "channels": 1,
        "frame_duration": 20
      },
      "from_server": {
        "format": "pcm",
        "sample_rate": 16000,
        "channels": 1,
        "frame_duration": 20
      }
    }
  }
}
```

服务端必须回：

```json
{"type": "hello_response", "code": 200, "msg": "ok"}
```

设备端 `rtc_websocket_parse_hello()` 只检查 `code` 和 `msg`，`code` 必须是 `200`；
收到后设备才认为连接成功（`g_connected_flag = true`）。

### 3.2 二进制音频帧

每个 WebSocket binary message = 16 字节帧头 + PCM 负载：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 2 | magic | `0xF0D5`，小端 |
| 2 | 2 | flags | bit0 = CRC 有效，通常为 1 |
| 4 | 4 | timestamp | 毫秒，小端 |
| 8 | 2 | sequence | 递增序号，小端 |
| 10 | 2 | length | PCM 负载字节数，小端 |
| 12 | 1 | crc | CRC8，初值 `0xFF` |
| 13 | 3 | reserved | 0 |
| 16 | N | payload | PCM s16le mono 16 kHz |

Python 解包：

```python
import struct

HEADER = struct.Struct("<HHIHHB3s")

magic, flags, ts, seq, length, crc, reserved = HEADER.unpack(data[:16])
payload = data[16:16 + length]
```

20 ms @ 16 kHz = 320 samples = **640 字节** PCM。设备端一帧通常是 656 字节。

CRC8 使用 `bk_wss.c` 中的 `crc8_table`，初值 `0xFF`。设备端只在
`DEBUG_CRC` 打开时校验；服务端发送时仍建议正确计算。

### 3.3 控制消息

设备端非 `CONFIG_BK_WSS_TRANS_NOPSRAM` 模式（当前有 PSRAM 的板子）只需要：

- `hello_response`（必须）
- 可选：`reply_text` / `request_text`，用于屏幕字幕：

```json
{"type": "reply_text", "text": "今天天气不错"}
```

- 可选：`agent.command`，用于控制对话/屏幕（当前固件已支持）：

```json
{"type": "agent.command", "action": "show_weather", "reason": "user_show_display", "silent": true}
{"type": "agent.command", "action": "end_session", "reason": "idle_timeout", "silent": true}
```

`show_weather` 让设备切回天气 + 时钟页并结束对话；`end_session` 只结束对话。
30 秒没有新对话时服务端发送 `end_session`，固件另有 35 秒本地兜底。
服务端在 VAD 检测到用户开始说话时还会发 `{"type":"agent.activity"}`，让固件
重置本地兜底计时（避免用户刚好在 30 秒边界开口时被本地计时器打断）。

如果使用 `CONFIG_BK_WSS_TRANS_NOPSRAM` 变体，还要支持：

- `session.update` → 回 `session.updated`
- `input_audio_buffer.commit` → 回 `input_audio_buffer.committed`
- `response.create` → 回 `response.created`
- `response.audio.done`

本方案优先按非 NOPSRAM（有 PSRAM）实现；两种都兼容会更稳。

---

## 4. 固件需要改的地方（具体到文件）

### 4.1 启用 Beken WebSocket 音频通道

在 `projects/beken_genie/config/bk7258/config` 增加：

```text
CONFIG_BK_WSS_TRANS=y
```

`CONFIG_BK_WSS_TRANS_NOPSRAM` 保持 `n`（板子有 PSRAM）。

### 4.2 服务器 URL 可配置

当前 `bk_wss_main.c` 里是硬编码：

```c
websocket_cfg.uri = "wss://ai.aclsemi.com:9015";
```

改成从设备网页已保存的 `d_ai_server_url` 推导：

- `http://host:port` → `ws://host:port/ws`
- `https://host` → `wss://host/ws`
- 为空时使用 Kconfig 默认值 `CONFIG_AGENT_WSS_URL`

这样设备网页的“Agent 服务地址”继续使用，不需要新增配置项。
如果希望更解耦，也可以在 `network_transfer/Kconfig` 增加：

```text
config AGENT_WSS_URL
    string "Self-hosted agent WebSocket URL"
    default "wss://agent.example.com/ws"
```

### 4.3 唤醒/关闭切换

`projects/common_components/bk_app_event/app_event.c` 当前是：

```c
case APP_EVT_ASR_WAKEUP:
    agora_convoai_engine_start();
    ...
case APP_EVT_ASR_STANDBY:
    agora_convoai_engine_stop();
```

改为：

```c
#if CONFIG_BK_WSS_TRANS
    beken_auto_run();
#else
    agora_convoai_engine_start();
#endif
```

关闭时：

```c
#if CONFIG_BK_WSS_TRANS
    beken_rtc_stop();
#else
    agora_convoai_engine_stop();
#endif
```

`beken_auto_run()` / `beken_rtc_stop()` 已经在 `bk_wss_main.c` 中实现，
只需在 `bk_wss.h` 加原型。

### 4.4 HTTP 配置页的“停止 AI 会话”

`projects/beken_genie/main/http_config_server.c` 的 `handle_ai_stop()` 目前调用
`agora_convoai_engine_stop()`；在 `CONFIG_BK_WSS_TRANS` 下改为 `beken_rtc_stop()`。

### 4.5 其他

- `APP_EVT_AGENT_JOINED`、`APP_EVT_RTC_CONNECTION_LOST` 在 `bk_wss` 中已经有发送，
  app_event 里已有处理，不需要重写。
- `CONFIG_AGORA_IOT_SDK` 可以暂时保留编译（不调用），等新链路稳定后再裁掉，
  减少一次大改的风险。
- 音频编码/解码保持 PCM 16k/20 ms，不需要改 codec。

---

## 5. Python 服务端设计

> 实际落地版本使用阿里云智能语音交互（ASR/TTS）+ 通义千问/DeepSeek（LLM），
> 代码和部署说明见 `agent_server/`。下面 5.x 保留方案阶段的设计说明。

### 5.1 进程与接口

```text
agent_server/
├── app/
│   ├── main.py          FastAPI：/ws、/healthz、/device（兼容旧网页测试）
│   ├── protocol.py      Beken 16 字节帧头、CRC8、hello/hello_response
│   ├── pipeline.py      VAD + ASR → LLM → TTS 编排、20ms 分帧
│   ├── asr.py           阿里云 ISI 一句话识别
│   ├── tts.py           阿里云 ISI 语音合成（PCM 16k）
│   ├── nls_token.py     CreateToken + 缓存
│   ├── llm.py           通义千问 / DeepSeek / Ollama（OpenAI 兼容 + tool loop）
│   ├── tools.py         日期时间 / 农历 / 天气 / 联网搜索工具注册
│   ├── lunar.py         公历转农历（lunardate）
│   ├── weather.py       和风天气 / Open-Meteo 天气查询
│   ├── web_search.py    DeepSeek Search API 联网搜索
│   ├── settings.py
│   └── store.py
├── scripts/fake_device.py   模拟固件，发 hello + PCM，收 TTS
├── tests/
├── deploy/
├── Dockerfile
└── README.md
```

WebSocket 路径：`wss://your-server/ws`。
HTTP `/device` 保留一个兼容响应，让设备网页“测试连接”不会报错；
真正的 AI 在唤醒后走 WebSocket。

### 5.2 连接状态机

```text
连上 WS
  → 等 hello（解析 format/sample_rate/frame_duration）
  → 回 hello_response code=200
  → 循环：
      binary 帧 → 解帧 → PCM 写入环形缓冲
      VAD 检测：
        语音开始 → 标记 speaking，若正在播 TTS 则打断
        语音结束（静音 500ms）→ 取整段 PCM
          → ASR 转文字
          → LLM 生成回复
          → TTS 合成 PCM
          → 先预缓冲约 300 ms，再按 20 ms 音频块批量回发 binary 帧
            （每帧仍是 640 字节 PCM；批量发送避免设备 20 ms 播放定时器饿死）
          → 可选 reply_text
```

### 5.3 模型/服务选型

推荐先做“混合”模式，部署成本低、中文效果好：

| 环节 | 默认 | 备选 |
|------|------|------|
| VAD | 能量 VAD（零依赖） | `webrtcvad`（可扩展） |
| ASR | 阿里云 ISI 一句话识别 | OpenAI Whisper API、FunASR/SenseVoice |
| LLM | 通义千问 `qwen-plus`（DashScope OpenAI 兼容） | DeepSeek、OpenAI、Ollama 本地 |
| TTS | 阿里云 ISI 语音合成 PCM 16k | Azure TTS、Edge-TTS、Piper 本地 |

- 当前落地：阿里云 ASR/TTS + 通义千问（或 DeepSeek），部署最轻。
- 工具调用：服务端注册日期时间、农历、天气和 DeepSeek 联网搜索四个 function calling 工具。天气默认 Open-Meteo（免 Key），可配和风天气；搜索用 DeepSeek Search API。工具轮会增加一次或几次 LLM 请求，`AGENT_TOOL_MAX_ROUNDS` 控制上限。
- 后台可调：板子网页“AI / 大模型配置”可改音色、语速、音量、人设、模型和思考模式；唤醒时通过 `agent.config` 同步到服务端。服务端 `/admin` 保留试听/调试。默认关闭模型思考，降低首句延迟。
- 本地化：把 `asr.py`/`tts.py` 换成 faster-whisper/Piper 即可，`pipeline.py` 接口不变。

### 5.4 延迟预算（目标）

| 阶段 | 目标 |
|------|------|
| 上行帧 | 20 ms |
| VAD 断句 | 400–600 ms |
| ASR | 0.5–2 s（阿里云短句） |
| LLM 首 token | 0.3–1.5 s |
| 工具调用 | 0.2–3 s（日期/农历/天气快，联网搜索慢） |
| TTS 首帧 | 0.2–0.8 s |
| 总计首响 | 1.5–4 s（不调用工具）；调用联网搜索时约 3–7 s |

如果要求 <1.5 s，需要流式 ASR + 流式 LLM + 流式 TTS，或使用更小的本地模型/GPU。

### 5.5 打断（barge-in）

设备有 AEC；服务端在 `speaking=True` 时如果 VAD 检测到用户说话：

- 立即停止发送当前 TTS 帧；
- 可选发送 `{"type":"response.audio.done"}`；
- 清空服务端 TTS 队列（设备端已缓冲的约 0.3–0.5 s 音频会继续播完）；
- 开始处理新语音。

### 5.6 安全

- WebSocket Upgrade 用 `Authorization: Bearer <device-token>` 头，服务端同时兼容
  `?token=<device-token>` query；固件支持 `ws://` 和 `wss://`；
- 或校验 `hello.session.devId` 白名单；
- 公网必须 `wss://`（Caddy/Nginx 反代）；
- 日志不打印 API Key、完整 Token、原始音频。

---

## 6. 部署

与普通 FastAPI 服务相同，但反向代理必须支持 WebSocket：

### Caddy（自动支持 WebSocket）

```caddyfile
agent.example.com {
    reverse_proxy 127.0.0.1:8000
}
```

### Nginx

```nginx
location /ws {
    proxy_pass http://127.0.0.1:8000;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_read_timeout 3600s;
}
```

Docker/systemd 结构与上一版 `agent_server/` 相同，只是端口/路径换成 `/ws`。

---

## 7. 测试计划

1. **协议单测**：16 字节帧头打包/解包、CRC8、20 ms 分帧。
2. **模拟设备**：`scripts/fake_device.py` 连接 `ws://localhost:8000/ws`，
   发送 hello 和一段 16k PCM（可用 TTS 生成或静音），接收 TTS PCM 并保存 WAV。
3. **Mock 管线**：不接 ASR/LLM/TTS，收到语音后回一段固定提示音，确认设备能播放。
4. **真实管线**：接 faster-whisper/DeepSeek/Edge-TTS，测中文短句。
5. **固件构建**：启用 `CONFIG_BK_WSS_TRANS`，编译 cp1/cp2/main，OTA。
6. **整机**：唤醒“小艾小艾”→ 说话 → 听到回复；说“再见再见”停止。
7. **验收指标**：首响 <4 s、连续 10 轮不崩、断网重连、唤醒/关闭正常。

---

## 8. 迁移步骤

1. 先实现 Python WebSocket 服务 + 模拟设备，确认协议；
2. 接 VAD/ASR/LLM/TTS，先用 mock/短句验证；
3. 给固件打补丁：`CONFIG_BK_WSS_TRANS`、URL、唤醒/关闭；
4. 编译 + OTA，整机联调；
5. 稳定后再裁掉 Agora/ConvoAI 代码，减小固件体积。

---

## 9. 已确认的选择

1. **音频传输**：Beken WebSocket（`bk_wss`，PCM 16k/20ms）。
2. **ASR/TTS**：阿里云智能语音交互（一句话识别 + 语音合成 PCM 16k）。
3. **LLM**：通义千问（DashScope OpenAI 兼容接口），可切 DeepSeek/Ollama。
4. **固件**：已加入 `CONFIG_BK_WSS_TRANS`、URL 推导和唤醒/关闭切换；
   服务端代码在 `agent_server/`，固件补丁见 `agent_server/README.md` 第 8 节。

模拟设备协议已跑通；真实阿里云联调需要填入 AccessKey/AppKey 和 LLM Key。
