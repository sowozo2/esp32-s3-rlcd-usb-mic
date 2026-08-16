#!/bin/bash
# 一键烧录 + 自动进麦模式 + 连测（用户只需按一次进下载模式）
set -e
PROJ=/Users/sowozo/Workbuddy/2026-08-01-00-50-45/esp32-uac-mic
PORT=/dev/cu.usbmodem101

cd "$PROJ"
source /Users/sowozo/esp/esp-idf/export.sh >/dev/null 2>&1
export IDF_SKIP_CHECK_SUBMODULES=1

if [ ! -e "$PORT" ]; then
  echo "ERROR: $PORT 不存在 —— 板子没在下载模式，请按住 BOOT+短按 PWR 进下载模式"
  exit 1
fi

echo "[1/4] 烧录固件..."
idf.py flash -p "$PORT" -b 921600 2>&1 | tail -20

echo "[2/4] 软件重启进麦模式（无需按键）..."
python3 -m esptool --chip esp32s3 -p "$PORT" run 2>&1 | tail -5 || true
# 若仍在下载模式，再发一次 run
sleep 2
if ls /dev/cu.* 2>/dev/null | grep -q usbmodem; then
  echo "  仍下载模式，再发 run..."
  python3 -m esptool --chip esp32s3 -p "$PORT" run 2>&1 | tail -3 || true
fi

echo "[3/4] 等待 UAC 设备枚举..."
sleep 8
echo "  --- 当前音频输入设备 ---"
system_profiler SPAudioDataType 2>/dev/null | grep -iE "Espressif|UAC|microphone" -B1 -A2 | head -20 || echo "  (暂无 Espressif)"

echo "[4/4] 连测 10 次开流 + 测峰值..."
/Users/sowozo/Workbuddy/2026-08-01-00-50-45/mac-stt/.venv/bin/python /tmp/verify10.py
