# AI_IDE_Agent_Status_Display

把 AI 编码助手的工作状态，实时显示在一块 ESP32-S3 开发板上——**无线 BLE 编程状态灯**，支持 Qoder / Claude Code / Cursor / Codex 多 IDE 并发，四状态一眼可见，无需切窗口。

[![License: MIT](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.4.3-blue.svg)](https://github.com/espressif/esp-idf)
[![Platform](https://img.shields.io/badge/platform-ESP32--S3-orange.svg)](https://www.espressif.com/)
[![Python](https://img.shields.io/badge/python-3.9%2B-blue.svg)](pc_bridge/requirements.txt)
[![PRs Welcome](https://img.shields.io/badge/PRs-welcome-brightgreen.svg)](#开发与贡献)

> **English** — A BLE status indicator for AI coding agents (Qoder / Claude Code / Cursor / Codex). Hooks pipe event JSON into `notify_led.py`, which POSTs a 4-state code to `bridge.py`; the bridge forwards it over BLE to an ESP32-S3 that renders it on LEDs, an optional LCD/OLED, and speaks a short voice prompt on the processing/attention/done states. Optional keyboard RGB sync via QMK/VIA or OpenRGB.

四种状态，全链路 <100ms：

| 状态 | 含义 | 语音 | 双灯 | WS2812 | LCD（ST7789） | OLED |
|---|---|---|---|---|---|---|
| `idle` | 空闲，等待任务 | 无 | 全灭 | 熄灭 | 暗色 `IDLE`，空进度条 | 笑脸图标 + `IDLE` |
| `processing` | Agent 正在执行 | `正在执行中` | 两灯交替闪（300ms） | 青色呼吸（1.2s） | 青色 `WORKING`，扫描条滑动 | 旋转 spinner + `WORKING` |
| `attention` | 需要你确认/介入 | `请注意，需要人工确认` | 两灯同步快闪（150ms） | 红色快闪（150ms） | 红色 `NEED YOU`，整条闪烁 | 扳手图标 + `NEED YOU` |
| `done` | 任务完成 | `任务已完成` | LED0 慢闪（1s），LED1 灭 | 绿色慢闪（1s） | 绿色 `DONE`，满格条 | 对勾图标 + `DONE` |

`done` 默认保持 **2 分钟**：`Stop` 之后紧跟的 `SessionEnd`（idle）不会立刻清掉完成状态，期间**同一会话**收到 `processing`/`attention` 立即切走；多个 Agent 同时工作时按会话独立保持（见[多 Agent 并发](#多-agent-并发)）。时长由 `STATUS_LED_DONE_HOLD` 调整（0=不提醒），到期自动回 `idle`。

语音由板载 ES8311 + 扬声器播出（`processing` / `attention` / `done` 各一句），只在**状态跃迁**的瞬间触发：同一状态重复下发不会重播（bridge 重连后补写的同值状态也不播），播报期间又来的新提示只保留最新一条，不会排队积压。menuconfig 可关闭（`STATUS_LED_AUDIO_ENABLE`）或调整音量（`STATUS_LED_AUDIO_VOLUME`，默认 70；70 清晰，接近 100 时小喇叭会削波失真）。PCM 素材已做响度归一化（活跃段约 -17 dBFS）与 -1 dBFS 峰值限幅。

## 界面预览

LCD（ST7789 320×240）四个状态的界面。右上角为 BLE 连接角标：实心绿点 `BLE` = 已连接，空心灰点 = 未连接；小字（副标题、底部品牌行）统一用 16 号字体，四态下都清晰可读。

![四个状态的 LCD 界面：idle / working / need you / done](docs/lcd_states.png)

> **第一次使用？** 直接看[快速开始](#快速开始)：烧录固件 → 启动 bridge → 注入一条测试状态，三步即可看到灯/屏/语音反馈。

## 目录

- [特性](#特性)
- [界面预览](#界面预览)
- [工作原理](#工作原理)
- [多 Agent 并发](#多-agent-并发)
- [事件映射](#事件映射)
- [硬件要求](#硬件要求)
- [目录结构](#目录结构)
- [快速开始](#快速开始)
- [后台常驻运行](#后台常驻运行)
- [配置项（menuconfig）](#配置项menuconfig)
- [BLE 协议](#ble-协议)
- [HTTP 接口](#http-接口)
- [键盘灯光联动（可选）](#键盘灯光联动可选)
- [PC 端环境变量](#pc-端环境变量)
- [诊断工具](#诊断工具)
- [性能与资源](#性能与资源)
- [故障排查](#故障排查)
- [开发与贡献](#开发与贡献)
- [卸载](#卸载)
- [致谢](#致谢)
- [License](#license)

## 特性

- **BLE 多连接 + 保持广播**：PC 桥接与手机/调试工具可同时接入（实测 Windows 上 bridge 常驻时，第二个 PC 进程直连会卡在 connect，PC 侧回读请走 bridge 的 HTTP 接口）
- **硬件可配置**：LED 类型、屏幕类型、全部引脚通过 `idf.py menuconfig` 配置，无需改代码
- **三种显示后端**：SPI LCD（彩色）/ I2C OLED（单色）/ 仅 LED
- **多 IDE 兼容**：一套事件归一化表覆盖 Qoder、Claude Code、Cursor、Codex
- **键盘灯光联动（可选）**：把状态同步到机械键盘 RGB 背光（QMK/VIA 或 OpenRGB）
- **断线自愈**：bridge 自动重连，重连后补写最新状态
- **完成提示不打扰**：`done` 保持 2 分钟再自动回 idle，期间新任务立即接管
- **多 Agent 互不干扰**：按 `source + session_id` 会话记账，attention > processing > done 聚合，多窗口并发时状态不互相覆盖
- **语音播报（可选）**：进入 `processing`/`attention`/`done` 时用板载 ES8311 播报一句中文提示，PCM 直接内嵌固件，不依赖文件系统
- **依赖极简**：除 IDF 自带组件外只追加 `espressif/esp_codec_dev`（组件管理器自动拉取，固件只链接其 ES8311 驱动）
- **CI 保障**：GitHub Actions 自动编译 esp32s3 固件，PR 可直接看编译结果

## 工作原理

```
Qoder / Claude Code / Cursor / Codex
        │  hooks：事件 JSON 经 stdin 传给 notify_led.py
        ▼
  notify_led.py  ──POST /state──▶  bridge.py  ──BLE GATT 写入──▶  ESP32-S3
                                                                   ├─ LED（双灯 / WS2812）
                                                                   ├─ 屏幕（ST7789 / OLED）
                                                                   └─ 扬声器（ES8311，processing/attention/done 语音）
```

- **事件归一化**：`notify_led.py` 把各家不同的事件名映射为 4 个状态码（`EVENT_TO_STATE` 表），新增 IDE 只需加几行映射，固件与 bridge 不用改。
- **桥接常驻**：`bridge.py` 维护一条 BLE 长连接，缓存最新状态并在断线重连后补写；hook 脚本“即起即走”，不会阻塞 IDE。
- **状态保持**：`done` 默认保持 120 秒（`STATUS_LED_DONE_HOLD`），期间 `SessionEnd` 之类的 idle 不会把完成提示清掉。
- **多 Agent 聚合**：每个会话（`source` + `session_id`）单独记账，按 `attention > processing > done > idle` 聚合后只下发一个状态；同一会话继续工作只作废自己的完成提醒，不会覆盖其他 Agent 的状态；超过 `STATUS_LED_SESSION_TTL` 无事件的会话自动清理；不带 `session_id` 的事件只停留 `STATUS_LED_UNSCOPED_TTL`（默认 90 秒），`processing` 无事件超 `STATUS_LED_PROCESSING_TTL`（默认 900 秒，0=关闭）也自动回落，避免空闲时卡在 WORKING。
- **单字节协议**：状态特征值只有 1 字节，从写入到渲染 <100ms，可用通用 BLE 调试工具直接验证。
- **为什么需要 PC 桥接**：IDE hooks 只能在 PC 上执行，固件保持极简（不跑 HTTP/蓝牙客户端，只做显示），双方通过 BLE 一根特征值解耦，任何一端重启都不影响另一端。

## 多 Agent 并发

同时开 Qoder、Claude Code、Cursor 多个窗口时，状态不是“谁最后发谁说了算”，而是按会话记账、聚合后只下发一个状态：

| 规则 | 说明 |
|---|---|
| 会话识别 | 每个 hook 事件带 `source`（IDE 名）与 `session_id`；bridge 以 `source:session_id前8位` 为键，如 `qoder:49a15189` |
| 聚合优先级 | `attention` > `processing` > `done` > `idle`：只要有一个会话需要确认就亮红，其次是有会话在干活 |
| done 按会话保持 | 某会话 `Stop` 后为它单独保持 2 分钟；别的会话继续工作只会**遮住**完成提醒，不会把它清掉 |
| 同会话继续工作 | 收到新的 `processing`/`attention` 只作废该会话自己的完成提醒，不影响其他会话 |
| 僵尸会话清理 | 三级兜底：无 `session_id` 的事件只占位 90 秒（`STATUS_LED_UNSCOPED_TTL`）；`processing` 无事件超 15 分钟自动回落（`STATUS_LED_PROCESSING_TTL`，0=关闭）；会话本身超 2 小时无事件移除（`STATUS_LED_SESSION_TTL`） |

一个典型时间线（两个窗口同时工作）：

| 时刻 | Qoder 窗口 | Cursor 窗口 | 灯/屏显示 |
|---|---|---|---|
| T0 | 提交任务 → processing | — | `processing` |
| T1 | 工具执行中 | 任务完成 → done | 仍 `processing`（Qoder 还在忙，完成提醒被遮住但保留） |
| T2 | 一轮结束 → idle | — | `done`（Cursor 的完成提醒还在 2 分钟窗口内） |
| T3 | 提交新任务 → processing | — | `processing`（Qoder 自己的 done 已作废） |

单会话行为与旧版一致；多会话时上表的优先级和独立保持就是“提醒不丢失、不被抢”的全部规则。排查时直接看会话明细：

```bash
curl "http://127.0.0.1:8765/state"
# {"state":1,"aggregate":1,"held":0,"connected":true,
#  "agents":[{"id":"cursor:probe01","state":0,"age":12.5,"done_hold":88},
#            {"id":"default:49a15189","state":1,"age":0.4,"done_hold":0}]}
```

`state` 是已下发的状态，`aggregate` 是实时聚合值，`agents` 是各会话明细（`done_hold` 为完成提醒剩余秒数）。

## 事件映射

各家 IDE 的事件名不同，但只有 `notify_led.py` 需要认识它们；一张表把事件归一成 4 个状态码，固件和 bridge 完全不关心事件名：

| 状态 | Qoder / Claude Code | Cursor | Codex CLI |
|---|---|---|---|
| `processing` | `UserPromptSubmit`、`PreToolUse`、`PostToolUse`、`PreCompact`、`SubagentStart`、`SubagentStop` | `beforeSubmitPrompt`、`before/afterShellExecution`、`before/afterMCPExecution`、`beforeReadFile`、`afterFileEdit`、`afterAgentThought`、`preCompact` | — |
| `attention` | `PermissionRequest`、`Elicitation`、`StopFailure`、`PostToolUseFailure` | 带 `error` 字段或 `terminationReason=ERROR/USER_CANCELED` 的事件 | 同左 |
| `done` | `Stop`、非权限类 `Notification` | `stop`、`afterAgentResponse` | `agent-turn-complete` |
| `idle` | `SessionStart`、`SessionEnd` | `sessionStart`、`sessionEnd` | — |

补充规则：

- **错误优先**：任何事件只要带 `error` 字段、`terminationReason` 为 `ERROR`/`USER_CANCELED`，或事件名含 `Failure`，一律归 `attention`（需要你介入），不会被误判成完成。
- **Notification 分流**：内容含 permission / approval / 授权 / 确认 → `attention`；其余通知视为完成提示 → `done`。
- **未知事件静默忽略**：不在表里、也不像错误的事件不上报；IDE 升级后多出新事件不会误亮灯。
- **会话 id 提取**：依次查找 payload 里的 `session_id` → `conversation_id` → `thread_id`，都没有就退化为按 `--source` 级会话记账。
- **语音只在跃迁时触发**：固件用原子状态交换检测变化，bridge 重连后补写的同值状态不会重复播报。

不经过 IDE，用一条假事件验证映射是否正确：

```bash
# bash / Git Bash
echo '{"hook_event_name":"PermissionRequest","session_id":"test01"}' | python pc_bridge/notify_led.py --source claude
```

```powershell
# PowerShell
'{"hook_event_name":"PermissionRequest","session_id":"test01"}' | python pc_bridge/notify_led.py --source claude
```

屏幕应立刻变红（attention），`GET /state` 的 `agents` 里能看到 `claude:test01`；attention 不会自动消失，该会话上报 `processing`/`idle` 后才恢复。

## 硬件要求

- ESP32-S3 开发板（参考板 16MB Flash；默认分区为单 app 大分区。当前镜像约 751 KB，4MB 板也够用，换板时把 menuconfig 的 Flash size 改成实际值）
- 状态指示：任意一款
  - 两个普通 LED（参考板使用 GPIO43/44，低电平点亮）
  - 一颗 WS2812 RGB 灯
- 显示（可选）：SPI ST7789 屏（参考板为 2.4 寸 320x240），或 I2C OLED（SSD1306/SH1106 128x64）
  - 彩色屏 UI 以 320×240 为基准等比缩放，其他分辨率直接改 menuconfig 即可
- 语音播报（可选）：板载 ES8311 codec + 扬声器
  - 参考板：ES8311 挂在独立 I2C1（SDA=4 / SCL=5），I2S 为 MCLK=45 / BCLK=39 / WS=41 / DOUT=42，功放使能 MUTE 由 XL9555 P1.7 控制
  - 没有 codec 的板子关闭 `STATUS_LED_AUDIO_ENABLE` 即可，LED / 屏幕 / BLE 不受影响

> 默认配置对应幻尔（hiwonder）ESP32-S3 开发板：LED0=GPIO43、LED1=GPIO44，LCD 走 SPI2（SCLK=21/MOSI=47/DC=3/CS=2），背光由 XL9555 的 P1.6 控制（I2C：SDA=38/SCL=48）；ES8311 走独立 I2C1（4/5）与 I2S（45/39/41/42）。换板时只需改 menuconfig。

## 目录结构

```
components/BSP/
  LED/        双 GPIO 灯 + WS2812（RMT）双模式驱动
  OLED/       SSD1306/SH1106 单色屏驱动（帧缓冲 + 图元）
  SPILCD/     ST7789 SPI 屏驱动（字库 + 图元）
  MYIIC/      I2C master 封装
  XL9555/     IO 扩展芯片（背光控制）
  AUDIO/      ES8311 语音播报（PCM 素材 + 播放任务）
  idf_component.yml  托管组件依赖声明（esp_codec_dev）
docs/         README 配图（lcd_states.png）
main/
  ble_svc.c   BLE GATT 服务（NimBLE）
  led_status.c 状态机与渲染调度
  ui_lcd.c    彩色屏四态界面
  Kconfig.projbuild  "Status LED" 配置菜单
pc_bridge/
  bridge.py       常驻桥接：HTTP -> BLE
  notify_led.py   hook 入口 / 事件归一化
  keyboard_light.py QMK/VIA 键盘灯光控制（raw HID，可选）
  openrgb_light.py  OpenRGB 键盘灯光控制（SDK，可选）
  install_hooks.py 生成带本机路径的 hook 配置
  read_state.py   BLE 状态回读（诊断）
  uart_snap.py    串口日志抓取（诊断）
  hooks_config/   各 IDE 配置模板
.github/workflows/build.yml  固件编译 CI
managed_components/  组件管理器拉取的 esp_codec_dev（.gitignore 忽略）
dependencies.lock    托管组件版本锁定
```

## 快速开始

### 0. 环境准备

- 固件：ESP-IDF **v5.4.3**（CI 使用同版本），目标芯片 `esp32s3`
- PC：Python **3.9+**，Windows / macOS / Linux 均可（BLE 由 bleak 跨平台封装）
- 首次构建时组件管理器会把 `espressif/esp_codec_dev` 拉取到 `managed_components/`（需联网；版本由 `dependencies.lock` 锁定）

### 1. 固件

```bash
# ESP-IDF v5.4.3（与 CI 同版本）；首次构建先执行 set-target
idf.py set-target esp32s3
idf.py menuconfig                 # "Status LED" 菜单，按硬件确认
idf.py -p COM3 flash monitor      # Windows 示例；macOS/Linux 换成 /dev/ttyUSB0 等
```

`sdkconfig.defaults` 已预置参考板参数；其他板子改 menuconfig 即可，代码无需改动。串口被 `monitor` 占用时先按 `Ctrl+]` 退出，再重新烧录。

### 2. PC 桥接

```bash
python -m pip install bleak        # 最小依赖，bridge 只需要它
python pc_bridge/bridge.py         # 前台运行；保持这个终端
```

> 在**系统终端**（PowerShell / cmd / Windows Terminal）里启动 bridge，不要用 IDE 的集成终端：集成终端运行在沙箱里，启动 python 可能报 `0xc0000142`（DLL 初始化失败）。

需要串口诊断时再装 `pyserial`；键盘灯光联动再装 `hidapi` / `openrgb-python`（也可一次装 `requirements.txt`，不影响状态灯）。

bridge 日志出现 `[ble] connected` 和 `[ble] sync state` 即链路打通；固件串口同时会打印 `advertising as "AI_IDE_Status"`。

> bridge 会占用当前终端；下一步自测请**另开一个终端**。Windows PowerShell 设置临时环境变量用 `$env:NAME=1`，不要照抄 bash 的 `NAME=1 python ...`。

### 3. 自测

```bash
python pc_bridge/notify_led.py --state attention
python pc_bridge/notify_led.py --state done
python pc_bridge/notify_led.py --state processing
```

`attention` 应立即变红并播报，`done` 变绿并保持 2 分钟，`processing` 进入工作动画。

### 4. 接入 IDE

```bash
python pc_bridge/install_hooks.py
```

把 `pc_bridge/hooks_config/generated/` 下的内容合并到对应工具配置：

| 文件 | 目标位置 |
|---|---|
| `claude_code_settings.json` | `~/.claude/settings.json` 或项目 `.claude/settings.json` |
| `cursor_hooks.json` | `~/.cursor/hooks.json` 或项目 `.cursor/hooks.json` |
| `codex_config.toml` | `~/.codex/config.toml` |

Qoder 的 hooks 配置方式与 Claude Code 相同（事件名兼容）；Qoder CN 版路径为 `~/.qoder-cn/settings.json`（Windows 为 `C:\Users\<你>\.qoder-cn\settings.json`）。

> Windows 下 hook 命令中的路径请用正斜杠（`C:/.../python.exe`），Git Bash 无法解析反斜杠；`install_hooks.py` 生成的配置已自动处理。

## 后台常驻运行

bridge 要一直开着，hook 才有接收方。以下三种方式都建议把路径换成你机器上的绝对路径；服务不会继承 shell 环境，`STATUS_LED_*` 变量要写进服务定义或系统用户变量。

### Windows（任务计划程序，推荐）

1. 打开“任务计划程序” → 创建任务
2. 触发器：**登录时**，并保留“只在用户登录时运行”（BLE 需要用户会话）
3. 操作：启动程序 `C:\Path\To\python.exe`，参数 `D:\Path\To\pc_bridge\bridge.py`，起始于 `D:\Path\To\pc_bridge`（路径有空格时用双引号包住）
4. 选项里勾“隐藏”可避免弹出控制台窗口（代价是看不到日志）

也有一条 `schtasks` 命令注册（cmd 里执行）：

```bat
schtasks /create /tn "AI IDE Status Bridge" /tr "C:\Path\To\python.exe D:\Path\To\pc_bridge\bridge.py" /sc onlogon
```

想保留日志时，改为在启动文件夹放一个 `start_bridge.cmd`，内容 `C:\Path\To\python.exe D:\Path\To\pc_bridge\bridge.py >> D:\Path\To\bridge.log 2>&1`。

### macOS（LaunchAgent）

`~/Library/LaunchAgents/com.local.ailedsstatus.plist`：

```xml
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>com.local.ailedsstatus</string>
  <key>ProgramArguments</key>
  <array>
    <string>/usr/bin/python3</string>
    <string>/Users/you/pc_bridge/bridge.py</string>
  </array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardOutPath</key><string>/tmp/status_bridge.log</string>
  <key>StandardErrorPath</key><string>/tmp/status_bridge.err</string>
</dict>
</plist>
```

```bash
launchctl load ~/Library/LaunchAgents/com.local.ailedsstatus.plist
```

### Linux（systemd 用户服务）

`~/.config/systemd/user/status-led-bridge.service`：

```ini
[Unit]
Description=AI IDE status LED bridge
After=bluetooth.target

[Service]
ExecStart=/usr/bin/python3 %h/pc_bridge/bridge.py
Environment=STATUS_LED_KEYBOARD=1
Restart=always
RestartSec=3

[Install]
WantedBy=default.target
```

```bash
systemctl --user daemon-reload
systemctl --user enable --now status-led-bridge
journalctl --user -u status-led-bridge -f      # 看日志
```

三种方式殊途同归：bridge 断线会自动重进扫描循环，重连后补写最新状态；改完脚本记得重启服务再验证。

## 配置项（menuconfig）

| 配置 | 说明 | 默认值（参考板） |
|---|---|---|
| `STATUS_LED_BLE_NAME` | BLE 广播名 | `AI_IDE_Status` |
| `STATUS_LED_LED_GPIO_DUAL` / `STATUS_LED_LED_WS2812` | LED 硬件类型 | 双 GPIO 灯 |
| `STATUS_LED_LED0_GPIO` / `STATUS_LED_LED1_GPIO` | 双灯引脚 | 43 / 44 |
| `STATUS_LED_LED_ACTIVE_LOW` | 低电平点亮 | 是 |
| `STATUS_LED_WS2812_GPIO` | WS2812 数据脚 | 48 |
| `STATUS_LED_DISPLAY_*` | 无屏 / OLED / LCD | LCD |
| `STATUS_LED_LCD_*` | SPI 引脚、分辨率、镜像、颜色反转 | 参考板参数 |
| `STATUS_LED_LCD_BL_*` | 背光：XL9555 / GPIO / 不控制 | XL9555 |
| `STATUS_LED_LCD_BL_GPIO_NUM` | 背光直连 GPIO（选 GPIO 时） | -1 |
| `STATUS_LED_LCD_GAP_X/Y` | 面板在控制器 RAM 内的偏移 | 0 / 0 |
| `STATUS_LED_I2C_SDA_GPIO` / `STATUS_LED_I2C_SCL_GPIO` | 板级 I2C（XL9555 / 背光） | 38 / 48 |
| `STATUS_LED_OLED_*` | OLED 的 SDA/SCL 引脚与 I2C 地址 | 8/9、0x3C（接板载 I2C 时改成 38/48） |
| `STATUS_LED_OLED_SH1106` | OLED 控制器为 SH1106 | 否 |
| `STATUS_LED_AUDIO_ENABLE` | `processing`/`attention`/`done` 语音播报开关 | 开 |
| `STATUS_LED_AUDIO_VOLUME` | 播报音量 0–100 | 70 |
| `STATUS_LED_AUDIO_*_GPIO` | codec 侧 I2C1（SDA 4 / SCL 5）与 I2S（MCLK 45 / BCLK 39 / WS 41 / DOUT 42） | 参考板参数 |

> 上表“默认”指仓库自带的 sdkconfig.defaults（参考板）；若从空白配置开始，显示后端默认是“无屏”。

## BLE 协议

- 设备名：`AI_IDE_Status`（menuconfig 可改）
- 服务 UUID：`12345678-1234-5678-1234-56789abcdef0`
- 状态特征值 UUID：`12345678-1234-5678-1234-56789abcdef1`
- 数据：1 字节，`0=idle 1=processing 2=attention 3=done`；特征值属性为**读 + 写 + 无应答写**，没有 notify——状态以主动读取为准（`read_state.py`、`GET /state?live=1` 都是读），bridge 写入用有应答写确保不丢
- 广播：通用可发现 + 无方向可连接，广播包里带完整设备名（complete local name），PC 端可按名称扫描；扫描响应携带 128 位服务 UUID，客户端可按服务过滤、避免同名设备误连
- 连接：NimBLE 最多 **3** 个同时连接（bridge + 手机调试 + 其他工具，数量由 sdkconfig 的 `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` 决定）；未占满时连接后仍继续广播，槽位满则暂停广播、断开后自动恢复。固件接受连接后会请求 10–30 ms 连接间隔（latency 0，supervision timeout 4s），保证写入到渲染的低延迟。注意：实测 Windows 上 bridge 常驻时，另开进程直连同一设备会一直卡在 connect（手机等其它中心不受影响）；PC 端回读请用 `read_state.py`（默认走 bridge 的 HTTP 接口）
- 无握手、无校验：写 1 字节即生效，协议本身没有应答包；读了什么就是当前显示的状态（`read_state.py` 依赖这一点）

不装任何 Python 依赖也能验证：用 [nRF Connect](https://www.nordicsemi.com/Products/Development-tools/nRF-Connect-for-mobile) 等通用 BLE 调试工具直接写这个特征值；PC 端回读用（bridge 在跑时走 HTTP，没跑时直连 BLE）：

```bash
python pc_bridge/read_state.py
python pc_bridge/read_state.py --ble   # 强制直连 BLE
```

## HTTP 接口

bridge 只监听回环地址 `127.0.0.1:8765`（可用 `STATUS_LED_HTTP_HOST/PORT` 改），接口只有两个：

> PowerShell 里 `curl` 是 `Invoke-WebRequest` 的别名，参数不同；等价的 `Invoke-RestMethod` 写法见[诊断工具](#诊断工具)。

### POST /state（上报）

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `state` | int | 是 | `0=idle 1=processing 2=attention 3=done` |
| `source` | string | 否 | 来源标记（qoder/claude/cursor/codex），参与会话键与日志 |
| `session` | string | 否 | 会话 id；缺省时按 source 级会话记账（兼容旧调用） |

```bash
curl -X POST http://127.0.0.1:8765/state \
     -H "Content-Type: application/json" \
     -d '{"state":1,"source":"qoder","session":"abc123"}'
# {"ok":true,"state":1,"held":0,"agents":1}
```

返回的 `state` 是**聚合后**的状态，可能与你上报的不同（例如别的会话正在 attention）；`held` 为 done 提醒剩余秒数。请求体上限 8 KB，超过返回 413；`source` / `session` 分别截断到 32 / 64 字符，不影响 bridge 运行。参数错误返回 400，BLE 未就绪返回 503。

### GET /state（查询）

```bash
curl "http://127.0.0.1:8765/state"           # 聚合状态 + 各会话明细
curl "http://127.0.0.1:8765/state?live=1"    # 直读固件当前状态（走 BLE）
# {"state":2,"live":true,"connected":true}
```

`?live=1` 需要 BLE 在线，否则返回 503；缓存与实读不一致时以 `live` 为准（例如有人用手机直接改了特征值）。

## 键盘灯光联动（可选）

把 AI 状态同步到机械键盘的 RGB 灯，不接管键盘输入，键盘仍正常插在 PC 上。两种后端按键盘类型二选一：

| 后端 | 适用键盘 | 依赖 | 启用 |
|---|---|---|---|
| VIA（默认） | 刷了 QMK/VIA 固件的键盘 | hidapi，无需额外服务 | `STATUS_LED_KEYBOARD=1` |
| OpenRGB | OpenRGB 支持的键盘（华硕/海盗船/雷蛇/微星等，以 OpenRGB 兼容列表为准） | openrgb-python + 本机运行 OpenRGB 并开启 SDK Server | `STATUS_LED_KEYBOARD=1 STATUS_LED_KEYBOARD_BACKEND=openrgb` |

> 下文 `STATUS_LED_KEYBOARD=1 python ...` 是 bash/macOS/Linux 写法；PowerShell 用 `$env:STATUS_LED_KEYBOARD=1; python pc_bridge/bridge.py`。

### VIA 后端（QMK 键盘）

原理：QMK 固件在 raw HID 接口（usage page `0xFF60` / usage `0x61`）实现了 VIA 协议，PC 端用 hidapi 发送 `custom set value` 报文，设置 RGB Matrix / RGB Light 的颜色、亮度、灯效模式与速度。

```bash
pip install hidapi
python pc_bridge/keyboard_light.py --list     # 带 * 的是 VIA raw HID 接口

python pc_bridge/keyboard_light.py --state attention            # 套用状态预设
python pc_bridge/keyboard_light.py --color FF3C3C --brightness 200
python pc_bridge/keyboard_light.py --channel rgblight --effect 1 --speed 128
```

与 bridge 联动：

```bash
STATUS_LED_KEYBOARD=1 python pc_bridge/bridge.py
```

### OpenRGB 后端

[OpenRGB](https://openrgb.org/) 是通用 RGB 控制软件，本机常驻一个 SDK 服务（默认 TCP `127.0.0.1:6742`），本项目通过 openrgb-python 调用它。

1. 安装并运行 OpenRGB，在 Settings 里勾选 **Start Server**（端口 6742），确认键盘出现在设备列表
2. `pip install openrgb-python`
3. 命令行测试：

```bash
python pc_bridge/openrgb_light.py --list                  # * 为自动选中的键盘
python pc_bridge/openrgb_light.py --state attention
python pc_bridge/openrgb_light.py --color 00C8CD --brightness 180
python pc_bridge/openrgb_light.py --device "Scope"        # 多键盘时按名称子串指定
```

4. 与 bridge 联动：

```bash
STATUS_LED_KEYBOARD=1 STATUS_LED_KEYBOARD_BACKEND=openrgb python pc_bridge/bridge.py
```

说明：OpenRGB 协议没有统一的“亮度”指令，`--brightness` 通过按比例缩放颜色实现；控制前脚本会尝试把键盘切到 Direct/Custom 模式。

之后 hook 状态变化会同时写 ESP32 与键盘灯。

### 默认状态预设

| 状态 | 颜色 | 亮度 | 观感 |
|---|---|---|---|
| idle | `1E90FF` | 32 | 暗蓝微光 |
| processing | `00C8CD` | 180 | 青色工作灯 |
| attention | `FF3C3C` | 255 | 红色告警 |
| done | `28C878` | 200 | 绿色完成 |

自定义预设：`STATUS_LED_KBD_PRESET=my_light.json`（按状态覆盖内置值，未写的状态继续沿用内置预设；VIA 后端的 `channel/effect/speed` 字段对 OpenRGB 无效，OpenRGB 可选 `mode`）

```json
{
  "channel": "rgb_matrix",
  "processing": {"color": "00C8CD", "brightness": 180, "effect": 1, "speed": 100},
  "attention":  {"color": "FF0000", "brightness": 255, "effect": 1}
}
```

注意事项：

- OpenRGB 后端只能控制 OpenRGB 兼容列表里的设备，不在列表里的键盘不受支持
- VIA 后端只支持 QMK/VIA 固件键盘；原厂私有协议无法通用控制
- VIA 的 `effect` 编号因固件而异，不确定时不要设置，只调颜色+亮度即可
- 多个键盘时用 `STATUS_LED_KBD_MATCH`（VIA）或 `STATUS_LED_OPENRGB_DEVICE` 指定目标
- VIA 默认不写键盘 EEPROM；需要断电保持时手动加 `--save`

## PC 端环境变量

| 变量 | 作用 | 默认 |
|---|---|---|
| `STATUS_LED_DEVICE` | bridge 扫描的 BLE 设备名；可逗号分隔多个候选（如 `AI_IDE_Status,Qoder-Status`） | `AI_IDE_Status` |
| `STATUS_LED_CHR_UUID` | 状态特征值 UUID | 见协议 |
| `STATUS_LED_HTTP_HOST` / `STATUS_LED_HTTP_PORT` | bridge HTTP 监听 | `127.0.0.1:8765` |
| `STATUS_LED_BRIDGE_URL` | notify_led.py 上报地址 | `http://127.0.0.1:8765/state` |
| `STATUS_LED_COM_PORT` | uart_snap.py 默认串口 | `COM3` |
| `STATUS_LED_DONE_HOLD` | `done` 提醒保持秒数（0=不提醒） | `120` |
| `STATUS_LED_SESSION_TTL` | 会话无事件多久后自动清理（最小 30） | `7200` |
| `STATUS_LED_UNSCOPED_TTL` | 无 session 归属的事件保持秒数（最小 30） | `90` |
| `STATUS_LED_PROCESSING_TTL` | `processing` 无事件超时秒数（0=不限） | `900` |
| `STATUS_LED_SOURCE` | notify_led.py 默认来源标记（可被 `--source` 覆盖） | 空 |
| `STATUS_LED_KEYBOARD` | 设为 1 时同步控制键盘灯光 | 关闭 |
| `STATUS_LED_KEYBOARD_BACKEND` | 键盘后端：`via`（QMK raw HID）/ `openrgb`（SDK） | `via` |
| `STATUS_LED_KBD_CHANNEL` | VIA：灯效通道 `rgb_matrix` / `rgblight` / `backlight` | `rgb_matrix` |
| `STATUS_LED_KBD_MATCH` | VIA：多键盘时按产品/厂商名子串选择 | 第一个 VIA 设备 |
| `STATUS_LED_KBD_PATH` | VIA：直接指定 raw HID 设备路径（`--list` 可查看） | 自动扫描 |
| `STATUS_LED_OPENRGB_ADDR` / `_PORT` | OpenRGB SDK 地址与端口 | `127.0.0.1:6742` |
| `STATUS_LED_OPENRGB_DEVICE` | OpenRGB：按设备名子串选择 | 第一个键盘设备 |
| `STATUS_LED_KBD_PRESET` | 自定义状态预设 JSON 路径 | 内置预设 |

换设备名时记得固件与 bridge 两端同步修改。

## 诊断工具

| 工具 | 用途 |
|---|---|
| `python pc_bridge/read_state.py` | 回读当前状态：bridge 在跑时走 `GET /state?live=1`（毫秒级、不占第二条连接），bridge 没跑时自动回退直连 BLE（需 bleak） |
| `python pc_bridge/notify_led.py --state done` | 绕过 IDE 直接注入状态，最小化验证整条链路；多 Agent 调试可加 `--source qoder --session s1` |
| `python pc_bridge/uart_snap.py 10 COM3` | 抓 10 秒串口日志（需 pyserial；打开串口可能触发一次复位，bridge 会自动重连） |

固件串口正常写入时会打印 `state <- 2`；语音播放完成会打印 `prompt 0 played (82732 bytes)`，可用于确认 BLE 与音频链路。

在线回读 bridge 的缓存 / 固件真实状态：

```bash
curl "http://127.0.0.1:8765/state"            # 缓存状态
curl "http://127.0.0.1:8765/state?live=1"     # 直读固件（connected=false 时返回 503）
```

PowerShell 用 `Invoke-RestMethod "http://127.0.0.1:8765/state?live=1"`（`curl` 在 PowerShell 中是别名，参数不同）。

`GET /state` 还会返回聚合结果与各会话明细（`aggregate`、`held`、`agents[].state`、`agents[].done_hold`），多 Agent 同时工作排查时先看 `agents`。

## 性能与资源

固件侧实测（`idf.py size`，ESP-IDF v5.4.3，esp32s3，当前默认配置）：

| 项目 | 占用 |
|---|---|
| APP 镜像 | 791,412 B（0xc1374）；`single factory app, large` 分区 1.5 MB，剩余 **50%**（781,452 B） |
| Flash Code | 394,190 B |
| Flash Data（字库、图标与约 161 KB 语音素材） | 284,732 B |
| DIRAM | 104,759 B（30.7%，余 237,001 B） |
| IRAM | 16,383 B（16 KB 内几乎用满，主要是中断向量与热路径） |

> 关闭语音播报（`STATUS_LED_AUDIO_ENABLE=n`）的对照构建：镜像 582,364 B（约 569 KB），比默认配置（791,412 B）省约 204 KB（三个 PCM 素材共 164,580 B 不再嵌入，另省少量播放代码）。

PC 侧：

| 项目 | 实测 |
|---|---|
| bridge 常驻内存 | ≈34 MB（bleak + asyncio；不开键盘后端时更低） |
| notify_led.py | 仅标准库，进程生命周期几十毫秒；bridge 未启动时 1 秒超时内静默退出 |
| 端到端延迟 | hook → HTTP → BLE 写入 → 灯/屏变化，通常 <100 ms（连接间隔协商 10–30 ms） |
| 空闲开销 | 无状态变化时零 BLE 流量；每 1 s 的聚合检查只在内存里做 |

- 屏幕是节流渲染：OLED 旋转动画 150 ms/帧（I2C 全屏刷约 25 ms，不节流会挤占总线拖慢 LED）；LCD 仅在状态或动画帧变化时重绘
- 语音素材（16 kHz / 16 bit / 单声道）以 rodata 内嵌：attention 2.59 s、processing 1.21 s、done 1.35 s，共约 161 KB flash；播放任务栈 4 KB，空闲时不占 CPU、不出声
- bridge 对相同状态有 1 秒去重窗口：1 秒内重复上报不重写，超过后重写一次，用来纠正被别人（如手机）手动改掉的特征值

## 故障排查

| 现象 | 排查方向 |
|---|---|
| 搜不到 `AI_IDE_Status` | 是否已占满 3 个连接槽；串口是否有 `advertising` 日志 |
| LED 不亮 | 确认引脚与极性（`STATUS_LED_LED_ACTIVE_LOW`）；WS2812 确认数据脚 |
| 屏幕有背光但无内容 | SPI 引脚/CS/DC 是否配错；分辨率与 `SWAP_XY` 是否匹配 |
| 屏幕无背光 | 背光控制方式选对了吗；XL9555 地址 0x20 是否在线（看串口 `xl9555` 日志） |
| 屏幕颜色反了/镜像 | 调整 `LCD_INVERT_COLOR` / `LCD_MIRROR_X` / `LCD_SWAP_XY` |
| 屏幕初始化失败 | 串口看 `spilcd` 报错；屏未接/接线错误只会禁用屏幕，LED 与 BLE 仍正常工作 |
| 状态不同步 | bridge 是否在运行；IDE 配置里的 Python 路径是否正确（用 `install_hooks.py` 生成） |
| hook 触发了但灯不变 | 先用假事件管道给 `notify_led.py` 排除脚本问题；再看 bridge 日志有没有 `[http]` 行；最后看有没有 `[ble] connected` |
| bridge 显示 connected 但状态不变 | `GET /state?live=1` 看固件实际值；串口应出现 `state <- N`。若设备被手机等手动改过，等下一次状态上报（超过 1 秒去重窗口）会重写纠正 |
| macOS/Linux 搜不到设备 | 检查系统蓝牙权限（macOS 隐私设置、Linux bluez 服务/用户组），并确认连接槽未占满（最多 3 个） |
| 首次构建卡在拉取组件 | 需要联网访问 components.espressif.com；确认 `dependencies.lock` 存在，重试 `idf.py reconfigure` |
| 启动报端口被占用 | 旧 bridge 没退干净：`Get-Process python` 找到后结束；或临时改 `STATUS_LED_HTTP_PORT=8766` |
| 启动报 `python.exe - 应用程序错误 0xc0000142` | 不要在 IDE 集成终端（沙箱）里启动 bridge，改用系统 PowerShell / cmd 或按“开机自启”一节的计划任务启动；沙箱下 `Start-Process` 拉起的 python 可能不监听端口或直接退出 |
| 多 Agent 工作时状态互相覆盖 | 各 IDE 的 hook 是否带 `--source`；`GET /state` 看 `agents` 是否按会话分开 |
| 屏幕一直 WORKING 但 IDE 已空闲 | 某类 hook 事件没带 `session_id`（如部分 `UserPromptSubmit`）会以 `default` 会话占位；现由 `STATUS_LED_UNSCOPED_TTL`（90 秒）与 `STATUS_LED_PROCESSING_TTL`（900 秒）兜底，`GET /state` 看 `agents` 里哪个会话在压着状态 |
| 键盘灯不跟随状态 | `STATUS_LED_KEYBOARD=1` 是否设置；VIA：`keyboard_light.py --list` 有无 raw HID 设备；OpenRGB：`openrgb_light.py --list` 是否连上 6742 端口 |
| 进入 processing/attention/done 没有声音 | 串口看 `audio` 日志：`ES8311 not found @0x18`（查 ES8311 的 I2C1 4/5 接线与 3.3V 供电）、`XL9555 unavailable`（MUTE 无法拉高）、`codec open failed`（codec 初始化寄存器失败）；确认 `STATUS_LED_AUDIO_VOLUME` 不为 0；语音只在状态**跃迁**到 processing/attention/done 时播放；插着 3.5mm 耳机时硬件会静音板载喇叭 |
| 声音小或破音 | 调 `STATUS_LED_AUDIO_VOLUME`（默认 70 清晰，接近 100 会削波失真）；换素材时保持 16 kHz / 16 bit / 单声道，并做响度归一化（活跃段约 -17 dBFS、峰值 ≤ -1 dBFS）后重新生成 `AUDIO/*.pcm` |

## 开发与贡献

```bash
# 只编译
idf.py build

# 烧录并看日志（Windows 示例端口）
idf.py -p COM3 flash monitor

# 改动 PC 脚本后做语法检查（跨平台，Windows 也能用）
python -m compileall -q pc_bridge
```

- **CI**：push / PR 到 `main` 会自动用 ESP-IDF v5.4.3 编译 `esp32s3` 目标（`.github/workflows/build.yml`）；提交前建议本地跑一次 `idf.py build` 确认无警告。
- **提交前**：`idf.py build`、`python -m compileall -q pc_bridge`、`git diff --check` 三项通过再提交。
- **新增 IDE 支持**：在 `pc_bridge/notify_led.py` 的 `EVENT_TO_STATE` 表里把该工具的事件名映射到 0~3，并在 `pc_bridge/hooks_config/` 增加一份配置模板（命令带 `--source <工具名>`）即可，固件与 bridge 无需改动。
- **报 Bug / 提需求**：请附上 ESP-IDF 版本、开发板型号、串口日志（`uart_snap.py`）与 `read_state.py` 输出。
- **PR**：欢迎直接提交，说明“改了什么 + 为什么”即可。

## 卸载

1. **移除 IDE hooks**：删掉 `~/.qoder-cn/settings.json`（或 `~/.claude/settings.json`、`~/.cursor/hooks.json`、`~/.codex/config.toml`）里指向 `notify_led.py` 的命令
2. **停掉 bridge**：结束 `python bridge.py` 进程；用任务计划 / launchd / systemd 注册过的先停服务并删除注册项
3. **卸载 Python 依赖**（可选）：`pip uninstall bleak hidapi openrgb-python`
4. **清空固件**（可选，转做他用时）：`idf.py -p COM3 erase-flash` 会擦除整片 flash，之后需重新 `idf.py flash` 才能恢复
5. 删除项目目录即可；本项目不写注册表、不装系统级服务（除非你按上一节自己注册过）

## 致谢

- [ESP-IDF](https://github.com/espressif/esp-idf) / [NimBLE](https://github.com/apache/mynewt-nimble)：固件框架与 BLE 协议栈
- [esp_codec_dev](https://components.espressif.com/components/espressif/esp_codec_dev)：ES8311 驱动与音频数据接口（语音播报）
- [bleak](https://github.com/hbldh/bleak)：跨平台 BLE 客户端
- [OpenRGB](https://openrgb.org/) / [openrgb-python](https://github.com/mphilip/openrgb-python)：键盘灯光后端
- [QMK](https://qmk.fm/) / [VIA](https://www.caniusevia.com/)：raw HID 键盘协议
- 参考硬件：幻尔（hiwonder）ESP32-S3 开发板

## License

[MIT](LICENSE) © 2026 AI_IDE_Agent_Status_Display contributors
