#!/usr/bin/env bash
# flash.sh 是 go.sh 的兼容包装。go.sh 才是真正的一键脚本。
# 用法:  bash flash.sh   （等价于 bash go.sh）
set -euo pipefail
cd "$(dirname "$0")"
exec bash go.sh "$@"
