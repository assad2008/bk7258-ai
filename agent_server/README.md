# 完全自研语音 Agent（Beken WebSocket + 阿里云 ASR/TTS）

## 1. 这是什么

这是 `SELF_HOSTED_AGENT.md` 的落地版本：

```text
BK7258 麦克风 PCM 16k/20ms
        │  WebSocket binary（16 字节帧头 + PCM）
        ▼
Python Agent Server（本目录）
        │  VAD
        ├─ 阿里云一句话识别（ASR）
        ├─ 通义千问 / DeepSeek（LLM）
        │     └─ 工具：日期时间 / 农历 / 天气 / 空气质量 / 生活指数 / 预警 / 计算 / 节气 / 节假日 / 诗词成语故事 / 数学口算 / 联网搜索
        └─ 阿里云语音合成（TTS，PCM 16k）
        │  WebSocket binary
        ▼
BK7258 扬声器播放
```

**运行时不再依赖 Agora / ConvoAI。** 音频通道复用固件已有的 Beken WebSocket
（`bk_wss`），服务端完全自己实现 ASR/LLM/TTS。

### 1.1 代码结构

```text
agent_server/
├── app/
│   ├── main.py            # 应用工厂 + lifespan，只负责组装各层
│   ├── api/               # HTTP/WebSocket 层
│   │   ├── dependencies.py
│   │   ├── security.py
│   │   └── routes/        # health / device / admin / websocket
│   ├── core/              # 配置、协议、运行时设置、会话存储、音频工具
│   ├── services/          # ASR / LLM / TTS / 对话管线（含 VAD）
│   ├── agent/             # 意图识别 + LLM 工具
│   ├── integrations/      # 和风天气、JWT、联网搜索
│   ├── knowledge/         # 本地知识/计算：农历、节气、节假日、诗词、口算
│   └── web/               # /admin 前端（无构建，见 web/README.md）
├── tests/
├── scripts/
├── deploy/
└── data/                  # 运行时生成（gitignore）
```

依赖方向：`api` → `services`/`agent`/`core`，`services` → `agent`/`core`，
`agent` → `integrations`/`knowledge`/`core`；`core` 不依赖其他层。

---

## 2. 为什么不是原来的 `/agent/start`

原来的 `/agent/start` 只是让 Agora 把一个 ConvoAI Agent 拉进 RTC 频道。
只要音频还在 Agora RTC 里，服务端就必须有 Agora RTC 客户端；Python 没有成熟的
官方 RTC SDK。因此本方案改用固件里已有的 `bk_wss` WebSocket 音频通道：

- 设备端：`bk_wss` 把麦克风 PCM 打成二进制帧发到 `wss://<server>/ws`
- 服务端：Python 直接处理 PCM，运行 VAD/ASR/LLM/TTS
- 设备端：把服务端返回的 PCM 帧直接写扬声器

固件只需要：

1. 打开 `CONFIG_BK_WSS_TRANS`；
2. 把 WebSocket URL 指向本服务；
3. 唤醒时调用 `beken_auto_run()`，关闭时调用 `beken_rtc_stop()`。

---

## 3. 固件协议

### 3.1 握手

设备连上 `/ws` 后发送：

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

设备端 `rtc_websocket_parse_hello()` 检查 `code` 和 `msg`，`code` 必须是 200。

### 3.2 音频二进制帧

每个 WebSocket binary message：

| 偏移 | 长度 | 字段 | 值 |
|------|------|------|----|
| 0 | 2 | magic | `0xF0D5`，小端 |
| 2 | 2 | flags | bit0 = CRC 有效 |
| 4 | 4 | timestamp | 毫秒，小端 |
| 8 | 2 | sequence | 递增 |
| 10 | 2 | length | PCM 字节数 |
| 12 | 1 | crc | CRC8，初值 `0xFF` |
| 13 | 3 | reserved | 0 |
| 16 | N | payload | PCM s16le mono 16 kHz |

20 ms @ 16 kHz = 640 字节 PCM，整帧 656 字节。

### 3.3 可选文本消息

