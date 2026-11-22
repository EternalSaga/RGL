#!/usr/bin/env bash
# Wayland 稳定性复验：同一份二进制跑 N 次，看「合成器杀连接」/协议错误是不是竞态。
# 用法：./repro_wayland.sh [N]                    （默认自建 subsurface；chrome 3 + nochrome 3）
#       MODE=toplevel ./repro_wayland.sh [N]      （普通子窗口路径，对照）
#       BIN=... ./repro_wayland.sh 5
set -u
cd "$(dirname "$0")"
N=${1:-3}
MODE=${MODE:-subsurface}
export XDG_RUNTIME_DIR=/run/user/1001 WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
unset GDK_BACKEND
BIN=${BIN:-./build/spike_wx}
mkdir -p logs reports
extra_mode=()
[[ $MODE == subsurface ]] && extra_mode=(--subsurface)
for mode in chrome nochrome; do
  extra=()
  [[ $mode == nochrome ]] && extra=(--no-chrome)
  for i in $(seq 1 "$N"); do
    tag="wl-${MODE}-${mode}-${i}"
    log="logs/${tag}.log"
    timeout 60 "$BIN" --tag="$tag" --report="reports/${tag}.md" --threads=engine-present --present=mailbox \
      "${extra_mode[@]}" "${extra[@]}" > "$log" 2>&1
    rc=$?
    dead=$(grep -c "Protocol error" "$log" || true)
    frames=$(sed -n 's/^SPIKE render\.frames=//p' "$log" | head -1)
    fps=$(sed -n 's/^SPIKE render\.fps=//p' "$log" | head -1)
    vvl=$(sed -n 's/^SPIKE vk\.vvl\.errors=//p' "$log" | head -1)
    q50=$(sed -n 's/^SPIKE events\.quiet_latency_p50_us=//p' "$log" | head -1)
    q99=$(sed -n 's/^SPIKE events\.quiet_latency_p99_us=//p' "$log" | head -1)
    ap=$(grep -c "verdict=PASS" "$log" || true)
    af=$(grep -c "verdict=FAIL" "$log" || true)
    printf "%-30s exit=%-3s proto_err=%-2s frames=%-4s fps=%-6s vvl=%-2s q50=%-7s q99=%-8s anchor=%s/%s\n" \
      "$tag" "$rc" "$dead" "${frames:-?}" "${fps:-?}" "${vvl:-?}" "${q50:-?}" "${q99:-?}" "$ap" "$af"
  done
done
