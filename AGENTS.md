# AGENTS.md

> 面向 AI 代理 / 自动化工具的工作说明。人类开发环境说明见 [`DEVELOPMENT_ENV.md`](DEVELOPMENT_ENV.md)。

## 项目概览

- **硬件**：BEKEN BK7258 AI 玩具开发板（V1.0，双 GC9D01 160×160 SPI LCD、DVP 摄像头、麦克风、双扬声器、CH340 USB-UART、锂电池）。
- **当前工程**：`beken_genie` + Agora 示例（SDK `bk_aidk` `ai_release/v2.0.1.8` + Agora 示例 `projects`）。
- **当前固件**：已通过 OTA 升级为本工作区构建的版本；已关闭 3 分钟待机深度睡眠；音量等级 10/10；Wi-Fi 配网保留；内置 HTTP 配置服务（端口 80）。
- **串口**：`COM9`，115200 8N1（板载 CH340）。
- **网络**：板子 `192.168.10.56`（DHCP，可能变化），PC `192.168.10.52`（2026-12-09 实测，DHCP，以 `Get-NetIPAddress` 为准）。
- **用户原始资料**：`BK7258_AI玩具开发板_开发技术文档.md`、`微信图片_20261125173931_94_76.jpg` —— 不要删除、覆盖或移动。

## 目录结构

| 路径 | 说明 |
|------|------|
| `Armino-Bash/` | 官方 Armino Bash 0.3.0（GCC 10.3/14.3、cmake、ninja、make、Python 3.12、venv） |
| `bk_aidk/` | SDK + 应用工程 + 构建产物（git 仓库，含 `bk_avdk`/`bk_idk` 子模块） |
| `bk_aidk/projects/` | Agora 示例工程（`beken_genie` + `common_components`） |
| `bk_aidk/projects_vendor/` | SDK 原厂 `projects` 备份 —— 不要删 |
| `bk_aidk/build/beken_genie/` | 最终构建（`app_pack.rbl` 是 OTA 交付物） |
| `agent_server/` | 自研 WebSocket Agent（FastAPI + 阿里云 ASR/TTS + LLM；见 `agent_server/README.md`） |
| `tools/bkfil/` | BKFIL 烧录工具（`bk_loader.exe`，GUI） |
| `downloads/` | Armino Bash 安装包、BKFIL 压缩包 —— 不要删 |
| `armino_env.sh` | 构建环境入口（PATH、`WINPTY=1`、`TOOLCHAIN_DIR`） |
| `armino_bash.bat` | 双击打开配置好的 Git Bash |
| `BK7258_CLI_help.txt` | 旧固件 227 条 CLI 命令备份 |
| `DEVELOPMENT_ENV.md` | 人类可读的环境/构建/OTA 说明 |
| `HTTP_CONFIG_SERVER.md` | 内置 HTTP 配置服务的使用说明与 API |

## 构建环境

统一使用 `armino_env.sh`，不要直接裸跑 `make`（否则 `armino` 会因非 TTY 的 winpty 自重启失败）：

```bash
# 交互终端
E:\MyProjects\YeeESP32AI\armino_bash.bat

# 或非交互构建
E:\MyProjects\YeeESP32AI\Armino-Bash\Tools\Git\2.55.0\bin\bash.exe --login -c \
  'source /e/MyProjects/YeeESP32AI/armino_env.sh; cd /e/MyProjects/YeeESP32AI/bk_aidk; make ...'
```

关键环境：

- `WINPTY=1`：跳过 `armino` 在 MSYS2 下的 winpty 自重启。
- `TOOLCHAIN_DIR`：指向 `Armino-Bash/Tools/gcc-arm-none-eabi-10.3-2021.10/bin`。
- Python venv：`Armino-Bash/Tools/armino-py`，`setuptools` 固定 80.9.0（82 移除了 `pkg_resources`）。

## 构建

```bash
cd /e/MyProjects/YeeESP32AI/bk_aidk
make bk7258_cp1 PROJECT=beken_genie -j8
make bk7258_cp2 PROJECT=beken_genie -j8
make bk7258 PROJECT=beken_genie -j8
```

