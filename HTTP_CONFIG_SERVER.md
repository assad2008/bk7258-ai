# HTTP 配置服务（beken_genie）

固件内置一个轻量 HTTP 服务，用于局域网内查看状态和修改常用配置。代码位于
`bk_aidk/projects/beken_genie/main/http_config_server.c`，默认端口 **80**。

> 服务是明文 HTTP、无 TLS，默认**不启用令牌**。请只在可信局域网使用；在公共网络
> 建议先在网页或 API 设置访问令牌。

## 启动方式

固件启动时自动运行（`user_app_main()` → `http_config_server_start()`），无需额外命令。

查看开发板 IP：

```text
串口 CLI（COM9, 115200）: ip
```

然后浏览器打开：

```text
http://<板子IP>/
```

例如当前实测为 `http://192.168.10.56/`（DHCP 可能变化）。

## 网页功能

页面源文件是 `bk_aidk/projects/beken_genie/main/webui/index.html`，由
`python main/webui/gen_ui_header.py` 生成 `main/http_config_server_ui.h`
（`s_index_html[]`），固件直接内嵌该头文件。**改完 HTML 记得重新生成头文件再编译。**

界面为六个标签页：

- **概览**：Wi-Fi（SSID / 信号格 / RSSI / IP）、电池（百分比条 / 电压 / 充电状态）、
  运行时长 / 固件 / OTA 状态、内部内存与 PSRAM 占用条、音量滑块（松手即保存）、
  板载红/绿指示灯开关（可恢复自动状态指示）
- **摄像头**：实时画面 / 拍一张 / 停止 / 新窗口打开
- **AI 助手**：Agent 地址、设备 Token、音色 / 语速 / 音量 / 人设 / 模型 / 思考模式、检测 AI 配置 / 测试语音 / 保存 / 停止会话
- **屏幕显示**：双屏文字（预设词条 + 自定义输入 + 回车发送）、天气 / 农历卡片与城市设置
- **网络**：Wi-Fi 设置（含密码显隐）+ 当前网络详情（IP / 掩码 / 网关 / DNS / 信道 / RSSI）
- **系统**：OTA 升级、访问令牌、重启设备、接口一览

交互细节：

- 所有请求走**串行队列**（设备一次只处理一个连接），并带 9 秒超时；
  遇到 401 会弹窗要求输入令牌并自动重试一次。
- 确认操作使用页面内弹窗（不再用浏览器 `confirm`），结果以右下角 toast 提示。
- 支持深色 / 浅色主题切换，标签页与主题记忆在浏览器 `localStorage`。
- 状态每 4 秒刷新、天气每 30 秒刷新，页面隐藏时暂停。

其它功能（与旧版一致）：

- Wi-Fi 设置：修改 STA 的 SSID/密码并保存到工厂配置，重启后自动重连
- 音量：0–10 级，掉电保存
- OTA：输入 `http://` 固件地址，后台下载并重启
- 重启设备
- 访问令牌：可选，设置后所有 `/api/*`（`/api/ping` 除外）需要 `X-Auth-Token`

## JSON API

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/status` | 运行状态 JSON |
| GET | `/api/ping` | 探测服务及是否需要令牌 |
| POST | `/api/wifi` | `{"ssid":"...","password":"..."}` |
| POST | `/api/volume` | `{"level":0..10}`，返回 `{"ok":true,"level":N}` |
| POST | `/api/ota` | `{"url":"http://host/app_pack.rbl"}` |
| POST | `/api/reboot` | 重启 |
| POST | `/api/token` | `{"token":"..."}`，空字符串表示清除 |
| GET | `/api/camera/status` | 摄像头是否可用、预览/Agora 视频占用状态 |
| POST | `/api/camera/stop` | 停止当前摄像头预览 |
| GET | `/api/ai/config` | 读取 Agent 地址、Token 是否已设置、语音配置（音色/语速/音量/人设/模型/思考） |
| POST | `/api/ai/config` | 修改 Agent 地址/Token/语音配置；语音配置存 `d_ai_agent_params`，唤醒时作为 `agent.config` 发给 Agent 服务端 |
| POST | `/api/ai/test` | 检测 Agent 地址、Token、ASR/TTS、LLM 配置，返回音色/思考模式/模型 |
| POST | `/api/ai/voice-test` | 从 Agent 服务端下载测试语音并播放，建议先停止 AI 会话 |
| POST | `/api/ai/start` | 模拟唤醒，启动一次 AI 会话（调试/联调用） |
| POST | `/api/ai/stop` | 停止当前 AI 会话 |
| GET | `/api/display/text` | 双屏显示“你好” |
| POST | `/api/display/text` | `{"text":"..."}` 双屏显示任意文字（字体含常用中英文字符） |
| GET | `/api/display/weather` | 抓取和风天气并显示：左屏天气、右屏时钟/日期/星期/农历 |
| GET | `/api/weather` | 最近一次天气抓取结果（城市、温度、天气、日期、星期、农历、错误信息） |
| GET | `/api/weather/city` | 读取已保存城市 `{"city":"西安","city_id":"101110101"}` |
| POST | `/api/weather/city` | `{"city":"北京"}` 通过和风天气查询 Location ID、保存并刷新天气 |
| GET | `/api/led` | 红/绿指示灯状态 `{"ok":true,"red":false,"green":true,"manual":false}` |
| POST | `/api/led` | `{"red":true,"green":false}` 手动开关指示灯；`{"manual":false}` 恢复自动状态指示 |
| POST | `/api/fs/fetch` | `{"url":"http://host/file.wav","path":"/file.wav"}` 从局域网 HTTP 下载文件并写入 SD NAND（用于更新提示音） |

天气页显示后会自动保持更新：左屏顶部为城市，下方为居中的“天气图标 + 天气文字”一行，再下方为 `最低℃至最高℃` 和湿度；右屏时钟每分钟刷新（冒号每秒闪烁），日期/星期/农历随本地时间变化；天气每 30 分钟静默刷新一次。切换到 AI 对话或动画时不会自动抢回画面。

示例（PowerShell）：

```powershell
Invoke-RestMethod http://192.168.10.56/api/status

