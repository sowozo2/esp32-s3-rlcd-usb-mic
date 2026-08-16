#!/bin/zsh
# 一键启动 ESP32 板子的实时转写（后台常驻，关终端不影响）。
# 用法:  ./start-stt.sh      启动/重启
#        ./start-stt.sh stop 停止
# 日志:  tail -f stt.log
cd "$(dirname "$0")"

if [ "$1" = "stop" ]; then
    pkill -f "stt.py" && echo "已停止" || echo "本来就没在跑"
    exit 0
fi

pkill -f "stt.py" 2>/dev/null
sleep 1
nohup .venv/bin/python stt.py --lang zh > stt.log 2>&1 &
echo "已启动 (pid=$!)，日志: stt.log"
sleep 8
tail -5 stt.log