**为什么 CPU1/CPU2 要单独先编**：`projects/beken_genie/pj_config.mk` 里的 `PRE_BUILD_TARGET :=` 会覆盖 `soc_config.mk` 加入的预构建目标，直接 `make bk7258` 只编 CPU0，最后打包会缺 `app1.bin`/`app2.bin`。

产物：

| 文件 | 说明 |
|------|------|
| `build/beken_genie/bk7258/app.bin` | CPU0 应用 |
| `build/beken_genie/bk7258_cp1/app.bin` | CPU1 应用 |
| `build/beken_genie/bk7258_cp2/app.bin` | CPU2 应用 |
| `build/beken_genie/bk7258/encrypt/app_pack.rbl` | **OTA 升级包，推荐交付物** |
| `build/beken_genie/bk7258/all-app.bin` | Windows 下为 0 字节（见已知问题） |

构建约 10–20 分钟（`-j8`），请放后台执行并检查日志尾部。

## 不要回退的 Windows 补丁

重新克隆 SDK / 还原文件后，以下补丁需要重做：

1. `armino_env.sh`：`export WINPTY=1`、`export TOOLCHAIN_DIR=...`。
2. `bk_idk/tools/build_tools/armino_actions/core_ext.py`：
   `if cur_dir != armino_path:` → `if realpath(cur_dir) != realpath(armino_path):`
   （Windows 盘符大小写 `E:` vs `e:` 会把项目路径改成 SDK 根目录）。
3. `bk_idk/tools/build_tools/cmake/kconfig.cmake`：`LOGIW(` → `LOGW(`。
4. 三个项目配置增加工具链路径：
   `projects/beken_genie/config/{bk7258,bk7258_cp1,bk7258_cp2}/config`
   ```text
   CONFIG_TOOLCHAIN_PATH="E:/MyProjects/YeeESP32AI/Armino-Bash/Tools/gcc-arm-none-eabi-10.3-2021.10/bin"
   ```
5. 三个工具链 cmake 增加 Windows `.exe` 后缀：
   `bk_idk/middleware/soc/{bk7258,bk7258_cp1,bk7258_cp2}/toolchain-*.cmake`
   （`CMAKE_HOST_WIN32` 时给 `arm-none-eabi-*` 加 `${toolchain_exe_suffix}`）。
6. `bk_idk/middleware/boards/bk7258/bk7258.wrapper`：
   - `BK_UTILS_TOOL = f'{sys.executable} {tools_dir}/beken_utils/main.py'`
   - `pack --prebuild` 生成头文件后把 `\r\r\n` 规范为 `\r\n`。
7. `bk_idk/tools/env_tools/beken_utils/scripts/gen_partition.py`：
   两个 `open(..., 'w+')` 改为 `open(..., 'w+', newline='')`。
8. `bk_idk/tools/build_tools/cmake/kconfig.cmake`：mconf 构建块前加
   `if(EXISTS "${src_path}/Makefile")`；SDK 副本缺少 `tools/build_tools/kconfig`
   C 源码时改为 `set(MCONF "echo")` 并 `LOGW`。否则每次 CMake 重配置都会因
   `No download info given for 'mconf-armino'` 失败。正常编译用 Python confgen，
   不依赖 mconf；此补丁仅让 `menuconfig` 变成空操作。

## 功能修改（当前固件）

- 语音唤醒：Wanson ASR 使用 `group_version_words_v2` 词表，唤醒词为 **“小艾小艾”**，关闭词 **“再见再见”**；配置在 `projects/beken_genie/config/bk7258_cp2/config`，结果匹配在 `projects/common_components/asr/armino_asr.c`。
  - 必须保证 `bk7258_cp1/config` 和 `bk7258_cp2/config` 都有 `CONFIG_AI_ASR_MODE_CPU2=y`：CPU1 靠它初始化 ASR 并回传 AEC 数据，CPU2 靠它处理 ASR 初始化/音频数据；任一为 `n` 唤醒词都会完全失效。
  - `projects/common_components/bk_app_event/app_event.c` 的 `app_event_asr_evt_callback()` 不能被提前 `return`，否则能识别唤醒词但 App 不启动对话（无提示音、无 AI 响应）。
  - 关闭词为模糊匹配：识别结果包含“再见”或“拜拜”即视为关闭（ASR 常返回“再见拜拜了”“拜拜再见”等变体，精确匹配“再见再见”会漏识别），逻辑在 `armino_asr.c`。
  - CPU2 的 ASR 日志不走主串口，验证关闭词看 App 日志 `app_evt:E(...):asr event callback: 1`（唤醒是 `0`）。
  - 语音调出天气/时间/日历：说 **“回家模式”**（`armino_asr.c` 返回 3 → CPU1 新事件 `AUD_TRAS_ASR_SHOW_WEATHER_IND` → App `APP_EVT_SHOW_WEATHER` → `weather_app_show_now()`，显示天气/时钟并结束对话）。Wanson 离线词表固定，**没有“屏幕显示”**；该词由服务端 ASR 识别（见下条），如要让它在离线状态也能直接唤醒，需要华镇重新生成 `libasr.a` 和 FST 模型。
  - 上述两项被重置后，串口仍可能有正常音频日志但唤醒无反应；可用 `log 1 3` 提高日志级别后对麦克风说“小艾小艾”，出现 `asr event callback: 0` 即识别链路正常。
