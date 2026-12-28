"""worker 进程（每进程加载一次 libclang；ctypes 持 GIL → 线程并行无效）。

ProcessPoolExecutor 一进程一文件，默认 min(cpu, 12) 个 worker，每进程 ~500-550MB 内存。
本模块函数必须保持模块顶层且仅依赖可 pickle 的参数/返回值（Windows spawn 下子
进程按模块名重新 import worker，包内其余模块随 sys.path 一并可导入）。

解析缓存（默认用户缓存目录，见 default_cache_dir；可用 KDX_CHECKS_CACHE_DIR 覆盖）：
key = sha256(CACHE_VERSION + toolchain + sha256(源字节) + command)；
toolchain = clang 驱动版本 + libclang 路径 + resource-dir + libclang stat 签名——
编译器升级自动换键，不再依赖“升级后手动清检查缓存”的口头约定（clangbind.py 头注释
记过旧坑）。条目是 {format, metrics, deps} 包装：deps 存本次解析实际依赖的
导入 PCM 文件与实际 include 头文件的 (path, size, mtime_ns)，命中前逐条 stat 校验，
任一变化/缺失即视为 miss 重解析——持久缓存跨 clean 构建复用，且不会返回陈旧指标。

产物竞态兜底（坑 4c，主防线 = CMake add_dependencies(source_checks kdx)）：
主进程先批量 `bmi_precheck` 对全部依赖并集做一次双采样，worker 解析前再 stat 一次与
快照比对；快照不匹配（缺失/刚变化）时退回逐文件 `bmi_stable` 双采样 + 失败退避重试
（1/2/4s）；全部尝试耗尽按"检查失败（跳过）"上报，不阻断构建。CXIndex 每 worker 建一次
复用，**永不 disposeIndex**（modules + Indexer 场景 dispose 必段错误，坑 7 附赠）。
"""

import ctypes
import hashlib
import json
import os
import time
from concurrent.futures import ProcessPoolExecutor

from clangbind import bind_indexer, bind_libclang
from cmdclean import (bmi_ready, bmi_stable, clean_cmd, dep_paths,
                      stat_signature)
from config import CACHE_VERSION
from metrics import analyze_file

_W = {}
_RETRY_WAITS = (0.0, 1.0, 2.0, 4.0)
CACHE_ENTRY_FORMAT = 1
CACHE_MAX_ENTRIES = 8000


def cache_key(src: bytes, command: list[str], toolchain: str,
              version: str = CACHE_VERSION) -> str:
    """解析缓存的键：schema 版本 + 工具链 + 源字节 + 编译命令，四维缺一不可。"""
    return hashlib.sha256(
        version.encode()
        + toolchain.encode()
        + hashlib.sha256(src).hexdigest().encode()
        + json.dumps(command, sort_keys=True).encode()
    ).hexdigest()[:24]


def default_cache_dir() -> str:
    """解析缓存目录：KDX_CHECKS_CACHE_DIR 覆盖；否则用户缓存目录下 kdx/source_checks。

    不再放 build/checks_cache（clean 构建会连缓存一起删）；跨 clean 复用靠条目里的
    依赖签名校验保证正确性。"""
    override = os.environ.get("KDX_CHECKS_CACHE_DIR")
    if override:
        return os.path.abspath(override)
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    else:
        base = os.environ.get("XDG_CACHE_HOME") or os.path.join(
            os.path.expanduser("~"), ".cache")
    return os.path.join(base, "kdx", "source_checks")


def prune_cache_dir(cache_dir: str, max_entries: int = CACHE_MAX_ENTRIES) -> int:
    """缓存条目数超上限时按 mtime 删最老的 .json；best-effort，不阻断检查。"""
    try:
        entries = [e for e in os.scandir(cache_dir) if e.name.endswith(".json")]
    except OSError:
        return 0
    excess = len(entries) - max_entries
    if excess <= 0:
        return 0

    def _mtime(e: os.DirEntry) -> int:
        try:
            return e.stat().st_mtime_ns
        except OSError:
            return 0

    entries.sort(key=_mtime)
    deleted = 0
    for e in entries[:excess]:
        try:
            os.unlink(e.path)
            deleted += 1
        except OSError:
            pass
    return deleted


