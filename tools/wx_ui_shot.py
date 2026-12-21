#!/usr/bin/env python3
"""wx 编辑器 UI 自动截图（开发/自动化用；stdlib-only）。

在无头 KWin virtual Wayland 合成器里跑 `just wx-editor`（可带项目目录），由编辑器自己经
`RGL_WX_UI_SHOT` 把 wx 顶层控件画成 PNG，并写 `ui_frame.json` sidecar（视口相对 frame 的
矩形 + gdk scale，供把引擎 `/shot` 合成进 UI 图）。不碰真实桌面：临时 `XDG_RUNTIME_DIR`、
独立 Wayland socket、不继承 DISPLAY/WAYLAND_DISPLAY；有 dbus-run-session 时在隔离会话里跑。

用法：
  python tools/wx_ui_shot.py                        # 大厅
  python tools/wx_ui_shot.py qa/configs/mesh_cell    # 直接打开项目
  python tools/wx_ui_shot.py --out /tmp/ui --delay-ms 1200
"""
from __future__ import annotations

import argparse
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_RGL = ROOT / "build" / "rgl"
VCPKG = ROOT / "build" / "vcpkg_installed" / "x64-linux-native"
DEFAULT_OUT = BUILD_RGL / "screenshots" / "wx_ui"


def reexec_in_dbus_session(argv: list[str]) -> None:
    """没有会话总线时在 dbus-run-session 里重跑自己（GTK/KWin 都少一堆噪声）。

    用环境标记防递归；找不到 dbus-run-session 就原地继续（不是硬依赖）。
    """
    if os.environ.get("RGL_WX_SHOT_DBUS") == "1" or os.environ.get("DBUS_SESSION_BUS_ADDRESS"):
        return
    dbus = shutil.which("dbus-run-session")
    if dbus is None:
        return
    env = dict(os.environ)
    env["RGL_WX_SHOT_DBUS"] = "1"
    os.execvpe(dbus, [dbus, "--", sys.executable, str(Path(__file__).resolve()), *argv], env)


def clean_display_env() -> dict[str, str]:
    """去真实桌面的显示变量：KWin 和编辑器都只认本次虚拟 socket。"""
    env = dict(os.environ)
    for name in ("DISPLAY", "WAYLAND_DISPLAY"):
        env.pop(name, None)
    return env


def start_kwin(runtime_dir: Path, socket: str, log_path: Path) -> subprocess.Popen | None:
    """起 KWin virtual 输出；等 socket 出现（最多 10 秒）。"""
    env = clean_display_env()
    env["XDG_RUNTIME_DIR"] = str(runtime_dir)
    log = open(log_path, "w", encoding="utf-8")
    proc = subprocess.Popen(
        ["kwin_wayland", "--virtual", "--socket", socket,
         "--width", "1600", "--height", "900"],
        env=env, stdout=log, stderr=subprocess.STDOUT)
    for _ in range(100):
        if (runtime_dir / socket).exists():
            return proc
        if proc.poll() is not None:
            break
        time.sleep(0.1)
    proc.terminate()
    return None


def stop_process(proc: subprocess.Popen | None, grace: float = 5.0) -> None:
    """先 TERM 再 KILL；吞掉已退出/无权限的常规错误。"""
    if proc is None or proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=grace)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()


def editor_env(runtime_dir: Path, socket: str, out_dir: Path, delay_ms: int) -> dict[str, str]:
    """编辑器子进程环境：虚拟显示 + 自截触发变量 + vcpkg 的 GTK 运行期数据。"""
    env = clean_display_env()
    env["XDG_RUNTIME_DIR"] = str(runtime_dir)
    env["WAYLAND_DISPLAY"] = socket
    env["RGL_WX_UI_SHOT"] = str(out_dir) + "/"
    env["RGL_WX_UI_SHOT_EXIT"] = "1"
    env["RGL_WX_UI_SHOT_DELAY_MS"] = str(delay_ms)
    if VCPKG.is_dir():
        env.setdefault("GSETTINGS_SCHEMA_DIR", str(VCPKG / "share" / "glib-2.0" / "schemas"))
        pixbuf = VCPKG / "lib" / "gdk-pixbuf-2.0" / "2.10.0" / "loaders.cache"
        if pixbuf.is_file():
            env.setdefault("GDK_PIXBUF_MODULE_FILE", str(pixbuf))
        env["XDG_DATA_DIRS"] = f"{VCPKG / 'share'}:/usr/share"
    return env