- 提示音：`projects/common_components/resource/*_zh.wav` 为中文提示音（16 kHz 单声道 16-bit，微软 Huihui TTS），`app_event.c` 使用 `_zh.wav` 路径；文件需放到 SD NAND 根目录。可用 `POST /api/fs/fetch` 从 PC HTTP 服务写入（见 `HTTP_CONFIG_SERVER.md`）。WAV 必须是标准 44 字节头（`fmt` 块 16 字节）；带 18 字节 `fmt`（含 cbSize）的文件会被 SDK 判定 `check wav head fail` 而无法播放，TTS 生成后需去掉 `fmt` 里的 2 字节 cbSize 并把 `fmt` 长度改为 16。
- `projects/common_components/bk_countdown/countdown_app.c`：
  `[COUNTDOWN_TICKET_STANDBY] = 3 * 60 * 1000` → `COUNTDOWN_INFINITE`，
  **取消 3 分钟待机深度睡眠**（网络错误/配网的 5 分钟倒计时保留）。
- 音量通过工厂配置 `volume=10`（`factory_write` + `factory_sync` + 重启钳到最大值），OTA 会保留。
- `projects/beken_genie/main/http_config_server.c`：内置 HTTP 配置服务（默认端口 80），页面 `/`，API `/api/status`、`/api/wifi`、`/api/volume`、`/api/ota`、`/api/reboot`、`/api/token`；令牌存工厂配置 `http_token`；可用 `CONFIG_HTTP_CONFIG_SERVER` 关闭。
- `projects/beken_genie/main/http_camera.c`：摄像头预览（默认端口 8081），`/snapshot` JPEG、`/stream` MJPEG（640×480，约 5 fps）；与 Agora 视频共享摄像头，AI 优先；可用 `CONFIG_HTTP_CAMERA` 关闭。
- `projects/beken_genie/main/http_config_server.c`：AI 配置页/API（`/api/ai/config`、`/api/ai/test`、`/api/ai/stop`）；Agent 地址、Token、启动参数存 easyflash（`d_ai_server_url`/`d_ai_token_id`/`d_ai_agent_params`）。
- `agent_server/`：自研 WebSocket Agent（FastAPI + WebSocket），直接处理固件 `bk_wss` 的 PCM 16k/20ms；流程为 VAD → 阿里云一句话识别 → 通义千问/DeepSeek → 阿里云 TTS（PCM 16k）→ 二进制帧回设备。设备网页“Agent 服务地址”填 HTTP(S) 基地址，固件自动推导 `ws(s)://.../ws?token=...`。部署、协议和固件补丁见 `agent_server/README.md`，总方案见 `SELF_HOSTED_AGENT.md`。
- `agent_server` 语音设置：主入口是板子网页“AI / 大模型配置”（音色/语速/音量/人设/模型/思考），存 easyflash `d_ai_agent_params`；唤醒连上 WSS 后由 `bk_wss_main.c` 以 `agent.config` 文本发给服务端，服务端写入 `data/agent_settings.json`。服务端 `/admin` 用账号密码登录（`data/admin.db`，scrypt 哈希 + HttpOnly Cookie）；首次启动可用页面初始化，或 `.env` 的 `ADMIN_USERNAME`/`ADMIN_PASSWORD` 自动建号；旧 `ADMIN_TOKEN` 仅保留 `X-Admin-Token` 脚本兼容。DeepSeek 默认关闭思考（`thinking: disabled`）。板子参数区约 1023 字节，人设建议 ≤240 汉字。
- `agent_server` 管理台 P0（2026-12-12）：`/admin` 支持登录/退出/改密、登录限流与审计；概览（版本/运行时长/配置状态/活跃会话/今日会话轮次）；AI 设置新增欢迎语、空闲超时、历史轮数、工具开关、默认城市/时区；会话按设备/日期筛选分页；`python -m app.cli list-users|create-admin|reset-password` 用于账号恢复。硬件控制（重启/OTA/LED/屏幕/摄像头/配网等）不纳入服务端后台。CSRF 来源校验按主机名比较并信任浏览器 `Sec-Fetch-Site: same-origin`；反向代理改写 Host 导致“请求来源不匹配”时，在 `.env` 设 `ADMIN_ALLOWED_ORIGINS`（逗号分隔）并重启。
- `agent_server` 管理台 P1（2026-12-12）：AI 配置拆为“大模型 / 音色与语音 / 提示词与工具”三个页签。大模型支持接口类型、Base URL、模型、温度、思考模式和在线测试；音色页支持阿里云 AccessKey ID/Secret、AppKey、地域、TTS 音调（Secret 只写不回显，只有显式修改才写入 `data/agent_settings.json`）；提示词页内置小艾/天才同桌/老师/故事大王/英语陪练/恐龙博士模板并支持自定义模板（`data/prompt_presets.json`），工具可逐个启用/禁用（`specs()` 过滤 + `execute()` 拒绝），另有欢迎语/空闲超时/历史轮数/默认城市/时区。`ADMIN_COOKIE_SECURE` 可覆盖 Cookie Secure 判断。
- `agent_server` 管理台路由与对话历史（2026-12-12）：管理台改为真实 URL（`/admin/overview|llm|voice|prompt|sessions|audit|account`，会话详情 `/admin/sessions/<id>`），前端用 `history.pushState` + `popstate`，刷新/深链/前进后退都可用；JSON 接口统一迁到 `/admin/api/*`（登录仍 `/admin/auth/*`），页面路由不再和接口抢路径。`sessions.db` 新增 `messages` 表，按轮记录用户语句和模型回复（`SessionStore.add_message`），会话列表新增 `message_count`，详情接口 `GET /admin/api/sessions/<id>`。大模型页改为纯 OpenAI 兼容：接口地址/模型/调用 Key（Key 只写不回显，仅显式修改时写入 `data/agent_settings.json`，否则继续用 `.env` 的 `LLM_API_KEY`），服务端按地址和模型自动推断 DeepSeek/通义/Ollama 的思考参数。页面在 4K 下最大宽度 2000px，≥1500px 时统计卡片 6 列、工具 4 列。
- `agent_server` 工具调用（2026-12-09，2026-12-12 扩展）：`app/agent/tools.py` 注册 `get_current_datetime`、`get_lunar_date`、`calculate`、`get_solar_term`、`get_holiday`、`get_culture_content`、`math_quiz`、`get_weather`、`get_air_quality`、`get_life_index`、`get_weather_warning`、`web_search`；和风天气三个工具仅在 `qweather_enabled` 时注册，复用 12 小时城市缓存，空气质量/预警缓存 10 分钟、生活指数 30 分钟。`app/services/llm.py` 实现 OpenAI 兼容 tool loop；天气默认 Open-Meteo（可选 `QWEATHER_API_KEY` 或 JWT），联网搜索用 DeepSeek Search API（`/v1/tools/search`，DeepSeek LLM 默认复用 `LLM_API_KEY`）；`AGENT_TOOLS=0` 可关闭，`AGENT_TOOL_MAX_ROUNDS=3` 限制工具轮数。
- `agent_server` 本地工具（2026-12-12）：`app/knowledge/calc.py` 用 AST 白名单做数学表达式求值和单位换算（含中文单位），`app/knowledge/city_tz.py` 提供城市→IANA 时区映射，`app/knowledge/solar_terms.py` 用天文公式算 1900–2100 二十四节气（UTC+8），`app/knowledge/cn_holidays.py` 内置国务院 2026–2027 节假日/调休表（每年通知发布后需更新），`app/knowledge/culture.py` + `app/knowledge/culture_data/*.json` 提供 76 首古诗（含 50 首《唐诗三百首》五绝/七绝）、70 个成语故事、12 个原创睡前故事（按标题/作者/关键词查询，连续推荐不重复），`app/knowledge/math_quiz.py` 提供按 WSS 会话隔离的数学口算游戏（默认 5 题，easy/medium/hard，答错一次提示、两次公布答案，支持中文数字答案）。`app/agent/tools.py` 的 `ToolContext.session_key` 由 `ConnectionSession` 注入，会话结束调用 `ToolRegistry.clear_session()` 清理状态。`get_solar_term` 默认返回全年列表 + 当前/下一节气；`get_holiday` 支持按年或按日期查询。
- 和风天气 JWT（2026-12-12）：`agent_server` 的 `get_weather` 已支持和风天气 Ed25519 JWT 认证（`QWEATHER_KID`/`QWEATHER_PROJECT_ID`/`QWEATHER_PRIVATE_KEY`，支持 PEM 或 Base64 PKCS#8，token 缓存自动续签，优先于 `QWEATHER_API_KEY`），凭证与 `esp32-yee-clock` 共用，配置在 `agent_server/.env`（已 gitignore）；专属 Host 为 `QWEATHER_API_HOST`；失败自动回退 Open-Meteo。
- 板子 AI 自检：`/api/ai/test` 返回 Token、ASR/TTS、LLM、音色、思考、模型；`/api/ai/voice-test` 会 POST 到服务端 `/device/voice-test`（Token 放在 Authorization 头，请求体带板子保存的 voice/speech_rate/volume），下载测试 WAV 后播放（建议先停止 AI 会话）。
- 自研 Agent 的固件开关：`projects/beken_genie/config/bk7258/config` 增加 `CONFIG_WEBSOCKET=y`、`CONFIG_WEBSOCKET_TLS=y`、`CONFIG_BK_WSS_TRANS=y`；`bk_wss_main.c` 从 `d_ai_server_url`/`d_ai_token_id` 生成 WebSocket URL；`app_event.c` 唤醒调用 `beken_auto_run()`、待机调用 `beken_rtc_stop()`；`bk_smart_config/CMakeLists.txt` 在 WSS 模式下排除 Agora 适配器，避免重复符号。
- 自研 Agent 固件补丁重做清单（重新克隆 SDK 后）：`network_transfer/Kconfig` 增加 `AGENT_WSS_URL`；`bk_wss_main.c` 增加 URL 推导、15 秒连接超时、`bk_ef.h`；`bk_wss.h` 暴露 `beken_auto_run`/`beken_rtc_stop`；`bk_smart_config/CMakeLists.txt` 让 WSS/Agora 适配器二选一；`agora_rtc_main.c` 在 WSS 模式下把 `g_connected_flag` 改为 `static`；`http_config_server.c` 的 `/api/ai/stop` 切到 `beken_rtc_stop`。
- WSS 稳定性加固（2026-12-09，已实测 OTA）：`bk_wss_main.c` 在 `rtc_websocket_create()` 失败时也会释放 `rtc_sem` 并复位 `rtc_thread_hdl`，避免 app_event 线程永久卡在 `beken_rtc_start()`；`beken_auto_run()` 防止重复启动；`beken_rtc_stop()` 处理“启动握手未完成”和自超时退出的情况；`bk_wss.c` 的音频发送加全局锁、指针检查和 1 秒发送超时，`rtc_websocket_stop()` 在释放 session 前与音频发送互斥；`bk_websocket_client.c` 增加 `os_malloc`/URI 空指针检查。`CONFIG_WIFI_PS_DISABLE=y`，且待机不再 `bk_wifi_sta_pm_enable()`，避免空闲时 Wi-Fi 掉线。
- 唤醒后卡死/假断网的真正根因（2026-12-09）：`rtc_websocket_msg_handle()` 的 `hello_response` 分支是 `ws_client_recv()` 在持有 `client->mutex` 时同步回调的，里面又调用 `__send_agent_config()` → `websocket_client_send_text()` 二次锁同一把非递归互斥锁，WebSocket 任务自死锁；随后音频发送也拿不到锁，`mic_data_rb` 被写满，HTTP/网络看起来全挂。已把 `agent.config` 发送移到 `beken_rtc_main()` 连接成功后的独立线程上下文。另在 `websocket_client_destroy()` 中先 `shutdown` socket、等待 RX 任务真正退出后再释放 session，避免第二次启动复用同一 fd 把 lwIP 发送队列搞死。
- 2026-12-09 22:25 实测（OTA 后）：`/api/ai/start` / `/api/ai/stop` 连续两次，堆内存每次从 ~13 KB 恢复到 ~65 KB，服务端会话正常结束；说“小艾小艾”唤醒后服务端会话 `turns` 持续增加（实测 6 轮），串口 `mic_data_rb` 错误为 0，HTTP 全程可访问。
- WSS Token 认证（2026-12-09）：固件不再把 token 拼进 URL，`__build_agent_auth_header()` 生成 `Authorization: Bearer <token>\r\n`，通过 `websocket_cfg.headers` 放进 WebSocket Upgrade 请求；Agent 地址支持 `http://`/`https://`/`ws://`/`wss://` 四种写法（http→ws、https→wss），旧配置里残留的 `?token=...` 会被忽略。服务端 `/ws` 同时兼容 query token 和 Authorization 头，固件日志不再打印 token 或自定义 header 内容。
- Token header 实测（2026-12-09 22:44）：串口显示 `custom headers: 67 bytes`，`ws://49.232.238.15:8771` 与 `wss://echo.websocket.org/ws` 均完成握手（后者 `ssl_handshake done`）；串口日志中 token 和 `Authorization: Bearer` 出现次数为 0；`/api/ai/config` 的 `server_url` 已恢复为 `http://49.232.238.15:8771`。
- 调试接口：`POST /api/ai/start` 模拟唤醒（走 `APP_EVT_ASR_WAKEUP`，用于不说话的 WSS 联调）；`POST /api/ai/stop` 现在也走 `APP_EVT_ASR_STANDBY`，由 app_event 线程统一启停。
- 关闭词匹配只接受较短的整句（UTF-8 ≤24 字节，约 8 个汉字）且包含“再见/拜拜”，避免长句里出现“再见”被误判为关闭。
- 对话交互（2026-12-09）：
  - 唤醒后双屏显示 `/genie_eye.avi`（眨眼）；对话结束不再 `lvgl_app_deinit()` 关屏，而是保持 LCD 常开并立即重绘天气 + 时钟/日期页（`weather_app_show_now()`，先显示缓存，数据过期再后台刷新）。
  - 30 秒无新对话结束：服务端 `AGENT_IDLE_TIMEOUT=30`（`agent_server/app/services/pipeline.py` 的 `idle_watch()`）发送 `{"type":"agent.command","action":"end_session","reason":"idle_timeout","silent":true}`；固件 `app_event.c` 的 `dlg_idle` 线程 35 秒本地兜底。WSS 文本、下行音频、唤醒都会刷新固件计时。
  - 语音“屏幕显示”：离线 Wanson 词表没有该词，必须先用“小艾小艾”唤醒，由服务端 `agent_server/app/agent/intent.py` 从 ASR 文本识别（“屏幕显示/显示屏幕/回家模式”），发送 `{"type":"agent.command","action":"show_weather"}`，设备显示天气 + 时钟并结束对话。
  - 说“对话结束/不想对话/不聊了/再见/拜拜”结束对话（服务端识别 + 原离线再见词）；`silent=1` 的结束不播放“再见”提示音。
  - `rtc_websocket_msg_handle()` 处理 `agent.command`；`lvgl_app_show_eyes()` 在显示已打开（天气页）时切回眼睛 AVI；`weather_app_show_now()` 直接调用 `lvgl_app_show_weather()`。
  - 正常结束由设备主动关 WSS，服务端不先关 socket，避免固件误报 `APP_EVT_RTC_CONNECTION_LOST` 并播放断线提示音（`app_event_dialog_active()` 也做了兜底判断）。
