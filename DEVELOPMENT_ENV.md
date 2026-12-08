# BK7258 开发环境（YeeESP32AI）

## 目录结构

| 路径 | 内容 |
|------|------|
| `Armino-Bash/` | 官方 Armino Bash 0.3.0（GCC 10.3 / 14.3、cmake、ninja、make、Python 3.12） |
| `bk_aidk/` | SDK（`ai_release/v2.0.1.8`，含 `bk_avdk` / `bk_idk` 子模块） |
| `bk_aidk/projects/` | Agora 示例工程（`beken_genie` + `common_components`） |
| `bk_aidk/projects_vendor/` | SDK 原厂 projects 备份 |
| `tools/bkfil/` | BKFIL 烧录工具（bk_loader.exe，GUI） |
| `downloads/` | 安装包与工具压缩包 |
| `armino_env.sh` | 构建环境入口脚本（PATH、TOOLCHAIN_DIR、WINPTY） |
| `armino_bash.bat` | 双击打开已配置好的 Git Bash |

## 打开开发终端

双击 `armino_bash.bat`，或手动：

```bash
E:\MyProjects\YeeESP32AI\Armino-Bash\Tools\Git\2.55.0\bin\bash.exe --login
```

## 编译

```bash
cd /e/MyProjects/YeeESP32AI/bk_aidk
make bk7258_cp1 PROJECT=beken_genie -j8
make bk7258_cp2 PROJECT=beken_genie -j8
make bk7258 PROJECT=beken_genie -j8
```

> CPU1/CPU2 需要单独先编，原因是 `pj_config.mk` 里的 `PRE_BUILD_TARGET :=` 会覆盖
> `soc_config.mk` 加入的预构建目标；直接 `make bk7258` 只编 CPU0。

产物：

| 文件 | 说明 |
|------|------|
| `build/beken_genie/bk7258/app.bin` | CPU0 应用 |
| `build/beken_genie/bk7258_cp1/app.bin` | CPU1 应用 |
| `build/beken_genie/bk7258_cp2/app.bin` | CPU2 应用 |
| `build/beken_genie/bk7258/encrypt/app_pack.rbl` | **OTA 升级包（推荐烧录方式）** |
| `build/beken_genie/bk7258/all-app.bin` | 需要 Linux 版 `cmake_encrypt_crc`，Windows 下为 0 字节 |

## OTA 升级（已验证可用）

1. PC 上启动 HTTP 服务（`encrypt` 目录）：

```powershell
D:\Python313\python.exe -m http.server 8000 --bind 0.0.0.0 `
  --directory "E:\MyProjects\YeeESP32AI\bk_aidk\build\beken_genie\bk7258\encrypt"
```

2. 板子串口 CLI（COM9，115200）执行：

```text
http_ota http://<PC局域网IP>:8000/app_pack.rbl
```

3. 日志出现 `ota_success` 后板子自动重启；新固件会保留 Wi-Fi 配网和音量配置
   （factory config 在 OTA 前会 `save config to flash`）。

本次实测 PC IP 为 `192.168.10.57`，板子 IP `192.168.10.60`。

## 已做的修改

### 功能修改

- `projects/common_components/bk_countdown/countdown_app.c`：
  `COUNTDOWN_TICKET_STANDBY` 由 `3 * 60 * 1000` 改为 `COUNTDOWN_INFINITE`，
  **取消 3 分钟待机深度睡眠**（网络错误/配网的 5 分钟倒计时保留）。

### Windows 构建适配（重要，重新克隆 SDK 后需要重做）

1. `armino_env.sh` 设置 `WINPTY=1`，跳过 `armino` 在 MSYS2 下的 winpty 自重启。
2. `bk_idk/tools/build_tools/armino_actions/core_ext.py`：
   `cur_dir != armino_path` 改为 `realpath(cur_dir) != realpath(armino_path)`，
   修复 Windows 盘符大小写（`E:` vs `e:`）导致项目路径被改写为 SDK 根目录。
3. `bk_idk/tools/build_tools/cmake/kconfig.cmake`：`LOGIW` → `LOGW`。
4. 项目配置增加工具链路径（三个文件）：
   `projects/beken_genie/config/{bk7258,bk7258_cp1,bk7258_cp2}/config`
   ```text
   CONFIG_TOOLCHAIN_PATH="E:/MyProjects/YeeESP32AI/Armino-Bash/Tools/gcc-arm-none-eabi-10.3-2021.10/bin"
   ```
5. 三个工具链 cmake 文件增加 Windows `.exe` 后缀：
   `middleware/soc/{bk7258,bk7258_cp1,bk7258_cp2}/toolchain-*.cmake`
6. `middleware/boards/bk7258/bk7258.wrapper`：
   `BK_UTILS_TOOL` 前加 `sys.executable`（Windows 下 `.py` 关联到系统 Python 会缺依赖）；
   `pack --prebuild` 复制生成头后把 `\r\r\n` 规范为 `\r\n`。
7. `tools/env_tools/beken_utils/scripts/gen_partition.py`：
   写文件使用 `newline=''`，避免 Windows 文本模式重复转换 `\r\n`。
8. `Armino-Bash/Tools/armino-py` 为手工创建的 venv；`pkg_resources` 需要
   `setuptools<81`，已安装 80.9.0。

## BKFIL（备用）

`tools/bkfil/bk_loader/bk_loader.exe` 是 GUI 烧录工具；UART 模式、COM9。
`all-app.bin` 在 Windows 下因缺少 Linux 版 `cmake_encrypt_crc` 无法生成，
优先使用上面的 OTA 方式；如需 BKFIL，可按分区偏移分别烧录
`bootloader.bin`(0x0)、`app.bin`(0x11000)、`app1.bin`(0x2db000)、`app2.bin`(0x451000)。

## 常用调试

- 串口：COM9，115200 8N1
- CLI：`help`、`state`、`factory_read`、`http_ota`、`reboot`（部分命令被项目配置裁剪）
- 板子空闲 3 分钟不再深睡（当前固件）
- 实测 2026-12-04：OTA 后 6 分钟仍能响应 `state`（uptime 385s），确认 3 分钟睡眠已取消
  （新固件不打印旧版的 AUD 心跳日志，用 `state` 判断即可）
