#!/usr/bin/env bash
# 最小复现驱动入口；参数见同目录 README.md / run.py。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "$SCRIPT_DIR/run.py" "$@"
