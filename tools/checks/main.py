"""Knodax 源码检查统一入口（CMake source_checks 目标 / just checks|doc-check|style-check）。

要求 **Python ≥ 3.14**（注解惰性求值 + 项目工具链对齐）。

单包单入口跑两套规则，**每个编译单元只做一次 libclang parse**，样式指标与
Doxygen 声明表共享同一份 AST 与同一份持久解析缓存（默认用户缓存目录下
kdx/source_checks，可用 KDX_CHECKS_CACHE_DIR 覆盖；键 = 源字节+命令+工具链，
条目带依赖 stat 校验；schema = metrics.py 文件头，CACHE_VERSION 随结构演进）：

- 样式规则（--only style|all）→ rules_metrics.evaluate_metrics + rules_text.*
  （判定与名单见 rules_*.py / config.py；设计见 docs/风格检查规则.md）。
- Doxygen 注释规则（--only doc|all）→ rules_doxygen.rule_doxygen；声明表来自
  libclang Indexer（穿透 export，坑 7；2026-09-23 起替代文本 -ast-dump 双管线，
  行为对账记录见 git:调试历史 同日条目）。impl 单元接口已声明函数的
  定义处不重复要求注释（真相源 = 声明处）。

工具侧（批次 A：tools/imgqa 纳入样式规则）：工具单元走**独立阈值集**、关掉 impl_slim
（C++20 modules 接口瘦身语义，对纯 .cpp 无意义），且 **Doxygen 规则跳过工具单元**
（imgqa 注释是散文式，套 doc 规则 = 265 条噪声）。存量钉死在 tool_baseline.json
「只准降不准升」（机制 → tool_baseline.py）；汇总单列一行报告工具侧，让 kdx 侧
「0 警告」这个既有性质仍然一眼可读。`--strict` 走**棘轮**：工具侧存量不夺非零码，
只有基线上升才红——否则 `just checks --strict` 0 警告这条验收仪式从此永久作废。

竞态契约（坑 4c）：本工具与编译并行会读到 ninja 半写的 BMI/.modmap →
libclang crash / parse NULL。主防线 = CMake 侧 add_dependencies(source_checks kdx)
（构建产物就绪后才跑检查）；worker 内 bmi_stable 双采样 + 1/2/4s 退避重试兜底
手动并行场景；全部尝试耗尽按"检查失败（跳过）"上报——**非 --strict 恒
exit 0，任何检查失败都不阻断构建**（BrokenProcessPool 同样只警告）。

坑位索引（详见各模块文件头）：@response 展开/resource-dir/argv 混入/BMI 预检
→ cmdclean.py；LLVM 22 结构体布局/Indexer/export 不可见 → clangbind.py；
TOK_COMMENT/CACHE_VERSION 等常量 → config.py；Warning/阈值 → models.py。

    用法：
    python3 tools/checks/main.py [--build-dir build] [--only style|doc|all]
                                 [--workers N] [--file-threshold N] [--func-threshold N]
                                 [--cognitive-threshold N] [--cognitive-error-threshold N]
                                 [--impl-threshold N] [--max-gap N] [--methods]
                                 [--strict] [--verbose] [--update-tool-baseline]
（--methods 为兼容旧调用的 no-op：方法检查现已恒开）
（--file-threshold/--func-threshold/--cognitive-* 显式传时 kdx 与工具侧**同步生效**，
  不传则各用各的默认；--update-tool-baseline 用当前条数重写工具侧基线）
"""

import argparse
import hashlib
import json
import os
import subprocess
import sys
import threading
from concurrent.futures.process import BrokenProcessPool
from pathlib import Path

if sys.version_info < (3, 14):
    raise SystemExit(
        f"error: tools/checks 需要 Python ≥3.14，当前 {sys.version.split()[0]}")

from clangbind import find_libclang
from cmdclean import bmi_precheck, bmi_ready, split_command, stat_signature
from config import (DEFAULT_COGNITIVE_ERROR_THRESHOLD, DEFAULT_COGNITIVE_THRESHOLD,
                    DEFAULT_FILE_THRESHOLD, DEFAULT_FUNC_THRESHOLD,
                    DEFAULT_IMPL_THRESHOLD, EXCLUDE_FILES, EXCLUDE_SUBDIRS, ROOT,
                    TOOL_COGNITIVE_ERROR_THRESHOLD, TOOL_COGNITIVE_THRESHOLD,
                    TOOL_DISABLED_RULES, TOOL_FILE_THRESHOLD, TOOL_FUNC_THRESHOLD,
                    TOOL_PCH_HEADERS, TOOL_PCH_MIN_GROUP, TOOL_PCH_PREFIXES,
                    TOOL_PCH_VERSION, TOOL_UNIT_PREFIXES, TOOL_UNIT_SUFFIXES,
                    HOT_RELOAD_BASELINE_FILE)
from cache_scope_checks import cache_scope_checks, cache_scope_readout
from coverage_layers import coverage_checks, coverage_readout
from fs import read_text
from rules_doxygen import interface_declared_names, rule_doxygen
from rules_ecs import (ecs_component_home_checks, ecs_component_purity_checks,
                       ecs_global_baseline_counts, ecs_global_readout,
                       ecs_global_state_checks, ecs_rules_readout,
                       ecs_scheduler_ban_checks, write_ecs_global_baseline)
from rules_metrics import evaluate_metrics
from rules_build import (build_flags_checks, build_flags_readout, build_scope_checks,
                         pcm_budget_checks, pcm_budget_readout)
from rules_layers import (IMPORT_CLOSURE_LAST_COUNTS, audio_closure_checks,
                          audio_closure_readout, audio_link_surface_checks,
                          graph_compiler_boundary_checks,
                          graph_compiler_boundary_readout,
                          graph_compiler_boundary_scope_checks,
                          import_closure_checks, import_closure_readout,
                          import_closure_scan, import_closure_scope_checks,
                          lib_layering_checks, load_import_closure_baseline,
                          render_closure_checks, render_closure_readout,
                          subsystem_boundary_checks, subsystem_boundary_readout,
                          write_import_closure_baseline)
from rules_math_view import (math_ops_manifest_checks, math_ops_readout,
                             math_recipe_checks, math_recipe_readout,
                             upscale_grad_manifest_checks, upscale_grad_readout)
from rules_reflection import reflection_contract_checks, scan_readout
from rules_rpc import rpc_schema_checks, rpc_schema_readout
from rules_lua import (lua_closure_checks, lua_closure_readout, lua_readout,
                       lua_role_checks, lua_role_scope_checks,
                       write_lua_closure_baseline)
from rules_zones import (layer_scc_checks, layer_zone_checks, layer_zones_readout,
                         zone_scope_checks)
from rules_text import (agents_doc_index_checks, agents_index_status_checks,
                        app_no_imgui_checks, app_no_imgui_readout,
                        coordinate_subtraction_checks, coordinate_subtraction_readout,
                        coordinate_subtraction_scope_checks,
                        file_io_home_checks, file_io_readout,
                        file_io_scope_checks,
                        test_json_literal_checks, test_json_literal_readout,
                        test_json_literal_scope_checks,
                        editor_ui_home_checks, editor_ui_home_readout,
                        gmf_header_whitelist_checks,
                        gmf_header_whitelist_readout,
                        gmf_header_whitelist_scope_checks,
                        imgui_namespace_checks, imgui_namespace_readout,
                        module_structure_scope_checks,
                        zero_entt_scope_checks,
                        doc_moved_counts, doc_pointer_checks,
                        doc_pointer_counts, doc_pointer_readout, doc_section_counts,
                        doc_tmp_counts,
                        generated_init_checks, generated_init_counts,
                        generated_init_readout,
                        graph_fact_predicate_checks, graph_fact_predicate_readout,
                        imgqa_selftest_checks, imgqa_selftest_readout,
                        jargon_counts, jargon_ratchet_checks, jargon_readout,
                        judgments_pointer_checks,
                        forbidden_vulkan_checks, rt_exemption_scope_checks,
                        load_raw_vulkan_baseline, raw_vulkan_counts,
                        raw_vulkan_readout, raw_vulkan_resource_checks,
                        raw_vulkan_scan, raw_vulkan_scope_checks,
                        write_raw_vulkan_baseline,
                        procedural_pattern_checks, procedural_pattern_readout,
                        production_decorator_checks, production_decorator_readout,
                        rg_enum_vocab_checks, rg_enum_vocab_readout,
                        retired_config_key_checks, retired_config_key_readout,
                        slang_load_bitcast_checks, meshlet_spec_checks,
                        modern_cpp_checks, text_checks, load_doc_pointer_baseline,
                        load_jargon_baseline, write_jargon_baseline,
                        write_doc_pointer_baseline, write_generated_init_baseline,
                        hot_reload_coverage_checks, SCAN_HOT_RELOAD,
                        write_hot_reload_baseline, wallclock_checks,
                         wallclock_readout, wallclock_scope_checks)
