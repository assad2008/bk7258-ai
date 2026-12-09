# YeeBKChipAI · BK7258 AI 玩具固件

基于 **BEKEN BK7258** AI 玩具开发板（V1.0）与 **Armino SDK**（`bk_aidk`，`ai_release/v2.0.1.8`）的定制固件，集成自研 Beken WebSocket 语音助手（阿里云 ASR/TTS + 通义千问/DeepSeek，音色/语速/人设/思考模式可在板子网页调整）、Wanson 离线语音唤醒、双屏天气/农历界面、局域网 HTTP 配置服务和 HTTP OTA。

---

## 硬件

| 项目 | 说明 |
|------|------|
| SoC | BK7258（CPU0 / CPU1 / CPU2 三核，Wi-Fi + BLE） |
| 屏幕 | 双 GC9D01 160×160 SPI LCD（左屏天气、右屏时钟/日期/农历） |
| 摄像头 | DVP 摄像头（HTTP 预览 / Agora 视频） |
| 音频 | 麦克风 + 双扬声器，AEC 回声消除 |
| 调试 | CH340 USB-UART，`COM9`，115200 8N1 |
| 电源 | 锂电池 + ETA3422 充电管理 |

原始资料：`BK7258_AI玩具开发板_开发技术文档.md`、`开发问题总结.md`、`微信图片_20261125173931_94_76.jpg`。

---

## 已实现功能

- **语音唤醒**：Wanson ASR，唤醒词 **“小艾小艾”**，关闭词 **“再见再见”**（兼容“再见/拜拜”类识别变体）；识别结果经 CPU2 → CPU1 → App 启动/停止 AI 会话。
- **语音显示天气**：说 **“回家模式”** 即可调出天气/时间/日历双屏页面（离线 ASR 词表固定，暂不支持“屏幕显示”四个字，需重做华镇模型）。
- **AI 语音助手（自研）**：Beken WebSocket PCM → 自研 Python Agent（阿里云 ASR/TTS + 通义千问/DeepSeek），不再依赖 Agora ConvoAI；Agent 地址 / Token 可在网页配置。
- **语音设置统一到板子后台**：音色（18 种）、语速、音量、人设、模型、思考模式都在板子网页“AI / 大模型配置”里调；保存到 easyflash，唤醒时通过 `agent.config` 同步给 Agent 服务端，服务端 `/admin` 仅保留试听/调试。
- **可部署 Agent 服务**：`agent_server/` 提供 Python/FastAPI + WebSocket 实现，直接处理固件 `bk_wss` 的 PCM 16k/20ms，跑 VAD → 阿里云一句话识别 → LLM → 阿里云 TTS；详见 `agent_server/README.md`。
- **中文提示音**：16 kHz 单声道 16-bit WAV，微软 Huihui TTS，存放于 SD NAND 根目录。
- **双屏界面**：
  - 左屏：城市、天气图标、天气文字、`最低℃至最高℃`、湿度；
  - 右屏：时钟（冒号闪烁）、日期、星期、农历。
  - 开机联网自动显示；天气每 30 分钟静默刷新，AI/动画占用屏幕时不抢占。
- **HTTP 配置服务**（端口 80）：状态、Wi-Fi、音量、OTA、重启、访问令牌、AI 配置（音色/语速/音量/人设/模型/思考、AI 自检、语音测试）、屏幕文字、天气/城市、指示灯、文件写入。
- **摄像头预览**（端口 8081）：`/snapshot` JPEG、`/stream` MJPEG（640×480，约 5 fps），与 Agora 共享摄像头。
- **取消 3 分钟待机深睡**：空闲不再进入深度睡眠，网络错误/配网的 5 分钟倒计时保留。
- **音量默认 10/10**，保存于工厂配置，OTA 后保留。

---

## 目录结构