Invoke-RestMethod -Method Post -Uri http://192.168.10.56/api/volume `
  -ContentType 'application/json' -Body '{"level":8}'

# 设置令牌后
$h = @{ 'X-Auth-Token' = 'my-token' }
Invoke-RestMethod -Headers $h http://192.168.10.56/api/status
```

修改 Wi-Fi 后设备会断开并重连，HTTP 响应可能收不到；请用新的 IP 重新访问。
OTA 只支持 `http://`（当前固件未启用 HTTPS OTA），升级成功会自动重启。

## 摄像头预览

摄像头服务在独立端口（默认 **8081**），避免 MJPEG 长时间占用配置页连接：

```text
http://<板子IP>:8081/snapshot   单张 JPEG
http://<板子IP>:8081/stream     MJPEG 实时流（640×480，约 5 fps）
```

网页“摄像头”卡片提供“实时画面 / 停止 / 拍一张”。MJPEG 用 `<img>` 直接显示。

- 摄像头与 Agora 视频共享：**AI 识图/视频优先**。AI 需要摄像头时会请求预览停止并等待最多约 3 秒。
- Agora 视频/识图占用时，`/api/camera/status` 返回 `available=false`，预览接口返回 503。
- 打开摄像头会按 SDK 逻辑临时关闭 BLE（复用媒体内存），请先完成配网。
- 设置了访问令牌时，8081 接口用 `?token=xxx`（因为 `<img>` 不能带自定义头）；
  80 端口的 `/api/*` 仍用 `X-Auth-Token`。
- 预览分辨率固定 640×480、JPEG；实际帧率受 Wi-Fi 和浏览器影响。

## 板载指示灯

板子上方有两路状态指示灯：红灯 GPIO40、绿灯 GPIO41。网页「概览 → 板载指示灯」
可以直接开关，也可以通过 API：

```powershell
# 红灯亮、绿灯灭（进入手动保持）
Invoke-RestMethod -Method Post -Uri http://192.168.10.56/api/led `
  -ContentType 'application/json' -Body '{"red":true,"green":false}'

# 恢复固件自动状态指示
Invoke-RestMethod -Method Post -Uri http://192.168.10.56/api/led `
  -ContentType 'application/json' -Body '{"manual":false}'
```

手动控制期间，Wi-Fi / 电量等状态事件不会改写指示灯；`manual:false` 后由
`app_event` 的 LED 状态机重新接管。状态也会出现在 `GET /api/status` 的
`led` 对象中。

> 注意：充电口旁的红色充电灯由 ETA3422 充电管理芯片的 CHRG 引脚硬件驱动，
> 充电时亮、充满后关闭（充满绿灯亮），**不受 SoC GPIO 或本 API 控制**。
> 软件只能控制板子上方的 GPIO40/41 两路状态灯。

## AI / 大模型配置

网页“AI / 大模型配置”卡片可以修改：

- **Agent 服务地址**：支持 `http://`、`https://`、`ws://`、`wss://` 四种写法，
  例如 `https://agent.example.com`；保存到 easyflash `d_ai_server_url`。`http://`
  会转成 `ws://`，`https://` 会转成 `wss://`；留空时固件回退到编译时的
  `CONFIG_AGENT_SERVER_URL`。
- **设备 Token**：保存到 easyflash `d_ai_token_id`；输入框留空表示保持原值，
  勾选“清除”会清空。页面只显示“已配置/未配置”，不会回显 Token。连接 WebSocket
  时 Token 放在 `Authorization: Bearer <token>` 请求头里，不再拼进 URL。