def resolve_dep_records(cmd: list[str], included: set[str]) -> list[list[object]]:
    """本次解析依赖 → [[绝对路径, size, mtime_ns], ...]（缺失记 -1，下次校验即 miss）。"""
    paths: set[str] = set()
    for p in included:
        paths.add(os.path.abspath(p))
    for a in cmd:
        if not a.startswith("-fmodule-file="):
            continue
        v = a[len("-fmodule-file="):]
        path = v.split("=", 1)[1] if "=" in v else v
        paths.add(os.path.abspath(path))
    records: list[list[object]] = []
    for path in sorted(paths):
        sig = stat_signature(path)
        if sig is None:
            records.append([path, -1, -1])
        else:
            records.append([path, sig[0], sig[1]])
    return records


def write_cache_entry(path: str, metrics: dict, deps: list[list[object]]) -> None:
    """原子写缓存条目（临时文件 + replace，避免并发读到半写 JSON）。"""
    payload = {"format": CACHE_ENTRY_FORMAT, "metrics": metrics, "deps": deps}
    tmp = f"{path}.tmp.{os.getpid()}"
    try:
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(payload, f, ensure_ascii=False)
        os.replace(tmp, path)
    finally:
        try:
            if os.path.exists(tmp):
                os.unlink(tmp)
        except OSError:
            pass


def load_cache_entry(path: str) -> dict | None:
    """读并校验缓存条目：格式/版本不符、JSON 坏、任一依赖 stat 变了都返回 None。"""
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict) or data.get("format") != CACHE_ENTRY_FORMAT:
        return None
    metrics = data.get("metrics")
    deps = data.get("deps")
    if not isinstance(metrics, dict) or not isinstance(deps, list):
        return None
    for item in deps:
        if not isinstance(item, list) or len(item) != 3:
            return None
        dep_path, size, mtime_ns = item
        if (not isinstance(dep_path, str) or type(size) is not int
                or type(mtime_ns) is not int):
            return None
        if stat_signature(dep_path) != (size, mtime_ns):
            return None
    return metrics


def _worker_init(ctx):
    lib = ctypes.CDLL(ctx["libclang"])
    bind_libclang(lib)
    bind_indexer(lib)
    _W["lib"] = lib
    _W["cxindex"] = lib.clang_createIndex(0, 0)
    _W["ctx"] = ctx


def _bmi_matches_snapshot(entry, snapshot: dict[str, tuple[int, int]]) -> bool:
    """依赖是否仍等于主进程批量预检时「双采样稳定」的快照。"""
    for path in dep_paths(entry):
        sig = snapshot.get(path)
        if sig is None or stat_signature(path) != sig:
            return False
    return True


def _analyze_and_store(lib, cxindex, entry, full, base_cmd, cmd, cache, ctx,
                       pch: str | None) -> dict:
    """解析 + 写持久缓存条目（deps 覆盖导入 PCM、实际 include 头文件与 PCH 依赖）。"""
    included: set[str] = set()
    try:
        m = analyze_file(lib, cxindex, entry, full, ctx["scratch_dir"], ctx["resdir"],
                         deps_out=included, cmd=cmd)
    except Exception:
        if pch is None:
            raise
        # PCH 只是性能优化：解析失败退回无 PCH 重试一次，绝不把检查变成 PCH 的附庸。
        included.clear()
        m = analyze_file(lib, cxindex, entry, full, ctx["scratch_dir"], ctx["resdir"],
                         deps_out=included, cmd=base_cmd)
        pch = None
    if pch is not None:
        # clang_getInclusions 不报 PCH 内部已经 include 的头（文档口径），
        # 需把 PCH 本体与其 sidecar 依赖一起计入持久缓存校验。
        included.add(pch)
        included.update(ctx.get("pch_deps", {}).get(pch, ()))
    # 主源字节已经进 cache key（内容哈希），不把主文件自身 stat 塞进 deps——
    # 否则 touch 一下源文件（内容没变）也会无谓 miss。
    included = {p for p in included
                if os.path.abspath(p) != os.path.abspath(full)}
    deps = resolve_dep_records(cmd, included)
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    write_cache_entry(cache, m, deps)
    return m