| 路径 | 内容 |
|------|------|
| `Armino-Bash/` | 官方 Armino Bash 0.3.0（GCC 10.3/14.3、cmake、ninja、Python 3.12、venv） |
| `bk_aidk/` | SDK + 应用工程 + 构建产物 |
| `bk_aidk/projects/beken_genie/` | 主工程（`main/`、`config/`、`webui/`） |
| `bk_aidk/projects/common_components/` | 公共组件（ASR、双屏 UI、天气、HTTP、提示音资源等） |
| `bk_aidk/projects_vendor/` | SDK 原厂 `projects` 备份 —— 不要删 |
| `bk_aidk/build/beken_genie/` | 构建输出，OTA 包为 `bk7258/encrypt/app_pack.rbl` |
| `agent_server/` | 自研 WebSocket Agent（FastAPI + 阿里云 ASR/TTS + LLM；见该目录 README） |
| `tools/bkfil/` | BKFIL 烧录工具（`bk_loader.exe`，GUI） |
| `downloads/` | 安装包与工具压缩包 —— 不要删 |
| `fw_backup_20261207/` | 2026-12-04 固件分区备份（`app*.bin`、`app_pack.rbl`） |
| `webui_preview/` | 配置网页多分辨率截图 |
| `armino_env.sh` / `armino_bash.bat` | 构建环境入口 / 已配置好的 Git Bash |
| `AGENTS.md` | 面向 AI 代理 / 自动化工具的工作说明 |
| `DEVELOPMENT_ENV.md` | 开发环境与 Windows 适配说明 |
| `HTTP_CONFIG_SERVER.md` | HTTP 服务页面与 API 详细说明 |
| `BK7258_CLI_help.txt` | 旧固件 CLI 命令备份 |

---

## 快速开始

### 1. 构建环境

统一通过 `armino_env.sh` 进入环境（设置 `PATH`、`WINPTY=1`、`TOOLCHAIN_DIR`），不要直接裸跑 `make`：

```bat
rem 双击打开已配置好的 Git Bash
E:\MyProjects\YeeBKChipAI\armino_bash.bat
```

或非交互构建：

```powershell
E:\MyProjects\YeeBKChipAI\Armino-Bash\Tools\Git\2.55.0\bin\bash.exe --login -c `
  'source /e/MyProjects/YeeBKChipAI/armino_env.sh; cd /e/MyProjects/YeeBKChipAI/bk_aidk; make ...'
```

> Windows 下对 SDK 做过若干必要补丁（盘符大小写、`.exe` 后缀、换行符等）。重新克隆 SDK 后需要重做，详见 `DEVELOPMENT_ENV.md`。

### 2. 编译

CPU1 / CPU2 必须**先单独编译**，否则 `make bk7258` 只编 CPU0，打包会缺 `app1.bin` / `app2.bin`：

```bash
cd /e/MyProjects/YeeBKChipAI/bk_aidk

make bk7258_cp1 PROJECT=beken_genie -j8
make bk7258_cp2 PROJECT=beken_genie -j8
make bk7258     PROJECT=beken_genie -j8
```

构建约 10–20 分钟（`-j8`），建议后台执行并检查日志尾部。

产物：

| 文件 | 说明 |
|------|------|
| `build/beken_genie/bk7258/app.bin` | CPU0 应用 |
| `build/beken_genie/bk7258_cp1/app.bin` | CPU1 应用 |
| `build/beken_genie/bk7258_cp2/app.bin` | CPU2 应用 |
| `build/beken_genie/bk7258/encrypt/app_pack.rbl` | **OTA 升级包（推荐交付物）** |
| `build/beken_genie/bk7258/all-app.bin` | Windows 下为 0 字节，不可用 |

### 3. OTA 升级（推荐）

**方式 A：串口 CLI**

```powershell
# PC 上启动 HTTP 服务（encrypt 目录）
D:\Python313\python.exe -m http.server 9000 --bind 0.0.0.0 `
  --directory "E:\MyProjects\YeeBKChipAI\bk_aidk\build\beken_genie\bk7258\encrypt"
```

串口（`COM9`，115200）发送：

```text
http_ota http://<PC局域网IP>:9000/app_pack.rbl
```

**方式 B：HTTP API**（无需串口）

```powershell
Invoke-RestMethod -Method Post -Uri http://<板子IP>/api/ota `
  -ContentType 'application/json' -Body '{"url":"http://<PC局域网IP>:9000/app_pack.rbl"}'