- `{"type":"request_text","text":"用户说的话"}`：设备可显示用户字幕
- `{"type":"reply_text","text":"小艾的回复"}`：设备可显示回复字幕
- `{"type":"response.audio.done"}`：本轮 TTS 播放结束
- `{"type":"agent.config","config":{...}}`：设备唤醒后上报板子网页保存的语音设置（音色、语速、音量、人设、模型、思考模式），服务端应用并写入 `data/agent_settings.json`
- `{"type":"agent.command","action":"show_weather","reason":"user_show_display","silent":true}`：设备切回天气 + 时钟页面，并结束当前对话
- `{"type":"agent.command","action":"end_session","reason":"idle_timeout","silent":true}`：设备结束对话。`silent=true` 时不播放“再见”提示音（30 秒空闲超时用）；用户明确说“对话结束/不想对话/再见”时为 `false`
- `{"type":"agent.activity"}`：VAD 检测到用户开始说话，设备收到后重置本地 35 秒空闲兜底计时（无需回复）

固件在收到 `hello_response` 后会发送一次 `agent.config`；当前非
`CONFIG_BK_WSS_TRANS_NOPSRAM` 固件只处理 `hello_response`、字幕和
`agent.command`，`reply_text` 在 `CONFIG_SINGLE_SCREEN_FONT_DISPLAY` 下显示。
不发字幕也不影响语音。

### 3.4 对话状态（固件行为）

- 只有“小艾小艾”会启动会话；唤醒后两块屏幕显示 `/genie_eye.avi` 眨眼动画。
- 服务端连续 30 秒没有新的用户语音/回复时发送 `end_session`（`AGENT_IDLE_TIMEOUT`）；固件另有 35 秒本地兜底。
- 对话结束后固件不再关闭屏幕，而是立即重绘天气 + 时钟/日期/农历页面。
- 说“屏幕显示”时服务端识别为显示命令（离线 Wanson 词表没有该词，必须先唤醒）；说“对话结束/不想对话/再见/拜拜”会结束对话。

---

## 4. 阿里云准备

### 4.1 智能语音交互（ASR + TTS）

1. 开通 **智能语音交互**；
2. 创建项目，选择中文/16 kHz 模型，记录 **AppKey**；
3. 创建 RAM 用户，授予调用 `CreateToken` 的权限，记录 **AccessKey ID/Secret**；
4. 把 AccessKey、AppKey、地域填入 `.env`。

```dotenv
ALIYUN_ACCESS_KEY_ID=...
ALIYUN_ACCESS_KEY_SECRET=...
NLS_APP_KEY=...
NLS_REGION=cn-shanghai
NLS_TTS_VOICE=zhixiaobai
```

服务端用 AccessKey 调 `CreateToken` 拿 NLS Token（缓存到过期前 60 秒），
再用 Token 调：

- ASR：`POST https://nls-gateway-cn-shanghai.aliyuncs.com/stream/v1/asr`
- TTS：`POST https://nls-gateway-cn-shanghai.aliyuncs.com/stream/v1/tts`

> 国内站 Token 域名是 `nls-meta.cn-shanghai.aliyuncs.com`，API 版本 `2019-02-28`；
> 国际站是 `nlsmeta.<region>.aliyuncs.com`，版本 `2019-07-17`。代码会按
> `NLS_REGION` 自动选择，`.env` 里也可显式覆盖。

### 4.2 大模型（二选一）

**通义千问（推荐，和阿里云同一套账号）**

```dotenv
LLM_PROVIDER=dashscope
LLM_API_KEY=sk-...
LLM_BASE_URL=https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions
LLM_MODEL=qwen-plus
```

**DeepSeek**

```dotenv
LLM_PROVIDER=deepseek
LLM_API_KEY=sk-...
LLM_BASE_URL=https://api.deepseek.com/chat/completions
LLM_MODEL=deepseek-flash
```

**本地 Ollama**

```dotenv
LLM_PROVIDER=ollama
LLM_BASE_URL=http://127.0.0.1:11434/v1/chat/completions
LLM_MODEL=qwen2.5:7b
```

---

## 5. 本地先跑通协议（不需要阿里云 Key）

```bash
cd agent_server
python -m pip install -r requirements-dev.txt
cp .env.example .env
```

`.env` 里先设：

```dotenv
MOCK_PIPELINE=1
DEVICE_TOKENS=test-token
SEND_GREETING=0
```

启动：

```bash
python -m uvicorn app.main:app --host 0.0.0.0 --port 8000
```

另开终端，模拟设备：

```bash
python scripts/fake_device.py --host 127.0.0.1 --port 8000 --token test-token
```

预期：

```text
server: {"type": "hello_response", "code": 200, "msg": "ok"}
server text: {"type": "request_text", "text": "你好小艾"}
server text: {"type": "reply_text", "text": "..."}
server text: {"type": "response.audio.done", ...}
received ... bytes, saved received.wav
```