def _worker_task(rel_entry):
    rel, entry = rel_entry
    ctx = _W["ctx"]
    full = os.path.join(ctx["root"], rel)
    try:
        with open(full, "rb") as f:
            src = f.read()
        cmd = clean_cmd(entry, full, ctx["scratch_dir"], ctx["resdir"])
    except Exception as ex:
        return rel, None, "error:" + str(ex).splitlines()[0]
    base_cmd = cmd
    pch = (ctx.get("tool_pch") or {}).get(rel)
    if pch is not None:
        cmd = cmd + ["-include-pch", pch]
    key = cache_key(src, cmd, ctx.get("toolchain", ""))
    cache = os.path.join(ctx["cache_dir"], key + ".json")
    if os.path.exists(cache):
        cached = load_cache_entry(cache)
        if cached is not None:
            return rel, cached, "cache"
    if not bmi_ready(entry):
        return rel, None, "skip:构建产物未就绪（modmap/BMI 缺失），编译完成后重跑即生效"
    last_err = "unknown"
    snapshot = ctx.get("bmi_snapshot")
    if snapshot is not None and _bmi_matches_snapshot(entry, snapshot):
        # 批量预检已证明依赖双采样稳定，且此刻 stat 仍全等：免逐文件 0.08s sleep。
        try:
            m = _analyze_and_store(_W["lib"], _W["cxindex"], entry, full, base_cmd,
                                   cmd, cache, ctx, pch)
        except Exception as ex:
            last_err = str(ex).splitlines()[0]
        else:
            return rel, m, "parsed"
    for wait in _RETRY_WAITS:
        if wait:
            time.sleep(wait)
        stable, missing = bmi_stable(entry)
        if not stable:
            # 🔴 两种"未就绪"分开报（合成一条会把人带去查不存在的竞态，2026-10-21 实测）：
            #  缺失 = 这份产物根本没构建过（imgqa 是 EXCLUDE_FROM_ALL，`just build` 不编它）
            #  变化 = 撞上并发构建的半写文件，退避重试才是对的对策
            last_err = ("构建产物缺失（该单元未构建，非并发竞态）: " + os.path.basename(missing[0])
                        if missing else "BMI/modmap 写入不稳定（疑似并发构建中）")
            continue
        try:
            m = _analyze_and_store(_W["lib"], _W["cxindex"], entry, full, base_cmd,
                                   cmd, cache, ctx, pch)
        except Exception as ex:
            last_err = str(ex).splitlines()[0]
            continue
        return rel, m, "parsed"
    return rel, None, "error:" + last_err + f"（重试 {len(_RETRY_WAITS)} 次）"


def start_pool_results(ctx, ready, workers):
    """在主线程建 ProcessPoolExecutor 并提交全部单元 → (pool, 结果迭代器)。

    提交（以及 forkserver 首次启动）留在调用线程里——避免在多线程进程里首次拉进程池；
    结果迭代器可交给后台线程消费，让主进程同时跑不依赖 AST 的纯文本规则。
    调用方负责 `pool.shutdown(wait=True, cancel_futures=True)`（迭代器耗尽后）。
    """
    pool = ProcessPoolExecutor(max_workers=workers, initializer=_worker_init,
                               initargs=(ctx,))
    try:
        results = pool.map(_worker_task, ready)
    except BaseException:
        pool.shutdown(wait=True, cancel_futures=True)
        raise
    return pool, results


def _pool_results(ctx, ready, workers):
    """ProcessPoolExecutor 一进程一文件跑 _worker_task，逐条 yield 结果（main 的
    try/except BrokenProcessPool 消费本生成器，worker 猝死不 traceback 阻断构建）。

    @param ctx _worker_init 上下文字典（libclang/root/scratch/cache/resdir）
    @param ready 预检就绪的 (rel, entry) 列表
    @param workers 并行进程数
    @return (rel, metrics, how) 三元组生成器（metrics=None 时 how 携 error:/skip: 描述）
    """
    pool, results = start_pool_results(ctx, ready, workers)
    try:
        yield from results
    finally:
        pool.shutdown(wait=True, cancel_futures=True)