```

看到 `OTA ... (100.00%)`、`ota_success.` 后设备自动重启。Wi-Fi、音量、AI 配置等保存在工厂配置 / easyflash 中，OTA 会保留。

> `fw_build` 取自 `http_config_server.c` 的 `__DATE__/__TIME__`，增量编译未重编该文件时不会变化，**不能单独作为 OTA 版本判据**。
>
> OTA 服务用完请及时关闭，不要长期开着。Windows 防火墙需放行 Python 或 TCP 9000。
>
> Windows 可能保留 8000 端口（`WinError 10013`）。如果 `http.server` 启动失败，改用 9000 等未被排除的端口，并同步修改 OTA URL；可用 `netsh interface ipv4 show excludedportrange protocol=tcp` 查看排除范围。

### 4. BKFIL 烧录（备用）

`all-app.bin` 因 Windows 缺少 Linux 版 `cmake_encrypt_crc` 而为 0 字节，优先 OTA。如必须用 BKFIL，可按分区偏移分别烧录：

| 文件 | 偏移 |
|------|------|
| `bootloader.bin` | `0x0` |
| `app.bin` | `0x11000` |
| `app1.bin` | `0x2db000` |
| `app2.bin` | `0x451000` |

烧录前建议先用 BKFIL 读 Flash 备份；不要在未确认的情况下擦除整片 Flash。

---

## HTTP 配置服务

固件启动后自动监听 **80** 端口，浏览器打开 `http://<板子IP>/`；摄像头预览在 **8081**。

