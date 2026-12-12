#!/bin/sh
# tools/build_zram.sh —— 把 build/ 挂到 zram 内存盘，冷备在 build.disk/（本机省 NVMe 写入）
#
# ## 为什么
# 改一次渲染图接口 .cppm 再 build+tests，实测写入 5.37 GiB（280 个 TU、7 次链接，
# 读数 → qa/log/build_io_2026-12-09/report.md）；一天几十次循环就是上百 GiB。
# 把这些写入放进 zram（zstd）后，复测同一场景 NVMe 写入从 269 MiB 降到约 3 MB
# （qa/log/build_io_2026-12-09/zram_verify.md）。
#
# ## 模型
#   build.disk/  = 冷备（持久，普通磁盘目录）
#   build/       = zram 上的工作副本（挂载点）
# 开工：mount（挂 zram + 从冷备 rsync 过去）；干活；收工：umount（回写冷备 + 卸载）。
# 挂载期间随时可以 sync 回写。zram 内容掉电即失，冷备是唯一持久副本。
#
# ## 用法（通常经 just 调用）
#   tools/build_zram.sh mount     # just build-mount
#   tools/build_zram.sh sync      # just build-sync
#   tools/build_zram.sh umount    # just build-umount（先 sync）
#   tools/build_zram.sh status    # just build-mem-status
#
# ## 可调环境变量
#   RGL_BUILD_ZRAM_SIZE            逻辑大小，默认 32G
#   RGL_BUILD_ZRAM_MIN_AVAIL_GIB    挂载前可用内存门槛，默认 16（低于则拒绝）
#   RGL_BUILD_ZRAM_FORCE=1         跳过内存门槛 / 构建进行中的检查
#   RGL_BUILD_ZRAM_NO_SYNC=1       umount 时不回写（丢弃当天构建产物）
#   RGL_BUILD_ZRAM_DRY_RUN=1       只打印特权命令，不执行
#
# ## 安全约束（脚本自己拒绝的情况）
# - build/ 非空且未挂载：拒绝挂载（挂载会把它盖住，先自己挪走）；
# - 没有 seed 标记（拷贝没成功）：拒绝回写（防止空 build 用 --delete 清掉冷备）；
# - ninja 还在 build/ 里跑：拒绝回写/卸载；
# - build.disk/ 本身是挂载点：拒绝回写。
#
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
BUILD="$ROOT/build"
COLD="$ROOT/build.disk"
SIZE=${RGL_BUILD_ZRAM_SIZE:-32G}
MIN_AVAIL_GIB=${RGL_BUILD_ZRAM_MIN_AVAIL_GIB:-16}
DRY=${RGL_BUILD_ZRAM_DRY_RUN:-0}
FORCE=${RGL_BUILD_ZRAM_FORCE:-0}
NO_SYNC=${RGL_BUILD_ZRAM_NO_SYNC:-0}
MARKER=.zram-seeded

log() { printf '%s\n' "$*"; }
die() { printf 'build_zram: %s\n' "$*" >&2; exit 1; }

usage() {
	cat <<EOF
用法: $0 {mount|sync|umount|status}
  mount    挂 zram 到 build/ 并从 build.disk/ 拷贝
  sync     build/ 回写到 build.disk/
  umount   回写后卸载并释放 zram
  status   查看当前状态
EOF
}

as_root() {
	if [ "$DRY" = 1 ]; then
		printf '+ sudo %s\n' "$*"
		return 0
	fi
	if [ "$(id -u)" = 0 ]; then
		"$@"
	else
		sudo "$@"
	fi
}

is_mounted() { mountpoint -q "$BUILD" 2>/dev/null; }

# 已挂载时打印设备名；否则空。
mounted_dev() {
	is_mounted || return 0
	findmnt -n -o SOURCE --target "$BUILD" 2>/dev/null | head -n1
}

is_zram_mount() {
	dev=$(mounted_dev)
	case "$dev" in
		/dev/zram*) return 0 ;;
		*) return 1 ;;
	esac
}

dir_nonempty() { [ -d "$1" ] && [ -n "$(ls -A "$1" 2>/dev/null)" ]; }