- 2026-12-09 23:14 OTA/实测：`app_pack.rbl` 通过 `POST /api/ota` 升级成功，`fw_build=Dec  9 2026 23:02:45`，Wi-Fi 自动回连；`/api/ai/start` → 4 s → `/api/ai/stop` 堆内存 66 KB → 51 KB → 66 KB；start 后不操作 42 s 堆内存恢复 66 KB，验证 35 秒本地兜底会结束会话。
- 截至本次 OTA，`49.232.238.15:8771` 上的 `agent_server` 仍是旧版；要让“屏幕显示”“对话结束/不想对话”“服务端 30 秒计时”生效，需要把本工作区 `agent_server` 部署上去（固件 35 秒兜底和离线“再见/拜拜”已生效）。
- `projects/common_components/dual_screen_avi_play/`：LVGL 双屏文字/天气界面；左屏（画布 y=0..159）城市在顶部，下方为居中的“当前温度 + 天气图标 + 天气文字”一行（20 px 字体，避免超出 160 px），再下方为最低℃至最高℃和湿度；右屏（y=160..319）时钟/日期/星期/农历；新增 `lv_font_hello.c`、`lv_font_weather_20/24/48.c`、`lv_font_lunar_22.c`、`weather_icons.c`（56×56 天气图标）。`lv_font_weather_24.c` 的 `--symbols` 需包含 `至`（温度范围分隔符），否则会缺字；`lv_font_lunar_22.c` 的 `--symbols` 需包含 `一`，否则“初一/十一/廿一/三十一”会缺“一”。
- `projects/beken_genie/main/weather_app.c`：和风天气 v7 `weather/now`；设备端 Ed25519 JWT（内置 TweetNaCl）、SNTP 对时、gzip（miniz tinfl）；城市通过 `/api/weather/city` 查询并保存到 easyflash `w_city_id`/`w_city_name`（默认西安）。
- 天气页自动刷新：首次显示后启动 `wx_tick` 线程，每分钟更新右屏时钟（`HH:MM`，冒号每 500 ms 切换一次实现每秒闪烁）并按本地时间重算日期/星期/农历；每 30 分钟静默刷新一次天气，AI 对话/动画占用屏幕时不抢占画面（显示关闭时仅更新状态）。左屏温度范围来自和风天气 `weather/3d` 的 `tempMin`/`tempMax`（显示为 `-7℃至0℃`），图标来自 `now.icon` / `iconDay`。
- 开机联网自动显示：`weather_app_event_register()` 在 `app_main.c` 的 `app_event_init()` 之后注册，监听 `APP_EVT_RECONNECT_NETWORK_SUCCESS` / `APP_EVT_NETWORK_PROVISIONING_SUCCESS`；拿到 IP 后立即打开双屏并画出占位页（城市、`--`、`--:--`），随后 SNTP 对时和天气返回后原位刷新。首次开机只一次，Wi-Fi 重连只做静默刷新，不抢占 AI 画面。
- `lv_font_weather_48.c` 已加入 `:` 字形用于时钟；如需重新生成字体，`--symbols` 必须包含 `:`。
- HTTP 新增：`GET /api/display/text`、`POST /api/display/text`、`GET /api/display/weather`、`GET /api/weather`、`GET|POST /api/weather/city`；控制台页面含“天气 / 农历”卡片。
- HTTP 新增 `GET|POST /api/led`：网页“概览 → 板载指示灯”控制上方状态红灯（GPIO40）/ 绿灯（GPIO41）开关；手动控制期间暂停 app_event 自动状态指示，`{"manual":false}` 恢复。充电口旁红色充电灯由 ETA3422 硬件驱动，软件无法关闭。