from md_table_checks import (load_md_table_baseline, md_table_checks, md_table_counts,
                             md_table_readout, write_md_table_baseline)
from models import Thresholds, Warning
from tool_baseline import compare as compare_baseline
from tool_baseline import load_baseline, write_baseline
from worker import (prune_cache_dir, default_cache_dir,
                    resolve_dep_records, _pool_results, start_pool_results)


def load_db(build_dir: str) -> tuple[dict[str, dict], str | None]:
    """读 compile_commands.json → ({绝对源路径: 条目}, clang 驱动路径)。"""
    db_path = os.path.join(build_dir, "compile_commands.json")
    if not os.path.exists(db_path):
        raise SystemExit(
            f"error: 找不到 {db_path}\n  检查器复用 Knodax 构建的编译命令（modules 依赖在里面）。\n"
            "  请先 just config && just build。")
    with open(db_path, encoding="utf-8") as f:
        db = json.load(f)
    by_file: dict[str, dict] = {}
    driver = None
    for e in db:
        full = os.path.abspath(os.path.join(e["directory"], e["file"]))
        by_file[full] = e
        if driver is None:
            first = split_command(e["command"])[0]
            if "clang" in os.path.basename(first):
                driver = first
    return by_file, driver


def select_units(by_file: dict[str, dict]) -> list[tuple[str, dict, bool]]:
    """db 条目 → 待检单元 [(rel, entry, is_tool)]（排除 generated/ 与 EXCLUDE_FILES）。

    两类单元（is_tool 区分，下游三处行为不同：阈值集 / 规则开关 / doc 规则跳过）：
    - kdx 单元 = `.cppm` 且路径含 `/kdx/`（generated/ 与 EXCLUDE_FILES 除外）；
    - 工具单元 = 落在 config.TOOL_UNIT_PREFIXES 下、后缀在 TOOL_UNIT_SUFFIXES 里
      （批次 A：tools/imgqa 的 15 个 .cpp TU；`.h` 现在没有独立编译命令，列上是为了
      将来把头挂进 target 时不用改代码）。
    两侧共用排除项，语义一致。
    """
    units: list[tuple[str, dict, bool]] = []
    root = Path(ROOT).resolve()
    for full in sorted(by_file):
        norm = full.replace(os.sep, "/")
        try:
            rel = Path(full).resolve().relative_to(root).as_posix()
        except ValueError:
            continue  # 仓库外的编译命令（vcpkg 生成物等）不检
        is_tool = (rel.startswith(TOOL_UNIT_PREFIXES)
                   and rel.endswith(TOOL_UNIT_SUFFIXES))
        if not is_tool and not (full.endswith(".cppm") and "/kdx/" in norm):
            continue
        if is_tool:
            # imgqa 的 @response(.modmap) 实测 0 字节且它没有 -fmodule-file，故允许缺失
            # （否则 imgqa 从未构建的树上工具侧护栏整体空转）——机制见 cmdclean.expand_at
            by_file[full]["at_optional"] = True
        if any(x in norm for x in EXCLUDE_SUBDIRS):
            continue
        if rel in EXCLUDE_FILES:
            continue
        units.append((rel, by_file[full], is_tool))
    return units


def _pch_compile_flags(entry: dict) -> list[str]:
    """编译命令 → PCH 构建 flags（去驱动/源文件/-c/-o/@modmap 模块边）。"""
    raw = split_command(str(entry["command"]))
    full = os.path.abspath(os.path.join(str(entry.get("directory", "")),
                                        str(entry.get("file", ""))))
    out: list[str] = []
    skip = False
    for a in raw[1:]:
        if skip:
            skip = False
            continue
        if a == "-c":
            continue
        if a == "-o":
            skip = True
            continue
        if a.startswith("@"):
            continue
        if os.path.abspath(a) == full:
            continue
        out.append(a)
    return out


def _parse_depfile(path: str) -> list[str]:
    """Make 风格 depfile → 依赖路径表（无空格路径；Windows 盘符只按 ': ' 切）。"""
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read().replace("\\\n", " ")
    except OSError:
        return []
    _target, sep, rest = text.partition(": ")
    if not sep:
        return []
    out = []
    for tok in rest.split():
        tok = tok.replace("\\ ", " ")
        if tok:
            out.append(os.path.abspath(tok))
    return out


def _pch_deps_valid(deps_path: str) -> list[str] | None:
    """校验 PCH 依赖 sidecar；全部 stat 仍等 → 返回依赖路径表，否则 None。"""
    try:
        with open(deps_path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict) or data.get("format") != 1:
        return None
    deps = data.get("deps")
    if not isinstance(deps, list):
        return None
    paths: list[str] = []
    for item in deps:
        if not isinstance(item, list) or len(item) != 3:
            return None
        p, size, mtime_ns = item
        if (not isinstance(p, str) or type(size) is not int
                or type(mtime_ns) is not int):
            return None
        if stat_signature(p) != (size, mtime_ns):
            return None
        paths.append(p)
    return paths