# ninja 的 cwd 在 build/ 下 = 构建还在跑；打印 pid。
build_running() {
	for pid in $(pgrep -x ninja 2>/dev/null || true); do
		cwd=$(readlink "/proc/$pid/cwd" 2>/dev/null || true)
		case "$cwd" in
			"$BUILD"|"$BUILD"/*)
				printf '%s' "$pid"
				return 0
				;;
		esac
	done
	return 1
}

cmd_status() {
	if is_zram_mount; then
		dev=$(mounted_dev)
		log "build/ = zram（$dev）"
		zramctl "$dev" 2>/dev/null || true
		df -h "$BUILD" 2>/dev/null | tail -n1 || true
		if [ -e "$BUILD/$MARKER" ]; then
			log "seed 标记：有（可回写）"
		else
			log "seed 标记：缺（回写会被拒绝）"
		fi
		log "工作副本：$(du -sh "$BUILD" 2>/dev/null | cut -f1)"
	elif is_mounted; then
		log "build/ 已挂载，但不是 zram：$(mounted_dev)"
	else
		log "build/ 未挂 zram"
		if [ -d "$BUILD" ]; then
			log "  磁盘上的 build/：$(du -sh "$BUILD" 2>/dev/null | cut -f1)"
		else
			log "  build/ 不存在"
		fi
	fi
	if dir_nonempty "$COLD"; then
		log "冷备 build.disk/：$(du -sh "$COLD" 2>/dev/null | cut -f1)"
	else
		log "冷备 build.disk/：不存在或为空"
	fi
}

cmd_mount() {
	if is_zram_mount; then
		log "build/ 已经挂在 zram 上，跳过。"
		return 0
	fi
	if is_mounted; then
		die "build/ 已挂载但不是 zram（$(mounted_dev)），先自己处理。"
	fi
	if dir_nonempty "$BUILD"; then
		die "build/ 非空且未挂 zram；挂载会盖住它。先挪走（例如 mv build build.disk.new）。"
	fi

	avail_kib=$(awk '/^MemAvailable:/{print $2}' /proc/meminfo)
	need_kib=$((MIN_AVAIL_GIB * 1024 * 1024))
	if [ "$FORCE" != 1 ] && [ "$avail_kib" -lt "$need_kib" ]; then
		die "可用内存 ${avail_kib} KiB < 门槛 ${need_kib} KiB（GPU/编译器峰值共享同一块 RAM）；确认后设 RGL_BUILD_ZRAM_FORCE=1。"
	fi

	mkdir -p "$BUILD"

	if [ "$DRY" = 1 ]; then
		log "+ sudo modprobe zram"
		log "+ sudo zramctl --find --size $SIZE --algorithm zstd（没有空闲设备则 /sys/class/zram-control/hot_add）"
		log "+ sudo mkfs.xfs -f -q <dev>"
		log "+ sudo mount -o noatime <dev> $BUILD"
		log "+ sudo chown $(id -u):$(id -g) $BUILD"
		if dir_nonempty "$COLD"; then
			log "+ rsync -aH --exclude=$MARKER $COLD/ $BUILD/"
		fi
		log "+ touch $BUILD/$MARKER"
		return 0
	fi

	as_root modprobe zram 2>/dev/null || true
	dev=$(as_root zramctl --find --size "$SIZE" --algorithm zstd 2>/dev/null || true)
	if [ -z "$dev" ]; then
		id=$(as_root cat /sys/class/zram-control/hot_add)
		dev="/dev/zram$id"
		as_root zramctl --size "$SIZE" --algorithm zstd "$dev"
	fi

	as_root mkfs.xfs -f -q "$dev"
	as_root mount -o noatime "$dev" "$BUILD"
	as_root chown "$(id -u):$(id -g)" "$BUILD"

	if dir_nonempty "$COLD"; then
		log "从 build.disk/ 拷贝到 zram（rsync）…"
		rsync -aH --exclude="$MARKER" "$COLD/" "$BUILD/"
	fi
	# 只有拷贝完整成功才写标记；sync 靠它区分「已灌好」与「半拷贝」。
	touch "$BUILD/$MARKER"
	log "完成：build/ = zram（$dev），可以 just build。"
}

cmd_sync() {
	if ! is_zram_mount; then
		die "build/ 不在 zram 上，拒绝回写（build.disk/ 才是冷备，别写反）。"
	fi
	if [ ! -e "$BUILD/$MARKER" ]; then
		die "缺 seed 标记（上次拷贝没成功？）；拒绝用可能不完整的 build/ 覆盖冷备。"
	fi
	if [ ! -f "$BUILD/build.ninja" ]; then
		die "build/build.ninja 不存在；拒绝回写。"
	fi
	if mountpoint -q "$COLD" 2>/dev/null; then
		die "build.disk/ 本身是挂载点；拒绝回写。"
	fi
	if pid=$(build_running) && [ "$FORCE" != 1 ]; then
		die "ninja 还在跑（pid $pid）；等构建结束再回写（或 RGL_BUILD_ZRAM_FORCE=1）。"
	fi

	mkdir -p "$COLD"
	log "回写 build/ → build.disk/（rsync --delete）…"
	rsync -aH --delete --exclude="$MARKER" "$BUILD/" "$COLD/"
	log "回写完成：build.disk/ = $(du -sh "$COLD" 2>/dev/null | cut -f1)"
}

cmd_umount() {
	if ! is_zram_mount; then
		die "build/ 不在 zram 上，没什么可卸的。"
	fi
	if [ "$NO_SYNC" != 1 ]; then
		cmd_sync
	else
		log "RGL_BUILD_ZRAM_NO_SYNC=1：跳过回写（当天的构建产物会丢）。"
	fi
	dev=$(mounted_dev)
	as_root umount "$BUILD"
	as_root zramctl --reset "$dev"
	rmdir "$BUILD" 2>/dev/null || true
	log "已卸载 $dev。下次构建前先 just build-mount。"
}

case "${1:-status}" in
	mount) cmd_mount ;;
	sync) cmd_sync ;;
	umount) cmd_umount ;;
	status) cmd_status ;;
	help | -h | --help) usage ;;
	*) usage; exit 2 ;;
esac
