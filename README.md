# ESP32-S3 RLCD 4.2 → Mac USB 麦克风 + 屏幕 UI

把一块微雪 **Waveshare ESP32-S3-RLCD-4.2** 开发板，变成 Mac 的**标准 USB 麦克风**，
板载 4.2 寸黑白反射屏实时显示录音状态（旋转唱片 / 音波条 / 点阵音量指向），
Mac 端用**本地 Whisper** 做实时语音转文字。

零驱动、零云端、零费用——插上就能被系统识别为「麦克风」。

---

## 特性

- **原生 USB UAC2 麦克风**：ESP32 原生 USB（GPIO19/20）直出，Mac 即插即识别，Zoom / Meet / 语音备忘录通用。
- **板载双 MEMS 采集**：经 ES7210 ADC，ESP32 侧 **I2S 主模式**拉流（这是无声问题的根因修复点）。
- **400×300 黑白反射屏 UI**：
  - 左侧**唱片**：录音开启时持续旋转；
  - 底部**音波条**：实时音量包络，正常说话时明显上下跳动；
  - 右侧**点阵网格**：一团黑点，**大小随音量涨缩、横向随左右声道平衡移动**（即「指向」）；
  - 右下 **ON / OFF**：麦克风开 / 关状态指示；
  - 板载 **KEY 键**：切换麦克风开关。
- **本地实时转写**：Mac 端 `faster-whisper` 从这块「麦克风」取流，说话停顿即出字（终端实时打印）。
- **可调增益**（默认 37.5dB 上限）、48k / 双声道。
- **CDC 命令行 + OTA**：`reboot` / `stat` / `gain` / `mic` / `ver` / `download` 等，方便诊断与升级。

---

## 硬件

| 部件 | 说明 |
|---|---|
| 开发板 | Waveshare ESP32-S3-RLCD-4.2 |
| 麦克风 | 板载双 MEMS，经 **ES7210** ADC（I2C 地址 `0x40`） |
| 屏幕 | **ST7305** 400×300 1bpp 反射屏，SPI3（MOSI=12 / SCK=11 / DC=5 / CS=40 / RST=41 / TE=6） |
| 按键 | 板载 KEY（GPIO18）作为麦克风开关 |
| 连接 | USB-C 直连 ESP32 原生 USB（GPIO19 D- / GPIO20 D+） |

> 不用额外焊接任何麦克风或屏幕，板子自带。

---

## 架构

```
板载双 MEMS ──> ES7210(I2S 从, 0x40) ──I2S──> ESP32(I2S 主)
                                                │
                                          环形缓冲(RingBuffer)
                                                │
                                        USB UAC2(TinyUSB)
                                                │ USB-C
                                            macOS CoreAudio
                                                │ 被识别为「麦克风」
                                                ├─> 任意 App(Zoom/Meet/录音机)
                                                └─> Mac 端 Whisper 实时转写(终端出字)

同时：采集到的音频也驱动屏幕 UI(碟片旋转 / 音波条 / 点阵音量指向)
```

- ESP32 把采集到的音频通过 USB 伪装成 UAC2 麦克风，Mac 原生识别。
- 同一路音频既供系统麦克风使用，也实时驱动板载屏幕的视觉反馈。

---

## 快速开始

### 1. 固件（把板子刷成 USB 麦克风）

环境（本机已配好，他人首次需准备）：
- ESP-IDF **v6.0.2**，装在 `~/esp/esp-idf`
- `usb_device_uac` 组件已 vendored 到 `components/usb_device_uac/`（未上 Component Manager registry）
- 纯 USB 音频固件，已关 WiFi/BT，`IDF_SKIP_CHECK_SUBMODULES=1` 即可跳过无线预编译库

```bash
cd esp32-uac-mic
bash go.sh          # 加载 IDF → set-target esp32s3 → build → 烧录到 /dev/cu.usbmodem*
```

> 烧录走 ESP32 原生 USB 下载模式。板子用 USB-C 连好 Mac，必要时按住 BOOT 再点 PWR 进入下载模式。
> 固件运行时 USB 被 UAC 占用，`idf.py monitor` 看不到日志，用 CDC 命令 `stat` 诊断。

**在 Mac 上确认：**
- 系统设置 → 声音 → 输入：应出现一个 USB 音频输入设备；
- 对它说话，看输入电平是否跳动；或打开「语音备忘录」录一段，能录到声即成功。

### 2. Mac 端（本地语音转文字）