`received.wav` 就是服务端发给设备的 PCM（mock 模式是提示音）。

运行单测：

```bash
python -m pytest -q
```

---

## 6. 接真实阿里云

把 `.env` 改成：

```dotenv
MOCK_PIPELINE=0
ALIYUN_ACCESS_KEY_ID=...
ALIYUN_ACCESS_KEY_SECRET=...
NLS_APP_KEY=...
NLS_REGION=cn-shanghai
NLS_TTS_VOICE=zhixiaobai
LLM_API_KEY=...
LLM_MODEL=qwen-plus
```

重新启动，用一段 16k 单声道 16-bit WAV 测试：

```bash
python scripts/fake_device.py --host 127.0.0.1 --port 8000 \
  --token test-token --wav test.wav --output reply.wav
```

服务端日志应出现：

```text
device hello: format=pcm rate=16000 ...
VAD utterance: 1.60 s
user: ...
assistant: ...
TTS ok: ...
```

如果 ASR 报 `40000001`，检查 NLS Token/AccessKey/AppKey；如果 TTS 返回 JSON，
把日志里的错误码对照阿里云文档。

> 调试技巧：`MOCK_PIPELINE=0` + `LLM_PROVIDER=mock` 表示**真实阿里云 ASR/TTS +
> mock 大模型**，适合先验证整机语音链路；填好 `LLM_API_KEY` 后再把
> `LLM_PROVIDER` 改回 `dashscope`。

### 6.1 后台设置（板子后台为主，`/admin` 管理台）

日常设置请在板子后台 `http://<板子IP>/` 的“AI / 大模型配置”里改：音色、语速、
音量、人设、模型、思考模式。保存后存在板子 `d_ai_agent_params`，每次唤醒连上
WebSocket 会作为 `agent.config` 发给服务端，并写入 `data/agent_settings.json`。
板子参数区约 1023 字节，人设建议不超过 240 个汉字。

服务端管理台使用**账号密码登录**：

```text
http://<服务器IP>:<端口>/admin
```

本机调试就是 `http://127.0.0.1:8771/admin`（按实际端口），会自动进入
`/admin/overview`。第一次打开时，如果 `data/admin.db` 还没有账号，页面会进入
“初始化管理员”：

- 若 `.env` 里保留了旧的 `ADMIN_TOKEN`，需要输入一次该 Token 才允许创建账号
  （防止迁移期间被人抢先初始化）；
- 也可以在 `.env` 设置 `ADMIN_USERNAME` / `ADMIN_PASSWORD`，服务启动时自动创建
  第一个超级管理员；这两项只在用户表为空时生效，之后以数据库为准。

登录后可以：

- **概览** `/admin/overview`：服务版本、运行时长、NLS/LLM/天气/搜索配置、活跃会话、今日会话/轮次；
- **大模型** `/admin/llm`：OpenAI 兼容的接口地址、模型名称、调用 Key、温度、思考模式，以及“测试大模型 API”；
- **音色与语音** `/admin/voice`：音色、语速、TTS 合成音量、TTS 音调，以及阿里云 AccessKey ID /
  Secret、语音项目 AppKey、地域；Secret 只写不回显；
- **提示词与工具** `/admin/prompt`：内置和自定义角色模板（天才同桌、老师、故事大王等）、系统提示词、
  单工具启用/禁用、工具总开关、欢迎语、空闲超时、历史轮数、默认城市/时区；
- **会话** `/admin/sessions`：按设备/日期筛选、分页查看；点“查看”进入
  `/admin/sessions/<id>`，按时间顺序显示用户和小艾的一来一往；
- **审计** `/admin/audit`：登录成功/失败、改密、设置变更记录；
- **账号** `/admin/account`：修改密码，其他登录会话自动失效。

每个视图都是独立 URL，浏览器刷新、收藏、前进/后退都保持当前页面。页面路由和
JSON 接口分开：接口在 `/admin/api/*`（会话详情是 `/admin/api/sessions/<id>`），
页面在 `/admin/<view>`。

对话内容保存在 `sessions.db` 的 `messages` 表（用户语句和模型回复），会话列表
的“最后一句”和轮次仍然保留。旧版本创建的会话没有历史消息，详情页会显示
当时记录的最后一句。