def editor_command(project: str | None) -> list[str]:
    """优先走 just 配方（与手工运行同一条路径）；没有 just 就直接调 run_engine。"""
    just = shutil.which("just")
    if just is not None:
        return [just, "wx-editor"] + ([project] if project else [])
    cmd = [sys.executable, str(ROOT / "tools" / "run_engine.py"), "--wx"]
    if project:
        cmd[-1:-1] = ["--config-dir", project]
    return cmd


def run_editor(cmd: list[str], env: dict[str, str], log_path: Path, timeout: int) -> int:
    """跑编辑器；超时按进程组收尾（just/引擎都是它的后代）。"""
    log = open(log_path, "w", encoding="utf-8")
    proc = subprocess.Popen(cmd, cwd=ROOT, env=env, start_new_session=True,
                            stdout=log, stderr=subprocess.STDOUT)
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        print(f"wx_ui_shot: 编辑器超过 {timeout}s 未退出，收尾进程组", file=sys.stderr)
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            proc.wait()
        return 124
    finally:
        log.close()


def collect_outputs(out_dir: Path) -> list[Path]:
    """本次运行的 PNG（按名字排序；sidecar 单独由 main 报告）。"""
    return sorted(out_dir.glob("*.png"))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("project", nargs="?", help="项目目录（省略 = 项目大厅）")
    parser.add_argument("--out", default=str(DEFAULT_OUT), help="产物目录（默认 build/rgl/screenshots/wx_ui）")
    parser.add_argument("--delay-ms", type=int, default=1200,
                        help="窗口显示后到自截的延迟（默认 1200；X11 首次绘制前需要等）")
    parser.add_argument("--timeout", type=int, default=180, help="编辑器整体超时秒数（默认 180）")
    args = parser.parse_args(argv)
    reexec_in_dbus_session(argv)

    if shutil.which("kwin_wayland") is None:
        print("wx_ui_shot: 需要 kwin_wayland（KWin virtual 输出）", file=sys.stderr)
        return 2
    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    runtime_dir = Path(tempfile.mkdtemp(prefix="rgl-wx-shot-"))
    os.chmod(runtime_dir, 0o700)  # Wayland 要求 XDG_RUNTIME_DIR 私有
    socket = f"wayland-rgl-{os.getpid()}"
    kwin = start_kwin(runtime_dir, socket, out_dir / "kwin_wayland.log")
    if kwin is None:
        print("wx_ui_shot: KWin virtual 没起来（看 kwin_wayland.log）", file=sys.stderr)
        shutil.rmtree(runtime_dir, ignore_errors=True)
        return 1
    try:
        return run_and_report(args, out_dir, runtime_dir, socket)
    finally:
        stop_process(kwin)
        shutil.rmtree(runtime_dir, ignore_errors=True)


def run_and_report(args: argparse.Namespace, out_dir: Path, runtime_dir: Path,
                   socket: str) -> int:
    """跑编辑器并把退出码/产物读数汇总成一行。"""
    # 清掉上次产物，避免 collect_outputs 把旧 PNG 算进本次结果。
    for stale in out_dir.glob("*.png"):
        stale.unlink()
    stale_sidecar = out_dir / "ui_frame.json"
    if stale_sidecar.exists():
        stale_sidecar.unlink()
    env = editor_env(runtime_dir, socket, out_dir, args.delay_ms)
    rc = run_editor(editor_command(args.project), env, out_dir / "wx_editor.log", args.timeout)
    images = collect_outputs(out_dir)
    sidecar = out_dir / "ui_frame.json"
    print(f"wx_ui_shot: editor rc={rc}，{len(images)} 张 PNG，sidecar={'有' if sidecar.is_file() else '无'} → {out_dir}")
    for image in images:
        print(f"  {image.name} ({image.stat().st_size} bytes)")
    if rc != 0:
        print(f"wx_ui_shot: 编辑器退出码 {rc}（看 {out_dir / 'wx_editor.log'}）", file=sys.stderr)
        return rc
    if not images:
        print("wx_ui_shot: 没有 PNG 产物（RGL_WX_UI_SHOT 没生效？看日志）", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