```bash
cd mac-stt
brew install portaudio                       # sounddevice 依赖
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt             # 首次会下载 Whisper 模型

python stt.py            # 自动选中名字含 ESP32/UAC/RLCD 的输入设备
python stt.py --list     # 先看看有哪些设备、各自的编号
python stt.py --lang zh --model small   # 指定语言 / 模型
```

说话停顿约 0.4 秒后，终端实时打印转写文字（带时间戳）。

---

## 屏幕 UI 说明

| 区域 | 行为 |
|---|---|
| 左侧唱片 | 麦克风开启时持续旋转，关闭时静止 |
| 底部音波条 | 实时音量包络，正常说话明显跳动 |
| 右侧点阵网格 | 一团黑点：大小随音量涨缩，横向位置随左右声道平衡（指向）移动 |
| 右下 ON/OFF | 当前麦克风开 / 关状态（开时 ON 加框） |
| KEY 键 | 物理切换麦克风开 / 关 |

---

## 调参

**固件侧（`esp32-uac-mic/main/main.c` 顶部）：**

| 宏 | 默认 | 说明 |
|---|---|---|
| `SAMPLE_RATE` | `48000` | 采样率 |
| `MIC_GAIN_DB` | `37.5f` | 麦克风增益（0–37.5，越大越灵敏，注意避免削波） |
| `CHANNELS` | `2` | 双声道；Whisper 取单声道 |
| I2S 角色 | `I2S_ROLE_MASTER` | **ESP32 必须为主**，ES7210 为从；二者皆从则无时钟、完全无声 |

**STT 侧：** `--model`(base/small/medium) / `--lang` / `--device`；VAD 灵敏度在 `stt.py` 的 `Segmenter(aggressiveness=2)`（0–3）。

---

## 排错

| 现象 | 可能原因 / 处理 |
|---|---|
| Mac 里不出现设备 | USB-C 非原生口；换线 / 换口；确认 `UAC_SUPPORT_MACOS=y` 已开 |
| 设备出现但完全无声 | **先查 I2S 主从**：ESP32 必须是 `I2S_ROLE_MASTER`、ES7210 为从；二者皆从则无 BCLK/WS，固件拿不到数据。其次查 `ES7210_I2C_ADDR`(0x40) 与 `MIC_GAIN_DB` |
| 声音断断续续 | 调大 `main.c` 环形缓冲或 `sdkconfig.defaults` 的 UAC 间隔 |
| App 找不到麦克风 | `brew install portaudio` 是否装好；`python stt.py --list` 确认设备编号 |
| `go.sh` 报子模块缺失 | 联网后重跑，或 `git submodule update --init` |

---

## 已知限制

- **浏览器网页端语音输入兼容性差**：在 Gemini / ChatGPT 等网页里用本设备做语音输入，常拿不到声音。原因是浏览器 WebRTC 音频管线（回声消除 / 降噪）对这类 USB 复合设备（mic+spk）初始化易失败；而原生 App（WorkBuddy、语音备忘录、Zoom）直接读原始 PCM 正常。建议网页场景用 `mac-stt` 出字后粘贴，或换用原生 App。
- **单轮语音时长**：受具体 App 限制（例如 WorkBuddy 约 60 秒自动截断一轮），与设备无关。
- 本板软件命令进 ROM 下载模式偶有不稳，烧录推荐用硬件 BOOT+PWR 组合进入下载模式。

---

## 文件结构

```
esp32-uac-mic/        ESP32-S3 UAC 麦克风固件 (ESP-IDF v6.0.2)
  ├─ go.sh            一键：加载 IDF → 构建 → 烧录
  ├─ CMakeLists.txt, sdkconfig.defaults, idf_component.yml, partitions.csv
  ├─ components/usb_device_uac/   vendored UAC 组件（非 registry 包）
  └─ main/
      ├─ main.c        I2S(主)采集 → 环形缓冲 → USB UAC2；CDC 命令；UI 驱动
      ├─ es7210.h/.c   ES7210 双麦 ADC 驱动
      ├─ st7305.h/.c   ST7305 400×300 屏幕驱动
      ├─ ui.h/.c       屏幕 UI（唱片 / 音波条 / 点阵网格 / ON-OFF）
      └─ font5x7.h     像素字体

mac-stt/              Mac 端本地语音转文字 (Python)
  ├─ stt.py           采集 → VAD 分段 → faster-whisper 实时转写
  ├─ board_text.py    历史：向板子推送中文位图（现 UI 已改点阵，转写走终端）
  ├─ requirements.txt
  └─ start-stt.sh     后台启动脚本
```

---

## License

[MIT](LICENSE) © 2026 sowozo