- **Agent 启动参数**：一段 JSON 对象，保存到 `d_ai_agent_params`，下次启动
  Agent 时合并进 `POST /agent/start` 的请求体，例如：

```json
{"model":"deepseek-chat","temperature":0.7}
```

注意：

- 真正调用 LLM、选择模型/提示词/音色的仍是 Agent 服务端；这里的
  `agent_params` 只是透传给服务端，服务端是否使用由它自己决定。
- LLM 的 API Key 建议只放在服务端；设备页面是明文 HTTP。
- 保存后**下次唤醒**才生效；当前正在运行的会话不会自动切换。可点“停止 AI”
  结束当前会话后再唤醒。
- “测试连接”会带 Token 请求 `/device`，只验证 Agent 服务地址和 Token，
  不会返回 RTC Token；修改地址后请先保存再测试。
- 以上接口都在 `/api/*` 下，设置了网页访问令牌后需要带 `X-Auth-Token`。

## 安全说明

- 默认无认证，同网段任何人都能访问。建议设置令牌，令牌只允许
  `A-Z a-z 0-9 . _ -`，最长 32 字符。
- 令牌保存在工厂配置 `http_token` 中，网页保存在浏览器 `localStorage`。
- 令牌通过明文 HTTP 传输，局域网嗅探仍可获取；不要用于不可信网络。
- 忘记令牌时，可在串口尝试 `factory_reset` 清空工厂配置（会同时清除 Wi-Fi、
  音量等；若当前固件未导出该命令，则重新烧录固件），然后重新配网。

## 配置开关

`menuconfig` 中：

```text
Beken_Genie Project Configuration
  [*] Enable local HTTP configuration server
  (80) HTTP configuration server port
  [*] Enable camera preview over HTTP (snapshot / MJPEG)
  (8081) Camera preview HTTP port
```

对应 `main/Kconfig.projbuild` 的 `CONFIG_HTTP_CONFIG_SERVER` /
`CONFIG_HTTP_CONFIG_SERVER_PORT` / `CONFIG_HTTP_CAMERA` /
`CONFIG_HTTP_CAMERA_PORT`。

## 限制

- 单任务、一次处理一个连接，适合配置用途，不适合高并发。
- 请求头上限 3 KB，请求体上限 2 KB。
- 只有 CPU0 编译该服务。
- 修改 Wi-Fi 时不会返回新 IP；请通过串口 `ip` 或路由器查看。

## 验证记录（2026-12-04）

- 通过 OTA 升级到 `Dec  4 2026 11:06:46` 构建，重启后服务自动监听 80 端口。
- `GET /`：HTTP 200，7503 字节，`text/html; charset=utf-8`。
- `GET /api/status`：返回 Wi-Fi、电池、音量、内存、PSRAM、OTA 状态。
- 音量 7 → 状态确认 → 恢复 10，均成功。
- 令牌 `test123`：设置后 `/api/ping` 显示 `auth_required=true`，无令牌/错误令牌返回 401，
  正确令牌返回 200；清除后 `auth_required=false`。
- `POST /api/reboot`：设备重启，重启后 Wi-Fi、音量 10、令牌已清除状态均保持。
- 2026-12-04 11:16 构建：`POST /api/volume` 返回 `{"ok":true,"level":N}`，页面
  “音量已设为 undefined” 问题已修复（页面同时保留旧固件兜底）。
- 2026-12-04 11:33 构建（摄像头预览）：
  - `/api/camera/status` 可用，`stream_port=8081`
  - `/snapshot`：HTTP 200，12,519 字节，JPEG 头 `FF D8 FF E0`
  - `/stream`：约 3 秒收到 13 帧，`--frame` 分隔和 JPEG 数据正常；停止后
    `preview_active=false`、`available=true`
  - 设置令牌后无 token 的 snapshot 返回 401，`?token=test123` 返回 200
  - 带 token 的 `/stream` 返回 200、4 秒约 541 KB，数据以 `--frame` 开头
  - 预览结束后 PSRAM 回落到约 2.0 MB 空闲，无持续占用
- 2026-12-04 13:45 构建（AI 配置页）：
  - `GET /api/ai/config` 返回 `server_url`、`token_set`、`agent_params`；
    当前板子 `token_set=false`（尚未写入 AI Token）
  - `POST /api/ai/config` 设置/清除 `agent_params` 均成功，GET 可读回
  - 非法 URL、非 JSON 对象参数返回 400
  - 临时写入/清除测试 Token 成功，`token_set` 随之变化；测试后已清除
  - 无 Token 时 `/api/ai/test` 返回 502（预期）
  - 页面 AI 卡片全宽显示，地址、Token、参数和三个按钮正常
  - 2026-12-04 13:49 构建：855 字节 `agent_params` 保存/读回/清除成功，
    请求体 2 KB 上限生效