## OTA 升级（首选）

1. PC 启动 HTTP 服务（`encrypt` 目录）：

```powershell
D:\Python313\python.exe -m http.server 9000 --bind 0.0.0.0 `
  --directory "E:\MyProjects\YeeBKChipAI\bk_aidk\build\beken_genie\bk7258\encrypt"
```

2. 串口 `COM9` 发送：

```text
http_ota http://192.168.10.52:9000/app_pack.rbl
```

3. 看到 `OTA ... (100.00%)`、`ota_success.`、`bk_reboot` 即成功；板子重启后自动回连 Wi-Fi，工厂配置会先 `save config to flash`，Wi-Fi/音量保留。

若 Windows 防火墙拦截 9000 端口，需要管理员放行 Python 或 TCP 9000。若 8000 启动时报 `WinError 10013`，是端口被系统排除，改用 9000 等未排除端口。

## BKFIL 备用

`tools/bkfil/bk_loader/bk_loader.exe`（GUI，UART，COM9）。当前 `all-app.bin` 为 0 字节，不能直接用；如必须用 BKFIL，可按分区偏移分别烧录：

| 文件 | 偏移 |
|------|------|
| `bootloader.bin` | `0x0` |
| `app.bin` | `0x11000` |
| `app1.bin` | `0x2db000` |
| `app2.bin` | `0x451000` |

烧录前建议先用 BKFIL 读 Flash 备份；`all-app.bin` 的 CRC 依赖 Linux 版 `cmake_encrypt_crc`，Windows 下不可用。

## 调试 / 验收

- 串口：`COM9` 115200 8N1；空闲 3 分钟不再深睡（当前固件）。
- 当前新固件 CLI 约 91 条命令：`help`、`state`、`factory_read`、`http_ota` 等；**没有 `version`**（项目配置裁剪），不要用旧固件的 227 条命令表硬套。
- 联网检查：`state` 应显示 `sta: 1`、`ssid=Cudy-178C`。
- HTTP 配置页：`http://<板子IP>/`；实测 `http://192.168.10.56/`，状态接口 `http://192.168.10.56/api/status`。设置令牌后需带 `X-Auth-Token`。
- 摄像头预览：`http://<板子IP>:8081/snapshot`（JPEG）、`http://<板子IP>:8081/stream`（MJPEG，约 5 fps）；状态接口 `/api/camera/status`。AI 视频/识图占用摄像头时预览返回忙。
- 睡眠验证：新固件不打印旧版 AUD 心跳；用 `state` 判断。实测 2026-12-04：OTA 后 6 分钟仍响应 `state`（uptime 385s），3 分钟睡眠已取消。
- 天气页自动刷新验证：触发 `/api/display/weather` 后串口 `tasklist` 应出现 `wx_tick`；实测 2026-12-08 OTA 后 `wx_tick` 存活、设备稳定。`fw_build` 取自 `http_config_server.c` 的 `__DATE__/__TIME__`，增量编译未重编该文件时不会变化，不能单独作为 OTA 版本判据。
- HTTP OTA 服务不要长期开着；用完 `Stop-Process` 停掉。