主要接口（完整说明见 `HTTP_CONFIG_SERVER.md`）：

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/status` | Wi-Fi、电池、音量、内存、OTA、LED 状态 |
| GET | `/api/ping` | 服务探测 / 是否需要令牌 |
| POST | `/api/wifi` | 修改 Wi-Fi |
| POST | `/api/volume` | 音量 0–10 |
| POST | `/api/ota` | HTTP OTA |
| POST | `/api/reboot` | 重启 |
| POST | `/api/token` | 设置 / 清除访问令牌 |
| GET/POST | `/api/ai/config` | Agent 地址、Token、语音配置（音色/语速/音量/人设/模型/思考） |
| POST | `/api/ai/test` | 检测 Agent 地址、Token、ASR/TTS、LLM 配置 |
| POST | `/api/ai/voice-test` | 从 Agent 服务端合成测试语音并在扬声器播放 |
| POST | `/api/ai/stop` | 停止当前 AI 会话 |
| GET/POST | `/api/display/text` | 双屏文字 |
| GET | `/api/display/weather` | 刷新天气页 |
| GET/POST | `/api/weather/city` | 查询 / 设置天气城市 |
| GET/POST | `/api/led` | 红/绿指示灯，`{"manual":false}` 恢复自动 |
| POST | `/api/fs/fetch` | 从局域网下载文件写入 SD NAND（更新提示音） |

- 默认无认证；设置令牌后所有 `/api/*`（`/api/ping` 除外）需带 `X-Auth-Token`。
- 8081 端口因 `<img>` 无法带自定义头，使用 `?token=xxx`。
- 服务为单任务、明文 HTTP，仅建议在可信局域网使用。

### 语音设置（板子后台）

板子网页 `http://<板子IP>/` 的“AI / 大模型配置”现在可以直接调：

- 音色：18 种阿里云普通话 / 童声 / 男声；
- 语速：`-500` 到 `500`，约 `0.5x` 到 `2x`；
- 音量：`0` 到 `100`；
- 人设：系统提示词，建议不超过 240 个汉字（easyflash 参数区约 1023 字节）；
- 模型：例如 `deepseek-flash`；
- 思考模式：默认关闭，降低首句延迟。

保存后存在 easyflash 的 `d_ai_agent_params`，唤醒连上 WebSocket 后作为 `agent.config` 发给 Agent 服务端，服务端写入 `data/agent_settings.json`。保存后**下次唤醒**生效。

板子网页还提供两个自检按钮：

- 检测 AI 配置：校验服务地址、Token、ASR/TTS、LLM，并显示当前音色和思考模式；
- 测试语音：从服务端合成一句测试话并在扬声器播放，建议先停止 AI 会话。

这两个自检请求都使用 POST，设备 Token 放在 `Authorization: Bearer` 头里；测试语音的请求体还会带上板子当前保存的音色、语速和音量。

服务端另保留 `/admin` 页面用于试听音色和调试，用 `agent_server/.env` 的 `ADMIN_TOKEN` 登录；日常不需要打开。

---

## 串口调试

- 端口：`COM9`，115200 8N1（CH340）。
- 常用 CLI：`help`、`state`、`factory_read`、`http_ota`、`ip`、`tasklist`。
- 新固件约 91 条命令，部分被项目配置裁剪（如没有 `version`、`reboot`）；重启可用 `POST /api/reboot`。
- 提高日志级别：`log 1 3`（INFO），串口可看到更多组件日志。
- 联网检查：`state` 应显示 `sta: 1` 及 SSID。

---

## 关键配置与注意事项

- **唤醒词链路**：`bk7258_cp1/config` 和 `bk7258_cp2/config` 都必须有 `CONFIG_AI_ASR_MODE_CPU2=y`，且 `app_event_asr_evt_callback()` 不能提前 `return`，否则唤醒词无效或无响应。关闭词匹配包含“再见/拜拜”的识别结果（ASR 可能返回“再见拜拜了”“拜拜再见”等变体）；CPU2 的 ASR 日志不走主串口，验证看 `app_evt:...:asr event callback: 1`。
- **提示音 WAV**：必须是标准 44 字节头（`fmt` 块 16 字节）；带 18 字节 `fmt`（cbSize）的文件会报 `check wav head fail`。文件需放在 SD NAND 根目录，可用 `/api/fs/fetch` 写入。
- **AI 会话**：唤醒后 `beken_auto_run()` 连接由 `d_ai_server_url` 推导的 `ws(s)://.../ws?token=...`；检查设备网页 Agent 地址/Token、服务端 WebSocket 是否可达、`DEVICE_TOKENS` 是否一致。板子网页保存的语音设置会在唤醒时以 `agent.config` 发给服务端，服务端日志出现 `device agent config applied` 表示同步成功。旧的 `convoai_*` 日志不再适用于新链路；服务端见 `agent_server/README.md`。
- **待机**：3 分钟待机深睡已取消；网络错误/配网的 5 分钟倒计时仍保留。
- **摄像头**：与 Agora 视频共享，AI 优先；预览被占用时返回 503。
- **指示灯**：GPIO40 红 / GPIO41 绿可软件控制；充电口旁的充电灯由 ETA3422 硬件驱动，软件无法控制。
- **SDK 目录**：不要删除 `projects_vendor/`、`downloads/`、`tools/`、`Armino-Bash/`；不要在 `bk_aidk` 执行 `git clean` / `git reset --hard`。

---

## 文档索引

| 文档 | 内容 |
|------|------|
| `AGENTS.md` | 代理工作规则、构建/OTA 细节、当前固件修改与已知问题 |
| `DEVELOPMENT_ENV.md` | Windows 开发环境、构建、Windows 适配补丁 |
| `HTTP_CONFIG_SERVER.md` | HTTP 页面功能、API、摄像头、AI 配置、验证记录 |
| `agent_server/README.md` | Agent 服务部署、WebSocket 协议、`/admin` 后台与故障排查 |
| `SELF_HOSTED_AGENT.md` | 自研 Agent 架构、固件补丁与选型 |
| `BK7258_AI玩具开发板_开发技术文档.md` | 开发板原始硬件资料 |
| `开发问题总结.md` | 开发过程中的问题与处理记录 |

---

## 安全说明

- 仓库与本 README 不包含 Wi-Fi 密码、Token、私钥等敏感信息；请勿把它们写入文档或提交到版本库。
- HTTP 配置服务默认无 TLS、无认证，仅在可信局域网使用；公网/不可信网络请设置访问令牌并谨慎开放端口。
- LLM API Key 建议只放在 Agent 服务端，设备端页面为明文 HTTP。