def _build_tool_pch(driver: str, toolchain: str, cache_dir: str,
                    ready_tool_entries: list[tuple[str, dict]]) -> tuple[
                        dict[str, str], dict[str, tuple[str, ...]]]:
    """给同编译 flags 的工具单元组生成/复用 PCH。

    @return ({rel: pch_path}, {pch_path: 依赖路径元组})；失败/组太小返回空表（回退逐文件解析）。
    """
    pch_by_rel: dict[str, str] = {}
    deps_by_pch: dict[str, tuple[str, ...]] = {}
    if not ready_tool_entries:
        return pch_by_rel, deps_by_pch
    groups: dict[tuple[str, ...], list[tuple[str, dict]]] = {}
    for rel, entry in ready_tool_entries:
        if not rel.startswith(TOOL_PCH_PREFIXES):
            continue
        flags = tuple(_pch_compile_flags(entry))
        groups.setdefault(flags, []).append((rel, entry))
    if not groups:
        return pch_by_rel, deps_by_pch
    header_text = "".join(f"#include <{h}>\n" for h in TOOL_PCH_HEADERS)
    pch_dir = os.path.join(cache_dir, "pch")
    os.makedirs(pch_dir, exist_ok=True)
    for flags, members in groups.items():
        if len(members) < TOOL_PCH_MIN_GROUP:
            continue
        key = hashlib.sha256(
            "\n".join((TOOL_PCH_VERSION, toolchain, driver,
                       json.dumps(flags, ensure_ascii=False), header_text)
            ).encode()).hexdigest()[:24]
        header = os.path.join(pch_dir, key + ".hpp")
        pch = os.path.join(pch_dir, key + ".pch")
        deps_json = os.path.join(pch_dir, key + ".deps.json")
        deps = _pch_deps_valid(deps_json) if os.path.exists(pch) else None
        if deps is None:
            # 生成 PCH：driver 原生编译头 + -MD 采集全部依赖；失败只回退不阻断检查。
            try:
                if not os.path.exists(header):
                    with open(header, "w", encoding="utf-8") as f:
                        f.write(header_text)
                tmp_pch = f"{pch}.tmp.{os.getpid()}"
                tmp_dep = f"{deps_json}.d.tmp.{os.getpid()}"
                cmd = ([driver] + list(flags)
                       + ["-x", "c++-header", header, "-o", tmp_pch,
                          "-c", "-MD", "-MF", tmp_dep])
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    print(f"[checks] 警告: 工具侧 PCH 生成失败（回退逐文件解析）: "
                          f"{r.stderr.strip().splitlines()[-1] if r.stderr.strip() else r.returncode}",
                          file=sys.stderr)
                    for p in (tmp_pch, tmp_dep):
                        try:
                            os.unlink(p)
                        except OSError:
                            pass
                    continue
                dep_paths = _parse_depfile(tmp_dep)
                rows = resolve_dep_records([], set(dep_paths))
                os.replace(tmp_pch, pch)
                with open(deps_json + f".tmp.{os.getpid()}", "w", encoding="utf-8") as f:
                    json.dump({"format": 1, "deps": rows}, f, ensure_ascii=False)
                os.replace(deps_json + f".tmp.{os.getpid()}", deps_json)
                try:
                    os.unlink(tmp_dep)
                except OSError:
                    pass
                deps = [row[0] for row in rows]
            except (OSError, subprocess.SubprocessError) as ex:
                print(f"[checks] 警告: 工具侧 PCH 生成失败（回退逐文件解析）: {ex}",
                      file=sys.stderr)
                continue
        all_deps = tuple(dict.fromkeys([*deps, pch]))
        for rel, _entry in members:
            pch_by_rel[rel] = pch
        deps_by_pch[pch] = all_deps
    return pch_by_rel, deps_by_pch


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Knodax 源码检查（样式 + Doxygen；需 Python ≥3.14）")
    ap.add_argument("--build-dir", default=None, help="build 目录（默认 <repo>/build）")
    ap.add_argument("--only", choices=("style", "doc", "all"), default="all",
                    help="只跑一组规则的求值（parse/缓存共享；默认 all）")
    ap.add_argument("--workers", type=int, default=min(os.cpu_count() or 4, 12),
                    help="并行进程数（默认 min(cpu,12)；实测 12 进程峰值 anon ~6.2GB，"
                         "每进程 ~500MB）")
    ap.add_argument("--file-threshold", type=int, default=DEFAULT_FILE_THRESHOLD,
                    help=f"文件代码行阈值（默认 {DEFAULT_FILE_THRESHOLD}）")
    ap.add_argument("--func-threshold", type=int, default=DEFAULT_FUNC_THRESHOLD,
                    help=f"函数代码行阈值（默认 {DEFAULT_FUNC_THRESHOLD}）")
    ap.add_argument("--cognitive-threshold", type=int,
                    default=DEFAULT_COGNITIVE_THRESHOLD,
                    help=f"函数认知复杂度阈值（默认 {DEFAULT_COGNITIVE_THRESHOLD}）")
    ap.add_argument("--cognitive-error-threshold", type=int,
                    default=DEFAULT_COGNITIVE_ERROR_THRESHOLD,
                    help=f"认知复杂度 error 级阈值（超此值红粗体高亮，"
                         f"默认 {DEFAULT_COGNITIVE_ERROR_THRESHOLD}；仍不阻断）")
    ap.add_argument("--impl-threshold", type=int, default=DEFAULT_IMPL_THRESHOLD,
                    help=f"接口单元函数体代码行阈值（默认 {DEFAULT_IMPL_THRESHOLD}）")
    ap.add_argument("--max-gap", type=int, default=0,
                    help="Doxygen：注释块与声明之间允许的最大空行数（默认 0 = 紧贴）")
    ap.add_argument("--methods", action="store_true",
                    help="兼容旧调用的 no-op（方法检查已恒开）")
    ap.add_argument("--strict", action="store_true",
                    help="有警告时 exit 1（默认只警告不阻断）。工具侧（tools/）存量由"
                         "基线豁免、不夺非零码，只有**基线上升/未登记**才变红（棘轮）")
    ap.add_argument("--verbose", action="store_true",
                    help="附加输出认知复杂度 top 6 函数（调阈值/sanity check 用）")
    ap.add_argument("--update-tool-baseline", action="store_true",
                    help="用当前工具侧条数重写 tool_baseline.json（样式警告降了之后收账；"
                         "上升时**不要**用它，那是拆函数的活儿）")
    ap.add_argument("--update-doc-pointer-baseline", action="store_true",
                    help="用当前反引号指针命中条数重写 doc_pointer_baseline.json"
                         "（§1.7 判定 ③④ 的存量棘轮收账；**先确认**没有新写的假指针再用它，"
                         "上升时不要用它，那是改指针的活儿）")
    ap.add_argument("--update-ecs-global-baseline", action="store_true",
                    help="用当前 namespace 作用域可变全局条数重写 ecs_global_baseline.json"
                         "（§9 R-EC4 的存量棘轮收账；上升时**不要**用它，"
                         "处置是把全局搬进 context/参数/成员）")
    ap.add_argument("--update-generated-init-baseline", action="store_true",
                    help="用当前「对反射生成物的位置聚合初始化」条数重写 "
                         "generated_init_baseline.json（§12 债-118 的存量棘轮收账；上升时"
                         "**不要**用它，处置是把调用点改成 `.字段 =` 指定初始化器）")
    ap.add_argument("--update-hot-reload-baseline", action="store_true",
                    help="重写每帧渲染输入的热重载基线（§17；只收已登记理由的条目）")
    ap.add_argument("--update-jargon-baseline", action="store_true",
                    help="用当前「对话黑话」条数重写 jargon_baseline.json（§16 存量棘轮收账；"
                         "上升时**不要**用它，处置是把那句隐喻改写成白话 → skill kdx-glossary）")
    ap.add_argument("--update-raw-vulkan-baseline", action="store_true",
                    help="用当前裸 Vulkan 资源生命周期 C API 命中条数重写 "
                         "raw_vulkan_baseline.json（§19 存量棘轮收账；上升时**不要**用它，"
                         "处置是把调用点改成 VmaBuffer / vk::raii::*）")
    ap.add_argument("--update-md-table-baseline", action="store_true",
                    help="用当前 markdown 表格坏行数重写 md_table_baseline.json"
                         "（债-174 存量棘轮收账；**先确认**没有新写坏的表再用它，"
                         "上升时不要用它，那是修表的活儿）")
    ap.add_argument("--update-import-closure-baseline", action="store_true",
                    help="用当前逐文件 import 闭包大小重写 import_closure_baseline.json"
                         "（§24 存量棘轮收账；只准在真的清掉一批后使用，"
                         "上升时不要用它，那是拆接口/按需 import 分片的活儿）")
    ap.add_argument("--update-lua-closure-baseline", action="store_true",
                    help="用当前 Lua 资产/脚本引用闭合与债-161 投影的存量重写 "
                         "lua_closure_baseline.json（只准在真的清掉一批后使用，上升时不要用它）")
    return ap.parse_args()


def tool_thresholds(args: argparse.Namespace) -> Thresholds:
    """工具侧阈值集。

    不传 CLI 时用 config.TOOL_*（起步与 kdx 现值一致）；**显式传了就两侧同步生效**
    ——阳性锚点靠这个性质：`--cognitive-threshold 200` 必须能看见工具侧条数掉下来，
    否则"阈值接到了工具单元上"这件事无法验证。impl 阈值无意义（impl_slim 已关）。
    """
    def pick(cli: int, kdx_default: int, tool_default: int) -> int:
        return tool_default if cli == kdx_default else cli

    return Thresholds(
        file=pick(args.file_threshold, DEFAULT_FILE_THRESHOLD, TOOL_FILE_THRESHOLD),
        func=pick(args.func_threshold, DEFAULT_FUNC_THRESHOLD, TOOL_FUNC_THRESHOLD),
        cognitive=pick(args.cognitive_threshold, DEFAULT_COGNITIVE_THRESHOLD,
                       TOOL_COGNITIVE_THRESHOLD),
        cognitive_error=pick(args.cognitive_error_threshold,
                             DEFAULT_COGNITIVE_ERROR_THRESHOLD,
                             TOOL_COGNITIVE_ERROR_THRESHOLD),
        impl=DEFAULT_IMPL_THRESHOLD)