## 已知问题 / 坑

- `all-app.bin` 为 0 字节：`bk7258_nosecurity.wrapper` 调用 Linux ELF `cmake_encrypt_crc`，Windows 无 `.exe`。用 OTA `app_pack.rbl` 绕过。
- 新固件无 `version` 命令；`factory_read` 在 help 中存在但可能因日志级别不打印。
- `bk_loader.exe` 可能被 Windows Defender 误杀；需要时从 `downloads/bk_loader_windows_4.1.8.261123328.zip` 重新解压。
- 板子空闲会进入深度睡眠（旧固件 3 分钟；当前固件已取消）。唤醒按 `RST` 或短按 S2。
- `PRE_BUILD_TARGET` 被 `pj_config.mk` 清空，CPU1/CPU2 必须手动先编。

## Agent 规则

1. **不要删除**：用户的两个原始文档/图片、`downloads/`、`Armino-Bash/`、`bk_aidk/`（SDK 与最终构建）、`tools/`、`projects_vendor/`、`BK7258_CLI_help.txt`、`DEVELOPMENT_ENV.md`、`AGENTS.md`。
2. **不要** 在 `bk_aidk` 执行 `git clean`、`git reset --hard`、`git checkout -- .`，否则会丢失上述 Windows 补丁和 Agora 工程。
3. **不要** 未经用户确认执行 BKFIL/擦除/烧录；优先 OTA。BKFIL 前先备份 Flash。
4. 构建放后台，避免前台超时；修改 SDK 后先单独编译 cp1/cp2，再编主工程。
5. 串口操作注意 CH340 只有一个占用者；不要同时开多个串口监视器。
6. 不要把 Wi-Fi 密码、Token 等敏感信息写入新文档或提交到仓库。
7. 只清理临时日志/失败构建目录；`app_pack.rbl` 和最终 `app.bin`/`app1.bin`/`app2.bin` 保留。