大模型、语音和提示词配置保存在 `data/agent_settings.json`。NLS Secret 只有在你
从页面显式修改时才会写进去；没改过时继续从 `.env` 读取。AccessKey ID / AppKey
在页面上只显示掩码。角色模板保存在 `data/prompt_presets.json`。

账号和登录会话保存在 `data/admin.db`；密码使用 scrypt 加盐哈希，登录态是
`HttpOnly` Cookie（默认 7 天有效、24 小时无操作过期）。旧的 `X-Admin-Token` 仍可
给脚本使用，但网页不再使用；把 `.env` 的 `ADMIN_TOKEN` 留空即可完全关闭。

如果通过反向代理或端口转发访问，登录/初始化时提示“请求来源不匹配”，说明
代理改写后的 `Host` 与浏览器 `Origin` 不一致。优先确认代理是否传递
`Host` / `X-Forwarded-Host`；也可以在 `.env` 显式放行：

```dotenv
ADMIN_ALLOWED_ORIGINS=https://agent.example.com,http://192.168.1.10:8000
```

修改后重启服务。浏览器同源请求（`Sec-Fetch-Site: same-origin`）本身会被信任，
该配置主要用于旧浏览器或特殊代理。

忘记密码或需要恢复账号：

```bash
python -m app.cli list-users
python -m app.cli reset-password --username admin
```

前端源码在 `app/web/`（HTML + CSS + 原生 ES Module，无构建步骤），目录结构和
本地调试方法见 `app/web/README.md`。

服务端设置保存在 `data/agent_settings.json`，优先级高于 `.env`；点“恢复默认”回到
`.env` 的初始值。板子下一次唤醒时会用它自己的配置覆盖服务端设置。

### 6.2 工具调用（日期 / 农历 / 天气 / 计算 / 节气 / 节假日 / 诗词成语故事 / 数学口算 / 联网搜索）

服务端最多注册 12 个 function calling 工具（基础 8 个，和风天气 3 个，联网搜索 1 个，均按配置启用）：

| 工具 | 作用 | 数据来源 |
|------|------|----------|
| `get_current_datetime` | 当前日期、时间、星期、时区；支持城市或 IANA 时区 | 服务器时钟 + `AGENT_TIMEZONE` |
| `get_lunar_date` | 公历转农历、干支生肖、传统节日 | `lunardate`（1900–2099） |
| `calculate` | 数学表达式、单位换算 | 本地安全 AST 求值 + 单位表 |
| `get_solar_term` | 二十四节气日期和时间 | 本地天文计算（UTC+8） |
| `get_holiday` | 法定节假日、调休上班、放假天数 | 内置国务院 2026–2027 安排 |
| `get_culture_content` | 古诗词、成语故事、睡前故事 | 本地语料库 `app/knowledge/culture_data/*.json` |
| `math_quiz` | 数学口算游戏：出题、判题、计分 | 本地出题，按 WSS 会话保存状态 |
| `get_weather` | 当前天气 + 未来 3 天预报 | 和风天气（配 API Key 或 JWT 时）或 Open-Meteo（免 Key） |
| `get_air_quality` | AQI、污染等级、主要污染物、PM2.5 | 和风天气 `/v7/air/now`（需凭据） |
| `get_life_index` | 穿衣、紫外线、运动、感冒等生活指数 | 和风天气 `/v7/indices/1d`（需凭据） |
| `get_weather_warning` | 当前生效的暴雨/高温/大风等预警 | 和风天气 `/v7/warning/now`（需凭据） |
| `web_search` | 联网搜索实时信息 | DeepSeek Search API |

说明：

- `AGENT_TOOLS=1` 开启（默认），`AGENT_TOOLS=0` 关闭。
- 一次用户语音可能需要多轮 LLM 请求（工具调用 + 最终回答）。
  `AGENT_TOOL_MAX_ROUNDS=3` 控制最多请求几次，最后一轮会强制 `tool_choice=none`
  直接回答，避免无限调用工具。