def main() -> None:
    args = parse_args()
    only = args.only
    run_style = only in ("style", "all")
    run_doc = only in ("doc", "all")
    thresholds = Thresholds(file=args.file_threshold, func=args.func_threshold,
                            cognitive=args.cognitive_threshold,
                            cognitive_error=args.cognitive_error_threshold,
                            impl=args.impl_threshold)

    build = os.path.abspath(args.build_dir) if args.build_dir else os.path.join(ROOT, "build")
    by_file, driver = load_db(build)
    if driver is None:
        raise SystemExit("error: compile_commands.json 里找不到 clang 驱动路径")
    libclang = find_libclang(driver)
    if libclang is None:
        print(f"[checks] 警告: 找不到 libclang（驱动 {driver} 推导），跳过检查")
        return
    resdir = subprocess.run([driver, "-print-resource-dir"],
                            capture_output=True, text=True).stdout.strip()
    driver_version = subprocess.run([driver, "--version"],
                                    capture_output=True, text=True).stdout.strip()

    units = select_units(by_file)
    tool_rels = {rel for rel, _e, is_tool in units if is_tool}
    tool_total = len(tool_rels)
    kdx_total = len(units) - tool_total

    # 预检构建产物（坑 4b）：clean 后首次构建 modmap/BMI 尚未生成，未就绪的跳过
    # libclang 解析——纯文本规则（分层/模块优先/STL 白名单）不受影响照常跑。
    # 工具单元（.cpp）的命令里没有 -fmodule-file，只 @ 自己的（空）modmap。
    ready = [(rel, entry) for rel, entry, _t in units if bmi_ready(entry)]
    ready_rels = {rel for rel, _e in ready}
    kdx_notready = sum(1 for rel, _e, is_tool in units
                       if not is_tool and rel not in ready_rels)

    cache_dir = default_cache_dir()
    libclang_sig = stat_signature(libclang)
    os.makedirs(cache_dir, exist_ok=True)
    prune_cache_dir(cache_dir)
    toolchain = "\n".join((driver_version, libclang, resdir, repr(libclang_sig)))
    tool_pch, pch_deps = _build_tool_pch(
        driver, toolchain, cache_dir,
        [(rel, entry) for rel, entry in ready if rel in tool_rels])
    ctx = {"root": ROOT, "build": build, "libclang": libclang,
           "cache_dir": cache_dir,
           "scratch_dir": os.path.join(build, "checks_scratch"),
           "resdir": resdir,
           "toolchain": toolchain,
           "tool_pch": tool_pch,
           "pch_deps": pch_deps,
           "bmi_snapshot": bmi_precheck(ready)}
    os.makedirs(ctx["scratch_dir"], exist_ok=True)

    tool_th = tool_thresholds(args)
    metrics_by_rel = {}
    warnings: list[Warning] = []
    text_warnings: list[Warning] = []
    tool_warnings: list[Warning] = []
    errors: list[tuple[str, str]] = []
    tool_errors: list[tuple[str, str]] = []
    hits = parsed = skipped_notready_err = 0
    tool_counts: dict[str, int] = {}   # rel → 当前样式条数（基线比对的输入）
    cog_top: list[tuple[int, str, int, str]] = []

    def report_broken_pool() -> None:
        # libclang worker 进程猝死（段错误/OOM）：本批未消费文件整体跳过（警告语义不
        # 阻断构建——2026-09-11 教训：pool 崩溃 traceback 会让 ninja 误判检查目标
        # 失败，-k1 停调度连带拖死整条构建）。已就绪 BMI 重跑即恢复。
        print("[checks] libclang worker 进程崩溃（BrokenProcessPool），本次剩余文件跳过"
              "——多为 BMI 写坏（构建中途 kill）或 libclang 缺陷，编译完成重跑即恢复")

    def consume_metrics(pool_iter) -> None:
        nonlocal hits, parsed, skipped_notready_err
        try:
            for rel, metrics, how in pool_iter:
                is_tool = rel in tool_rels
                if metrics is None:
                    bucket = tool_errors if is_tool else errors
                    if how.startswith("skip:"):
                        if not is_tool:
                            skipped_notready_err += 1
                        bucket.append((rel, "跳过（产物未就绪）: " + how[5:]))
                    else:
                        bucket.append((rel, how[len("error:"):]))
                    continue
                if not is_tool:  # 工具侧不单独计缓存命中（汇总行只报条数/基线）
                    if how == "cache":
                        hits += 1
                    else:
                        parsed += 1
                metrics_by_rel[rel] = metrics
                if not run_style:
                    continue
                if is_tool:
                    # 工具侧：独立阈值集 + 关掉 impl_slim（modules 专属语义）
                    found = evaluate_metrics(rel, metrics, tool_th, TOOL_DISABLED_RULES)
                    tool_warnings.extend(found)
                    tool_counts[rel] = len(found)
                else:
                    warnings.extend(evaluate_metrics(rel, metrics, thresholds))
                    for fn in metrics["functions"]:
                        cog_top.append((fn["cognitive"], rel, fn["line"], fn["name"]))
        except BrokenProcessPool:
            report_broken_pool()

    # 纯文本规则不依赖 AST：与 libclang worker 解析并行（后台线程收 worker 结果，
    # 主进程同时跑 text_checks 等）。--update-* 收账命令走串行，避免失败退出时留下
    # 仍在跑的 worker 池。非 --only style 也走串行（doc 需要 metrics_by_rel）。
    overlap = run_style and not any(
        v for k, v in vars(args).items() if k.startswith("update_"))
    pool_thread: threading.Thread | None = None
    collected: list = []
    pool_error: list[BaseException] = []
    if overlap:
        pool, results = start_pool_results(ctx, ready, args.workers)

        def _collect_pool() -> None:
            try:
                collected.extend(results)
            except BaseException as ex:  # noqa: BLE001 —— 主线程据此复抛/报险
                pool_error.append(ex)
            finally:
                pool.shutdown(wait=True, cancel_futures=True)

        pool_thread = threading.Thread(target=_collect_pool, name="checks-pool",
                                       daemon=False)
        pool_thread.start()

    if run_style:
        # 检查框架自身缓存的正反自检（改缓存必须过它；失败 = 缓存可能返回陈旧结果）
        text_warnings.extend(cache_scope_checks())
        text_warnings.extend(text_checks())
        # 重型第三方头 GMF 白名单（§23）：只许包装模块 include；另配规则自检锚点
        text_warnings.extend(gmf_header_whitelist_checks())
        text_warnings.extend(gmf_header_whitelist_scope_checks())
        text_warnings.extend(zero_entt_scope_checks())
        text_warnings.extend(module_structure_scope_checks())
        # import 闭包预算（§24）：逐文件/分区粒度的传递闭包棘轮 + 绝对上限
        if args.update_import_closure_baseline:
            import_closure_scan()
            if not import_closure_readout():
                print("[style-check-ERROR] import 闭包基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            old = sum(load_import_closure_baseline()[0].values())
            merged = {k: v for k, v in IMPORT_CLOSURE_LAST_COUNTS.items() if v > 0}
            path = write_import_closure_baseline(merged)
            print(f"[style-check] import 闭包基线已重写: {len(merged)} 个单元 / 合计 "
                  f"{sum(merged.values())}（旧基线合计 {old}）→ {path}")
        text_warnings.extend(import_closure_checks())
        text_warnings.extend(import_closure_scope_checks())
        # 构建格式与 PCM 预算（§25）：Clang reduced BMI + 单阶段 -fmodule-output；PCM 体积预算
        text_warnings.extend(build_scope_checks())
        text_warnings.extend(build_flags_checks(build, by_file))
        text_warnings.extend(pcm_budget_checks(build))
        # 编辑器 UI 归位：kdx/app 零 ImGui + 裸 ImGui 只能住 editor::imgui / hud::imgui 包装
        text_warnings.extend(app_no_imgui_checks())
        text_warnings.extend(imgui_namespace_checks())
        text_warnings.extend(editor_ui_home_checks())
        text_warnings.extend(forbidden_vulkan_checks())
        # 护栏的护栏：RT 豁免的射程锚（合成输入喂规则本体，秒级）。它红 = 上面那条规则真的坏了，
        # 而"0 警告"当时会被读成"没人偷偷用旧式 API"——理由 → rules_text.rt_exemption_scope_checks。
        text_warnings.extend(rt_exemption_scope_checks())
        # 裸 Vulkan C API 棘轮收账（§19：先扫拿计数 → 重写基线 → 正式跑与新基线比对）
        if args.update_raw_vulkan_baseline:
            raw_vulkan_scan()
            if not raw_vulkan_readout():
                print("[style-check-ERROR] 裸 Vulkan 基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            old_raw = load_raw_vulkan_baseline()[0]
            merged_raw = {k: v for k, v in raw_vulkan_counts().items() if v > 0}
            path = write_raw_vulkan_baseline(merged_raw)
            print(f"[style-check] 裸 Vulkan C API 基线已重写: {sum(old_raw.values())} → "
                  f"{sum(merged_raw.values())} 条 / {len(old_raw)} → "
                  f"{len(merged_raw)} 个文件 → {path}")
        text_warnings.extend(raw_vulkan_resource_checks())
        print(f"[style-check] 裸 Vulkan C API: {raw_vulkan_readout()} / "
              f"命中 {sum(raw_vulkan_counts().values())} 条 / "
              f"基线 {sum(load_raw_vulkan_baseline()[0].values())} 条")
        print(f"[style-check] kdx/app 零 ImGui: {app_no_imgui_readout() or '**本次未执行**（规则没跑到）'}")
        print(f"[style-check] ImGui 命名空间: {imgui_namespace_readout() or '**本次未执行**（规则没跑到）'}")
        print(f"[style-check] 编辑器 UI 归位: {editor_ui_home_readout() or '**本次未执行**（规则没跑到）'}")
        # 护栏的护栏：豁免名单与名单宽度靠合成输入钉住（理由同 RT 豁免锚）
        text_warnings.extend(raw_vulkan_scope_checks())
        text_warnings.extend(slang_load_bitcast_checks())
        # 程序化图案的两条契约（§21）：eval 必须用满三因子、底色禁绝对颜色三元组。
        text_warnings.extend(procedural_pattern_checks())
        text_warnings.extend(meshlet_spec_checks())
        text_warnings.extend(modern_cpp_checks())
        # 确定性 T0：墙钟读取面 = 允许名单（名单外新增一处就红），锚点吃规则本体防静默失效
        text_warnings.extend(wallclock_checks())
        text_warnings.extend(wallclock_scope_checks())
        # 坐标原点减法只在唯一换算模块（债-219 刀C）：名单外一处即红；锚点同上防静默失效
        text_warnings.extend(coordinate_subtraction_checks())
        text_warnings.extend(coordinate_subtraction_scope_checks())
        # 文件 IO 唯一出口（2026-12-29）：散落的 ifstream/ofstream/fopen 只准活在 base/file_io.cppm
        text_warnings.extend(file_io_home_checks())
        text_warnings.extend(file_io_scope_checks())
        # 测试夹具禁手拼 JSON 文档（债-230）：整段 JSON 字面量一律 nlohmann::json 构造
        text_warnings.extend(test_json_literal_checks())
        text_warnings.extend(test_json_literal_scope_checks())
        text_warnings.extend(agents_doc_index_checks())
        text_warnings.extend(agents_index_status_checks())
        # 对话黑话棘轮收账（§16）：先扫一遍拿计数 → 重写基线 → 下面正式跑时与**新**基线比对。
        # 🔴 同样「扫描面没跑起来就拒绝落笔」：把"没数"写进基线 = 之后每次跑都零命中 = 护栏
        # 永久变瞎而"零警告"照旧（同 §1.7 的收账纪律）。
        if args.update_jargon_baseline:
            jargon_counts()
            if not jargon_readout():
                print("[style-check-ERROR] 黑话棘轮基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            old_jargon = load_jargon_baseline()[0]
            merged = {k: v for k, v in jargon_counts().items() if v > 0}
            path = write_jargon_baseline(merged)
            print(f"[style-check] 黑话棘轮基线已重写: {sum(old_jargon.values())} → "
                  f"{sum(merged.values())} 条 / {len(old_jargon)} → {len(merged)} 个键 → {path}")
        text_warnings.extend(jargon_ratchet_checks())
        # 每帧渲染输入的热重载覆盖性（§17，债-175）：漏接 = 扫描要重开进程（实测慢 20 倍）。
        if args.update_hot_reload_baseline:
            n, note = write_hot_reload_baseline()
            if note != "ok":
                print(f"[style-check-ERROR] 热重载基线**未重写**：{note}", file=sys.stderr)
                sys.exit(2)
            print(f"[style-check] 热重载基线已重写: {n} 条 → {HOT_RELOAD_BASELINE_FILE}")
        text_warnings.extend(hot_reload_coverage_checks())
        # 反引号指针棘轮收账（先扫一遍拿计数 → 重写基线 → 下面正式跑时与**新**基线比对，
        # 形态同 --update-tool-baseline：重写必然持平，不会自己喊自己上升）
        if args.update_doc_pointer_baseline:
            doc_pointer_checks()
            # 🔴 扫描面没跑起来就**拒绝落笔**：把"没数"写进基线 = 之后每次跑都零命中 =
            # 护栏永久变瞎而"零警告"照旧（同本规则"失效必须出声"的纪律）。
            if not doc_pointer_readout():
                print("[style-check-ERROR] 反引号指针基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            # 🔴 基线 = **本次命中**，不是"旧基线 ∪ 本次命中"。踩过的坑：并集写法让清零的
            # 文件永远留在基线里（update 只覆盖同名键、不删已清零的键），于是正式跑时
            # 那条"基线仍记 N 条但该文件已清零"的警告**用收账命令本身消不掉** ——
            # 收账命令自己造出一个它要求你去收的账。
            old = load_doc_pointer_baseline()[0]
            merged = {k: v for k, v in doc_pointer_counts().items() if v > 0}
            moved = {k: v for k, v in doc_moved_counts().items() if v > 0}
            tmp = {k: v for k, v in doc_tmp_counts().items() if v > 0}
            sections = {k: v for k, v in doc_section_counts().items() if v > 0}
            path = write_doc_pointer_baseline(merged, moved, tmp, sections)
            print(f"[style-check] 反引号指针基线已重写: 悬空 {sum(old.values())} → "
                  f"{sum(merged.values())} 条 / {len(old)} → {len(merged)} 个文件；"
                  f"搬迁口径 {sum(moved.values())} 条 / {len(moved)} 个文件；"
                  f"/tmp 口径 {sum(tmp.values())} 条 / {len(tmp)} 个文件；"
                  f"小节号 {sum(sections.values())} 条 / {len(sections)} 个文件 → {path}")
        text_warnings.extend(doc_pointer_checks())
        # markdown 表格列数（债-174）：与反引号指针同一种棘轮形态（按文件记存量，只准降）。
        if args.update_md_table_baseline:
            md_table_checks()
            if not md_table_readout():
                print("[style-check-ERROR] 表格列数基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            old_t = load_md_table_baseline()[0]
            merged_t = {k: v for k, v in md_table_counts().items() if v > 0}
            path_t = write_md_table_baseline(merged_t)
            print(f"[style-check] 表格列数基线已重写: {sum(old_t.values())} → "
                  f"{sum(merged_t.values())} 条 / {len(old_t)} → {len(merged_t)} 个文件 → {path_t}")
        text_warnings.extend(md_table_checks())
        text_warnings.extend(judgments_pointer_checks())
        # 已退役配置键的「可执行配方」对账（§1.10）：§1.7 只认路径、不认符号名，删掉的配置键
        # 会以「抄了就能跑的旧配方」形态留在文档里。判定与不判散文的理由 → rules_text 同名函数。
        text_warnings.extend(retired_config_key_checks())
        text_warnings.extend(lib_layering_checks())
        # 层内 zone 方向 + 同层 SCC（docs/引擎分层细化_plan.md §4 阶段 0/1）：
        # 存量基线内不报；新环/新越级/规则失效 error 出声；锚点吃纯函数防静默失效
        text_warnings.extend(layer_zone_checks())
        text_warnings.extend(layer_scc_checks())
        text_warnings.extend(zone_scope_checks())
        # 渲染闭包（物理模块化 §3 第一行）：与分层同组、同一个归属解析（rules_layers 文件头）
        text_warnings.extend(render_closure_checks())
        # 音频闭包（docs/音频系统_plan.md §2 不变量 1）：kdxgfx/kdxframe/kdxgame 闭包零 audio*
        text_warnings.extend(audio_closure_checks())
        # 音频链接面（同 §2 不变量 2）：kdx 可执行目标不链后端/假插件/miniaudio
        text_warnings.extend(audio_link_surface_checks())
        # 子系统边界（主路径只经 main:subsystems 通用挂点，不直连 CellMap 实现/类型）
        text_warnings.extend(subsystem_boundary_checks())
        # 图编译器边界（docs/引擎分层细化_plan.md §3.6 硬验收）：非编译器模块 import
        # 编译器实现模块必须红；合成夹具自检证明规则会红也会绿
        text_warnings.extend(graph_compiler_boundary_checks())
        text_warnings.extend(graph_compiler_boundary_scope_checks())
        text_warnings.extend(reflection_contract_checks())
        # 数学视图 mathOps 清单对账（阶段 1 第 5 小步，docs/数学视图_规范.md；§28）：
        # schema ↔ JSON 逐字段 + 源码锚唯一性，规则自检锚点在函数开头跑
        text_warnings.extend(math_ops_manifest_checks())
        # 固定梯度 manifest 对账（docs/FSR纳入自身_规范.md §3.4；§29）：
        # manifest ↔ 生成 md ↔ 规范 §3.4 指针/无手工表 + shader 源码锚
        text_warnings.extend(upscale_grad_manifest_checks())
        # MathRecipe 目录对账（阶段 3 P3，docs/数学视图_规范.md 阶段 3；§30）：
        # recipe ↔ math_ops.json ↔ manifest 行 ↔ 视图目录 ↔ 参数注册表 + 边界适配器锚
        text_warnings.extend(math_recipe_checks())
        # ECS 规范护栏（债-14）：规范 2 调度器禁令 + 规范 5 组件纯度/定义位 + 规范 3 全局可变状态
        text_warnings.extend(ecs_scheduler_ban_checks())
        text_warnings.extend(ecs_component_purity_checks())
        text_warnings.extend(ecs_component_home_checks())
        if args.update_ecs_global_baseline:
            ecs_global_state_checks()  # 先跑一遍拿计数
            if not ecs_global_readout():
                print("[style-check-ERROR] ECS 全局可变状态基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            merged = {k: v for k, v in ecs_global_baseline_counts().items() if v > 0}
            path = write_ecs_global_baseline(merged)
            print(f"[style-check] ECS 全局可变状态基线已重写: {sum(merged.values())} 条 / "
                  f"{len(merged)} 个文件 → {path}")
        text_warnings.extend(ecs_global_state_checks())
        # 分层测试覆盖（债-15）：**只出数不裁决**，本行只可能因「扫描面为空 / 清单解析不到」
        # 报 error。全表在 `just coverage`，不在这里印（每次构建印一张没人裁决的表 = 噪声）。
        text_warnings.extend(coverage_checks())
        # RPC 能力单源对账（债-125 换血）：schema ↔ .cppm ↔ .json 三方逐条 + 手写路由字面量。
        text_warnings.extend(rpc_schema_checks())
        # Lua 角色头/路径归属/import/纯数据档越权（docs/Lua角色与资产路径治理_规范.md）。
        text_warnings.extend(lua_role_checks())
        # 资产/脚本引用闭合 + 债-161 纯棘轮投影（M4）：先跑一遍拿实际存量，再按需收账。
        if args.update_lua_closure_baseline:
            lua_closure_checks()
            if not lua_closure_readout():
                print("[style-check-ERROR] Lua 资产闭合基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            path = write_lua_closure_baseline()
            print(f"[style-check] Lua 资产闭合基线已重写: "
                  f"{lua_closure_readout()} → {path}")
        text_warnings.extend(lua_closure_checks())
        text_warnings.extend(lua_role_scope_checks())
        # 渲染图 Lua 词表对账（债-122 另一半）：枚举加了档、词表没挂号 = 配置面写不出来。
        text_warnings.extend(rg_enum_vocab_checks())
        # 图事实谓词「无问者即红」（债-129 S1a）：查询面建了没人用 = isSchedulable 第二。
        text_warnings.extend(graph_fact_predicate_checks())
        # 生产装饰器「禁止新增」（长程计划 §4 P2-c 护栏换轨）：又一枚直接改真实 desc 的
        # `decorate*Pass` = 第二条生产改图路径；allowlist 只收「在案例外」的入口，且随退场同批缩表。
        text_warnings.extend(production_decorator_checks())
        # 生成物聚合初始化棘轮收账（债-118）：先扫一遍拿计数 → 重写基线 → 下面正式跑时与
        # **新**基线比对（形态同 R-EC4：重写必然持平，不会自己喊自己上升）。
        if args.update_generated_init_baseline:
            generated_init_checks()
            # 🔴 扫描面没跑起来就**拒绝落笔**：把"没数"写进基线 = 之后每次跑都零命中 =
            # 护栏永久变瞎而"零警告"照旧（同本规则"失效必须出声"的纪律）。
            if not generated_init_readout():
                print("[style-check-ERROR] 生成物聚合初始化基线**未重写**：本次扫描面未运行"
                      "（覆盖面读数为空）——先修规则，别把「没数」写进基线", file=sys.stderr)
                sys.exit(2)
            # 🔴 基线 = **本次命中**，不是"旧基线 ∪ 本次命中"（并集写法会让清零的文件永远
            # 留在基线里 = 收账命令自己造出一个它要求你去收的账，见 main.py 反引号那段的教训）。
            merged = {k: v for k, v in generated_init_counts().items() if v > 0}
            path = write_generated_init_baseline(merged)
            print(f"[style-check] 生成物聚合初始化基线已重写: {sum(merged.values())} 条 / "
                  f"{len(merged)} 个文件 → {path}")
        # 生成物聚合初始化护栏（债-118）：位置初始化 = 改字段名/换序都不红，生成物单源白单。
        text_warnings.extend(generated_init_checks())
        # imgqa selftest 对账（债-123）：断言三口径相等 + testXxx 声明/定义/调用三方集合相等。
        # 定义了没被 cmdSelftest 路由 = 整条测试静默不跑而 selftest 仍「0 条失败」——只有本条抓。
        text_warnings.extend(imgqa_selftest_checks())

    if pool_thread is not None:
        pool_thread.join()
        if pool_error and not isinstance(pool_error[0], BrokenProcessPool):
            raise pool_error[0]
        consume_metrics(collected)
        if pool_error:
            report_broken_pool()
    else:
        consume_metrics(_pool_results(ctx, ready, args.workers))
    # 保持与旧串行版本一致的警告顺序（libclang 指标在前，纯文本规则在后）。
    warnings.extend(text_warnings)

    # 工具侧基线（只准降不准升）：--update-tool-baseline 先重写再比对（必然持平）。
    # 未解析的 TU 不参与比对，其基线条数原样保留（否则 clean 后一跑就把基线清零）。
    baseline_warnings: list[Warning] = []
    tool_report = None
    if run_style and tool_total:
        if args.update_tool_baseline:
            merged = {k: v for k, v in load_baseline().items()
                      if os.path.exists(os.path.join(ROOT, k))}
            merged.update(tool_counts)
            path = write_baseline(merged)
            print(f"[style-check] 工具侧基线已重写: {sum(merged.values())} 条 / "
                  f"{len(merged)} 个文件 → {os.path.relpath(path, ROOT)}")
        tool_report = compare_baseline(tool_counts, load_baseline(),
                                       unparsed=tool_total - len(tool_counts))
        baseline_warnings = tool_report.warnings

    doc_warnings: list[Warning] = []
    doc_checked = doc_unverified = doc_skipped = 0
    if run_doc:
        # 工具单元不吃 doc 规则（imgqa 注释是散文式，265 条 d2/d4/d6 噪声）——
        # 声明名表与求值两处都要排除，否则工具单元会混进 iface_names 与计数。
        doc_rels = [r for r in metrics_by_rel if r not in tool_rels]
        # 第一遍：接口单元声明名表（impl 定义处跨查豁免用）
        iface_names = {}
        for rel in doc_rels:
            if not rel.endswith("_impl.cppm"):
                iface_names[rel] = interface_declared_names(metrics_by_rel[rel])
        for rel in sorted(doc_rels):
            src = read_text(Path(ROOT) / rel)
            if src is None:
                continue
            lines = src.splitlines()
            skip = None
            if rel.endswith("_impl.cppm"):
                base = rel[: -len("_impl.cppm")] + ".cppm"
                skip = iface_names.get(base)
            w, c, u, s = rule_doxygen(rel, metrics_by_rel[rel], lines,
                                      max_gap=args.max_gap, skip_names=skip)
            doc_warnings.extend(w)
            doc_checked += c
            doc_unverified += u
            doc_skipped += s

    def emit(ws: list[Warning], tag: str) -> None:
        """按 (rel,line) 稳定序打印警告；error 级红粗体辣眼高亮（强制 ANSI，ninja
        捕获输出也可见；仍不阻断构建）。"""
        for w in sorted(ws, key=lambda x: (x.rel, x.line)):
            loc = f"{w.rel}:{w.line}" if w.line else w.rel
            if w.severity == "error":
                print(f"\033[1;31m[{tag}-ERROR] {loc}: {w.msg}\033[0m")
            else:
                print(f"[{tag}] {loc}: {w.msg}")

    style_warnings = warnings if run_style else []
    if run_style:
        emit(style_warnings, "style-check")
        emit(tool_warnings + baseline_warnings, "style-check")
    for rel, err in errors + tool_errors:
        print(f"[checks] {rel}: 检查失败（跳过）: {err}")
    if run_doc:
        for w in sorted(doc_warnings, key=lambda x: (x.rel, x.line)):
            print(f"[doc-check] {w.rel}:{w.line}: {w.msg}")
    if args.verbose and run_style:
        print("[style-check] 认知复杂度 top 6:")
        for cog, rel, line, name in sorted(cog_top, reverse=True)[:6]:
            print(f"[style-check]   {cog:3d}  {rel}:{line}  {name}")
    if run_style:
        n_err = sum(1 for w in style_warnings if w.severity == "error")
        skipped_note = f"、产物未就绪跳过 {kdx_notready}" if kdx_notready else ""
        err_note = f"（其中 ERROR {n_err}）" if n_err else ""
        print(f"[style-check] 汇总: {len(style_warnings)} 警告{err_note} / {kdx_total} 个 .cppm"
              f"（缓存命中 {hits}、解析 {parsed}、失败 {len(errors)}{skipped_note}）")
        print("[style-check] GMF 重型头白名单: "
              + (gmf_header_whitelist_readout()
                 if gmf_header_whitelist_readout() else "**本次未执行**（规则没跑到）"))
        print("[style-check] import 闭包预算: "
              + (import_closure_readout()
                 if import_closure_readout() else "**本次未执行**（规则没跑到）"))
        print("[style-check] 构建格式对账: "
              + (build_flags_readout()
                 if build_flags_readout() else "**本次未执行**（规则没跑到）"))
        print("[style-check] PCM 体积预算: "
              + (pcm_budget_readout()
                 if pcm_budget_readout() else "**本次未执行**（规则没跑到）"))
        # 反射三方对账的覆盖面读数（rules_reflection）：一条「什么都没找到」的规则与一条
        # 「扫错了目录」的规则输出必须不同，所以读数每次构建都印，不藏进 --verbose。
        readout = scan_readout()
        print("[style-check] 反射三方对账: "
              + (readout if readout else "**本次未执行**（规则没跑到）"))
        # 数学视图 mathOps 清单的读数（§28）：台账条数 / 源码锚命中 / 字段对账条数一起印
        # ——「清单一致」与「根本没扫到 ops」必须一眼可分（同上一行的读数纪律）。
        math_readout = math_ops_readout()
        print("[style-check] mathOps 清单: "
              + (math_readout if math_readout else "**本次未执行**（规则没跑到）"))
        # 固定梯度 manifest 的读数（§29）：行数 / 源码锚命中 / 视图行数一起印
        grad_readout = upscale_grad_readout()
        print("[style-check] 固定梯度 manifest: "
              + (grad_readout if grad_readout else "**本次未执行**（规则没跑到）"))
        recipe_readout = math_recipe_readout()
        print("[style-check] MathRecipe 对账: "
              + (recipe_readout if recipe_readout else "**本次未执行**（规则没跑到）"))
        bp_readout = doc_pointer_readout()
        print("[style-check] 反引号指针对账: "
              + (bp_readout if bp_readout else "**本次未执行**（规则没跑到）"))
        mt_readout = md_table_readout()
        print("[style-check] 表格列数对账: "
              + (mt_readout if mt_readout else "**本次未执行**（规则没跑到）"))
        # 退役配置键配方的读数（§1.10）：「命中 0」与「扫了 0 个文件 / 0 个围栏」必须一眼可分
        rk_readout = retired_config_key_readout()
        print("[style-check] 退役键配方对账: "
              + (rk_readout if rk_readout else "**本次未执行**（规则没跑到）"))
        # 覆盖量具的读数（债-15）：一行，不是全表。留这一行的理由 = 这工具若静默烂掉，
        # 下一次需要它的人拿到的是一张假表；有读数才有「它今天跑了、覆盖面多大」的凭据。
        cov_readout = coverage_readout()
        print("[style-check] 分层测试覆盖: "
              + (cov_readout if cov_readout else "**本次未执行**（规则没跑到）")
              + "（全表 just coverage）")
        # 渲染闭包的读数（物理模块化 §3 第一行）：起点数与越界边数必须一起印——
        # 「闭包干净」与「压根没找到渲染模块所以当 0 条」是两种完全不同的状态。
        rc_readout = render_closure_readout()
        print("[style-check] 渲染闭包对账: "
              + (rc_readout if rc_readout else "**本次未执行**（规则没跑到）"))
        zone_readout = layer_zones_readout()
        print("[style-check] 层内 zone/SCC 对账: "
              + (zone_readout if zone_readout else "**本次未执行**（规则没跑到）"))
        ac_readout = audio_closure_readout()
        print("[style-check] 音频闭包对账: "
              + (ac_readout if ac_readout else "**本次未执行**（规则没跑到）"))
        sb_readout = subsystem_boundary_readout()
        print("[style-check] 子系统边界对账: "
              + (sb_readout if sb_readout else "**本次未执行**（规则没跑到）"))
        gc_readout = graph_compiler_boundary_readout()
        print("[style-check] 图编译器边界对账: "
              + (gc_readout if gc_readout else "**本次未执行**（规则没跑到）"))
        # ECS 规范护栏的读数（债-14）：同覆盖量具的纪律——有读数才有「它今天跑了、
        # 覆盖面多大」的凭据（判据与盲区 → docs/风格检查规则.md §9）。
        # 🔴 收账守卫只看 R-EC4 自己的读数（ecs_global_readout），混不得（见 rules_ecs 注释）。
        ecs_rules = ecs_rules_readout()
        ecs_global = ecs_global_readout()
        print("[style-check] ECS 规范护栏: "
              + (f"{ecs_rules} / " if ecs_rules else "")
              + (ecs_global if ecs_global else "**本次未执行**（规则没跑到）"))
        # RPC 能力单源对账的读数（债-125 换血）：三方条数 + 扫描面每次构建都印——「一致」这个
        # 判据只有在「确实数到了 N 条」时才成立，没数与数出 0 条必须区分（同反射对账的读数纪律）。
        rpc_readout = rpc_schema_readout()
        print("[style-check] RPC 能力单源对账: "
              + (rpc_readout if rpc_readout else "**本次未执行**（规则没跑到）"))
        lua_read = lua_readout()
        print("[style-check] Lua 角色与路径归属: "
              + (lua_read if lua_read else "**本次未执行**（规则没跑到）"))
        lua_closure_read = lua_closure_readout()
        print("[style-check] Lua 资产闭合与债-161 投影: "
              + (lua_closure_read if lua_closure_read else "**本次未执行**（规则没跑到）"))
        # 渲染图词表对账的读数（债-122）：五张表逐张「覆盖/总数」，没数与数出全过必须区分。
        vocab_readout = rg_enum_vocab_readout()
        print("[style-check] 渲染图词表对账: "
              + (vocab_readout if vocab_readout else "**本次未执行**（规则没跑到）"))
        # 图事实谓词对账的读数（债-129 S1a）：条数 + 问者分布每次构建都印——「每条都有人问」
        # 这个判据只有在「确实数到了 N 条谓词」时才成立（同 §7 / §10 的读数纪律）。
        gfp_readout = graph_fact_predicate_readout()
        print("[style-check] 图事实谓词对账: "
              + (gfp_readout if gfp_readout else "**本次未执行**（规则没跑到）"))
        # 生产装饰器对账的读数（长程计划 §4 P2-c 护栏换轨）：「扫描面命中 N 条 / allowlist 命中 M 条」
        # 是分母——只报「未登记 0 条」而扫描面掉到 0 会被读成干净，所以四个数一起印（同 §14 的读数纪律）。
        decorator_readout = production_decorator_readout()
        print("[style-check] 生产装饰器对账: "
              + (decorator_readout if decorator_readout else "**本次未执行**（规则没跑到）"))
        # 生成物聚合初始化的读数（债-118）：名单条数 + 命中数 + 位置初始化数 + 基线——
        # 「没有位置初始化」与「名单解析出 0 个类型所以什么都没对」必须一眼可分。
        wc_readout = wallclock_readout()
        print("[style-check] 墙钟读取面: "
              + (wc_readout if wc_readout else "**本次未执行**（规则没跑到）"))
        cs_readout = coordinate_subtraction_readout()
        print("[style-check] 坐标减法守卫: "
              + (cs_readout if cs_readout else "**本次未执行**（规则没跑到）"))
        fio_readout = file_io_readout()
        print("[style-check] 文件 IO 出口守卫: "
              + (fio_readout if fio_readout else "**本次未执行**（规则没跑到）"))
        json_readout = test_json_literal_readout()
        print("[style-check] 测试夹具禁手拼 JSON: "
              + (json_readout if json_readout else "**本次未执行**（规则没跑到）"))
        gen_readout = generated_init_readout()
        print("[style-check] 生成物聚合初始化: "
              + (gen_readout if gen_readout else "**本次未执行**（规则没跑到）"))
        # imgqa selftest 对账的读数（债-123）：三口径三个数 + 三方三个数——「断言一条没丢」
        # 与「口径标记没了所以什么都没数」必须一眼可分（同 §7 / §10–§12 的读数纪律）。
        selftest_readout = imgqa_selftest_readout()
        print("[style-check] imgqa selftest 对账: "
              + (selftest_readout if selftest_readout else "**本次未执行**（规则没跑到）"))
        cache_readout = cache_scope_readout()
        print("[style-check] 检查框架缓存自检: "
              + (cache_readout if cache_readout else "**本次未执行**（规则没跑到）"))
        # 程序化图案契约的读数（§21）：解析到的图案数与三元组数一起印——「零警告」既可能是
        # 都守约，也可能是正则没扫到东西；这两个数让两种状态一眼可分。
        pp_readout = procedural_pattern_readout()
        print("[style-check] 程序化图案契约: "
              + (pp_readout if pp_readout else "**本次未执行**（规则没跑到）"))
        # 对话黑话棘轮的读数（§16）：覆盖面 + 棘轮词数 + 基线存量。「0 警告」既可能是"没人再
        # 新增黑话"也可能是"表解析出 0 条所以没词可数"——两个数一起印，一眼可分（同 §10–§13）。
        print("[style-check] 每帧热重载覆盖: "
              + (" / ".join(f"{k} {v}" for k, v in SCAN_HOT_RELOAD.items())
                 if SCAN_HOT_RELOAD else "**本次未执行**（规则没跑到）"))
        jargon_note = jargon_readout()
        print("[style-check] 对话黑话棘轮: "
              + (f"{jargon_note} / 基线存量 {sum(load_jargon_baseline()[0].values())} 条"
                 if jargon_note else "**本次未执行**（规则没跑到）"))
        if kdx_notready:
            print("[style-check] 提示: 跳过 = modmap/BMI 构建产物缺失（clean 后首次构建属正常，"
                  "与编译并行时尚未生成）；本次仅跑纯文本规则，编译完成后重跑即全量生效")
        if tool_total and tool_report:
            # 工具侧单列一行：kdx 侧「0 警告」是既有性质，不被工具侧存量污染
            cur, allowed = tool_report.current, tool_report.allowed
            compared, unparsed = tool_report.compared, tool_report.unparsed
            n_tool_err = sum(1 for w in tool_warnings + baseline_warnings
                             if w.severity == "error")
            err_note_tool = f"（其中 ERROR {n_tool_err}）" if n_tool_err else ""
            if compared == 0:
                # 一个都没解析成（imgqa 从未构建 → modmap 缺失）：绝不许读成
                # 「基线 0，持平」——没数不是零，那是假绿的镜像
                state = f"未比对：{unparsed} 个 TU 未解析"
            else:
                delta = cur - allowed
                trend = ("持平" if delta == 0 else
                         f"上升 {delta}" if delta > 0 else f"可下调 {-delta}")
                state = (f"基线 {allowed}，{trend}"
                         + (f"，未解析 {unparsed}（未比对）" if unparsed else ""))
            label = "、".join(p.rstrip("/") for p in TOOL_UNIT_PREFIXES)
            print(f"[style-check] 工具侧（{label}）: "
                  f"{len(tool_warnings)} 警告{err_note_tool} / {tool_total} 个 TU"
                  f"（{state}）")
            if unparsed:
                print("[style-check] 工具侧提示: 未解析 = imgqa 的 .modmap 尚未生成"
                      "（编译命令里没有 -fmodule-file，但 bmi_ready 要 @response 文件在）"
                      "——跑 just build-tools 后即生效")
    if run_doc:
        print(f"[doc-check] 汇总: {len(doc_warnings)} 警告 / {doc_checked} 声明已检查"
              f"（{doc_unverified} 行号未验证、{doc_skipped} 接口已声明跳过），"
              f"{kdx_total} 个 .cppm")
    # --strict 的计数面（**棘轮**，不是"全部警告"）：`just checks --strict` 0 警告是本项目
    # 历次批次的验收仪式（phase10b/11 多处以此收账）。工具侧一次性纳入时存量 74 条，
    # 若把它计入，这条仪式从此永久红，往后每条验收都得解释例外——仪式作废比没有仪式更贵。
    # 故：工具侧**存量**由基线豁免（照常打印，只是不夺非零码），**基线上升/未登记**
    # （error 级）照样让 --strict 变红——棘轮只挡倒退，不挡历史。
    # 「可下调」（warning 级）不计数：降了是好事，非零码会惩罚正确的行为。
    strict_warns = (style_warnings if run_style else []) + (doc_warnings if run_doc else [])
    if run_style:
        strict_warns += [w for w in baseline_warnings if w.severity == "error"]
    sys.exit(1 if (args.strict and (strict_warns or errors or tool_errors)) else 0)


if __name__ == "__main__":
    main()
