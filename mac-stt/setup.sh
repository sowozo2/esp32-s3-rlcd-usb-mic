#!/usr/bin/env bash
# 一键搭建 Mac 端语音转文字环境
set -e
cd "$(dirname "$0")"

if ! command -v brew >/dev/null 2>&1; then
  echo "请先安装 Homebrew: https://brew.sh"
  exit 1
fi

echo "==> 安装 PortAudio (sounddevice 依赖)"
brew install portaudio

echo "==> 创建虚拟环境"
python3 -m venv .venv
source .venv/bin/activate

echo "==> 安装 Python 依赖 (首次会下载 Whisper 模型 ~140MB)"
pip install -r requirements.txt

echo "==> 完成。运行："
echo "   source .venv/bin/activate"
echo "   python stt.py --list      # 看设备"
echo "   python stt.py             # 开始转写"