- `calculate` 使用 AST 白名单求值，不会执行任意代码；支持四则运算、乘方、开方、三角函数（弧度）、对数、阶乘等，单位换算支持长度、重量、温度、面积、体积、速度、时间、数据量和压力，并接受中文单位名（公里、斤、摄氏度、GB 等）。
- `get_solar_term` 用天文公式计算 1900–2100 年的二十四节气（UTC+8，误差约几分钟）；不传年份时额外返回今天所处节气和下一个节气。
- `get_holiday` 内置国务院 2026–2027 年节假日和调休安排，支持按年份或日期查询；数据是静态表，每年通知发布后需要更新 `app/knowledge/cn_holidays.py`。
- `get_culture_content` 的 `kind` 取 `poem` / `idiom` / `story`，可按 `title`、`author`（仅诗词）或 `keyword` 查找；都不传时随机推荐，并避免最近 4 条重复。语料在 `app/knowledge/culture_data/`：`poems.json`（76 首，含 50 首从《唐诗三百首》挑选的五绝/七绝）、`idioms.json`（70 个成语故事）、`stories.json`（12 个原创睡前故事），按现有字段追加 JSON 即可扩充，无需改代码。古诗为公版作品，成语故事和睡前故事为本项目原创短文。
- `math_quiz` 按 WebSocket 会话保存状态（`ToolContext.session_key`），默认每局 5 题、`easy/mixed`；支持 `start/answer/next/stop/status`。答对自动下一题，答错一次给提示，第二次公布答案；答案只保存在服务端，支持阿拉伯数字和中文数字（`15`、`十五`），会话结束时自动清理。难度：`easy` 1–2 年级、`medium` 3–4 年级、`hard` 5–6 年级；题型：`add/sub/mul/div/mixed`。
- 天气默认使用 Open-Meteo，无需 Key。国内部署更稳可以配置
  [和风天气](https://console.qweather.com/) 的项目凭据，支持两种认证方式：
  ```dotenv
  # 方式一：API KEY
  QWEATHER_API_KEY=...
  QWEATHER_API_HOST=devapi.qweather.com

  # 方式二：Ed25519 JWT（kid / ProjectID / PKCS#8 私钥，支持 PEM 或纯 Base64）
  QWEATHER_API_HOST=abcxyz.qweatherapi.com
  QWEATHER_KID=...
  QWEATHER_PROJECT_ID=...
  QWEATHER_PRIVATE_KEY=...
  QWEATHER_TOKEN_TTL=3600
  ```
  服务端 JWT 模式用私钥本地签发 token 并以 `Authorization: Bearer` 发送，
  token 会缓存到过期前 60 秒自动续签；API KEY 模式用 `X-QW-Api-Key` 请求头。
  JWT 凭据优先于 API KEY，两者都未配置时用 Open-Meteo。和风天气失败时会自动
  回退到 Open-Meteo。
- `get_air_quality`、`get_life_index`、`get_weather_warning` 只在和风天气凭据配置后
  注册；三者复用 `get_weather` 的城市查询缓存（12 小时），空气质量/预警缓存 10 分钟，
  生活指数缓存 30 分钟。`get_life_index` 的 `types` 支持 1–16，不传默认
  `1,2,3,5,9`（运动、洗车、穿衣、紫外线、感冒）。
- 联网搜索使用 DeepSeek 官方 Search API
  （`POST https://api.deepseek.com/v1/tools/search`）。`LLM_PROVIDER=deepseek`
  时自动复用 `LLM_API_KEY`；如果 LLM 走代理或使用其他模型，单独配置：
  ```dotenv
  DEEPSEEK_SEARCH_API_KEY=sk-...
  ```
  DeepSeek Chat Completions 的内置 `deepseek_web_search` 服务端工具不能和普通
  function 工具同时声明，所以这里用同一搜索引擎的独立 Search API 作为
  `web_search` 工具，这样能和日期/农历/天气工具共存。没有可用 Key 时不会注册
  `web_search`，但日期/农历/天气仍可用。
- `AGENT_DEFAULT_CITY=西安`：用户只说“今天天气怎么样”时使用的默认城市。
- 工具结果只用于生成本轮回答，不写入对话历史；历史里只保留用户原话和最终回复。
- 验证：`GET http://127.0.0.1:8000/healthz`，`tools` 字段会显示是否启用、
  `web_search` 是否配置以及天气来源（`qweather` / `open-meteo`）。

---

## 7. 部署

### 7.1 systemd + venv

```bash
sudo useradd --system --home /opt/bk7258-wss-agent --shell /usr/sbin/nologin agent
sudo mkdir -p /opt/bk7258-wss-agent
sudo chown -R agent:agent /opt/bk7258-wss-agent

cd /opt/bk7258-wss-agent
sudo -u agent python3 -m venv .venv
sudo -u agent .venv/bin/pip install -r requirements.txt
sudo -u agent cp .env.example .env
sudo -u agent chmod 600 .env
sudo -u agent mkdir -p data
# 编辑 .env
```

安装 systemd：

```bash
sudo cp deploy/agent-server.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now agent-server
sudo systemctl status agent-server
curl http://127.0.0.1:8000/healthz
```

### 7.2 Docker

```bash
cp .env.example .env
mkdir -p data
# 如果容器内 UID 10001 无法写 data：
# sudo chown -R 10001:10001 data
docker compose up -d --build
docker compose logs -f
```

### 7.3 HTTPS / WebSocket 反代

Caddy（自动处理 WebSocket）：

```caddyfile
agent.example.com {
    reverse_proxy 127.0.0.1:8000
}
```

Nginx：

```nginx
location /ws {
    proxy_pass http://127.0.0.1:8000;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_read_timeout 3600s;
}
```

设备使用：

```text
Agent 服务地址：https://agent.example.com
WebSocket：wss://agent.example.com/ws
Token：放在 WebSocket Upgrade 请求的 Authorization: Bearer <设备Token> 头里
```

只放行 80/443，不要直接暴露 8000。

---

## 8. 固件补丁

### 8.1 打开配置

`projects/beken_genie/config/bk7258/config` 增加：

```text
CONFIG_WEBSOCKET=y
CONFIG_WEBSOCKET_TLS=y
CONFIG_BK_WSS_TRANS=y
CONFIG_AGENT_WSS_URL="wss://agent.example.com/ws"
```

### 8.2 服务器 URL

`bk_wss_main.c` 里原本硬编码：

```c
websocket_cfg.uri = "wss://ai.aclsemi.com:9015";
```

改为从设备网页的 `d_ai_server_url` + `d_ai_token_id` 生成：

```text
http://192.168.10.55:8000  -> ws://192.168.10.55:8000/ws
https://agent.example.com  -> wss://agent.example.com/ws
ws://192.168.10.55:8000     -> ws://192.168.10.55:8000/ws
wss://agent.example.com     -> wss://agent.example.com/ws
```

Token 不再拼进 URL，而是作为 `Authorization: Bearer <token>\r\n` 放进
WebSocket Upgrade 请求头；服务端 `/ws` 同时兼容 query token 和 Authorization
头，固件现在优先用头。`http(s)://` 和 `ws(s)://` 两种写法都接受。

### 8.3 唤醒/关闭

`app_event.c`：

```c
#if CONFIG_BK_WSS_TRANS
    beken_auto_run();
#else
    agora_convoai_engine_start();
#endif
```

关闭同理调用 `beken_rtc_stop()`。

### 8.4 HTTP 配置页“停止 AI 会话”

`http_config_server.c` 的 `handle_ai_stop()` 在 `CONFIG_BK_WSS_TRANS` 下调用
`beken_rtc_stop()`。

### 8.5 设备自检

- `POST /device` 除兼容字段外，还返回 `configured`、`nls_configured`、`llm_configured`、
  `voice`、`thinking`、`model`，供板子网页“检测 AI 配置”使用；Token 放在
  `Authorization: Bearer <token>` 头里。
- `POST /device/voice-test`（同样用 Authorization 头）请求体可带板子保存的
  `voice`、`speech_rate`、`volume`；用指定音色合成一句测试话并返回 WAV，板子下载到
  SD NAND 后通过扬声器播放，对应“测试语音”。

### 8.6 构建

```bash
cd bk_aidk
make bk7258_cp1 PROJECT=beken_genie -j8
make bk7258_cp2 PROJECT=beken_genie -j8
make bk7258 PROJECT=beken_genie -j8
```

OTA 包：`build/beken_genie/bk7258/encrypt/app_pack.rbl`。

> 板子网页“AI / 大模型配置”里的音色、语速、音量、人设、模型、思考模式会保存到
> easyflash 的 `d_ai_agent_params`，唤醒后作为 `agent.config` 发给服务端；`.env`
> 里的对应项只作为初始默认值。

---

## 9. 设备配置与验收

1. 设备网页“Agent 服务地址”填 `https://agent.example.com`；
2. “设备 Token”填 `DEVICE_TOKENS` 里的值；
3. 保存，重启/唤醒；
4. 对设备说“小艾小艾”，然后说话；
5. 服务端日志应依次出现：
   - `WebSocket /ws [accepted]`（Token 在 `Authorization` 头里）
   - `device hello: format=pcm ...`
   - `VAD utterance: ...`
   - `user: ...`
   - `assistant: ...`
   - `TTS ok ...`
6. 设备应能听到回复；说“再见”“对话结束”或“不想对话”停止会话；
7. 说完后 30 秒没有新对话，服务端日志出现 `conversation idle for 30.0 s, ending session`，设备屏幕回到天气/时钟页；
8. 对话中说“屏幕显示”，服务端日志出现 `voice command: show weather/clock page`，设备立即显示天气/时钟并结束会话；
9. 说“现在几点了”“今天农历几号”“西安天气怎么样”“搜一下今天的新闻”，服务端日志出现 `LLM tool call ...`，回复包含实时结果。

---

## 10. 配置项

| 变量 | 默认 | 说明 |
|------|------|------|
| `DEVICE_TOKENS` | 空 | 设备 Token，逗号分隔；为空时开发模式放行 |
| `ADMIN_USERNAME` | 空 | 首次启动且用户表为空时创建的超管用户名；之后以数据库为准 |
| `ADMIN_PASSWORD` | 空 | 首次启动时使用的超管密码（至少 8 位）；只在建号时生效 |
| `ADMIN_TOKEN` | 空 | 旧版 `X-Admin-Token` 兼容；网页登录已改为账号密码，留空可关闭 |
| `ADMIN_SESSION_TTL_HOURS` | 168 | 登录 Cookie 最长有效小时数 |
| `ADMIN_SESSION_IDLE_HOURS` | 24 | 无操作自动退出小时数 |
| `ADMIN_LOGIN_MAX_FAILURES` | 5 | 同一 IP + 用户名连续失败多少次后锁定 |
| `ADMIN_LOGIN_LOCK_SECONDS` | 600 | 登录失败锁定时长（秒） |
| `ADMIN_COOKIE_SECURE` | `auto` | Cookie 是否加 `Secure`；auto 按浏览器 Origin 判断，代理误报时可设 `never` |
| `ADMIN_ALLOWED_ORIGINS` | 空 | 反向代理改写 Host 导致“请求来源不匹配”时，显式允许的来源，逗号分隔 |
| `ALIYUN_ACCESS_KEY_ID` | 空 | RAM AccessKey |
| `ALIYUN_ACCESS_KEY_SECRET` | 空 | RAM Secret |
| `NLS_APP_KEY` | 空 | 智能语音交互项目 AppKey |
| `NLS_REGION` | `cn-shanghai` | 地域 |
| `NLS_TTS_VOICE` | `zhixiaobai` | 发音人初始值，可在后台页面改 |
| `NLS_TTS_SPEED` | 0 | 语速初始值 -500~500，可在后台改 |
| `LLM_PROVIDER` | `dashscope` | dashscope/deepseek/openai/ollama |
| `LLM_API_KEY` | 空 | 大模型 Key |
| `LLM_MODEL` | `qwen-plus` | 模型名初始值，可在后台改 |
| `LLM_THINKING` | 0 | 模型思考模式初始值，默认关闭；后台可改 |
| `AGENT_TOOLS` | 1 | 是否启用日期/农历/天气/联网搜索工具 |
| `AGENT_DISABLED_TOOLS` | 空 | 初始禁用工具，逗号分隔；页面可按工具单独开关 |
| `AGENT_TIMEZONE` | `Asia/Shanghai` | 日期时间工具使用的时区 |
| `AGENT_DEFAULT_CITY` | `西安` | 天气工具默认城市 |
| `AGENT_TOOL_TIMEOUT` | 12 | 单个工具 HTTP 请求超时（秒） |
| `AGENT_TOOL_MAX_ROUNDS` | 3 | 每轮用户语音最多几次 LLM 请求（工具轮 + 最终回答） |
| `QWEATHER_API_KEY` | 空 | 和风天气 API KEY（`X-QW-Api-Key`）；为空用 Open-Meteo |
| `QWEATHER_API_HOST` | `devapi.qweather.com` | 和风天气 API Host，可用项目专属 Host |
| `QWEATHER_KID` | 空 | 和风天气 JWT KeyID（控制台上传公钥后获取） |
| `QWEATHER_PROJECT_ID` | 空 | 和风天气 JWT ProjectID（sub） |
| `QWEATHER_PRIVATE_KEY` | 空 | Ed25519 PKCS#8 私钥，PEM 或纯 Base64 |
| `QWEATHER_TOKEN_TTL` | 3600 | 本地签发的 JWT 有效期（秒，最长 86400） |
| `WEB_SEARCH` | 1 | 是否启用 DeepSeek 联网搜索工具 |
| `DEEPSEEK_SEARCH_API_KEY` | 空 | 独立搜索 Key；DeepSeek LLM 默认复用 `LLM_API_KEY` |
| `DEEPSEEK_SEARCH_URL` | `https://api.deepseek.com/v1/tools/search` | DeepSeek Search API 地址 |
| `WEB_SEARCH_TIMEOUT` | 12 | 联网搜索超时（秒） |
| `AGENT_SYSTEM_PROMPT` | 内置 | 人设 |
| `VAD_ENERGY_THRESHOLD` | 450 | 能量阈值，嘈杂环境调高 |
| `VAD_END_MS` | 600 | 静音多久算说完 |
| `VAD_MAX_SPEECH_MS` | 15000 | 单段最长 |
| `MOCK_PIPELINE` | 0 | 1 = 本地假 ASR/LLM/TTS |
| `SEND_GREETING` | 1 | 连接后是否主动问候 |
| `AGENT_IDLE_TIMEOUT` | 30 | 多少秒没有新对话就结束会话；0 = 关闭服务端空闲计时（固件仍有 35 秒兜底） |
| `TTS_PREBUFFER_MS` | 300 | 首个语音帧前预填给设备的音频量 |
| `TTS_BUFFER_LOW_MS` | 400 | 设备缓冲区低于该值就补发（估算值） |
| `TTS_BURST_MS` | 120 | 每次补发的音频长度 |
| `TTS_SEND_TICK_MS` | 30 | 缓冲区检查周期 |

---

## 11. 故障排查

| 现象 | 排查 |
|------|------|
| WebSocket 连不上 | 反向代理是否支持 Upgrade；URL 是否 `/ws`；token 是否匹配 |
| 连上但设备没声音 | 服务端是否收到 binary；VAD 是否触发；TTS 是否返回 PCM；设备扬声器音量 |
| 一直 `VAD` 不触发 | `VAD_ENERGY_THRESHOLD` 太高；麦克风增益/采样率不对；先看服务端是否收到帧 |
| ASR 40000001 | NLS Token 无效/过期；AccessKey、AppKey、地域是否配套 |
| ASR 41010101 | 采样率/模型不匹配；项目模型是否 16k 中文 |
| TTS 返回 JSON | 看错误码；发音人/文本长度/TTS 权限 |
| 设备播放卡顿 | 服务端是否保持约 300–500 ms 预缓冲（`TTS_PREBUFFER_MS`/`TTS_BUFFER_LOW_MS`）；网络抖动；降低 TTS 语速或换更短回复 |
| 首响太慢 | 后台关闭模型思考；本地 ASR 换 small；LLM 换 qwen-turbo/DeepSeek；TTS 文本拆短 |
| 天气查不到 | 服务端能否访问和风天气专属 Host / Open-Meteo；城市名是否准确；配置了和风天气时检查 API Key 或 JWT 的 kid/sub/私钥，失败会自动回退 |
| 联网搜索返回 401/402/429 | DeepSeek Search API Key 无效、余额不足或请求过快；检查 `DEEPSEEK_SEARCH_API_KEY`，DeepSeek LLM 默认复用 `LLM_API_KEY` |
| 工具调用很多、回复变慢 | 降低 `AGENT_TOOL_MAX_ROUNDS`；关闭思考模式；或设 `AGENT_TOOLS=0` 完全关闭工具 |
| 后台打不开 / 401 / 403 | `/admin` 用服务器 IP:端口；确认已初始化管理员并登录；忘记密码用 `python -m app.cli reset-password --username <名字>` |
| 设备重复唤醒 | 固件 ASR 问题，不是本服务；检查唤醒词配置 |

---

## 12. 注意事项

- 阿里巴巴 TTS 单次文本最多 300 字符；服务端已按句子拆分。
- NLS Token 用 AccessKey 在服务端获取并缓存；不要把 AccessKey/Token 写进固件。
- 设备 Token 通过 URL query 传递；请使用 URL-safe 随机串，并只走 `wss://`。
- 设备音频固定 PCM 16 kHz/20 ms；如改固件采样率，服务端 `SAMPLE_RATE`/`FRAME_MS` 要同步。
- 后台改的音色/语速/人设/模型/思考模式存 `data/agent_settings.json`，重启保留；删掉该文件或点“恢复默认”即回到 `.env`。
