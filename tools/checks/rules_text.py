"""纯文本样式规则：模块结构解析 + 分层/模块优先 + modern C++ + 旧式 Vulkan API 名单
（主进程直读源码，不走 libclang）。

- text_checks：A3 分层零 entt + 点名禁止 import 边 + 模块优先（kdx/ 禁 .h/.hpp/.hh、
  .cpp 白名单、禁内部头 #include "）+ GMF STL 白名单 + 模块结构四条
- modern_cpp_checks / forbidden_vulkan_checks /
  agents_doc_index_checks / agents_index_status_checks / doc_pointer_checks：见各自
  docstring 与 docs/风格检查规则.md §1–§2
"""

import json
import re
from functools import lru_cache
from pathlib import Path
from typing import NamedTuple

from config import (ALLOWED_CPP, AGENTS_DOC_INDEX_SECTION, AGENTS_FILE,
                    AGENTS_INDEX_STATUS_WORDS, APP_IMGUI_MSG, APP_IMGUI_SCAN_DIR,
                    C_ABI_BRIDGE_HEADERS,
                    COORDINATE_ORIGIN_BASE_NAMES, COORDINATE_ORIGIN_FIELD_SUFFIXES,
                    COORDINATE_SUBTRACTION_ALLOWED_FILES,
                    FILE_IO_ALLOWED_FILES, FILE_IO_DOC_ANCHOR, FILE_IO_MSG,
                    FILE_IO_SCAN_DIRS,
                    TEST_JSON_DOC_ANCHOR, TEST_JSON_MSG, TEST_JSON_SCAN_DIR,
                    COORDINATE_SUBTRACTION_DOC_ANCHOR, COORDINATE_SUBTRACTION_MSG,
                    DOC_POINTER_BARE_EXTS, DOC_POINTER_BASELINE_COMMENT,
                    DOC_POINTER_BASELINE_FILE, DOC_POINTER_EXAMPLE_FILES,
                    DOC_POINTER_IMGQA_CLI_TABLE, DOC_POINTER_JUSTFILE,
                    DOC_POINTER_MOVED_KEY,
                    DOC_POINTER_SECTION_KEY,
                    DOC_POINTER_TMP_KEY,
                    DOC_POINTER_PATH_EXTS, DOC_POINTER_PATH_ROOTS,
                    DOC_POINTER_REF_ROOTS, DOC_POINTER_UPDATE_CMD,
                    EXCLUDE_FILES,
                    EXPORT_NAMESPACE_EXEMPT, FORBIDDEN_EDGES,
                    FORBIDDEN_VULKAN_APIS, FORBIDDEN_VULKAN_MSG, JUDGMENTS_TABLE_GLOBS,
                    GMF_HEAVY_THIRD_PARTY_DOC_ANCHOR,
                    GMF_HEAVY_THIRD_PARTY_PREFIXES,
                    GMF_HEAVY_THIRD_PARTY_SCAN_DIRS, GMF_WRAPPER_ALLOWLIST,
                    RT_BOUND_TOKENS, RT_PIPELINE_MARKER,
                    GENERATED_INIT_BASELINE_COMMENT, GENERATED_INIT_BASELINE_FILE,
                    HOT_RELOAD_BASELINE_COMMENT, HOT_RELOAD_BASELINE_FILE,
                    HOT_RELOAD_CTX_FILE, HOT_RELOAD_CTX_STRUCT,
                    HOT_RELOAD_FRAME_FILES, HOT_RELOAD_PARAM_MIRROR_FILE,
                    HOT_RELOAD_UPDATE_CMD,
                    HOT_RELOAD_WATCH_KEY, HOT_RELOAD_WIRING_FILE,
                    GENERATED_INIT_SCAN_DIRS, GENERATED_INIT_UPDATE_CMD,
                    GENERATED_CONTRACT_SOURCES, GENERATED_STRUCT_RE,
                    GENERATED_TRUTH_DIR,
                    GRAPH_FACT_PREDICATE_RE, GRAPH_FACT_PREDICATE_SOURCE_FILE,
                    GRAPH_FACT_PROVIDER_FILES,
                    IMGQA_SELFTEST_CALL_RE, IMGQA_SELFTEST_CHK_TOKEN,
                    IMGQA_SELFTEST_DECL_COUNT_RE, IMGQA_SELFTEST_EXPECT_RE,
                    IMGQA_SELFTEST_HEADER, IMGQA_SELFTEST_ROUTINE,
                    IMGQA_SELFTEST_ROUTINE_CALL_RE, IMGQA_SELFTEST_ROUTINES,
                    IMGQA_SELFTEST_TEST_RE, IMGQA_SELFTEST_TU_GLOB,
                    JARGON_BASELINE_COMMENT, JARGON_BASELINE_FILE,
                    JARGON_DISPOSITIONS, JARGON_DISPOSITION_REPLACE,
                    JARGON_GLOSSARY_FILE, JARGON_SCAN_DIRS, JARGON_SCAN_EXCLUDE,
                    JARGON_SCAN_FILES, JARGON_SCAN_SUFFIXES, JARGON_TABLE_HEAD,
                    JARGON_UPDATE_CMD,
                    MODERN_BANNED,
                    NEW_DELETE_EXEMPT,
                    PROCEDURAL_COLOR_MAX, PROCEDURAL_COLOR_MIN,
                    PROCEDURAL_COLOR_WEIGHT_CALLS, PROCEDURAL_PATTERN_FACTOR_EXEMPT,
                    PROCEDURAL_PATTERN_FACTORS, PROCEDURAL_PATTERNS_FILE,
                    PRODUCTION_DECORATOR_ALLOWLIST, PRODUCTION_DECORATOR_RE,
                    PRODUCTION_DECORATOR_SCAN_DIRS,
                    RAW_VULKAN_BASELINE_COMMENT, RAW_VULKAN_BASELINE_FILE,
                    RAW_VULKAN_MSG, RAW_VULKAN_RESOURCE_APIS,
                    RAW_VULKAN_UPDATE_CMD, VAM_WRAPPER_FILES,
                     WALLCLOCK_ALLOWED_FILES, WALLCLOCK_DOC_ANCHOR,
                     WALLCLOCK_MSG, WALLCLOCK_TOKENS,
                    RETIRED_CONFIG_KEYS, RETIRED_DOC_NAMES,
                    RETIRED_KEY_CMD_PREFIXES, RETIRED_KEY_COMMENT_PREFIXES,
                    RETIRED_KEY_EXAMPLE_FILES, RETIRED_KEY_EXCLUDE_DIRS,
                    RETIRED_KEY_EXPLAIN_WORDS, RETIRED_KEY_EXEC_HINTS, ROOT,
                    RG_ENUM_VOCAB_ENUMS, RG_ENUM_VOCAB_SOURCE_FILE,
                    RG_ENUM_VOCAB_TABLE_FILE,
                    STL_GMF_EXCEPTIONS,
                    STL_HEADERS, SPLIT_INTERFACE_MODULES, USING_NAMESPACE_EXEMPT,
                    VULKAN_HPP_INCLUDE_FILES, ZERO_ENTT_MODULES)
from fs import (docs_markdown_files, doc_pointer_files, kdx_cppm_files,
                kdx_tree_files, project_cppm_files, read_text, rel_posix)
from models import Warning

MODULE_LINE_RE = re.compile(r"^\s*(?:export\s+)?module\s*([\w:]+)?\s*;")
# export import 也是真依赖边（与 import 同一条闭包/分层语义）；2026-12-28 起由
# parse_module_file 统一收录，避免旧规则只认行首 import 而把 export import 读成零边。
IMPORT_RE = re.compile(r"^\s*(?:export\s+)?import\s+([\w:]+)\s*;")
# 两组定界符各自闭合（不能用 \1 反引用：< 的闭合符是 >）
INCLUDE_RE = re.compile(r"^\s*#include\s*(?:<([^>]+)>|\"([^\"]+)\")")


class ModuleScan(NamedTuple):
    """parse_module_file 结果（GMF include / 声明后 include / partition 判定）。"""

    name: str | None
    imps: dict[str, int]
    gmf_incs: list[tuple[str, int, str]]
    post_incs: list[tuple[str, int, str]]
    module_line: int | None
    is_partition: bool


@lru_cache(maxsize=4096)
def parse_module_file(src: str) -> ModuleScan:
    """按行状态机解析：GMF = 裸 module; 之后、具名模块声明之前。

    post_incs = 具名模块声明之后的 #include（违规盲区，module_structure 消费）；
    is_partition = `module X:part;`（非 export module 主接口）。
    imps 收录 `import X;` 与 `export import X;` 两种写法（同上方 IMPORT_RE 注释）。
    ⚠ 返回值进进程内 LRU 缓存，**调用方只读**（需要改就自己浅拷贝 dict/list）。
    """
    name: str | None = None
    imps: dict[str, int] = {}
    gmf_incs: list[tuple[str, int, str]] = []
    post_incs: list[tuple[str, int, str]] = []
    in_gmf = named = is_partition = False
    module_line: int | None = None
    for i, ln in enumerate(src.splitlines(), 1):
        m = MODULE_LINE_RE.match(ln)
        if m:
            if m.group(1) is None:
                in_gmf = True
            else:
                name = m.group(1)
                in_gmf = False
                named = True
                module_line = i
                # 分区实现 = 裸 `module X:part;`；主接口 = `export module X[...]`
                is_partition = (":" in name) and not ln.lstrip().startswith("export")
            continue
        m = INCLUDE_RE.match(ln)
        if m and (in_gmf or (named and name is not None)):
            path = m.group(1) if m.group(1) is not None else m.group(2)
            delim = "<" if m.group(1) is not None else '"'
            if in_gmf:
                gmf_incs.append((path, i, delim))
            elif named:
                post_incs.append((path, i, delim))
        m = IMPORT_RE.match(ln)
        if m and m.group(1) not in imps:
            imps[m.group(1)] = i
    return ModuleScan(name, imps, gmf_incs, post_incs, module_line, is_partition)


def is_internal_header(rel: str, inc: str) -> bool:
    """引号 include 能否解析到仓库内文件 = 内部头（模块优先违规）。

    外部 SDK 头（如 Aftermath GFSDK_*.h，include 目录在仓库外）解析不到 → 不误报
    （引号 include 本身不违规，违规的是"内部头文件存在"——模块间只走 import）。
    """
    root = Path(ROOT).resolve()
    base = (Path(ROOT) / rel).parent
    for cand in (base / inc, Path(ROOT) / inc):
        p = cand.resolve()
        if p.is_file() and p.is_relative_to(root):
            # C ABI 边界头（kdx_basisu_bridge 那份）不是"模块间的内部头"：它跨的是**编译标准**
            # 的边界（C++17 库 ↔ C++23 模块），import 表达不了这件事。逐文件名精确匹配，
            # 理由 → config.C_ABI_BRIDGE_HEADERS。
            if p.name in C_ABI_BRIDGE_HEADERS:
                return False
            return True
    return False


def _scan_zero_entt(files: dict[str, str]) -> list[Warning]:
    """A3 底层零 entt + 点名禁止 import 边（规则本体；吃 {相对路径: 源码}，剥注释后判）。

    entt 有两条暴露路径：GMF `#include <entt/...>` 与包装模块 `import kdxentt;`（旧
    `import ecs;` 一并保留）——三条都要拦，否则迁移包装模块后旧护栏留盲区。
    """
    warnings: list[Warning] = []
    for rel, src in sorted(files.items()):
        scan = parse_module_file(strip_comments(src))
        name = scan.name
        if name is None:
            continue
        imps, gmf_incs = scan.imps, scan.gmf_incs
        base = name.split(":", 1)[0]
        if base in ZERO_ENTT_MODULES:
            if "ecs" in imps:
                warnings.append(Warning(rel, imps["ecs"],
                    f"模块 '{name}' import ecs——底层渲染层不得依赖 ECS"
                    f"（entity/component/system 归场景层，分层判据见 kdx/CMakeLists.txt 六份清单）",
                    "error"))
            if "kdxentt" in imps:
                warnings.append(Warning(rel, imps["kdxentt"],
                    f"模块 '{name}' import kdxentt——底层渲染层零 entt（包装模块也不行）；"
                    f"需要 entt 的模块归场景层/上层（分层判据见 kdx/CMakeLists.txt 六份清单）",
                    "error"))
            for inc, i, _ in gmf_incs:
                if inc.startswith("entt/"):
                    warnings.append(Warning(rel, i,
                        f"模块 '{name}' GMF #include <{inc}>"
                        f"——底层渲染层零 entt（分层判据见 kdx/CMakeLists.txt 六份清单）",
                        "error"))
        for target in sorted(FORBIDDEN_EDGES.get(base, ())):
            if target in imps:
                warnings.append(Warning(rel, imps[target],
                    f"模块 '{name}' import '{target}'——禁止依赖边"
                    f"（见 AGENTS.md 构造依赖图原则）", "error"))
    return warnings


def text_checks() -> list[Warning]:
    """A3 分层依赖 + B1 模块优先 + B2 GMF STL 白名单 + 模块结构四条。"""
    warnings: list[Warning] = []
    raw_files: dict[str, str] = {}
    for rel in kdx_cppm_files():
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        raw_files[rel] = src
        scan = parse_module_file(src)
        if scan.name is None:
            continue
        name, imps, gmf_incs = scan.name, scan.imps, scan.gmf_incs
        # B1 内部头 + B2 GMF STL 白名单（一趟扫 gmf_incs）
        for inc, i, delim in gmf_incs:
            if delim == '"' and is_internal_header(rel, inc):
                warnings.append(Warning(rel, i,
                    f'GMF #include "{inc}"——模块优先：模块间依赖只走 import，'
                    f"内部头文件不应存在"))
            elif (delim == "<" and "/" not in inc
                  and inc in STL_HEADERS and inc not in STL_GMF_EXCEPTIONS):
                warnings.append(Warning(rel, i,
                    f"GMF #include <{inc}>——STL 走 import kdxstd"
                    f"（例外仅 ranges/filesystem/chrono；kdxstd 缺名则补入 kdxstd.cppm）"))
        # 模块结构：GMF 外 include + partition 四条（见 docs/风格检查规则.md §1）
        warnings.extend(_module_structure_checks(
            rel, name, imps, scan.post_incs, scan.module_line, scan.is_partition, src))
    # A3：底层零 entt + 点名禁止边
    warnings.extend(_scan_zero_entt(raw_files))
    # B1：kdx/ 下 .h/.hpp/.hh/.cpp 文件
    for rel in kdx_tree_files(".h", ".hpp", ".hh", ".cpp"):
        fn = Path(rel).name
        if fn in C_ABI_BRIDGE_HEADERS:
            continue  # C ABI 边界头（跨 C++ 标准边界的第三方 glue），理由 → config 该常量处
        if fn.endswith((".h", ".hpp", ".hh")):
            warnings.append(Warning(rel, 0,
                "头文件——模块优先：所有新代码必须 C++20 modules (.cppm)"))
        elif fn.endswith(".cpp") and fn not in ALLOWED_CPP:
            warnings.append(Warning(rel, 0,
                ".cpp 文件——模块优先：仅单头库实现单元（tinygltf_impl/vam_impl）"
                "允许 .cpp"))
    return warnings


# ─── 重型第三方头 GMF 白名单（§23）───────────────────────────────────────────

GMF_HEADER_SCAN_NOTES: dict[str, int] = {}


def _heavy_third_party_prefix(inc: str) -> str | None:
    for prefix in GMF_HEAVY_THIRD_PARTY_PREFIXES:
        if inc.startswith(prefix):
            return prefix
    return None


def _scan_gmf_heavy_headers(files: dict[str, str]) -> list[Warning]:
    """规则本体：吃 {相对路径: 源码}，剥注释后只看 GMF 段的重型第三方头 include。

    白名单逐文件精确匹配（配置 = GMF_WRAPPER_ALLOWLIST）；包装文件只放行自己负责的包
    （kdxglm.cppm include entt 仍报）。注释里的 include 不命中（块注释逐行剥空、行号保真）。
    """
    warnings: list[Warning] = []
    for rel, src in sorted(files.items()):
        scan = parse_module_file(strip_comments(src))
        if scan.name is None:
            continue
        allowed = GMF_WRAPPER_ALLOWLIST.get(rel, ())
        for inc, i, delim in scan.gmf_incs:
            prefix = _heavy_third_party_prefix(inc)
            if prefix is None or prefix in allowed:
                continue
            target = GMF_HEAVY_THIRD_PARTY_PREFIXES[prefix]
            close_delim = ">" if delim == "<" else '"'
            warnings.append(Warning(rel, i,
                f"GMF #include {delim}{inc}{close_delim}——重型第三方头只许白名单包装文件 include；"
                f"其余模块改用 import {target}（白名单与判据见 {GMF_HEAVY_THIRD_PARTY_DOC_ANCHOR}）",
                "error"))
    return warnings


_HEAVY_HEADER_ANCHORS: tuple[tuple[str, dict[str, str], bool, str | None], ...] = (
    ("kdx 模块 GMF include glm 必须报（阳性对照）",
     {"kdx/probe.cppm": "module;\n#include <glm/glm.hpp>\nexport module probe;\n"},
     True, "glm/glm.hpp"),
    ("kdx 模块 GMF include entt 必须报",
     {"kdx/probe.cppm": "module;\n#include <entt/entt.hpp>\nexport module probe;\n"},
     True, "entt/entt.hpp"),
    ("tests 模块 GMF include nlohmann 必须报（扫描面跨目录不只 kdx）",
     {"tests/probe.cppm": "module;\n#include <nlohmann/json.hpp>\nexport module probe;\n"},
     True, "nlohmann/json.hpp"),
    ("spdlog 只许 kdxlogger：kdx 模块 include 必须报",
     {"kdx/probe.cppm": "module;\n#include <spdlog/spdlog.h>\nexport module probe;\n"},
     True, "spdlog/spdlog.h"),
    ("包装模块 include 自己负责的头放行",
     {"kdxstd/kdxglm.cppm": "module;\n#include <glm/glm.hpp>\nexport module kdxglm;\n"},
     False, None),
    ("kdxlogger 显式白名单放行 spdlog/fmt/json",
     {"logger/kdxlogger.cppm":
      "module;\n#include <spdlog/spdlog.h>\n#include <fmt/format.h>\n"
      "#include <nlohmann/json.hpp>\nexport module kdxlogger;\n"},
     False, None),
    ("包装文件不许跨包放行（kdxglm include entt 仍报）",
     {"kdxstd/kdxglm.cppm": "module;\n#include <entt/entt.hpp>\nexport module kdxglm;\n"},
     True, "entt/entt.hpp"),
    ("注释里的 include 不算（剥注释生效）",
     {"kdx/probe.cppm": "module;\n// #include <glm/glm.hpp>\n/*\n#include <fmt/format.h>\n*/\n"
                        "export module probe;\n"},
     False, None),
)


def gmf_header_whitelist_scope_checks() -> list[Warning]:
    """§23 护栏的护栏：白名单没被放宽、剥注释没坏、跨目录扫描面没缩水。"""
    out: list[Warning] = []
    for name, case_files, want, token in _HEAVY_HEADER_ANCHORS:
        ws = _scan_gmf_heavy_headers(case_files)
        if want and not any(token in w.msg for w in ws):
            out.append(Warning("tools/checks/config.py", 0,
                f"GMF 重型头白名单锚点失效：「{name}」没报出 {token}——规则静默失效或白名单被放宽",
                "error"))
        if not want and ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"GMF 重型头白名单锚点失效：「{name}」误报 {ws[0].msg.split('——')[0]}"
                "——剥注释或白名单匹配被改坏", "error"))
    return out


def gmf_header_whitelist_checks() -> list[Warning]:
    """§23：重型第三方头只许白名单包装文件在 GMF include，其余 .cppm 即 error。"""
    paths = project_cppm_files(GMF_HEAVY_THIRD_PARTY_SCAN_DIRS)
    files = {rel: src for rel in paths if (src := read_text(Path(ROOT) / rel)) is not None}
    hits = _scan_gmf_heavy_headers(files)
    missing_whitelist = sorted(set(GMF_WRAPPER_ALLOWLIST) - set(files))
    GMF_HEADER_SCAN_NOTES.clear()
    GMF_HEADER_SCAN_NOTES.update({
        "文件": len(files),
        "白名单": len(GMF_WRAPPER_ALLOWLIST),
        "命中": len(hits),
    })
    warnings: list[Warning] = []
    if not files:
        warnings.append(Warning("tools/checks/config.py", 0,
            "GMF 重型第三方头白名单检查**未执行**：扫描面为空——这不是「没有违规」", "error"))
    if missing_whitelist:
        warnings.append(Warning("tools/checks/config.py", 0,
            f"GMF 重型第三方头白名单里的文件不存在（配置漂移/文件搬走？）："
            f"{'、'.join(missing_whitelist)}——白名单放行面已失效", "error"))
    warnings.extend(hits)
    return warnings


def gmf_header_whitelist_readout() -> str:
    """覆盖面读数；空串 = 规则没跑起来（main 据此印「本次未执行」）。"""
    n = GMF_HEADER_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return (f"扫描 {n} 个 .cppm（kdx/tests/tools/plugins/kdxstd/logger）/ "
            f"白名单 {GMF_HEADER_SCAN_NOTES['白名单']} 个 / "
            f"违规命中 {GMF_HEADER_SCAN_NOTES['命中']} 条")


_ZERO_ENTT_ANCHORS: tuple[tuple[str, dict[str, str], bool, str | None], ...] = (
    ("ZERO_ENTT 模块 import ecs 必须报（既有拦截保持）",
     {"kdx/scene/render_graph/render_graph.cppm": "module;\nexport module render_graph;\nimport ecs;\n"},
     True, "import ecs"),
    ("ZERO_ENTT 模块 import kdxentt 必须报（包装模块路径，阳性对照）",
     {"kdx/scene/render_graph/render_graph.cppm": "module;\nexport module render_graph;\nimport kdxentt;\n"},
     True, "import kdxentt"),
    ("ZERO_ENTT 模块 export import kdxentt 也必须报",
     {"kdx/scene/render_graph/render_graph.cppm":
      "module;\nexport module render_graph;\nexport import kdxentt;\n"},
     True, "import kdxentt"),
    ("ZERO_ENTT 模块的分区 import kdxentt 也必须报（按 base 归属）",
     {"kdx/scene/render_graph/render_graph_impl.cppm":
      "module;\nmodule render_graph:impl;\nimport kdxentt;\n"},
     True, "import kdxentt"),
    ("ZERO_ENTT 模块 GMF #include <entt/...> 必须报（既有拦截保持）",
     {"kdx/scene/render_graph/render_graph.cppm":
      "module;\n#include <entt/entt.hpp>\nexport module render_graph;\n"},
     True, "entt/entt.hpp"),
    ("非 ZERO_ENTT 模块 import kdxentt 放行（名单没被放大）",
     {"kdx/scene/camera.cppm": "module;\nexport module camera;\nimport kdxentt;\n"},
     False, None),
    ("注释里的 import kdxentt 不算（剥注释生效）",
     {"kdx/scene/render_graph/render_graph.cppm":
      "module;\nexport module render_graph;\n// import kdxentt;\n/* import ecs; */\n"},
     False, None),
)


def zero_entt_scope_checks() -> list[Warning]:
    """A3 零 entt 规则自检：kdxentt / ecs / GMF entt 三条路径都要红，非名单模块不误伤。"""
    out: list[Warning] = []
    for name, case_files, want, token in _ZERO_ENTT_ANCHORS:
        ws = _scan_zero_entt(case_files)
        if want and not any(token in w.msg for w in ws):
            out.append(Warning("tools/checks/config.py", 0,
                f"零 entt 规则锚点失效：「{name}」没报出 {token}——拦截路径被改坏", "error"))
        if not want and ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"零 entt 规则锚点失效：「{name}」误报 {ws[0].msg.split('——')[0]}"
                "——名单被放宽或剥注释无效", "error"))
    return out


# ─── 编辑器 UI 归位（2026-12-16）：kdx/app 零 ImGui；裸 ImGui 仅 allowed in editor::imgui/hud::imgui ──
_APP_IMGUI_INCLUDE_RE = re.compile(r"^\s*#\s*include\s*[<\"][^>\"]*imgui[^>\"]*[>\"]", re.M)
_APP_IMGUI_IMPORT_RE = re.compile(r"^\s*import\s+imgui(?:\s*:|::|\s*;)", re.M)
_APP_IMGUI_CODE_RE = re.compile(
    r"\bImGui\b|\bImGui[A-Za-z0-9_]*\s*::|\bImDrawList\b|\bImDrawData\b|"
    r"\bImGuiIO\b|\bImVec2\b|\bImVec4\b|\bImU32\b|\bImFont\b|\bImFontConfig\b|"
    r"\bImGuiContext\b|\bImGuiStyle\b|\bIM_[A-Z0-9_]+\b|\busing\s+namespace\s+ImGui\b")

APP_IMGUI_SCAN_NOTES: dict[str, int] = {}


def _scan_app_imgui(files: dict[str, str]) -> list[Warning]:
    """扫描给定路径→源码表里的 ImGui include/类型/宏（剥注释后判定）。"""
    warnings: list[Warning] = []
    for rel, src in sorted(files.items()):
        code = strip_comments(src)
        for i, line in enumerate(code.splitlines(), 1):
            if (_APP_IMGUI_INCLUDE_RE.search(line) or _APP_IMGUI_IMPORT_RE.search(line)
                    or _APP_IMGUI_CODE_RE.search(line)):
                warnings.append(Warning(rel, i, APP_IMGUI_MSG, "error"))
    return warnings


# 自检锚点：(名字, {路径: 源码}, 是否必须报)。第一条 = 阳性对照，后两条 = 合规阴性。
_APP_IMGUI_ANCHORS: tuple[tuple[str, dict[str, str], bool], ...] = (
    ("违规样本：#include <imgui.h> 必须报（阳性对照）",
     {"kdx/app/probe.cppm": "module;\n#include <imgui.h>\nexport module probe;\nvoid f() {}\n"},
     True),
    ("违规样本：ImGui::GetIO() 必须报",
     {"kdx/app/probe.cppm": "module;\nexport module probe;\nvoid f() { ImGui::GetIO(); }\n"},
     True),
    ("合规样本：wx/SDL 与 editor::imgui 包装引用不报",
     {"kdx/app/probe.cppm": "module;\nexport module probe;\nimport editor_imgui;\n"
                            "void f(editor::imgui::Layer& layer) { layer.setCustomDraw({}); }\n"},
     False),
    ("合规样本：注释里的 ImGui 字样不报（剥注释生效）",
     {"kdx/app/probe.cppm": "module;\nexport module probe;\n// #include <imgui.h>\n"
                            "/* ImGui::GetIO() */\nvoid f() {}\n"},
     False),
)


def app_no_imgui_checks() -> list[Warning]:
    """债-226 护栏：`kdx/app` 不许 include/使用 ImGui（规则自检 + 实际扫描）。"""
    out: list[Warning] = []
    # 先自检规则本体：阳性样本必须红、阴性样本必须绿；自检失败 = 规则不可信。
    for name, files, want in _APP_IMGUI_ANCHORS:
        hits = _scan_app_imgui(files)
        if want and not hits:
            out.append(Warning("tools/checks/config.py", 0,
                f"kdx/app 零 ImGui 规则自检失败：「{name}」没报——规则失效", "error"))
        if not want and hits:
            out.append(Warning("tools/checks/config.py", 0,
                f"kdx/app 零 ImGui 规则自检失败：「{name}」误报——规则误伤合规代码", "error"))
    # 实际扫描 kdx/app 全部 .cppm（读失败静默跳过是 fs.read_text 口径；扫描面为空要出声）。
    prefix = APP_IMGUI_SCAN_DIR.rstrip("/") + "/"
    paths = [rel for rel in kdx_tree_files(".cppm") if rel.startswith(prefix)]
    APP_IMGUI_SCAN_NOTES.clear()
    APP_IMGUI_SCAN_NOTES["文件"] = len(paths)
    if not paths:
        out.append(Warning("tools/checks/config.py", 0,
            f"kdx/app 零 ImGui 检查**未执行**：{APP_IMGUI_SCAN_DIR} 下扫不到 .cppm"
            "（规则静默失效，别把 0 警告读成干净）", "error"))
        return out
    files: dict[str, str] = {}
    for rel in paths:
        src = read_text(Path(ROOT) / rel)
        if src is not None:
            files[rel] = src
    hits = _scan_app_imgui(files)
    APP_IMGUI_SCAN_NOTES["命中"] = len(hits)
    out.extend(hits)
    return out


def app_no_imgui_readout() -> str:
    """覆盖面读数；空串 = 扫描面没跑起来。"""
    n = APP_IMGUI_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return f"{APP_IMGUI_SCAN_DIR} 扫描 {n} 个 .cppm / ImGui 命中 {APP_IMGUI_SCAN_NOTES.get('命中', 0)} 条"


# ─── ImGui 命名空间即依赖判据（2026-12-16 用户裁决）：所有编辑器 UI 归 game/editor；
# 裸用 `ImGui::` / imgui 头只允许出现在 `Knodax::editor::imgui`（未来 `Knodax::hud::imgui`）包装里。 ──
_IMGUI_INCLUDE_RE = _APP_IMGUI_INCLUDE_RE
_IMGUI_IMPORT_RE = _APP_IMGUI_IMPORT_RE
_IMGUI_CODE_RE = re.compile(
    r"\bImGui\b|\bImGui(?!Overlay\b)[A-Za-z0-9_]*::|\bImDraw(List|Data|Vertex|Index)\b|"
    r"\bImVec[234]\b|\bImU32\b|\bImFont[A-Za-z0-9_]*\b|"
    r"\bImGui(?!Overlay\b)[A-Za-z0-9_]*\b|\bIM_[A-Z0-9_]+\b|\busing\s+namespace\s+ImGui\b")

IMGUI_SCAN_NOTES: dict[str, int] = {}


def _imgui_wrapper_allowed(rel: str, code: str) -> bool:
    """@return true = 该文件的 ImGui 裸用被包装命名空间豁免（路径 + 模块 + 命名空间三者同源）。"""
    scan = parse_module_file(code)
    module = (scan.name or "").split(":", 1)[0]
    if module == "editor_imgui":
        return rel.startswith("kdx/game/editor/") and (
            "namespace Knodax::editor::imgui" in code
            or re.search(r"namespace\s+Knodax\s*::\s*editor\s*::\s*imgui", code) is not None)
    if module == "hud_imgui":
        return rel.startswith("kdx/game/") and (
            "namespace Knodax::hud::imgui" in code
            or re.search(r"namespace\s+Knodax\s*::\s*hud\s*::\s*imgui", code) is not None)
    return False


def _scan_imgui_namespace(files: dict[str, str]) -> list[Warning]:
    warnings: list[Warning] = []
    for rel, src in sorted(files.items()):
        code = strip_comments(src)
        hits: list[tuple[int, str]] = []
        for i, line in enumerate(code.splitlines(), 1):
            if _IMGUI_INCLUDE_RE.search(line) or _IMGUI_IMPORT_RE.search(line):
                hits.append((i, "include/import 裸 imgui 头/模块"))
            elif _IMGUI_CODE_RE.search(line):
                hits.append((i, "裸用 ImGui 符号"))
        if not hits or _imgui_wrapper_allowed(rel, code):
            continue
        for line, what in hits:
            warnings.append(Warning(rel, line,
                f"裸用 ImGui（{what}）——必须放在 game/editor 的 editor::imgui 或未来 "
                f"hud::imgui 包装模块内；别的模块只 import 包装后的接口（命名空间即依赖判据）"))
    return warnings


IMGUI_ANCHORS: tuple[tuple[str, dict[str, str], bool], ...] = (
    ("违规样本：kernel 文件 #include <imgui.h> 必须报",
     {"kdx/frame/probe.cppm": "module;\n#include <imgui.h>\nexport module probe;\n"
                              "namespace Knodax { void f() {} }\n"},
     True),
    ("违规样本：非包装模块裸用 ImGui:: 必须报",
     {"kdx/app/probe.cppm": "export module probe;\nnamespace Knodax { void f() { ImGui::NewFrame(); } }\n"},
     True),
    ("合规样本：editor_imgui 模块 + editor::imgui 命名空间不报",
     {"kdx/game/editor/editor_imgui_probe.cppm":
      "module;\n#include <imgui.h>\nexport module editor_imgui;\n"
      "namespace Knodax::editor::imgui { void f() { ImGui::NewFrame(); } }\n"},
     False),
    ("合规样本：hud_imgui 模块 + hud::imgui 命名空间（未来 HUD）不报",
     {"kdx/game/hud/hud_imgui_probe.cppm":
      "module;\n#include <imgui.h>\nexport module hud_imgui;\n"
      "namespace Knodax::hud::imgui { void f() { ImGui::NewFrame(); } }\n"},
     False),
    ("合规样本：项目枚举名 ControlSource::ImGuiOverlay 不是裸用 ImGui 不报",
     {"kdx/base/probe.cppm":
      "export module probe;\nnamespace Knodax { enum class ControlSource { ImGuiOverlay }; "
      "const char* name() { return \"ImGuiOverlay\"; } }\n"},
     False),
    ("合规样本：注释里的 ImGui 字样不报（剥注释生效）",
     {"kdx/frame/probe.cppm": "export module probe;\n// #include <imgui.h> ImGui::NewFrame()\n"
                              "void f() {}\n"},
     False),
)


def imgui_namespace_checks() -> list[Warning]:
    """2026-12-16 护栏：裸 ImGui 只允许住 editor::imgui / hud::imgui 包装（规则自检 + 全仓扫描）。"""
    out: list[Warning] = []
    for name, files, want in IMGUI_ANCHORS:
        hits = _scan_imgui_namespace(files)
        if want and not hits:
            out.append(Warning("tools/checks/config.py", 0,
                f"ImGui 命名空间规则自检失败：「{name}」没报——规则失效", "error"))
        if not want and hits:
            out.append(Warning("tools/checks/config.py", 0,
                f"ImGui 命名空间规则自检失败：「{name}」误报——规则误伤合规代码", "error"))
    paths = kdx_cppm_files()
    IMGUI_SCAN_NOTES.clear()
    IMGUI_SCAN_NOTES["文件"] = len(paths)
    if not paths:
        out.append(Warning("tools/checks/config.py", 0,
            "ImGui 命名空间规则**未执行**：kdx/ 下扫不到 .cppm", "error"))
        return out
    files: dict[str, str] = {}
    for rel in paths:
        src = read_text(Path(ROOT) / rel)
        if src is not None:
            files[rel] = src
    hits = _scan_imgui_namespace(files)
    IMGUI_SCAN_NOTES["命中"] = len(hits)
    out.extend(hits)
    return out


def imgui_namespace_readout() -> str:
    """@return 覆盖面读数；空串 = 规则没跑起来"""
    n = IMGUI_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return f"kdx 扫描 {n} 个 .cppm / 裸 ImGui 越界 {IMGUI_SCAN_NOTES.get('命中', 0)} 条"


# ─── 编辑器 UI 归位（2026-12-16）：wx 控件/头只允许住 game/editor 或 app 的 wx 外壳；
# 内核四库（kdxbase/kdxgfx/kdxscene/kdxframe）与游戏领域层 kdxgame 不许直接链接 imgui / wx。 ──
_WX_INCLUDE_RE = re.compile(r"^\s*#\s*include\s*[<\"](wx/[^>\"]+)[>\"]", re.M)
_WX_SHELL_FILES = frozenset(
    {"kdx/app/shell/main_wx.cppm", "kdx/app/shell/wx_input.cppm", "kdx/app/shell/wx_ui_shot.cppm",
     "kdx/app/shell/wx_project_create.cppm"})
_KERNEL_LIBS = ("kdxbase", "kdxgfx", "kdxscene", "kdxframe", "kdxgame")
_EDITOR_UI_HOME_ANCHORS: tuple[tuple[str, dict[str, str], bool], ...] = (
    ("违规样本：内核模块 #include <wx/button.h> 必须报",
     {"kdx/frame/probe.cppm": "module;\n#include <wx/button.h>\nexport module probe;\n"},
     True),
    ("违规样本：app 普通分区 #include <wx/button.h> 必须报",
     {"kdx/app/probe.cppm": "module;\n#include <wx/button.h>\nexport module probe;\n"},
     True),
    ("合规样本：game/editor 的 wx 面板不报",
     {"kdx/game/editor/probe.cppm": "module;\n#include <wx/button.h>\nexport module probe;\n"},
     False),
    ("合规样本：app 的 wx 外壳 main_wx 不报",
     {"kdx/app/shell/main_wx.cppm": "module;\n#include <wx/frame.h>\nexport module main:wx;\n"},
     False),
)

EDITOR_UI_HOME_SCAN_NOTES: dict[str, int] = {}


def _scan_wx_home(files: dict[str, str]) -> list[Warning]:
    warnings: list[Warning] = []
    for rel, src in sorted(files.items()):
        if rel.startswith("kdx/game/editor/") or rel in _WX_SHELL_FILES:
            continue
        for m in _WX_INCLUDE_RE.finditer(src):
            line = src[:m.start()].count("\n") + 1
            warnings.append(Warning(rel, line,
                f"#include <{m.group(1)}>——wx 编辑器 UI 只允许住 kdx/game/editor（或 app 的 "
                "wx 外壳 main_wx / wx_input）；内核四库零 wx", "error"))
    return warnings


def _scan_kernel_gui_links(cmake: str) -> list[Warning]:
    warnings: list[Warning] = []
    for m in re.finditer(r"target_link_libraries\(\s*(\w+)(.*?)\)", cmake, re.S):
        target = m.group(1)
        if target not in _KERNEL_LIBS:
            continue
        body = m.group(2)
        for token in ("imgui::imgui", "wx::"):
            idx = body.find(token)
            if idx < 0:
                continue
            line = cmake[:m.start(2) + idx].count("\n") + 1
            warnings.append(Warning("kdx/CMakeLists.txt", line,
                f"内核/游戏领域库 {target} 链接了 {token}——ImGui/wx 只允许链 kdxeditor"
                "（editor::imgui / game/editor 面板）或 kdx 可执行外壳", "error"))
    return warnings


def editor_ui_home_checks() -> list[Warning]:
    """2026-12-16 护栏：编辑器 wx UI 归 game/editor；内核库与 kdxgame 不链 imgui/wx（规则自检 + 全仓扫描）。"""
    out: list[Warning] = []
    for name, files, want in _EDITOR_UI_HOME_ANCHORS:
        hits = _scan_wx_home(files)
        if want and not hits:
            out.append(Warning("tools/checks/config.py", 0,
                f"编辑器 UI 归位规则自检失败：「{name}」没报——规则失效", "error"))
        if not want and hits:
            out.append(Warning("tools/checks/config.py", 0,
                f"编辑器 UI 归位规则自检失败：「{name}」误报——规则误伤合规代码", "error"))
    # CMake 链接面规则自检（合成输入喂规则本体；真实 CMake 走同一套解析）
    bad_link = _scan_kernel_gui_links(
        "target_link_libraries(kdxframe PUBLIC kdxbase)\n"
        "target_link_libraries(kdxframe PRIVATE imgui::imgui)\n")
    good_link = _scan_kernel_gui_links(
        "target_link_libraries(kdxeditor PRIVATE imgui::imgui)\n"
        "target_link_libraries(kdx PRIVATE wx::core wx::base)\n")
    if not bad_link or good_link:
        out.append(Warning("tools/checks/config.py", 0,
            "编辑器 UI 归位规则自检失败：内核库链接 imgui/wx 的合成样本未按预期判定", "error"))

    cmake = read_text(Path(ROOT) / "kdx/CMakeLists.txt")
    if cmake is None:
        out.append(Warning("kdx/CMakeLists.txt", 0,
            "编辑器 UI 归位检查**未执行**：读不到 kdx/CMakeLists.txt", "error"))
    else:
        out.extend(_scan_kernel_gui_links(cmake))
    paths = kdx_cppm_files()
    EDITOR_UI_HOME_SCAN_NOTES.clear()
    EDITOR_UI_HOME_SCAN_NOTES["文件"] = len(paths)
    if not paths:
        out.append(Warning("tools/checks/config.py", 0,
            "编辑器 UI 归位检查**未执行**：kdx/ 下扫不到 .cppm", "error"))
        return out
    files: dict[str, str] = {}
    for rel in paths:
        src = read_text(Path(ROOT) / rel)
        if src is not None:
            files[rel] = src
    hits = _scan_wx_home(files)
    EDITOR_UI_HOME_SCAN_NOTES["命中"] = len(hits)
    out.extend(hits)
    return out


def editor_ui_home_readout() -> str:
    """@return 覆盖面读数；空串 = 规则没跑起来"""
    n = EDITOR_UI_HOME_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return f"kdx 扫描 {n} 个 .cppm / wx 越界 {EDITOR_UI_HOME_SCAN_NOTES.get('命中', 0)} 条"


def _module_structure_checks(
    rel: str, name: str, imps: dict[str, int],
    post_incs: list[tuple[str, int, str]],
    module_line: int | None, is_partition: bool, src: str,
) -> list[Warning]:
    """模块结构四条（§1.1–1.4）：partition export / 主接口 import / GMF 外 include /
    vulkan.hpp 仅 kdxvk。name 形如 `foo:impl`（partition）或 `foo`（主接口）。"""
    warnings: list[Warning] = []
    # §1.4 vulkan C++ 头仅 kdxvk
    if rel not in VULKAN_HPP_INCLUDE_FILES:
        for inc, i, _delim in post_incs:
            if inc in ("vulkan/vulkan.hpp", "vulkan/vulkan_raii.hpp"):
                warnings.append(Warning(rel, i,
                    f"#include <{inc}>——Vulkan C++ 头一律 import kdxvk"
                    f"（仅 kdxvk.cppm 可 include hpp；C 头 vulkan.h 仍允许）"))
    # §1.3 具名模块声明之后的任何 #include（GMF 外）
    for inc, i, _delim in post_incs:
        warnings.append(Warning(rel, i,
            f"模块声明后 #include <{inc}>——GMF 外禁 #include；"
            f"第三方/STL 头放 GMF（裸 module; 之后、具名 module 之前）"))
    # 主接口名 = partition 前缀（name = base:part）
    base = name.split(":", 1)[0]
    # 主接口拆片（SPLIT_INTERFACE_MODULES，今天 = main）：**任何**分区（接口分区
    # `export module main:x;` 与实现分区 `module main:x;` 都算）按需 import 具体分片
    # （`:contract_*`），禁止再 import 整份主接口（会把全部分片闭包重新拉回来）。
    if ":" in name and base in SPLIT_INTERFACE_MODULES and base in imps:
        warnings.append(Warning(rel, imps[base],
            f"partition '{name}' import {base}（整份主接口）——主接口已拆成接口分片，"
            f"按需 import 需要的 :contract_* 分片；import 整份 {base} 会把全部 import 闭包"
            f"重新拉回来（编译峰值内存根因，见 docs/风格检查规则.md §24）", "error"))
    if not is_partition or module_line is None:
        return warnings
    # 是否缺声明由编译器兜底，不再强制显式 import 主接口。
    if base not in imps and base not in SPLIT_INTERFACE_MODULES:
        warnings.append(Warning(rel, module_line,
            f"partition '{name}' 缺 import {base}——"
            f"clang 不给 partition impl 隐式 import 主接口，必须显式"))
    # §1.1 partition 实现单元禁 export 声明（export import/using 放行）
    for i, ln in enumerate(src.splitlines(), 1):
        if i <= module_line:
            continue
        if re.match(r"^export\s+", ln) and not re.match(
                r"^export\s+(import|using|module)\b", ln):
            warnings.append(Warning(rel, i,
                f"partition '{name}' 实体内带 export——"
                f"导出实体在实现单元定义不得带 export（接口已声明，三条坑 #3）"))
    return warnings


def _structure_warnings_of(src: str, rel: str = "kdx/app/probe.cppm") -> list[Warning]:
    """合成源码 → 模块结构规则本体（自检锚点与生产共用同一入口）。"""
    clean = strip_comments(src)
    scan = parse_module_file(clean)
    if scan.name is None:
        return []
    assert scan.name is not None
    return _module_structure_checks(
        rel, scan.name, scan.imps, scan.post_incs, scan.module_line, scan.is_partition, clean)


_MAIN_UMBRELLA_ANCHORS: tuple[tuple[str, str, bool], ...] = (
    ("main 实现分区 import 整份 main 必须报（阳性对照）",
     "module;\nmodule main:probe;\nimport main;\n", True),
    ("main 接口分区（export module main:x）import 整份 main 也必须报",
     "module;\nexport module main:probe;\nimport main;\n", True),
    ("main 分区 export import main 也必须报",
     "module;\nexport module main:probe;\nexport import main;\n", True),
    ("main 接口分区按需 import :contract_* 放行",
     "module;\nexport module main:probe;\nimport :contract_common;\n", False),
    ("main 实现分区按需 import :contract_* 放行",
     "module;\nmodule main:probe;\nimport :contract_common;\n", False),
    ("非 main 分区 import 自己的主接口不误报",
     "module;\nmodule foo:impl;\nimport foo;\n", False),
)


def module_structure_scope_checks() -> list[Warning]:
    """模块结构护栏自检：main 拆片后禁止分区重新 import 整份 main。"""
    out: list[Warning] = []
    for name, src, want in _MAIN_UMBRELLA_ANCHORS:
        ws = _structure_warnings_of(src)
        hit = any("整份主接口" in w.msg for w in ws)
        if want and not hit:
            out.append(Warning("tools/checks/config.py", 0,
                f"main 主接口拆片锚点失效：「{name}」没报——整包 import 拦截被改坏", "error"))
        if not want and hit:
            out.append(Warning("tools/checks/config.py", 0,
                f"main 主接口拆片锚点失效：「{name}」误报——按需 import 分片被误伤", "error"))
    return out


# ─── 现代 C++ 零违规回归护栏 + new/delete + using/export namespace ────────────

_MODERN_REGEXES = [(msg, re.compile(rx)) for rx, msg in MODERN_BANNED]
_NEW_RX = re.compile(r"\bnew\s+[A-Za-z_(]")
_DELETE_RX = re.compile(r"(?<![=\w])\bdelete\s+(?!default\b)")
_USING_NS_RX = re.compile(r"^using namespace\s+", re.M)
_EXPORT_NS_RX = re.compile(r"^export namespace\s+", re.M)


def modern_cpp_checks() -> list[Warning]:
    """§2.1–2.2：剥注释后 token 级现代 C++ 护栏 + new/delete 豁免 + namespace 豁免。"""
    warnings: list[Warning] = []
    for rel in kdx_cppm_files():
        if rel in EXCLUDE_FILES:
            continue
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        clean = strip_comments(src)
        lines = clean.splitlines()
        for lineno, line in enumerate(lines, 1):
            for msg, rx in _MODERN_REGEXES:
                if rx.search(line):
                    warnings.append(Warning(rel, lineno, msg))
        if rel not in NEW_DELETE_EXEMPT:
            for lineno, line in enumerate(lines, 1):
                if _NEW_RX.search(line):
                    warnings.append(Warning(rel, lineno,
                        "new 表达式——禁裸 new（分配器/C API 包装走豁免名单 "
                        "NEW_DELETE_EXEMPT；其余用 make_unique/make_shared/RAII）"))
                if _DELETE_RX.search(line):
                    warnings.append(Warning(rel, lineno,
                        "delete 表达式——禁裸 delete（= delete 特殊成员删除不命中；"
                        "分配器 deleter 走 NEW_DELETE_EXEMPT）"))
        if rel not in USING_NAMESPACE_EXEMPT:
            for m in _USING_NS_RX.finditer(clean):
                lineno = clean[:m.start()].count("\n") + 1
                warnings.append(Warning(rel, lineno,
                    "using namespace——仅入口 main_impl 豁免；模块内用限定名"))
        if rel not in EXPORT_NAMESPACE_EXEMPT:
            for m in _EXPORT_NS_RX.finditer(clean):
                lineno = clean[:m.start()].count("\n") + 1
                warnings.append(Warning(rel, lineno,
                    "export namespace——仅 kdxvk 的 vk re-export 豁免"))
    return warnings


# ─── AGENTS.md 文档索引双向对账（§1.6）───────────────────────────────────────

# AGENTS 正文里指向 docs 的相对路径串（含中文名与 §引用前的路径）
# `git:` 前缀 = 原文只在 git 历史里（见 RETIRED_DOC_NAMES / docs/风格检查规则.md §1.7），
# 不做存在性检查——它本来就该在磁盘上找不到。
_AGENTS_DOC_PATH_RX = re.compile(r"(?<!git:)docs/[0-9A-Za-z_\u4e00-\u9fff./\-]*\.md")


def agents_doc_index_checks() -> list[Warning]:
    """AGENTS.md 写出的文档指针须**指向存在的路径**（单向反查）。

    🔴 **正查（「docs/ 下每篇都须出现在 AGENTS」）已于 2026-10-15 退役**，用户拍板：
    「AGENTS.md 不需要索引，索引在我脑子里。」正查的前提是 *AGENTS 是唯一开机路由表*，
    而这个前提被它的 owner 当面否证 ⟹ 继续跑它只会产出每次构建 24 条与真实工作无关的警告，
    而**脆护栏的实际效果是把人训练成忽略警告**（债-118 的同一取向：先有阳性锚点再谈入册，
    前提没了就直接撤）。撤的是判据，不是记忆——想查有哪些文档，`ls docs/` 就是真相源。

    **保留的半边**（反查，error）：`AGENTS.md` 里写出的 `docs/**.md` 磁盘上须存在——
    文档撒谎比缺文档更贵，这一条与"谁持有索引"无关，故不受正查退役影响。
    通配写法（`docs/*_已删除.md`）不作单文件判定。

    AGENTS.md 读不到 → error 级**出声**而不是静默通过（"零警告"会被读成"指针干净"，
    同 rules_layers.py 失效也报 error 的取向）。
    """
    agents = read_text(Path(ROOT) / AGENTS_FILE)
    if agents is None:
        return [Warning(AGENTS_FILE, 1,
            f"读不到 {AGENTS_FILE}——文档指针对账**无法执行**（这不是「指针干净」）", "error")]
    warnings: list[Warning] = []
    for path in sorted(set(_AGENTS_DOC_PATH_RX.findall(agents))):
        if "*" in path or "~" in path:
            continue
        if not (Path(ROOT) / path).exists():
            warnings.append(Warning(AGENTS_FILE, 1,
                f"AGENTS 本节写出的 {path} 磁盘上不存在——悬空指针（先补目的地再修指针，"
                "见 skill kdx-doc-placement）", "error"))
    return warnings


# ─── 全仓文档指针有效性（§1.7）───────────────────────────────────────────────

# 仓库根起的项目目录 + 中文文件名 + §引用前的路径（同 §1.6 的形态，但扫全仓不止 AGENTS）
_DOC_PATH_RX = re.compile(
    r"(?<![\w/.-])(?<!git:)((?:" + "|".join(re.escape(r) for r in DOC_POINTER_REF_ROOTS)
    + r")/[0-9A-Za-z_\u4e00-\u9fff./\-]*\.md)")


def doc_pointer_checks() -> list[Warning]:
    """全仓（含代码注释）写出的文档指针须**指向存在的路径**，且**不得指向退役文档**。

    §1.6 只管 AGENTS.md 一个文件；本条把同一判据铺到全仓，动机是 2026-10-08 删除全局
    调试时间线文档那类 MOVE：一份文档被 70+ 处引用（docs 与代码注释各占一半），删完文件
    留下满仓悬空指针 = 后来者按指针找不到东西，比从没有过指针更贵（会怀疑是自己没找到）。

    判定 ①–④（均 error 级）：
    1. **悬空**：`<项目目录>/**.md` 磁盘上不存在。含通配（`*`）或 `~` 的写法跳过——
       那是模式不是路径（`docs/*_已删除.md`）；`git:` 前缀 = 原文只在 git 历史里，跳过
       （归档目录已整体删除，统一形态 `git:docs/archive/…`）。
    2. **退役**：出现 `config.RETIRED_DOC_NAMES` 里的文件名（裸名或带目录都算）。
       删文档的复发形态是"从 git 捞回来重建一份"，只查悬空查不到（文件一回来指针就"有效"了），
       故退役名单单独点名，并在消息里给出**现在的归宿**。
    3. **反引号内的项目路径**（债-111）：`` `tools/x/` `` / `` `kdx/x.cppm` `` / `` `docs/x.md` ``
       这类形态磁盘上不存在。判据形态与**排除形态**见 `_bad_backtick_path`。
    4. **反引号内的命令名**（债-111）：`` `just <配方>` `` / `` `imgqa <子命令>` `` 的第二 token
       不在真相源（Justfile / imgqa 注册表）里。

    ③④ 的存量走**棘轮基线**（`config.DOC_POINTER_BASELINE_FILE`，机制先例 =
    `tool_baseline.py` / `byte_offset_baseline.json`）：只准降不准升，新增一条即红；
    🔴 基线不可用 / 扫描面为空 / 真相源解析出 0 条 ⟹ 一律 error 声明「本次未做任何对账」，
    绝不把"零警告"读成"指针都有效"（同 `rules_layers` / `rules_reflection` 的纪律）。

    判定 ⑤–⑦（各自棘轮段，均 error 级）：

    5. **目录搬迁口径**（`moved` 段）：指针写的是搬家前的目录、基名唯一命中——存在性判据
       刻意容忍搬迁，但读的人看不出它旧了；新写一条旧口径即红。
    6. **/tmp 口径**（`tmp` 段，债-176）：反引号里出现 `/tmp/` 前缀的路径。`/tmp` 是机器
       本地临时盘（重启即蒸发），而它常被当读数出处 / 变异工装 / 原始日志的证据指针 ⟹
       下一个会话按它复核时一条都读不到，最坏是唯一物证消失。`DOC_POINTER_PATH_ROOTS`
       只认仓库根起的项目目录，`/tmp/...` **结构性**不在 ③ 的扫描面里——所以「0 警告」
       与「43 条悬空」可以同时成立，这条就是补那个盲区。
       **给出路（不是只说"不许写"）**：要当证据的东西要么**进仓库**（小文本 / 读数表，
       直接写进任务文档或台账），要么落 `~/program/kdx-artifacts/<日期>_<主题>/` 并在
       文档里写**相对主题名**而不是绝对路径（绝对路径绑的是这台机器）。

    7. **文档小节号**（`sections` 段，2026-12-29 立）：`docs/x.md §3.2` 里的 3.2 必须是那份
       文档**现存的编号标题**。①③ 只判路径存在性，压缩/重排文档会改小节号 ⟹「指针不悬空
       但翻空」——读的人按 §3.2 找不到，只会怀疑自己没找到。`git:` 前缀 = 指旧版本，跳过；
       `§576 行`是行号惯用法，跳过；目标文档不存在归 ①，不在这里重复报。存量只准降。

    扫描面/排除面见 `config.DOC_POINTER_*`（tools/checks/ 自身不扫：规则必然写出被禁名）。
    """
    warnings: list[Warning] = []
    files = doc_pointer_files()
    for rel in files:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        for name, where in RETIRED_DOC_NAMES.items():
            idx = src.find(name)
            if idx >= 0:
                warnings.append(Warning(rel, src[:idx].count("\n") + 1,
                    f"引用已退役文档 {name}——{where}", "error"))
        for m in _DOC_PATH_RX.finditer(src):
            path = m.group(1)
            if "*" in path or "~" in path:
                continue
            if not _rel_path_exists(path):
                warnings.append(Warning(rel, src[:m.start()].count("\n") + 1,
                    f"悬空文档指针 {path} 磁盘上不存在——先补目的地再修指针"
                    "（见 skill kdx-doc-placement）", "error"))
    warnings.extend(_backtick_pointer_checks(files))
    warnings.extend(_section_pointer_checks(files))
    return warnings


# ─── 判定 ③④：反引号内的项目路径 / 命令名（债-111）────────────────────────────

# 反引号片段。单行、上限 120 字符：跨行反引号在本仓是排版事故，不是指针。
_BACKTICK_RX = re.compile(r"`([^`\n]{1,120})`")
# 出现即**不是路径**的字符：通配与占位 ⟹ 那是模式（`docs/*.md`、`kdx/scene_config*.cppm`、
# `third_party/{meshoptimizer,vcpkg-ports}/`、`build/kdx/*`），按存在性判必误报。
_MODE_CHARS = frozenset("*?[]{}~<>$%…")
# `x.cppm:12-30` / `x.cppm::Sym` / `docs/x.md §段` —— 行号 / 符号 / 段号后缀不是路径的一部分。
# 🔴 只截到路径为止：**符号存在性是台账明写的第二步**（要 grep/ctags 兜底，误报面大）。
_SUFFIX_RX = re.compile(r"::|[:§]")
# 判定 ④ 的真相源解析：Justfile 配方行（根 Justfile + just/*.just；`name:` / `name ARGS="x":`，
# **不含** `VAR := …` 变量行）
# 与 imgqa 注册表条目名（`SubcommandSpec{ "名字"`，权威清单 = cli_table.cpp 本体）。
# ⚠ 变量行的排除**不能**写成 `[^:=]*`（那是"既不含 : 也不含 ="，`test *ARGS=""` 里的 = 会把
# 整条配方判没，实测 44 条只解析出 18 条 ⟹ 真配方被报成"没有这一条"= 规则说谎）。
# 别名行 `alias run := playground` 同样是合法命令入口（`just run` 可调用），解析其左名。
_JUST_RECIPE_RX = re.compile(
    r"(?m)^(?:(?!@?[A-Za-z_][A-Za-z0-9_-]*\s*[:?+]?=)@?([A-Za-z_][A-Za-z0-9_-]*)(?:\s.*)?:[ \t]*$"
    r"|alias[ \t]+([A-Za-z_][A-Za-z0-9_-]*)[ \t]*:=)")
_IMGQA_SUB_RX = re.compile(r'SubcommandSpec\{\s*"([a-z][a-z0-9_-]*)"')
# 反引号里写成命令时**不算子命令名**的第二 token：flag、可选参数、交替简写、占位
_CMD_PLACEHOLDER = ("-", "[", "<", "(", '"', "“", "…", "|", "*", "$")

# 最近一次反引号指针对账的覆盖面读数（取向同 rules_reflection.SCAN：一条"什么都没抓到"的
# 规则与一条"扫错了目录"的规则，输出必须不同）。
SCAN_BACKTICK: dict[str, int] = {}
# 最近一次执行逐文件命中的条数（`--update-doc-pointer-baseline` 收账时的输入）
LAST_BACKTICK_COUNTS: dict[str, int] = {}
LAST_MOVED_COUNTS: dict[str, int] = {}
LAST_TMP_COUNTS: dict[str, int] = {}
LAST_SECTION_COUNTS: dict[str, int] = {}
# 判定 ⑦（小节号）的覆盖面读数（同 SCAN_BACKTICK：跑没跑过必须可区分）
SCAN_SECTION: dict[str, int] = {}


def doc_pointer_readout() -> str:
    """最近一次反引号指针对账的覆盖面读数；没跑过 = 空串（调用方据此判规则有没有跑）。"""
    parts: list[str] = []
    if SCAN_BACKTICK:
        parts.append(" / ".join(f"{k} {v}" for k, v in SCAN_BACKTICK.items()))
    if SCAN_SECTION:
        parts.append(" / ".join(f"{k} {v}" for k, v in SCAN_SECTION.items()))
    return "；".join(parts)


def doc_section_counts() -> dict[str, int]:
    """最近一次「文档小节号」判定的逐文件条数（收账命令的输入；未跑过 = 空表）。"""
    return dict(LAST_SECTION_COUNTS)


def doc_pointer_counts() -> dict[str, int]:
    """最近一次执行逐文件命中的条数（收账命令的输入；未跑过 = 空表）。"""
    return dict(LAST_BACKTICK_COUNTS)


def doc_moved_counts() -> dict[str, int]:
    """最近一次执行"目录搬迁口径"的逐文件条数（与悬空分开计数，收账时一并写回）。"""
    return dict(LAST_MOVED_COUNTS)


def doc_tmp_counts() -> dict[str, int]:
    """最近一次执行「/tmp 口径」的逐文件条数（债-176；收账时与另两档一并写回）。"""
    return dict(LAST_TMP_COUNTS)


# 「基名 → 仓库内全部相对路径」索引，一次扫描多处共用（裸名判据 + 斜杠路径的搬迁容忍）。
_PATH_INDEX: dict[str, set[str]] | None = None


def _repo_path_index() -> dict[str, set[str]]:
    """基名 → 它在项目根目录下的全部相对路径（POSIX、仓库根起）。扫描面同 `_basename_index`。"""
    global _PATH_INDEX
    if _PATH_INDEX is None:
        idx: dict[str, set[str]] = {}
        for d in DOC_POINTER_PATH_ROOTS:
            base = Path(ROOT) / d
            if not base.is_dir():
                continue
            for p in base.rglob("*"):
                if p.is_file():
                    idx.setdefault(p.name, set()).add(p.relative_to(Path(ROOT)).as_posix())
        _PATH_INDEX = idx
    return _PATH_INDEX


@lru_cache(maxsize=None)
def _rel_path_exists(s: str) -> bool:
    """项目路径指针是否**可导航**——容忍目录搬迁，不容忍查无此名与歧义。

    三层判定：① 字面路径在；② 补上已知扩展名后在（`tests/test_scene_config` 就是
    `test_scene_config.cppm`）；③ 都不在，但**末段基名在同一个根目录下唯一命中**。

    ③ 是为 2026-11-12 那笔分层目录搬迁开的（`kdx/` 根下 281 个 `.cppm` 按四库搬进
    `kdx/{base,gfx,scene,frame,app}/`）：指针写的是「模块名 + 落笔当时的目录」，目录那一层
    是装饰，而搬一次目录要跟着改的指针实测 351 处——用户拍板不改文档，故让判据吃基名。
    🔴 只放**唯一命中**：零命中仍悬空；多命中（同名两份）也算悬空——指针的价值是可导航，
    两条落点让人自己挑 = 把护栏哑掉。
    """
    if (Path(ROOT) / s).exists():
        return True
    if any((Path(ROOT) / (s + e)).exists() for e in DOC_POINTER_PATH_EXTS):
        return True
    segs = s.split("/")
    if len(segs) < 2 or segs[0] not in DOC_POINTER_PATH_ROOTS:
        return False
    tail = segs[-1]
    names = {tail} | {tail + e for e in DOC_POINTER_PATH_EXTS if "." not in tail}
    hits = {h for n in names for h in _repo_path_index().get(n, ())
            if h.split("/")[0] == segs[0]}
    return len(hits) == 1


@lru_cache(maxsize=None)
def _moved_target(s: str) -> str | None:
    """字面不存在的斜杠路径 → **唯一**搬迁目标的相对路径；零/多命中 → None。

    与 `_rel_path_exists` 的第③层同一条判据，只是把"命中"本身交出来：存在性判断只需要
    bool，而棘轮要报"现在在哪"。两条口径必须同源，否则会出现"判据说可导航、棘轮说没命中"
    的分裂——所以这里复用 `_repo_path_index`，不另建索引。
    """
    if (Path(ROOT) / s).exists():
        return None
    if any((Path(ROOT) / (s + e)).exists() for e in DOC_POINTER_PATH_EXTS):
        return None
    segs = s.split("/")
    if len(segs) < 2 or segs[0] not in DOC_POINTER_PATH_ROOTS:
        return None
    tail = segs[-1]
    names = {tail} | {tail + e for e in DOC_POINTER_PATH_EXTS if "." not in tail}
    hits = {h for n in names for h in _repo_path_index().get(n, ())
            if h.split("/")[0] == segs[0]}
    return next(iter(hits)) if len(hits) == 1 else None


def _basename_index() -> set[str]:
    """裸名判据的存在性索引 = 各仓库根目录下所有文件的基名（不含 build/ 与 .git/）。

    裸名指针（`` `render_graph.cppm` ``）写的时候不带目录，存在性只能问"全仓有没有这个文件"；
    索引面 = `config.DOC_POINTER_PATH_ROOTS` **再加仓库根散文件**（实测踩过两次：漏了 `logger/`
    把真存在的 `kdxlogger.cppm` 判成悬空、漏了仓库根把 `AGENTS.md` 判成悬空 ×27）。
    """
    out: set[str] = {p.name for p in Path(ROOT).iterdir() if p.is_file()}
    out |= set(_repo_path_index())
    return out


def _bad_backtick_path(span: str, names: set[str]) -> tuple[bool, str | None, str | None]:
    """反引号片段 → (是不是**路径候选**, 磁盘上不存在的判定串或 None, 规范化后的路径或 None)。

    第三项是给「目录搬迁口径」棘轮用的（`_moved_target` 要知道写死的那个串长什么样）。
    它只在**斜杠路径候选**上非空；裸名分支恒 None。

    反引号里绝大多数内容不是路径（实测 24933 个片段里只有约 1500 个像路径），判据必须收窄。
    **排除形态**（逐条都有实测误报作依据，别当保守删掉）：

    - 含空白 / `=`：命令行与配置键（`just reflect`、`aa = "off"`、`shadow_lod = -1`）；
    - 含通配与占位（`_MODE_CHARS`）：`docs/*.md`、`aa_coverage.{h,cpp}`、`<项目目录>`；
    - 含 `xxx` / `yyy`：示例占位（`xxx_impl.cppm`）；
    - 斜杠路径但首段不是项目根：外部与系统路径（`vulkan/vulkan.hpp`、`glm/glm.hpp`、
      `github.com/…`、`~/…`、`C:/…`），以及 `build/…`（构建产物随机器漂，不是源码指针）；
    - 斜杠路径的中间段带扩展名：`kdx/diagnostics.cppm/_impl.cppm` 是「主接口 + 实现单元」
      **两个文件**的简写，不是路径（本仓 7 处，全在 archive）；
    - 裸名但扩展名不是项目自有（`.h` / `.hpp` / `.cpp` / `.glsl` / `.json`）：本仓大量按裸名
      引用**上游与 SDK 文件**（`ShadowMap.cpp` = Filament、`vulkan_core.h` = SDK、
      `callbacks_glsl.h` = FSR vendor），磁盘上本来就没有 ⟹ 判悬空是纯误报，且没有
      "上游文件白名单"这种不漂的真相源可写；
    - 裸名以 `_` / `.` 开头：那是**命名模式**不是文件（`_impl.cppm`、`_schema.lua`、
      `.manifest.json`、`.mesh.slang`）。
    """
    s = span.strip()
    if s.startswith("git:"):
        return False, None, None
    if not s or any(c in s for c in _MODE_CHARS) or "=" in s:
        return False, None, None
    if any(c.isspace() for c in s):
        return False, None, None
    s = _SUFFIX_RX.split(s, maxsplit=1)[0]
    if not s or "xxx" in s.lower() or "yyy" in s.lower():
        return False, None, None
    if "/" in s:
        segs = s.split("/")
        if any("." in seg for seg in segs[:-1]):
            return False, None, None
        if segs[0] not in DOC_POINTER_PATH_ROOTS:
            return False, None, None
        # 存在性 + 搬迁容忍 + 无扩展名补全（`tests/test_scene_config` 指的就是
        # test_scene_config.cppm）全部走 _rel_path_exists，别在这里各抄一遍口径
        return (True, None, s) if _rel_path_exists(s) else (True, s, s)
    if s.startswith(("_", ".")) or Path(s).suffix.lower() not in DOC_POINTER_BARE_EXTS:
        return False, None, None
    return ((True, None, None) if s in names else (True, s, None))


def _bad_backtick_command(span: str, recipes: set[str], subs: set[str]) -> tuple[bool, str | None]:
    """反引号片段 → (是不是**命令候选**, 不在真相源里的判定串或 None)。

    只做 `just X` 与 `imgqa X` 两条：它们有**机器可读的真相源**（Justfile 配方行 /
    imgqa 注册表本体），零歧义。不做"任意命令名存在性"——实测含空格的反引号片段 2872 处、
    首 token 755 种，绝大多数是散文/公式/代码片段（`if (flag)`、`gate = saturate(2 − motion)`、
    `base = ti*3`），没有不漂的外部命令白名单可写，硬做就把护栏变成没人敢写反引号的墙。
    """
    s = span.strip()
    for tool, truth, label in (("just", recipes, "Justfile 配方"),
                               ("imgqa", subs, "imgqa 子命令注册表")):
        if s != tool and not s.startswith(tool + " "):
            continue
        rest = s[len(tool):].strip().split()
        if not rest:
            return False, None
        tok = rest[0]
        # `just cpu [--arms …]` / `just regress ab|floor|burst` / `just run-*` / `imgqa <子命令>`
        # —— 参数位上的占位与交替简写不是配方名
        if tok.startswith(_CMD_PLACEHOLDER) or any(c in tok for c in "*|…()<>"):
            return False, None
        return (True, None) if tok in truth else (
            True, f"{tool} {tok}（{label}里没有这一条）")
    return False, None


def load_doc_pointer_baseline() -> tuple[dict[str, int], str | None]:
    """读反引号指针棘轮基线 → ({rel: 允许条数}, 不可用原因)。

    🔴 与 `tool_baseline.load_baseline`（缺失 → 空表按未登记）**故意不同**：这里的空表会被
    下游读成「零悬空指针」，正是"失效不出声 = 假绿"。缺失 / 坏 JSON / 格式不符一律返回原因串
    （先例 = `check_shader_deps.py::load_byte_offset_baseline`）。
    """
    path = Path(ROOT) / DOC_POINTER_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{DOC_POINTER_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return {}, f"基线文件读不出来：{DOC_POINTER_BASELINE_FILE}（{type(e).__name__}: {e}）"
    if not isinstance(data, dict):
        return {}, f"基线顶层不是 JSON 对象：{DOC_POINTER_BASELINE_FILE}"
    files = data.get("files")
    if not isinstance(files, dict):
        return {}, f"基线缺 `files` 对象（格式不符）：{DOC_POINTER_BASELINE_FILE}"
    bad = sorted(str(k) for k, v in files.items()
                 if isinstance(v, bool) or not isinstance(v, int))
    if bad:
        return {}, f"基线 `files` 有非整数条数（格式不符）：{DOC_POINTER_BASELINE_FILE} 的 {bad[:3]}"
    return {str(k): int(v) for k, v in files.items()}, None


def _load_doc_pointer_section(key: str) -> tuple[dict[str, int], str | None]:
    """读基线文件里的一个分档段（`moved` / `tmp`）→ ({rel: 条数}, 不可用原因)。

    缺失 = 未登记，**不是零**：调用侧据此报「本次未做任何对账」，别把没数读成干净。
    """
    path = Path(ROOT) / DOC_POINTER_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{DOC_POINTER_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return {}, f"基线文件读不出来：{DOC_POINTER_BASELINE_FILE}（{type(e).__name__}: {e}）"
    section = data.get(key) if isinstance(data, dict) else None
    if not isinstance(section, dict):
        return {}, (f"基线缺 `{key}` 段（格式不符）：{DOC_POINTER_BASELINE_FILE}"
                    f"——用 `{DOC_POINTER_UPDATE_CMD}` 重建")
    bad = sorted(str(k) for k, v in section.items()
                 if isinstance(v, bool) or not isinstance(v, int))
    if bad:
        return {}, (f"基线 `{key}` 有非整数条数：{DOC_POINTER_BASELINE_FILE} 的 {bad[:3]}")
    return {str(k): int(v) for k, v in section.items()}, None


def load_doc_pointer_moved_baseline() -> tuple[dict[str, int], str | None]:
    """读"目录搬迁口径"棘轮段（同一基线文件的 `moved`）。缺失 = 未登记，不是零。"""
    return _load_doc_pointer_section(DOC_POINTER_MOVED_KEY)


def load_doc_pointer_tmp_baseline() -> tuple[dict[str, int], str | None]:
    """读「/tmp 口径」棘轮段（同一基线文件的 `tmp`，债-176）。缺失 = 未登记，不是零。"""
    return _load_doc_pointer_section(DOC_POINTER_TMP_KEY)


def load_doc_pointer_section_baseline() -> tuple[dict[str, int], str | None]:
    """读「文档小节号」棘轮段（同一基线文件的 `sections`）。缺失 = 未登记，不是零。"""
    return _load_doc_pointer_section(DOC_POINTER_SECTION_KEY)


def write_doc_pointer_baseline(counts: dict[str, int],
                               moved: dict[str, int] | None = None,
                               tmp: dict[str, int] | None = None,
                               sections: dict[str, int] | None = None) -> str:
    """按当前条数重写棘轮基线（收账）；返回写入路径。

    四档都写：`files`（悬空/命令名）、`moved`（目录搬迁口径）、`tmp`（/tmp 口径，债-176）、
    `sections`（文档小节号，判定 ⑦）。少写一档 = 收账只降一档，下一次又会喊"可下调"
    （或那一档整段被判「未登记」）。
    """
    files = {k: int(v) for k, v in sorted(counts.items())}
    moved_files = {k: int(v) for k, v in sorted((moved or {}).items()) if v > 0}
    tmp_files = {k: int(v) for k, v in sorted((tmp or {}).items()) if v > 0}
    section_files = {k: int(v) for k, v in sorted((sections or {}).items()) if v > 0}
    path = Path(ROOT) / DOC_POINTER_BASELINE_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(
        {"_comment": DOC_POINTER_BASELINE_COMMENT,
         "total": sum(files.values()), "files": files,
         DOC_POINTER_MOVED_KEY: moved_files,
         DOC_POINTER_TMP_KEY: tmp_files,
         DOC_POINTER_SECTION_KEY: section_files},
        ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return DOC_POINTER_BASELINE_FILE


def _truth_source(pattern: str | tuple[str, ...], rx: re.Pattern[str],
                  label: str) -> tuple[set[str], str | None]:
    """解析一个真相源（Justfile 配方 / imgqa 子命令表，路径可 glob / 多 pattern）→ (名字集合, 失效原因)。

    解析出 **0 条**（或 glob 打不到文件）= 真相源格式变了而本规则没跟上 ⟹ 判定 ④ 空跑。
    空跑必须出声（同 `meshlet_spec_checks` 的「constants 块解析不到」纪律），绝不把
    "零命中"读成"全对"。
    """
    patterns = (pattern,) if isinstance(pattern, str) else pattern
    files: list[Path] = []
    for p in patterns:
        files.extend(Path(ROOT).glob(p))
    files = sorted(set(files))
    pattern_label = " / ".join(patterns)
    if not files:
        return set(), f"真相源 {pattern_label} 一个文件都没找到（改名了？）"
    names: set[str] = set()
    for f in files:
        src = read_text(f)
        if src is None:
            return set(), f"真相源 {rel_posix(f)} 读不到"
        for m in rx.finditer(src):
            groups = [g for g in m.groups() if g]
            if groups:
                names.add(groups[0].lstrip("@"))
    if not names:
        return set(), f"真相源 {pattern_label} 解析出 0 条{label}（格式变了？同步改正则，别让判定 ④ 空跑）"
    return names, None


# ─── 判定 ⑥：/tmp 口径（债-176）──────────────────────────────────────────────
# 机器本地临时盘路径：重启即蒸发，当证据出处引用 = 下一个会话读不到（最坏是唯一物证消失）。
# 判据 = 反引号片段（去空白后）以 `/tmp/` 开头。刻意**不**判 `/tmp` 的其它出现形态：
#   · 片段中间（`cp a /tmp/b`、`"/tmp/x"`）= 命令行/代码，不是"出处指针"（同 ③④ 的收窄理由）；
#   · 裸 `/tmp`（无尾斜杠）= 目录名而非某个产物，且本仓实测引用都是具体路径。
_TMP_PREFIX = "/tmp/"
# 判据自检锚点：(片段, 期望是否判)。阳性对照必须在，阴性锚点钉住"不是路径的形态"。
_TMP_POINTER_ANCHORS: tuple[tuple[str, bool], ...] = (
    ("/tmp/opencode/readings/summary.json", True),   # 阳性对照
    ("  /tmp/opencode/log.txt  ", True),             # 去空白后判
    ("docs/mdi_plan.md", False),                     # 仓库内路径不归本条
    ("/home/u/tmp/x.txt", False),                    # 只有**前缀**是 /tmp/ 才算
    ("tmp/opencode/x.log", False),                   # 缺前导斜杠 = 相对路径
    ("cp a /tmp/b", False),                          # 命令行里的 /tmp 不是出处指针
)


def _is_tmp_pointer(span: str) -> bool:
    """判定 ⑥ 的判据本体：反引号片段是不是 /tmp 前缀路径（锚点自检吃同一个）。"""
    return span.strip().startswith(_TMP_PREFIX)


def _backtick_pointer_checks(files: list[str]) -> list[Warning]:
    """判定 ③④⑤⑥ 的驱动：扫反引号片段 → 逐文件计数 → 与棘轮基线比对。"""
    warnings: list[Warning] = []
    # 先自检判定 ⑥ 的判据本体：阳性锚点必须判、阴性锚点必须不判（判据自己也会漂）。
    for sample, want in _TMP_POINTER_ANCHORS:
        if _is_tmp_pointer(sample) != want:
            warnings.append(Warning("tools/checks/rules_text.py", 0,
                f"/tmp 判据自检失败：{sample!r} 期望 {'判' if want else '不判'}", "error"))
    SCAN_BACKTICK.clear()
    if not files:
        SCAN_BACKTICK["文件"] = 0
        return [Warning("tools/checks/config.py", 1,
            "反引号指针对账（§1.7 判定 ③④）**本次未做任何对账**：扫描面为空"
            "（doc_pointer_files() 返回 0 个文件）——「零警告」不是「指针都有效」", "error")]

    recipes, bad_just = _truth_source(DOC_POINTER_JUSTFILE, _JUST_RECIPE_RX, "配方")
    subs, bad_sub = _truth_source(DOC_POINTER_IMGQA_CLI_TABLE, _IMGQA_SUB_RX, "子命令")
    # 真相源坏了只停判定 ④（路径判定照跑），并在下面出声——不许静默把 ④ 读成"已通过"
    cmd_off = bool(bad_just or bad_sub)
    names = _basename_index()

    counts: dict[str, int] = {}
    hits: dict[str, list[tuple[int, str]]] = {}
    moved_counts: dict[str, int] = {}
    moved_hits: dict[str, list[tuple[int, str]]] = {}
    tmp_counts: dict[str, int] = {}
    tmp_hits: dict[str, list[tuple[int, str]]] = {}
    spans = paths = cmds = 0
    path_cache: dict[str, tuple[bool, str | None, str | None]] = {}
    cmd_cache: dict[str, tuple[bool, str | None]] = {}
    for rel in files:
        if rel in DOC_POINTER_EXAMPLE_FILES:
            continue  # 规则全景文档必须原样写出被禁形态（见 config 注释），①② 仍管它
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        for m in _BACKTICK_RX.finditer(src):
            spans += 1
            span = m.group(1)
            # 判定 ⑥（债-176）：反引号里的 /tmp 前缀路径。与 ③④ 分开计数：它不是
            # "仓库里找不到"，而是**根本不在仓库**（机器本地临时盘）⟹ 扫描面结构性看不见它，
            # 这正是本判据存在的理由（存量走同一基线文件的 `tmp` 段棘轮）。
            if span.strip().startswith("/tmp/"):
                line = src.count("\n", 0, m.start()) + 1
                tmp_counts[rel] = tmp_counts.get(rel, 0) + 1
                tmp_hits.setdefault(rel, []).append((line,
                    f"反引号里的 /tmp 路径 {span.strip()}：/tmp 是机器本地临时盘（重启即蒸发），"
                    "下一个会话会把它当权威出处却读不到。要当证据的东西要么**进仓库**"
                    "（小文本/读数表），要么落 `~/program/kdx-artifacts/<日期>_<主题>/` 并在文档里"
                    "写**相对主题名**而不是绝对路径（绝对路径绑这台机器）——债-176"))
            cached = path_cache.get(span)
            if cached is None:
                cached = _bad_backtick_path(span, names)
                path_cache[span] = cached
            cand, bad, pth = cached
            kind = "项目路径"
            if not cand and not cmd_off:
                cached_cmd = cmd_cache.get(span)
                if cached_cmd is None:
                    cached_cmd = _bad_backtick_command(span, recipes, subs)
                    cmd_cache[span] = cached_cmd
                cand, bad = cached_cmd
                kind = "命令"
                pth = None
            if not cand:
                continue
            if kind == "项目路径":
                paths += 1
            else:
                cmds += 1
            if bad is None:
                mv = _moved_target(pth) if pth else None
                if mv:
                    line = src.count("\n", 0, m.start()) + 1
                    moved_counts[rel] = moved_counts.get(rel, 0) + 1
                    moved_hits.setdefault(rel, []).append((line,
                        f"指针写的是搬迁前的目录 {pth}（现为 {mv}）——存在性判据容忍搬迁，"
                        "但读的人看不出它旧；处置是改成现位置，不是来登记额度"))
                continue
            why = (f"反引号里的{kind} {bad} 磁盘上不存在——凭记忆写的指针（先 ls / grep 再写）"
                   if kind == "项目路径" else
                   f"反引号里的命令 {bad}——凭记忆写的子命令/配方名")
            line = src.count("\n", 0, m.start()) + 1
            counts[rel] = counts.get(rel, 0) + 1
            hits.setdefault(rel, []).append((line, why))

    base_total = sum(counts.values())
    LAST_BACKTICK_COUNTS.clear()
    LAST_BACKTICK_COUNTS.update(counts)
    LAST_MOVED_COUNTS.clear()
    LAST_MOVED_COUNTS.update(moved_counts)
    LAST_TMP_COUNTS.clear()
    LAST_TMP_COUNTS.update(tmp_counts)
    baseline, bad_base = load_doc_pointer_baseline()
    SCAN_BACKTICK.update({"文件": len(files) - len(DOC_POINTER_EXAMPLE_FILES),
                          "反例豁免": len(DOC_POINTER_EXAMPLE_FILES),
                          "反引号": spans, "路径候选": paths,
                          "命令候选": cmds, "命中": base_total,
                          "搬迁口径": sum(moved_counts.values()),
                          "tmp 口径": sum(tmp_counts.values()),
                          "基线": sum(baseline.values()) if not bad_base else 0})
    # 🔴 三条"规则空转"失效：扫描面非空却一个反引号都没抓到（正则坏了）、真相源解析出 0 条、
    # 基线不可用。任何一种都不许把"零警告"读成"已对账"。
    if not spans:
        warnings.append(Warning("tools/checks/rules_text.py", 1,
            f"反引号指针对账**本次未做任何对账**：扫了 {len(files)} 个文件却一个反引号片段"
            "都没抓到（_BACKTICK_RX 坏了？）", "error"))
    for bad in (bad_just, bad_sub):
        if bad:
            warnings.append(Warning("tools/checks/rules_text.py", 1,
                f"判定 ④（命令名）**本次未做任何对账**：{bad}", "error"))
    if not names:
        warnings.append(Warning("tools/checks/config.py", 1,
            "判定 ③（裸名指针）**本次未做任何对账**：基名索引为空"
            "（DOC_POINTER_PATH_ROOTS 一个目录都打不到？），别把「零命中」读成「裸名都对」",
            "error"))
    if bad_base:
        warnings.append(Warning(DOC_POINTER_BASELINE_FILE, 1,
            f"反引号指针棘轮**本次未做任何对账**：{bad_base}（当前命中 {base_total} 条未比对）"
            "——先修基线文件，别把「没数」读成「零悬空指针」", "error"))
        return warnings

    for rel in sorted(set(counts) | set(baseline)):
        cur, base = counts.get(rel, 0), baseline.get(rel, 0)
        if rel not in counts:
            if base > 0:
                warnings.append(Warning(rel, 0,
                    f"反引号指针基线仍记 {base} 条但该文件已不在扫描面上（或已清零）——"
                    f"用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
            continue
        if cur > base:  # 未登记按 base=0 处理，同样进这一支
            for line, why in hits[rel]:
                warnings.append(Warning(rel, line, why, "error"))
            if rel not in baseline:
                warnings.append(Warning(rel, 0,
                    f"反引号指针基线未登记：当前 {cur} 条（新文件要显式登记进 "
                    f"{DOC_POINTER_BASELINE_FILE}——但**先确认**这些指针本该存在，"
                    "新增一条的处置是改指针，不是来这里登记额度）", "error"))
            else:
                warnings.append(Warning(rel, 0,
                    f"反引号指针基线上升 {cur} > {base}——处置是把凭记忆写的指针改成真实存在的"
                    f"名字，**不是**改基线（基线只准降；确实清了才用 `{DOC_POINTER_UPDATE_CMD}`）",
                    "error"))
        elif cur < base:
            warnings.append(Warning(rel, 0,
                f"反引号指针可下调 {cur} < {base}——用 `{DOC_POINTER_UPDATE_CMD}` 收账"
                "（悄悄漂移等于没有基线）"))

    # ── 判定 ③ 的第二档：「目录搬迁口径」棘轮 ──
    # 判据③ 刻意容忍搬迁（`_rel_path_exists` 第③层），代价是指针旧了没人知道、再搬一次
    # 就成悬空。这里把"容忍下来的那些"单独计数、只准降：新写一条旧口径即红。
    moved_base, bad_moved = load_doc_pointer_moved_baseline()
    if bad_moved:
        warnings.append(Warning(DOC_POINTER_BASELINE_FILE, 1,
            f"搬迁口径棘轮**本次未做任何对账**：{bad_moved}"
            f"（当前 {sum(moved_counts.values())} 条未比对）", "error"))
        return warnings
    for rel in sorted(set(moved_counts) | set(moved_base)):
        cur, base = moved_counts.get(rel, 0), moved_base.get(rel, 0)
        if rel not in moved_counts:
            if base > 0:
                warnings.append(Warning(rel, 0,
                    f"搬迁口径基线仍记 {base} 条但该文件已清零/不在扫描面——"
                    f"用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
            continue
        if cur > base:
            for line, why in moved_hits[rel]:
                warnings.append(Warning(rel, line, why, "error"))
            warnings.append(Warning(rel, 0,
                f"搬迁口径条数上升 {cur} > {base}——新写指针直接写现位置，基线只准降"
                f"（确实清了才用 `{DOC_POINTER_UPDATE_CMD}`）", "error"))
        elif cur < base:
            warnings.append(Warning(rel, 0,
                f"搬迁口径可下调 {cur} < {base}——用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
    # ── 判定 ⑥：「/tmp 口径」棘轮（债-176）──
    # /tmp 路径结构性不在 ③ 的扫描面里（DOC_POINTER_PATH_ROOTS 只认仓库根起的项目目录），
    # 所以「0 警告」与「43 条悬空」曾经同时成立。单独计数、只准降：新写一条即红，文案指
    # 持久盘约定（给出路），不是只说「不许写」。
    tmp_base, bad_tmp = load_doc_pointer_tmp_baseline()
    if bad_tmp:
        warnings.append(Warning(DOC_POINTER_BASELINE_FILE, 1,
            f"/tmp 口径棘轮**本次未做任何对账**：{bad_tmp}"
            f"（当前 {sum(tmp_counts.values())} 条未比对）", "error"))
        return warnings
    for rel in sorted(set(tmp_counts) | set(tmp_base)):
        cur, base = tmp_counts.get(rel, 0), tmp_base.get(rel, 0)
        if rel not in tmp_counts:
            if base > 0:
                warnings.append(Warning(rel, 0,
                    f"/tmp 口径基线仍记 {base} 条但该文件已清零/不在扫描面——"
                    f"用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
            continue
        if cur > base:
            for line, why in tmp_hits[rel]:
                warnings.append(Warning(rel, line, why, "error"))
            warnings.append(Warning(rel, 0,
                f"/tmp 口径条数上升 {cur} > {base}——把证据产物挪到持久盘并在文档里写相对主题名，"
                f"基线只准降（确实清了才用 `{DOC_POINTER_UPDATE_CMD}`）", "error"))
        elif cur < base:
            warnings.append(Warning(rel, 0,
                f"/tmp 口径可下调 {cur} < {base}——用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
    return warnings



# ─── 判定 ⑦：文档小节号（`docs/x.md §3.2`）────────────────────────────────────
# 动机（2026-12-29）：压缩/重排文档会改小节号，而 ①③ 只判路径存在性 ⟹ 指针"不悬空但翻空"。
# 实测一轮压缩就留下 16 处（rpc §3.1/§3.2、evssm §3.1、compute §7.10–§7.15、denoiser §8.10…），
# 判据必须机器化才挡得住下一轮。
_DOC_SECTION_REF_RX = re.compile(
    r"(?<![\w/.-])(git:)?(docs/[0-9A-Za-z_\u4e00-\u9fff./\-]+?\.md)`?"
    r"\s*(§\s*\d+(?:\.\d+)*(?:\s*/\s*§\s*\d+(?:\.\d+)*)*)")
_SECTION_NUM_RX = re.compile(r"\d+(?:\.\d+)*")
# `§576 行附近` = **行号**惯用法（本仓真实存在，别当小节号），行号不是本节判据的事。
_SECTION_LINE_SUFFIX_RX = re.compile(r"\s*行")
# 编号标题：`## 3.` / `### 3.2` / `## §1 结论`；中文大号 `## 十四、` 单独一支（本仓有一份
# 用中文序号的调研文档，而引用侧写的是 `§14`——不认它就会把有效指针判红）。
_SECTION_HEAD_RX = re.compile(r"^#{2,4}\s+§?\s*(\d+(?:\.\d+)*)\.?\s")
_SECTION_HEAD_CN_RX = re.compile(r"^#{2,4}\s*([一二三四五六七八九十]{1,3})、")
_CN_DIGIT = {"一": 1, "二": 2, "三": 3, "四": 4, "五": 5,
             "六": 6, "七": 7, "八": 8, "九": 9}
_SECTION_INDEX: dict[str, frozenset[str]] = {}
# 判据自检锚点：(样例, 期望目标文档 或 None, 期望号列表 或 None)
_SECTION_REF_ANCHORS: tuple[tuple[str, str | None, list[str] | None], ...] = (
    ("读数 → `docs/rtgi_plan.md` §3.4/§3.5 两处", "docs/rtgi_plan.md", ["3.4", "3.5"]),
    ("git:docs/x.md §3 只在该版本", None, None),           # 历史口径不判
    ("docs/rtgi_plan.md §576 行附近", None, None),         # 行号惯用法不判
    ("§3.2 单独出现（无文档路径）", None, None),           # 裸节号不归本条
)


def _cn_section_number(tok: str) -> int | None:
    """中文序号 → 整数（`一`…`九十九`；本仓只用到 `十四`，但别写成特例）。"""
    if not tok:
        return None
    if tok == "十":
        return 10
    if "十" in tok:
        head, _, tail = tok.partition("十")
        tens = _CN_DIGIT.get(head, None) if head else 1
        ones = _CN_DIGIT.get(tail, None) if tail else 0
        if tens is None or ones is None:
            return None
        return tens * 10 + ones
    return _CN_DIGIT.get(tok)


def _section_ref_hits(src: str) -> list[tuple[int, str, list[str]]]:
    """判定 ⑦ 的判据本体：(行号, 目标文档, 节号链)。锚点自检吃同一个函数。"""
    hits: list[tuple[int, str, list[str]]] = []
    for m in _DOC_SECTION_REF_RX.finditer(src):
        if m.group(1):  # `git:docs/x.md §N` = 明写"指旧版本"，现行文档不该有那节也合法
            continue
        if _SECTION_LINE_SUFFIX_RX.match(src, m.end()):
            continue
        hits.append((src.count("\n", 0, m.start()) + 1, m.group(2),
                     _SECTION_NUM_RX.findall(m.group(3))))
    return hits


def _doc_section_numbers(rel: str) -> frozenset[str] | None:
    """目标文档的编号标题集合（含中文大号归一）；读不到 = None（调用侧跳过，不假装通过）。"""
    cached = _SECTION_INDEX.get(rel)
    if cached is not None:
        return cached
    src = read_text(Path(ROOT) / rel)
    if src is None:
        return None
    nums: set[str] = set()
    for line in src.splitlines():
        m = _SECTION_HEAD_RX.match(line)
        if m:
            nums.add(m.group(1))
            continue
        c = _SECTION_HEAD_CN_RX.match(line)
        if c:
            value = _cn_section_number(c.group(1))
            if value is not None:
                nums.add(str(value))
    _SECTION_INDEX[rel] = frozenset(nums)
    return _SECTION_INDEX[rel]


def _section_sort_key(num: str) -> tuple[int, ...]:
    return tuple(int(x) for x in num.split("."))


def _section_pointer_checks(files: list[str]) -> list[Warning]:
    """判定 ⑦ 的驱动：`docs/x.md §N` 的 N 必须是该文档现存的编号标题 → 与棘轮基线比对。"""
    warnings: list[Warning] = []
    for sample, want_path, want_nums in _SECTION_REF_ANCHORS:
        hits = _section_ref_hits(sample)
        got = (hits[0][1], hits[0][2]) if hits else (None, None)
        if got != (want_path, want_nums):
            warnings.append(Warning("tools/checks/rules_text.py", 0,
                f"小节号判据自检失败：{sample!r} 解析成 {got!r}，期望 "
                f"{(want_path, want_nums)!r}", "error"))
    SCAN_SECTION.clear()
    if not files:
        SCAN_SECTION["文件"] = 0
        return [Warning("tools/checks/config.py", 1,
            "小节号判据（§1.7 判定 ⑦）**本次未做任何对账**：扫描面为空", "error")]
    counts: dict[str, int] = {}
    hits_by_file: dict[str, list[tuple[int, str]]] = {}
    refs = 0
    for rel in files:
        if rel in DOC_POINTER_EXAMPLE_FILES:
            continue
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        for line, target, nums in _section_ref_hits(src):
            if not (Path(ROOT) / target).is_file():
                continue  # ① 已判悬空路径，这里不重复报
            have = _doc_section_numbers(target)
            if have is None:
                continue
            for num in nums:
                refs += 1
                if num in have:
                    continue
                counts[rel] = counts.get(rel, 0) + 1
                listed = ",".join(sorted(have, key=_section_sort_key)[:10]) or "（无编号标题）"
                hits_by_file.setdefault(rel, []).append((line,
                    f"小节指针 {target} §{num} 在该文档里不存在（现有：{listed}"
                    f"{' …' if len(have) > 10 else ''}）——压缩/重排文档会改小节号；改成现行小节号，"
                    f"读数只在旧版本时写 `git:{target} §{num}`"))
    LAST_SECTION_COUNTS.clear()
    LAST_SECTION_COUNTS.update(counts)
    base, bad_base = _load_doc_pointer_section(DOC_POINTER_SECTION_KEY)
    SCAN_SECTION.update({"文件": len(files) - len(DOC_POINTER_EXAMPLE_FILES),
                         "引用": refs, "命中": sum(counts.values()),
                         "基线": sum(base.values()) if not bad_base else 0})
    if not refs:
        warnings.append(Warning("tools/checks/rules_text.py", 1,
            "小节号判据**本次未做任何对账**：扫了文件却一个 `docs/x.md §N` 都没解析出来"
            "（_DOC_SECTION_REF_RX 坏了？）", "error"))
    if bad_base:
        warnings.append(Warning(DOC_POINTER_BASELINE_FILE, 1,
            f"小节号棘轮**本次未做任何对账**：{bad_base}（当前命中 {sum(counts.values())} 条未比对）",
            "error"))
        return warnings
    for rel in sorted(set(counts) | set(base)):
        cur, was = counts.get(rel, 0), base.get(rel, 0)
        if rel not in counts:
            if was > 0:
                warnings.append(Warning(rel, 0,
                    f"小节号基线仍记 {was} 条但该文件已清零/不在扫描面——"
                    f"用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
            continue
        if cur > was:
            for line, why in hits_by_file[rel]:
                warnings.append(Warning(rel, line, why, "error"))
            warnings.append(Warning(rel, 0,
                f"小节号基线上升 {cur} > {was}——处置是把指针改到现存小节，不是改基线"
                f"（基线只准降；确实清了才用 `{DOC_POINTER_UPDATE_CMD}`）", "error"))
        elif cur < was:
            warnings.append(Warning(rel, 0,
                f"小节号可下调 {cur} < {was}——用 `{DOC_POINTER_UPDATE_CMD}` 收账"))
    return warnings


# ─── 判据契约表的「出处指针」有效性（§1.8）────────────────────────────────────

# 出处指针的形态：`tools/imgqa/<文件>` 紧跟一个反引号标识符或「段名」——判据表把它当字符串
# 抄在「钉住：…」里，两种锚点写法都要查（`cmdTemporalTailCamera` 与「判决线」是同一类指针）。
_JUDGMENTS_POINTER_RX = re.compile(
    r"tools/imgqa/([a-z_0-9]+\.(?:cpp|h))\s*(?:`([^`]{1,60})`|「([^」]{2,40})」)")


def judgments_pointer_checks() -> list[Warning]:
    """判据契约表里的 **文件 + 锚点** 出处指针，必须指向该文件里**真实存在**的符号或段名。

    动机（2026-10-11，imgqa 拆 TU 那批）：判据表把"这条判据的口径写在哪个文件的哪段注释"
    抄成字符串，`imgqa check` 原样打印。拆文件把实现搬走后，**文件还在、锚点没了**——
    现有 §1.7 只查 `.md` 路径存在性，管不到这种"指针不悬空但翻空"的失效；实测一次拆文件
    就留下 18 处失效（全在 judgments_table_tail.cpp），闸门全程绿。

    两条判定（均 error 级）：
    1. 指向的 `tools/imgqa/*.{cpp,h}` 磁盘上不存在；
    2. 锚点（剥掉 `()` 与 `::` 右半后）不在该文件文本里 —— 消息里直接给出**当前真正含该
       锚点的文件**，改起来是一次复制不是一次搜索。

    范围只到 `tools/imgqa/`：判据表的职责就是钉住 imgqa 自己的仪器口径。
    """
    warnings: list[Warning] = []
    root = Path(ROOT)
    imgqa = root / "tools/imgqa"
    corpus = {p.name: (read_text(p) or "")
              for p in sorted(imgqa.glob("*.cpp")) + sorted(imgqa.glob("*.h"))}
    tables = [p for pattern in JUDGMENTS_TABLE_GLOBS for p in sorted(imgqa.glob(pattern))]
    for tbl in tables:
        src = read_text(tbl) or ""
        rel = rel_posix(tbl)
        for m in _JUDGMENTS_POINTER_RX.finditer(src):
            target, ref = m.group(1), (m.group(2) or m.group(3))
            line = src[:m.start()].count("\n") + 1
            if target not in corpus:
                warnings.append(Warning(rel, line,
                    f"判据出处指针 {target} 磁盘上不存在——文件已改名或删除，改判据表", "error"))
                continue
            key = ref.replace("()", "").split("::")[0]
            if key in corpus[target]:
                continue
            here = sorted(n for n, t in corpus.items() if key in t)
            warnings.append(Warning(rel, line,
                f"判据出处指针 {target} 里没有 `{ref}`——锚点已搬走，现在在 "
                + ("、".join(here[:3]) if here else "全仓找不到")
                + "（拆文件要连着改判据表，否则 imgqa check 打印的出处翻空）", "error"))
    return warnings


# ─── 纯文本：禁用旧式 Vulkan API（回归护栏）──────────────────────────────────

# 注释/字面量词法 token（保持与旧状态机逐字节等价的边界形态）：
# - 行注释吃掉到换行前（换行本身留在原文里）；块注释吃到 */ 或文件尾；
# - 字符串/字符字面量整段保留（含转义与未闭合到行尾的退化形态），内部的 // 与 /*
#   因此不会被误当注释；raw string 不特殊处理（同旧状态机，当前 kdx/*.cppm 无出现）。
_COMMENT_OR_LITERAL_RX = re.compile(
    r"//[^\n]*"
    r"|/\*.*?(?:\*/|\Z)"
    r'|"(?:\\.|[^"\\])*(?:"|\Z)'
    r"|'(?:\\.|[^'\\])*(?:'|\Z)",
    re.S,
)


@lru_cache(maxsize=4096)
def strip_comments(src: str) -> str:
    """剥离 // 行注释与 /* */ 块注释（字符置空格、换行保留——行号不漂移）。

    字符串/字符字面量内的 // 与 /* 不进注释态（_COMMENT_OR_LITERAL_RX 词法 token）；
    raw string R"(...)" 不特殊处理——当前 kdx/*.cppm 无出现，若未来引入
    含 vk 旧 API 字样的 shader 内嵌源再补。
    进程内按源文 LRU 缓存：同一份源码会被十几条文本规则各剥一次，纯函数结果相同。
    """
    def repl(m: re.Match[str]) -> str:
        s = m.group()
        if s[0] in "\"'":
            return s
        return "".join("\n" if c == "\n" else " " for c in s)

    return _COMMENT_OR_LITERAL_RX.sub(repl, src)


def _build_forbidden_regexes() -> list[tuple[str, re.Pattern[str]]]:
    """token → 带标识符边界的正则（预编译一次）。

    边界是护栏必需（实测）：裸子串匹配会让 bindPipeline 命中项目自己的现代接口
    bindPipelineToAsset（ShaderRegistry，AGENTS.md 现行 API）。边界规则：
    - 左右邻字符不得是 [A-Za-z0-9_]（'.'/'(' ':' 空格 均放行——vk::X 与 cmd->X()
      调用式照抓）；
    - 以 '(' 结尾的 token（pushConstants(）本身即调用签名，只加左边界；
    - 以 '*' 结尾的 token = 显式前缀匹配（去 '*'、**不**加右边界）：结构体族
      （VkVertexInput*）与 sync2 变体（vkCmdBindVertexBuffers2）用，名单里
      只给确定封死的全族（见 config.FORBIDDEN_VULKAN_APIS 注释，防误伤现代名）。
    精确串互不包含现代名（VkDescriptorSetAndBindingMappingEXT 等均不命中）。"""
    out: list[tuple[str, re.Pattern[str]]] = []
    for tok in FORBIDDEN_VULKAN_APIS:
        if tok.endswith("*"):
            out.append((tok, re.compile(r"(?<![A-Za-z0-9_])" + re.escape(tok[:-1]))))
            continue
        esc = re.escape(tok)
        right = "" if not (tok[-1].isalnum() or tok[-1] == "_") else r"(?![A-Za-z0-9_])"
        out.append((tok, re.compile(r"(?<![A-Za-z0-9_])" + esc + right)))
    return out


FORBIDDEN_REGEXES = _build_forbidden_regexes()

# 标识符/限定名扫描（纯文本规则提速：不再每行×60 个正则地跑）；
# FORBIDDEN_REGEXES 保留作不支持 token 形态时的回退与语义对照。
_IDENT_RX = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
_IDENT_CHAIN_RX = re.compile(r"[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_][A-Za-z0-9_]*)*")


def _forbidden_scan_plan() -> tuple[
        dict[str, tuple[str, int]],
        dict[str, tuple[str, int]],
        list[tuple[str, str, int]],
        list[tuple[list[str], str, int]]] | None:
    """名单 → (exact/qualified 表, call 表, 简单前缀表, 限定前缀表)；
    有奇怪 token 形态则 None 回退正则。

    判据与 `_build_forbidden_regexes` 同口径：标识符边界、`*` 前缀、`(` 调用、
    `vk::X` 限定名；限定名匹配允许出现在更长限定名的任意 segment 切片上
    （旧正则的 lookbehind/lookahead 只拦字母数字下划线，冒号是放行的）。
    """
    exact: dict[str, tuple[str, int]] = {}
    calls: dict[str, tuple[str, int]] = {}
    prefixes: list[tuple[str, str, int]] = []
    chain_prefixes: list[tuple[list[str], str, int]] = []
    for idx, tok in enumerate(FORBIDDEN_VULKAN_APIS):
        if tok.endswith("*"):
            base = tok[:-1]
            if _IDENT_RX.fullmatch(base):
                prefixes.append((base, tok, idx))
            elif _IDENT_CHAIN_RX.fullmatch(base):
                chain_prefixes.append((base.split("::"), tok, idx))
            else:
                return None
        elif tok.endswith("("):
            base = tok[:-1]
            if not _IDENT_RX.fullmatch(base):
                return None
            calls[base] = (tok, idx)
        else:
            if not _IDENT_CHAIN_RX.fullmatch(tok):
                return None
            exact[tok] = (tok, idx)
    prefixes.sort(key=lambda x: -len(x[0]))
    chain_prefixes.sort(key=lambda x: -len("::".join(x[0])))
    return exact, calls, prefixes, chain_prefixes


_FORBIDDEN_SCAN_PLAN = _forbidden_scan_plan()


def _line_for_offset(code: str, offset: int) -> int:
    """源码偏移 → 1-based 行号（只在命中时算，避免为每个反引号/候选重扫前缀）。"""
    return code.count("\n", 0, offset) + 1


def _forbidden_hits_in_code(code: str, exempt: bool,
                            plan: tuple[dict[str, tuple[str, int]],
                                        dict[str, tuple[str, int]],
                                        list[tuple[str, str, int]],
                                        list[tuple[list[str], str, int]]]
                            ) -> list[tuple[int, int, str]]:
    """单文件源码 → 按 (行号, 名单序) 排好的 (line, token_idx, token) 命中。"""
    exact, calls, prefixes, chain_prefixes = plan
    hits: dict[tuple[int, int], str] = {}
    for m in _IDENT_CHAIN_RX.finditer(code):
        s = m.group()
        line = None
        matched: list[tuple[str, int]] = []
        if "::" not in s:
            ent = exact.get(s)
            if ent is not None:
                matched.append((ent[0], ent[1]))
            ent = calls.get(s)
            if ent is not None and code[m.end():m.end() + 1] == "(":
                matched.append((ent[0], ent[1]))
            for base, tok, idx in prefixes:
                if s.startswith(base):
                    matched.append((tok, idx))
        else:
            parts = s.split("::")
            for i in range(len(parts)):
                for j in range(i, len(parts)):
                    ent = exact.get("::".join(parts[i:j + 1]))
                    if ent is not None:
                        matched.append((ent[0], ent[1]))
                if i == len(parts) - 1:
                    ent = calls.get(parts[i])
                    if ent is not None and code[m.end():m.end() + 1] == "(":
                        matched.append((ent[0], ent[1]))
                seg = parts[i]
                for base, tok, idx in prefixes:
                    if seg.startswith(base):
                        matched.append((tok, idx))
                for bp, tok, idx in chain_prefixes:
                    end = i + len(bp)
                    if end > len(parts):
                        continue
                    if (parts[i:end - 1] == bp[:-1]
                            and parts[end - 1].startswith(bp[-1])):
                        matched.append((tok, idx))
        for tok, idx in matched:
            if exempt and tok in RT_BOUND_TOKENS:
                continue
            if line is None:
                line = _line_for_offset(code, m.start())
            hits.setdefault((line, idx), tok)
    return [(line, idx, tok) for (line, idx), tok in sorted(hits.items())]


def _raw_vulkan_scan_plan() -> tuple[dict[str, int], bool]:
    """裸 Vulkan 名单全为普通标识符时给快速集合；有奇怪形态则回退旧正则。"""
    idxs: dict[str, int] = {}
    for idx, tok in enumerate(RAW_VULKAN_RESOURCE_APIS):
        if not _IDENT_RX.fullmatch(tok):
            return {}, False
        idxs[tok] = idx
    return idxs, True


_RAW_VULKAN_TOKEN_IDX, _RAW_VULKAN_FAST = _raw_vulkan_scan_plan()


# 模块名解析：`export module X;` / `export module X:part;` / `module X:part;`（分区实现单元）。
# `module;`（全局模块片段）不匹配——它没有模块名。
_MODULE_DECL_RE = re.compile(r"^\s*(?:export\s+)?module\s+([A-Za-z_][\w:]*?)\s*;", re.MULTILINE)


def _module_base(code: str) -> str:
    """本单元所属模块的**基名**（分区 `X:part` → `X`）；解析不出（裸实现文件）→ 空串。"""
    m = _MODULE_DECL_RE.search(code)
    if not m:
        return ""
    return m.group(1).split(":")[0]


def forbidden_vulkan_checks() -> list[Warning]:
    """禁用旧式 Vulkan API 扫描：全部 kdx/*.cppm（排除 kdxvk 包装层与 generated/），
    剥注释后按行匹配名单。

    🔴 **唯一的射程收窄 = 建 RT 管线的那个模块里的 RT 结构性必需 token**（判据与三条理由住在
    `config.RT_PIPELINE_MARKER` / `RT_BOUND_TOKENS` 的注释里，别在这里重新发明）。两点口径：
    ① 钥匙是**代码里真的出现 `RayTracingPipelineCreateInfoKHR`**（剥注释后），不是文件名白名单
       ——在注释里提一句 RT 换不来豁免，那正是"抑制注释"这条路；
    ② 判定的**单位是模块，不是文件**：一个模块只要有任何一个单元建了 RT 管线，它的**全部**单元
       都获得那份窄豁免。理由实测过：`rt_gt` 的管线创建在 `:pipeline` 分区、而经典描述符集与
       `bindDescriptorSets` 在 `:impl` 分区——按文件判定会让**拆文件本身**变成一次护栏回归
       （拆完 impl 里没有 marker 了，豁免当场失效、五条警告复活）。按模块判定既仍然不可伪造
       （要换豁免必须真的在某个模块里建一条 RT 管线），又不惩罚正确的拆分。
    名单里其余 token（render pass / 经典输入装配 / graphics+compute 管线创建）对这类模块
    **照旧全量生效**。
    """
    # 生产入口：读真实文件清单，规则本体交给 _scan_forbidden（锚点喂合成输入走同一个函数）。
    files: dict[str, str] = {}
    for rel in kdx_cppm_files():
        if rel in EXCLUDE_FILES:
            continue
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        files[rel] = src
    return _scan_forbidden(files)


def _scan_forbidden(files: dict[str, str]) -> list[Warning]:
    """规则本体：吃 {仓库相对路径: 源码}，吐警告。

    🔴 **不碰磁盘**，所以射程锚点（`rt_exemption_scope_checks`）能直接喂合成输入进来——
    锚与规则因此**共用同一份实现**，锚不可能验的是一条已经没人走的路径。
    @param files 相对路径 → 源码（含注释，本函数自己剥）
    @return 命中的警告列表（空 = 无违规）
    """
    # 第一遍：读全部单元，记下"哪些模块建了 RT 管线"。
    codes: dict[str, str] = {}
    bases: dict[str, str] = {}
    for rel, src in files.items():
        code = strip_comments(src)
        codes[rel] = code
        bases[rel] = _module_base(code)
    rt_modules = {b for rel, b in bases.items() if b and RT_PIPELINE_MARKER in codes[rel]}
    # 第二遍：标识符级扫描（与旧逐行×regex 同口径；回退路径见 _forbidden_scan_plan）。
    warnings: list[Warning] = []
    if _FORBIDDEN_SCAN_PLAN is not None:
        for rel, code in codes.items():
            exempt = bases[rel] in rt_modules
            for lineno, _idx, tok in _forbidden_hits_in_code(
                    code, exempt, _FORBIDDEN_SCAN_PLAN):
                warnings.append(Warning(rel, lineno, f"{tok}——{FORBIDDEN_VULKAN_MSG}"))
        return warnings
    for rel, code in codes.items():
        exempt = bases[rel] in rt_modules
        for lineno, line in enumerate(code.splitlines(), 1):
            for tok, rx in FORBIDDEN_REGEXES:
                if exempt and tok in RT_BOUND_TOKENS:
                    continue
                if rx.search(line):
                    warnings.append(Warning(rel, lineno, f"{tok}——{FORBIDDEN_VULKAN_MSG}"))
    return warnings


# ─── RT 豁免的射程锚点（护栏的护栏）─────────────────────────────────────────

# 一行"这个单元在建 RT 管线"的标记代码（豁免的唯一钥匙，见 config.RT_PIPELINE_MARKER 的理由）
_RT_MARKER_LINE = "vk::RayTracingPipelineCreateInfoKHR info{};"

# 用例形如 (名字, {路径: 源码}, 必须报出的 token, 必须放行的 token)；None = 该侧不判。
# 🔴 **第一条是探针自身的阳性对照**（非 RT 模块用 bindDescriptorSets 必须报红）：少了它，
# 后面几条"没报"全都无法与"规则根本没跑 / 正则坏了"区分——那正是本项目反复踩的假绿形态。
_RT_EXEMPTION_CASES: tuple[tuple[str, dict[str, str], str | None, str | None], ...] = (
    ("非 RT 模块用 bindDescriptorSets 必须报（阳性对照）",
     {"kdx/probe_a.cppm": "module;\nexport module probe_a;\n"
                          "void f() { cmd.bindDescriptorSets(a); }\n"},
     "bindDescriptorSets", None),
    ("建 RT 管线的模块用 bindDescriptorSets 才放行",
     {"kdx/probe_b.cppm": "module;\nexport module probe_b;\nvoid f() { " + _RT_MARKER_LINE +
                          " cmd.bindDescriptorSets(a); }\n"},
     None, "bindDescriptorSets"),
    ("豁免不含 graphics 管线创建",
     {"kdx/probe_c.cppm": "module;\nexport module probe_c;\nvoid f() { " + _RT_MARKER_LINE +
                          " vkCreateGraphicsPipelines(d, l, 1, &ci, a, &p); }\n"},
     "vkCreateGraphicsPipelines", None),
    ("豁免不含 render pass",
     {"kdx/probe_d.cppm": "module;\nexport module probe_d;\nvoid f() { " + _RT_MARKER_LINE +
                          " VkRenderPass rp; }\n"},
     "VkRenderPass", None),
    ("marker 只出现在注释里换不来豁免（否则等于开'抑制注释'这条路）",
     {"kdx/probe_e.cppm": "module;\nexport module probe_e;\n// " + _RT_MARKER_LINE +
                          "\nvoid f() { cmd.bindDescriptorSets(a); }\n"},
     "bindDescriptorSets", None),
    ("按模块判定：marker 在 :pipeline、经典描述符在 :impl，impl 仍放行（拆文件不该变成护栏回归）",
     {"kdx/probe_f1.cppm": "module;\nexport module probe_f:pipeline;\nvoid f() { " + _RT_MARKER_LINE + " }\n",
      "kdx/probe_f2.cppm": "module;\nmodule probe_f:impl;\nvoid g() { cmd.bindDescriptorSets(a); }\n"},
     None, "bindDescriptorSets"),
)


def rt_exemption_scope_checks() -> list[Warning]:
    """钉住 `FORBIDDEN_VULKAN_APIS` 那条 RT 豁免的**射程**：既没被放宽、也没窄到误伤。

    为什么必须有这条锚：`FORBIDDEN_VULKAN_APIS` 是一条**会静默失效**的规则——豁免判据一旦被
    改坏（最典型：有人把 marker 的判定从"剥注释后"改成"整份文件"，于是任何在注释里提一句
    RT 的文件都能换豁免），全仓 0 警告照样绿，而"0 警告"会被后来者读成"没人偷偷用旧式 API"。
    本锚吃的就是规则本体（`_scan_forbidden`），所以它红 = 规则真的坏了，不是锚与规则漂移。
    @return 锚点失效时逐条 error；全对时空表
    """
    out: list[Warning] = []
    for name, case_files, want, want_absent in _RT_EXEMPTION_CASES:
        hits = {w.msg.split("——")[0] for w in _scan_forbidden(case_files)}
        if want is not None and not any(want in h for h in hits):
            out.append(Warning("tools/checks/config.py", 0,
                f"RT 豁免射程锚点失效：「{name}」没报出 {want} —— 豁免被放宽了，或规则静默失效"
                "（名单不再命中任何东西也是这个症状）", "error"))
        if want_absent is not None and any(want_absent in h for h in hits):
            out.append(Warning("tools/checks/config.py", 0,
                f"RT 豁免射程锚点失效：「{name}」误报 {want_absent} —— 豁免窄了，"
                "会把正确的模块拆分判成违规（后果是有人拿抑制注释绕过去）", "error"))
    return out


# ─── 纯文本：裸 Vulkan 资源生命周期 C API 仅 VAM 包装层（§19）───────────────────

_RAW_VULKAN_REGEXES = tuple(
    (tok, re.compile(rf"(?<!\w){re.escape(tok)}(?!\w)"))
    for tok in RAW_VULKAN_RESOURCE_APIS
)

# 最近一次扫描的覆盖面读数与逐文件命中（收账命令自检用；空读数 = 扫描面没跑起来）
RAW_VULKAN_SCAN_NOTES: dict[str, int] = {}
RAW_VULKAN_LAST_COUNTS: dict[str, int] = {}


def _scan_raw_vulkan(files: dict[str, str], exempt: frozenset[str]) -> dict[str, list[tuple[int, str]]]:
    """剥注释后按标识符边界扫一份源码表 → {文件: [(行号, token)]}。"""
    hits: dict[str, list[tuple[int, str]]] = {}
    if not _RAW_VULKAN_FAST:
        for rel, src in files.items():
            if rel in exempt:
                continue
            found = [(i, tok) for i, line in enumerate(strip_comments(src).splitlines(), 1)
                     for tok, rx in _RAW_VULKAN_REGEXES if rx.search(line)]
            if found:
                hits[rel] = found
        return hits
    for rel, src in files.items():
        if rel in exempt:
            continue
        code = strip_comments(src)
        matched: dict[tuple[int, int], str] = {}
        for m in _IDENT_RX.finditer(code):
            tok = m.group()
            idx = _RAW_VULKAN_TOKEN_IDX.get(tok)
            if idx is None:
                continue
            matched.setdefault((_line_for_offset(code, m.start()), idx), tok)
        if matched:
            hits[rel] = [(line, tok)
                         for (line, _idx), tok in sorted(matched.items())]
    return hits


def raw_vulkan_scan() -> dict[str, list[tuple[int, str]]]:
    """扫 kdx/*.cppm（减 VAM 包装层与 EXCLUDE_FILES）→ 命中表；记读数与计数。"""
    all_cppm = kdx_cppm_files()
    paths = [f for f in all_cppm
             if f not in VAM_WRAPPER_FILES and f not in EXCLUDE_FILES]
    RAW_VULKAN_SCAN_NOTES["files"] = len(paths)
    RAW_VULKAN_SCAN_NOTES["vam_excluded"] = sum(f in VAM_WRAPPER_FILES for f in all_cppm)
    files = {rel: src for rel in paths if (src := read_text(Path(ROOT) / rel)) is not None}
    hits = _scan_raw_vulkan(files, VAM_WRAPPER_FILES)
    RAW_VULKAN_LAST_COUNTS.clear()
    RAW_VULKAN_LAST_COUNTS.update({rel: len(v) for rel, v in hits.items()})
    return hits


def raw_vulkan_readout() -> str:
    """覆盖面读数；空串 = 扫描面没跑起来（收账命令据此拒绝落笔）。"""
    n = RAW_VULKAN_SCAN_NOTES.get("files", 0)
    return (f"{n} 个 .cppm（减 {RAW_VULKAN_SCAN_NOTES.get('vam_excluded', 0)} 个 VAM 包装层）"
            if n else "")


def raw_vulkan_counts() -> dict[str, int]:
    """最近一次执行逐文件命中条数（收账命令的输入）。"""
    return dict(RAW_VULKAN_LAST_COUNTS)


def load_raw_vulkan_baseline() -> tuple[dict[str, int], str | None]:
    """读棘轮基线 → ({文件: 允许条数}, 不可用原因)；空表 / 坏格式不当零额度用。"""
    path = Path(ROOT) / RAW_VULKAN_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{RAW_VULKAN_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return {}, f"基线文件读不出来：{RAW_VULKAN_BASELINE_FILE}（{type(e).__name__}: {e}）"
    if not isinstance(data, dict) or not isinstance(data.get("files"), dict):
        return {}, f"基线顶层或缺 `files` 对象（格式不符）：{RAW_VULKAN_BASELINE_FILE}"
    bad = sorted(str(k) for k, v in data["files"].items()
                 if isinstance(v, bool) or not isinstance(v, int))
    if bad:
        return {}, f"基线 `files` 有非整数条数：{RAW_VULKAN_BASELINE_FILE} 的 {bad[:3]}"
    return {str(k): int(v) for k, v in data["files"].items()}, None


def write_raw_vulkan_baseline(counts: dict[str, int]) -> str:
    """按当前条数重写棘轮基线（收账）；返回写入路径。"""
    files = {k: int(v) for k, v in sorted(counts.items())}
    path = Path(ROOT) / RAW_VULKAN_BASELINE_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(
        {"_comment": RAW_VULKAN_BASELINE_COMMENT,
         "total": sum(files.values()), "files": files},
        ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return RAW_VULKAN_BASELINE_FILE


def _raw_vulkan_warnings(hits: dict[str, list[tuple[int, str]]],
                         baseline: dict[str, int]) -> list[Warning]:
    """命中数 > 基线的文件逐条点名；等于 / 低于基线 = 存量，不报。"""
    warnings: list[Warning] = []
    for rel, found in sorted(hits.items()):
        allowed = baseline.get(rel, 0)
        if len(found) <= allowed:
            continue
        extra = len(found) - allowed
        for lineno, tok in found:
            warnings.append(Warning(rel, lineno,
                f"{tok}——{RAW_VULKAN_MSG}"
                f"（本文件基线 {allowed} 条，现 {len(found)} 条，新增 {extra} 条）", "error"))
    return warnings


def raw_vulkan_resource_checks() -> list[Warning]:
    """§19：裸资源生命周期 C API 只允许在 VAM 包装层；新增命中即 error 高亮。

    失效必须出声：基线读不到 / 扫描面为空 ⟹ 一条 error 明写"本次未执行"，
    绝不把"没数"读成"没人绕开 RAII"（同 §1.7 / §16 的纪律）。
    """
    baseline, err = load_raw_vulkan_baseline()
    if err:
        return [Warning(RAW_VULKAN_BASELINE_FILE, 0,
            f"裸 Vulkan C API 检查**未执行**（{err}）——这不是「没有新增」；"
            f"用 `{RAW_VULKAN_UPDATE_CMD}` 重建基线", "error")]
    hits = raw_vulkan_scan()
    if not raw_vulkan_readout():
        return [Warning(RAW_VULKAN_BASELINE_FILE, 0,
            "裸 Vulkan C API 检查**未执行**：扫描面为空——这不是「没有新增」", "error")]
    return _raw_vulkan_warnings(hits, baseline)


_RAW_VK_PROBE = "void f() { vkCreateBuffer(dev, &info, nullptr, &buf); }\n"

# 锚点形如 (名字, {路径: 源码}, 豁免集, 基线, 必须报出的 token / None = 必须不报)
_RAW_VK_ANCHORS: tuple[tuple[str, dict[str, str], frozenset[str], dict[str, int], str | None], ...] = (
    ("非 VAM 文件裸调必须报", {"kdx/frame/probe.cppm": _RAW_VK_PROBE},
     frozenset(), {}, "vkCreateBuffer"),
    ("VAM 包装层放行", {"kdx/gfx/vk/VmaBuffer.cppm": _RAW_VK_PROBE},
     VAM_WRAPPER_FILES, {}, None),
    ("注释里的 token 不算命中",
     {"kdx/frame/probe.cppm": "// vkCreateBuffer(dev, &info, nullptr, &buf);\n"},
     frozenset(), {}, None),
    ("旧式 API 归上一条规则管，本条不重复报",
     {"kdx/frame/probe.cppm": "void g() { VkDescriptorPool p; vkCmdBindDescriptorSets(c); }\n"},
     frozenset(), {}, None),
    ("名单不许放宽到任意 vkCreate*",
     {"kdx/frame/probe.cppm": "void f() { vkCreateShaderModule(d, &i, nullptr, &m); }\n"},
     frozenset(), {}, None),
    ("命中数 == 基线 = 存量，不报", {"kdx/frame/probe.cppm": _RAW_VK_PROBE},
     frozenset(), {"kdx/frame/probe.cppm": 1}, None),
)


def raw_vulkan_scope_checks() -> list[Warning]:
    """钉住 §19 规则的边界：豁免没被放宽、名单没被拓宽、棘轮没变成恒真。

    阳性对照 = 第一条；少了它，后面几条「没报」无法与「规则根本没跑」区分（同
    rt_exemption_scope_checks 的理由）。本锚吃的是规则本体（_scan_raw_vulkan +
    _raw_vulkan_warnings），所以它红 = 规则真的坏了，不是锚与规则漂移。
    """
    out: list[Warning] = []
    for name, files, exempt, baseline, want in _RAW_VK_ANCHORS:
        ws = _raw_vulkan_warnings(_scan_raw_vulkan(files, exempt), baseline)
        hit = want is not None and any(want in w.msg for w in ws)
        if want is not None and not hit:
            out.append(Warning(RAW_VULKAN_BASELINE_FILE, 0,
                f"裸 Vulkan C API 锚点失效：「{name}」没报出 {want}"
                "——豁免被放宽，或规则静默失效", "error"))
        if want is None and ws:
            out.append(Warning(RAW_VULKAN_BASELINE_FILE, 0,
                f"裸 Vulkan C API 锚点失效：「{name}」误报 {ws[0].msg.split('——')[0]}"
                "——名单、豁免或剥注释被改坏，会把正确写法判成违规", "error"))
    return out


# ─── 纯文本：.slang ByteAddressBuffer 位转纪律（回归护栏）────────────────────

# 文件内声明的字节寻址缓冲变量名（Load/Store 返回 uint 位模式）
_BAB_DECL_RX = re.compile(r"\b(?:RW)?ByteAddressBuffer\s+(\w+)\s*;")
# floatN 名 = ... buf.Load...( 且整行无 asfloat —— 裸赋值 = slang 生成
# ConvertUToF（数值转换非位转），静默出错（2026-10-02 IZB「门开无影」根因①）
_BAB_BARE_LOAD_RX_TMPL = r"\bfloat[234]?\s+\w+\s*=\s*[^;]*\b{name}\.Load[234]?\s*\("


# ─── 纯文本：meshlet 路径规格三方对账（schema ↔ shader ↔ 关系式）─────────────

# mesh stage 的线程数声明：`[numthreads(N, 1, 1)]`，N 允许是字面量或本文件/schema 的常量名
# （★M-3T-b 起两枚 meshlet mesh shader 都写常量名，见各自文件内注释）
_MESH_NUMTHREADS_RX = re.compile(r"\[\s*numthreads\s*\(\s*([A-Za-z_]\w*|\d+)\s*,")
# 文件内的 `const uint 名 = N u?;` 声明（用于把 numthreads 里的标识符还原成数值）
_MESH_CONST_DECL_RX = re.compile(r"\bconst\s+uint\s+(\w+)\s*=\s*(\d+)u?\s*;")


def meshlet_spec_checks() -> list[Warning]:
    """meshlet 路径规格：schema 常量 ↔ .slang 字面量 ↔ 关系式，三方对账。

    ## 为什么反射不够、必须有这条
    `tools/generator.cppm` 对 constants 的原话是「反射端无对应数据，直接由 schema 声明生成」
    ⟹ schema 里的 `constants` **反射不校验**，它只是 C++ 侧的单一声明点。而 meshlet 这批数
    （每任务三角数 85、簇上限 128、段步长 44/48）真正的消费者是**着色器字面量**与
    `render_list_impl.cppm` 的 task 数——schema 漂了反射一声不吭。本规则把"schema 是真相源"
    这句话变成构建期可执行的。

    ## 四段判据（缺一段就有一类漂移隐身）
    1. **数值对账**：schema 常量名若在任一 `.slang` 里以 `const uint <名> = <值>u;` 出现，
       值必须相等（改了 shader 没改 schema、或反之，都红）。
    2. 🔴 **关系对账 ①**（比数值更要命）：`3 × kTaskTris ≤ kMeshletMaxOutputVertices`。
       去索引发射下每任务顶点数 = 3×三角数；这条破了 = mesh shader **越界写顶点输出**，
       不报错、只画垃圾或崩。数值各自"看着都对"而关系破了是真实形态（85→86 就是）。
    3. 🔴 **关系对账 ②**（★M-3T-b 的再武装路径，与关系对账 ① 同族）：任一 `kdx/shaders/*.mesh.slang`
       的 `[numthreads(N, …)]` 之 **N ≤ `kMeshletMaxWorkGroupInvocations`**（= 我们支持的
       设备下限，三机最小值 = NVIDIA 的 128）。
       **为什么规则 1 管不到这一半**：规则 1 是「出现才对账」——它只在 `.slang` 里真出现
       `const uint <schema 常量名> = <值>u;` 时才生效。哪天有人把那个常量删掉、`numthreads`
       直接写回 `256`，规则 1 一声不响；规则 4（死常量）也救不了，因为
       `main_meshlet_tables.cppm::checkMeshletDeviceFit` 永远是该常量的 C++ 侧消费者、它恒
       "被使用" ⟹ 构建全绿，而 NV 上 `vkCreateShadersEXT` 启动就撞
       VUID-RuntimeSpirv-MeshEXT-07295/07298（本批修的就是这个 bug）。本条把**声明的线程数
       本身**纳入射程。取 ≤ 而非 =：其余 mesh shader 本来就远低于上限（`model` /
       `shadow` / `izb_mask` = 32，`light` = 3；内建 cube 那条随该子系统删除，`skybox`
       已随刀②.2 删除），它们不需要恰好等于。
       🔴 **失效必须出声**（同 `rules_layers` 的纪律：失效不出声，"零警告"会被读成"分层干净"）：
       schema 常量缺失、某枚 `.mesh.slang` 解析不到 `[numthreads(…)]`、线程数是个还原不出数值
       的标识符 ⟹ 三种情形都出警告，不许静默跳过本条。
    4. **死常量**：schema 常量既不出现在任何 `.slang`、也不被任何非生成 `.cppm` 使用
       = 本表已漂成小说（生成物 `kdx/generated/` 排除，否则它永远"被使用"）。

    ## 本规则**管不到**的那一半（别把它当设备安全保证）
    `kMeshletMaxOutputVertices = 256` 是**本机实测下限的钉值**，不是设备保证。引擎至今
    **从不运行期查询** `maxMeshOutputVertices`（全仓只出现在注释里）⟹ 换台更低的机器，
    本规则照样全绿而渲染已经坏了。运行期核对 + 不够就回落旧路径 = 挂号项
    （`docs/mdi_plan.md` §17.4）。
    """
    warnings: list[Warning] = []
    schema_rel = "kdx/shaders/meshlet_cull_schema.lua"
    schema_src = read_text(Path(ROOT) / schema_rel)
    if schema_src is None:
        return warnings  # 文件不在 = 别的规则会点名，这里不重复出声

    # ── 解析 schema constants（stdlib-only，不引 lua 解析依赖）──
    const_rx = re.compile(r'\{\s*name\s*=\s*"([A-Za-z_]\w*)"\s*,\s*value\s*=\s*(\d+)\s*\}')
    schema_consts: dict[str, int] = {}
    block = re.search(r"constants\s*=\s*\{(?P<body>.*?)\n    \},", schema_src, re.S)
    if not block:
        # 🔴 失效出声：constants 块整块解析不到 = 本函数四条判据全部空跑（格式变了没同步本规则）。
        # 静默 return 会让"零警告"被读成"规格自洽"（同 rules_layers 的失效必出声纪律）。
        warnings.append(Warning(schema_rel, 1,
            "meshlet schema 的 constants 块整块解析不到（格式变了？同步改 "
            "tools/checks/rules_text.py::meshlet_spec_checks，别让它静默全绿）"))
        return warnings
    for name, value in const_rx.findall(block.group("body")):
        schema_consts[name] = int(value)
    if not schema_consts:
        warnings.append(Warning(schema_rel, 1,
            "meshlet schema 的 constants 块解析出 0 条（格式变了？同步改 "
            "tools/checks/rules_text.py::meshlet_spec_checks，别让它静默全绿）"))
        return warnings

    # ── 收集 .slang 里的同名字面量声明 ──
    decl_rx = {name: re.compile(rf"\bconst\s+uint\s+{name}\s*=\s*(\d+)u?\s*;")
               for name in schema_consts}
    cppm_text: list[tuple[str, str]] = []
    for rel in kdx_tree_files(".cppm"):
        if rel.startswith("kdx/generated/"):
            continue
        text = read_text(Path(ROOT) / rel)
        if text is not None:
            cppm_text.append((rel, text))

    used: set[str] = set()
    for rel in kdx_tree_files(".slang"):
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        stripped = strip_comments(src)
        for name, rx in decl_rx.items():
            for lineno, line in enumerate(stripped.splitlines(), 1):
                hit = rx.search(line)
                if not hit:
                    continue
                used.add(name)
                if int(hit.group(1)) != schema_consts[name]:
                    warnings.append(Warning(rel, lineno,
                        f"meshlet 规格漂移：着色器字面量 {name} = {hit.group(1)}，而 "
                        f"{schema_rel} 的 constants 声明 {name} = {schema_consts[name]}"
                        "（两处必须同改；本表是 meshlet 路径规格的唯一声明点）"))

    for rel, text in cppm_text:
        for name in schema_consts:
            if re.search(rf"\b{name}\b", text):
                used.add(name)

    for name, value in schema_consts.items():
        if name not in used:
            warnings.append(Warning(schema_rel, 1,
                f"meshlet 规格常量 {name} = {value} 无任何消费者（.slang 与手写 .cppm 都不用它）"
                "—— 要么接上消费者，要么删掉；留着会让本表慢慢变成不被校验的散文"))

    # ── 关系对账：去索引发射的硬约束 ──
    tris = schema_consts.get("kTaskTris")
    max_out = schema_consts.get("kMeshletMaxOutputVertices")
    if tris is not None and max_out is not None and 3 * tris > max_out:
        warnings.append(Warning(schema_rel, 1,
            f"meshlet 发射规格破了硬约束：去索引下每任务顶点数 = 3 × kTaskTris = {3 * tris}"
            f" > kMeshletMaxOutputVertices = {max_out} ⟹ mesh shader 越界写顶点输出"
            "（不报错，只画垃圾/崩）。改 kTaskTris 必须同时确认设备上限"))

    # ── 关系对账 ②：mesh stage 声明的线程数 ≤ 设备下限（判据与"为什么规则 1 不够"见 docstring）──
    max_wgi = schema_consts.get("kMeshletMaxWorkGroupInvocations")
    if max_wgi is None:
        warnings.append(Warning(schema_rel, 1,
            "meshlet schema 缺常量 kMeshletMaxWorkGroupInvocations ⟹ 「mesh 线程数 ≤ 设备下限」"
            f"这条对账无上限可比（本批刚为它加判据，别让它空跑）：{schema_rel} 的 constants 补回来"))
        return warnings
    for rel in kdx_tree_files(".slang"):
        if not rel.endswith(".mesh.slang"):
            continue
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        stripped = strip_comments(src)  # 注释里的 numthreads 字样不算声明
        hit = _MESH_NUMTHREADS_RX.search(stripped)
        if not hit:
            warnings.append(Warning(rel, 1,
                "mesh shader 解析不到 `[numthreads(N, …)]`（写法变了？同步改 "
                "tools/checks/rules_text.py::meshlet_spec_checks 的 _MESH_NUMTHREADS_RX）"
                "—— 本条线程数上限判据对它是空跑，别把这种空跑读成通过"))
            continue
        token, lineno = hit.group(1), stripped[:hit.start()].count("\n") + 1
        n: int | None = None
        if token.isdigit():
            n = int(token)
        elif token in schema_consts:
            n = schema_consts[token]
        else:
            # 常量名 → 本文件的 `const uint 名 = Nu;`（两枚 meshlet mesh shader 的形态：
            # 文件级 static const uint 拼写 schema 常量，值由规则 1 另行钉成相等）
            n = {name: int(v) for name, v in _MESH_CONST_DECL_RX.findall(stripped)}.get(token)
        if n is None:
            warnings.append(Warning(rel, lineno,
                f"[numthreads({token}, …)] 的线程数还原不出数值：既不是字面量，也不是 schema 常量，"
                "本文件内也没有 `const uint " + token + " = <值>u;` 声明 ⟹ 本条判据空跑"))
            continue
        if n > max_wgi:
            warnings.append(Warning(rel, lineno,
                f"mesh shader 声明的线程数 {n} > kMeshletMaxWorkGroupInvocations = {max_wgi}"
                f"（{schema_rel}，= 我们支持的设备下限，三机最小值 = NVIDIA 的 maxMeshWorkGroupInvocations）"
                " ⟹ NV 上 vkCreateShadersEXT 撞 VUID-RuntimeSpirv-MeshEXT-07295/07298，"
                "shader 根本建不出来。要么降线程数并循环化覆盖输出（见 meshlet.mesh.slang 的 strided 循环），"
                "要么先重测三机能力矩阵再动 schema"))
    return warnings


def slang_load_bitcast_checks() -> list[Warning]:
    """kdx/shaders/*.slang：floatN 直接 = ByteAddressBuffer.Load…（无 asfloat）→ 警告。

    缓冲名 = **全仓 .slang 声明的并集**（sceneData 声明在 scene.slang、经 import
    跨文件使用——只收本文件声明会漏掉主犯，首版实测踩过）。同名异型（如某文件把
    同名声明成 Texture2D）理论上会误报，全仓现状无此撞名；撞了再收紧。
    StructuredBuffer 全仓未用（用了会带模板参数 <T>，正则不匹配）。
    跨行赋值不追（本仓 shader 无此写法，出现即漏报——lint 取窄不误报是自觉取舍）。
    """
    warnings: list[Warning] = []
    srcs = {}
    for rel in kdx_tree_files(".slang"):
        src = read_text(Path(ROOT) / rel)
        if src is not None:
            srcs[rel] = src
    names = {n for src in srcs.values() for n in _BAB_DECL_RX.findall(src)}
    rxs = [re.compile(tmpl.format(name=n)) for n, tmpl in
        ((n, _BAB_BARE_LOAD_RX_TMPL) for n in names)]
    for rel, src in srcs.items():
        for lineno, line in enumerate(strip_comments(src).splitlines(), 1):
            if "asfloat" in line:
                continue
            if any(rx.search(line) for rx in rxs):
                warnings.append(Warning(rel, lineno,
                    "ByteAddressBuffer.Load 返回 uint 位模式——floatN 裸赋值会被 slang "
                    "降低成 ConvertUToF（数值转换非位转，静默出错）；须 asfloat(buf.Load…)"))
    return warnings


# ─── 程序化图案：三因子必须透传 + 底色禁绝对颜色常量（§21）────────────────────

# float3 的**纯数值**三元组。表达式（float3(luma)、float3(-grad.x, …)）不算：
# 相对派生写出来是乘子表达式，绝对色才是一串裸数字。允许 `.5` 与 `1.` 写法，
# 不认科学计数法 / 带符号分量（本仓现状没有；负分量本来就 < 下限，判不出颜色）。
_FLOAT3_NUM = r"(?:\d+\.?\d*|\.\d+)"
_FLOAT3_TRIPLE_RX = re.compile(
    rf"float3\(\s*({_FLOAT3_NUM})[fF]?\s*,\s*({_FLOAT3_NUM})[fF]?\s*,"
    rf"\s*({_FLOAT3_NUM})[fF]?\s*\)")
# 图案 struct 与它的求值函数（只认 `struct X : IPattern` 这一种形态）。
_PATTERN_STRUCT_RX = re.compile(r"\bstruct\s+(\w+)\s*:\s*IPattern\b")
_PATTERN_EVAL_RX = re.compile(r"\bSurfaceSample\s+eval\s*\(")

SCAN_PROCEDURAL_PATTERN: dict[str, int] = {}


def procedural_pattern_readout() -> str:
    """最近一次程序化图案检查的覆盖面读数；没跑过 = 空串（调用方据此判规则有没有跑）。"""
    if not SCAN_PROCEDURAL_PATTERN:
        return ""
    return " / ".join(f"{k} {v}" for k, v in SCAN_PROCEDURAL_PATTERN.items())


def _match_delim(src: str, open_idx: int, open_ch: str, close_ch: str) -> int | None:
    """从 open_idx 处的开定界符找配对的闭定界符下标；不闭合 = None。

    只做括号计数，不认字符串/字符字面量：调用点是剥过注释的 .slang 图案文件，
    体内没有带括号的字符串（真出现了会以「解析失败」error 出声，不会静默错判）。
    """
    depth = 0
    for i in range(open_idx, len(src)):
        if src[i] == open_ch:
            depth += 1
        elif src[i] == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return None


def _pattern_factor_warnings(code: str) -> tuple[list[Warning], dict[str, tuple[str, ...]]]:
    """§21 ①：每个图案 eval 的**函数体**必须引用 baseColor / roughness / metallic。

    只数函数体内的标识符：形参声明在签名里，天然不算；注释已在 code 里剥掉。
    语义豁免只认 `config.PROCEDURAL_PATTERN_FACTOR_EXEMPT` 的具名条目（图案名 + 理由），
    不提供宽泛跳过。返回 (警告, {检查过的图案名: 缺的因子})；空元组 = 该项通过。
    """
    warnings: list[Warning] = []
    missing_by: dict[str, tuple[str, ...]] = {}
    for m in _PATTERN_STRUCT_RX.finditer(code):
        name, line = m.group(1), code[:m.start()].count("\n") + 1
        if name in PROCEDURAL_PATTERN_FACTOR_EXEMPT:
            continue
        missing_by[name] = ()  # 先按通过登记；解析失败只出 error，不静默丢出名单
        struct_open = code.find("{", m.end())
        struct_end = (_match_delim(code, struct_open, "{", "}")
                      if struct_open >= 0 else None)
        if struct_end is None:
            warnings.append(Warning(PROCEDURAL_PATTERNS_FILE, line,
                f"图案 {name} 的 struct 体解析不到闭合括号（写法变了？同步改 "
                "tools/checks/rules_text.py::_pattern_factor_warnings）"
                "——本条对它是空跑，别把空跑读成通过", "error"))
            continue
        struct_body = code[struct_open:struct_end]
        ev = _PATTERN_EVAL_RX.search(struct_body)
        if ev is None:
            warnings.append(Warning(PROCEDURAL_PATTERNS_FILE, line,
                f"图案 {name} 里找不到 `SurfaceSample eval(`（写法变了？）"
                "——三因子判据对它是空跑", "error"))
            continue
        fn_open = struct_body.find("{", ev.end())
        fn_end = (_match_delim(struct_body, fn_open, "{", "}")
                  if fn_open >= 0 else None)
        if fn_end is None:
            warnings.append(Warning(PROCEDURAL_PATTERNS_FILE, line,
                f"图案 {name} 的 eval 函数体解析不到（写法变了？）"
                "——三因子判据对它是空跑", "error"))
            continue
        fn_body = struct_body[fn_open:fn_end]
        missing = tuple(f for f in PROCEDURAL_PATTERN_FACTORS
                        if not re.search(rf"\b{f}\b", fn_body))
        missing_by[name] = missing
        if missing:
            warnings.append(Warning(PROCEDURAL_PATTERNS_FILE, line,
                f"图案 {name} 的 eval 没有用到材质因子 {'、'.join(missing)}"
                "——图案只该决定空间结构，不该拒绝材质作者给的值（让因子透传或参与调制；"
                "确实语义上不用的，在 config.PROCEDURAL_PATTERN_FACTOR_EXEMPT 具名登记理由）"))
    return warnings, missing_by


def _enclosing_call(text: str, pos: int) -> str | None:
    """text 的 pos 处实参所属的最内层调用名；找不到 = None。

    括号计数向左扫：成对的括号组是同级表达式，跳过；第一个「未配对的开括号」才是包围者。
    跨行也成立（扫的是整份文本）——本仓图案的调用写全在一行，但不是判据依赖这一点。
    """
    depth = 0
    for i in range(pos - 1, -1, -1):
        if text[i] == ")":
            depth += 1
        elif text[i] == "(":
            if depth == 0:
                m = re.search(r"([A-Za-z_]\w*)\s*$", text[max(0, i - 80):i])
                return m.group(1) if m else None
            depth -= 1
    return None


def _color_literal_warnings(code: str) -> tuple[list[Warning], int, int]:
    """§21 ②：底色禁止绝对颜色常量（float3 数值三元组三分量全 ∈ [0.03, 0.98]）。

    结构排除：三元组是 `config.PROCEDURAL_COLOR_WEIGHT_CALLS`（目前只有 dot）的实参
    = 亮度权重/方向，不是颜色。排除按**外层调用名**，不按行、不按逐条名单。
    返回 (警告, 扫到的三元组数, 落在区间内的三元组数)。
    """
    warnings: list[Warning] = []
    triples = in_range = 0
    for m in _FLOAT3_TRIPLE_RX.finditer(code):
        triples += 1
        vals = [float(g) for g in m.groups()]
        if not all(PROCEDURAL_COLOR_MIN <= v <= PROCEDURAL_COLOR_MAX for v in vals):
            continue
        in_range += 1
        if _enclosing_call(code, m.start()) in PROCEDURAL_COLOR_WEIGHT_CALLS:
            continue
        warnings.append(Warning(PROCEDURAL_PATTERNS_FILE,
            code[:m.start()].count("\n") + 1,
            f"绝对颜色常量 {' '.join(m.group(0).split())}（三分量全在 "
            f"[{PROCEDURAL_COLOR_MIN}, {PROCEDURAL_COLOR_MAX}]）"
            "——底色必须从材质底色相对派生（乘一个至少一分量 ≥1 的乘子，或先按 "
            "baseColor 亮度派生再加权）；写死绝对色会在别的底色上露出不属于它的色相"
            "（skill kdx-procedural-texture §1）"))
    return warnings, triples, in_range


# 合成夹具（判据的判据）：每条同时断言「该报的报」与「不该报的不报」。
# 形态 = (名字, 源码, ①期望的 {图案: 缺因子}, ②期望绝对色条数)。
_PROCEDURAL_FIXTURES: tuple[tuple[str, str, dict[str, tuple[str, ...]], int], ...] = (
    ("三因子透传 + 相对乘子 ⟹ 两条都干净",
     "struct Good : IPattern {\n"
     "    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic) {\n"
     "        float3 albedo = baseColor * float3(1.03, 1.00, 0.95);\n"
     "        return makeSurface(albedo, roughness * 0.9, metallic, float3(0.0, 0.0, 1.0));\n"
     "    }\n"
     "};\n", {"Good": ()}, 0),
    ("拒绝材质因子（Thatch 旧形态：形参在、函数体不用）",
     "struct Bad : IPattern {\n"
     "    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic) {\n"
     "        return makeSurface(baseColor, 0.85 + 0.15 * uv.x, 0.0, float3(0.0, 0.0, 1.0));\n"
     "    }\n"
     "};\n", {"Bad": ("roughness", "metallic")}, 0),
    ("亮度权重 dot 不是颜色 ⟹ 结构排除",
     "float luma = dot(baseColor, float3(0.299, 0.587, 0.114));\n", {}, 0),
    ("同一行：dot 权重放过、旁边的绝对色照报",
     "float3 c = dot(baseColor, float3(0.2, 0.7, 0.1)) + float3(0.1, 0.2, 0.3);\n", {}, 1),
    ("真绝对色（Brick 砂浆旧形态）",
     "float3 mortar = baseColor * 0.55 + float3(0.05, 0.048, 0.044);\n", {}, 1),
    ("几何常数与区间外乘子不算绝对色",
     "float3 n = float3(0.0, 0.0, 1.0);\n"
     "float3 rust = substrate * float3(1.05, 0.60, 0.38);\n", {}, 0),
    ("注释里的绝对色不算（先剥注释）",
     "// float3 old = float3(0.16, 0.15, 0.14);\n", {}, 0),
)


def _procedural_selftest() -> str | None:
    """跑合成夹具 → 不符时返回一句人话（None = 全对）。"""
    for i, (name, text, want_missing, want_colors) in enumerate(_PROCEDURAL_FIXTURES, 1):
        code = strip_comments(text)
        _factor_ws, missing_by = _pattern_factor_warnings(code)
        color_ws, _triples, _in_range = _color_literal_warnings(code)
        if missing_by != want_missing:
            return f"夹具 {i}（{name}）期望缺因子 {want_missing}，实得 {missing_by}"
        if len(color_ws) != want_colors:
            return (f"夹具 {i}（{name}）期望绝对色 {want_colors} 条，"
                    f"实得 {len(color_ws)} 条")
    return None


def procedural_pattern_checks() -> list[Warning]:
    """§21：程序化图案的两条文本判据（三因子必须透传 + 底色禁绝对颜色常量）。

    扫描面 = `config.PROCEDURAL_PATTERNS_FILE` 单个 .slang，先剥注释（行号不漂）。
    这是**会静默失效**的规则（正则漂了 = 零命中 = 看起来全绿），所以：
    规则本体先跑合成夹具；夹具失败 / 文件读不到 / 图案解析出 0 个 / float3 三元组
    扫出 0 条 ⟹ 一律 error 明写「本次未做任何对账」，绝不把「没数」读成「图案都守约」。
    """
    SCAN_PROCEDURAL_PATTERN.clear()  # 先清：早退时不许留上一轮的数被读成本轮读数
    bad = _procedural_selftest()
    if bad:
        return [Warning("tools/checks/rules_text.py", 1,
            f"程序化图案规则自检失败：{bad}——规则本体已不可信，本次**未做任何对账**"
            "（先修 _pattern_factor_warnings / _color_literal_warnings，"
            "别把「零警告」读成「图案都守约」）", "error")]
    src = read_text(Path(ROOT) / PROCEDURAL_PATTERNS_FILE)
    if src is None:
        return [Warning(PROCEDURAL_PATTERNS_FILE, 0,
            f"程序化图案检查**未执行**：{PROCEDURAL_PATTERNS_FILE} 读不到（改名/搬走了？"
            "同步改 tools/checks/config.py）——「零警告」不是「图案都守约」", "error")]
    code = strip_comments(src)
    factor_ws, missing_by = _pattern_factor_warnings(code)
    color_ws, triples, in_range = _color_literal_warnings(code)
    SCAN_PROCEDURAL_PATTERN.update({
        "图案": len(missing_by),
        "三因子缺": sum(1 for v in missing_by.values() if v),
        "float3 三元组": triples,
        "区间内": in_range,
        "绝对色": len(color_ws),
    })
    warnings = factor_ws + color_ws
    if not missing_by:
        warnings.append(Warning(PROCEDURAL_PATTERNS_FILE, 1,
            "三因子检查**未做任何对账**：一个 `struct X : IPattern` 都没解析到"
            "（写法变了？），别把「零警告」读成「每个图案都用满了三因子」", "error"))
    if triples == 0:
        warnings.append(Warning(PROCEDURAL_PATTERNS_FILE, 1,
            "绝对颜色检查**未做任何对账**：一个 float3 数值三元组都没扫到"
            "（_FLOAT3_TRIPLE_RX 坏了？）", "error"))
    return warnings


# ─── AGENTS「其他文档」条目禁状态摘要（§1.9）──────────────────────────────────

_AGENTS_SECTION_HEAD_RX = re.compile(
    rf"^## {re.escape(AGENTS_DOC_INDEX_SECTION)}[^\n]*\n", re.M)
_AGENTS_DATE_RX = re.compile(r"20\d{2}-\d{2}-\d{2}")
_AGENTS_BATCH_RX = re.compile(r"批\s*\d+(?:\.\d+)?")


def agents_index_status_checks() -> list[Warning]:
    """AGENTS「其他文档」的**索引条目**里不得出现日期 / 批次号 / 进度状态词。

    **立论**：条目里写日期 / 批次 / 进度 = 同一状态开第二份副本，而副本必然漂——推进文档的人不会
    记得同步 AGENTS，**漏一次就永久错**。实测抓到两条已漂且方向是误导：一条把文档明写的「非反转」
    写成「已反转」，一条把已恢复推进的轴写成「挂起」。
    §1.6 只对账**文件名** ⟹ 加挂号有构建奖励、摘要过期零惩罚 = 单向棘轮。本条把「摘要会漂」
    从节规变成机器判据（判据不判"该不该写这条"，只判"是不是状态副本"）。

    **判定**（warning 级）：本节 bullet 行命中 ① `20YY-MM-DD` ② `批 N[.M]` ③
    `config.AGENTS_INDEX_STATUS_WORDS` 任一项。**`>` 引言块豁免**——那里是规则说明区，写日期
    属于论证不属于状态（本节自己的「教训写哪（2026-10-08 换轨…）」就是这条豁免的活体反向用例：
    它必须恒为静默）。

    **失效出声**（error 级）：AGENTS 读不到 / 找不到本节 ⟹ 本节被改名或删掉会让护栏**静默变瞎**，
    而"零警告"会被读成"摘要干净"（同 §1.6 / §5 / §8 的取向）。
    """
    agents = read_text(Path(ROOT) / AGENTS_FILE)
    if agents is None:
        return [Warning(AGENTS_FILE, 1,
            f"读不到 {AGENTS_FILE}——索引状态摘要检查**无法执行**（这不是「摘要干净」）", "error")]
    head = _AGENTS_SECTION_HEAD_RX.search(agents)
    if head is None:
        return [Warning(AGENTS_FILE, 1,
            f"找不到「## {AGENTS_DOC_INDEX_SECTION}」节——本节被改名/删除会让本规则静默变瞎，"
            "要么把节改回来、要么同步 config.AGENTS_DOC_INDEX_SECTION", "error")]
    body = agents[head.end():]
    nxt = re.search(r"^## ", body, re.M)
    if nxt:
        body = body[:nxt.start()]
    head_line = agents[:head.end()].count("\n")
    warnings: list[Warning] = []
    for offset, line in enumerate(body.splitlines(), 1):
        if not line.strip() or line.lstrip().startswith(">"):
            continue  # 空行 / 引言块 = 规则说明区，不判
        hits: list[str] = []
        if date := _AGENTS_DATE_RX.search(line):
            hits.append(f"日期 `{date.group(0)}`")
        if batch := _AGENTS_BATCH_RX.search(line):
            hits.append(f"批次号 `{batch.group(0)}`")
        hits += [f"状态词 `{w}`" for w in AGENTS_INDEX_STATUS_WORDS if w in line]
        if hits:
            warnings.append(Warning(AGENTS_FILE, head_line + offset,
                "「其他文档」条目写状态摘要（" + "、".join(hits) + "）——状态只住文档头部，"
                "本节只写「什么时候该读它」与「读哪一节省钱」；文档一推进这条就静默变错"
                "（写法 → skill kdx-doc-placement）"))
    return warnings


# ─── 已退役配置键的「可执行配方」对账（§1.10）─────────────────────────────────

# 围栏定界行（``` 或 ~~~，允许缩进）。定界行本身**不算**块内。
_FENCE_RX = re.compile(r"^\s*(?:```|~~~)")
# 反引号片段（单行、上限 200 字符——判定 ③ 的片段是一条完整命令，比 §1.7 的 120 要宽）
_RETIRED_BACKTICK_RX = re.compile(r"`([^`\n]{1,200})`")

# 最近一次对账的覆盖面读数（取向同 §7 / §10：「没数」与「数出 0 条」必须一眼可分）
SCAN_RETIRED_KEY: dict[str, int] = {}

# 现代入口（消息里给的是**今天真能跑**的形态：`--gbuf` 见 tools/smoke.py，`/shot` 族见
# kdx/capture_sink.cppm；旧键的运行时响声 = tools/smoke.py::patch_lua 的「键命中 ≠ 1 即 FAIL」）
_RETIRED_KEY_MODERN = ("G-buffer 直读 = `--gbuf N`（→ `POST /shot {\"gbuf\": N}`），"
                       "截图 = RPC `/shot` / `/shotburst`（模块 `capture_sink`）")


def retired_config_key_readout() -> str:
    """最近一次退役键配方对账的覆盖面读数；没跑过 = 空串（调用方据此判规则有没有跑）。"""
    if not SCAN_RETIRED_KEY:
        return ""
    return " / ".join(f"{k} {v}" for k, v in SCAN_RETIRED_KEY.items())


def _retired_key_hits(text: str, *, markdown: bool) -> list[tuple[int, str]]:
    """一段文本 → [(行号, 命中形态)]。**纯函数**（不碰磁盘，合成夹具直接喂它）。

    只判四种「抄下来就能执行」的形态（① 围栏代码块 ② 围栏外行首命令 ③ 反引号里的 `--set `
    参数 ④ 代码注释里的命令），**散文与表格历史一律不判**：那些句子是「当年跑过什么」的记录，
    把它们判红只会逼人删掉实测凭据、或放宽判据——两者都比漏报贵。判据全文 → §1.10。
    """
    out: list[tuple[int, str]] = []
    in_fence = False
    for n, raw in enumerate(text.splitlines(), 1):
        stripped = raw.strip()
        if markdown and _FENCE_RX.match(raw):
            in_fence = not in_fence
            continue
        toks = [t for t in RETIRED_CONFIG_KEYS if t in raw]
        if not toks:
            continue
        if markdown:
            if in_fence:
                out.append((n, "围栏代码块内"))
                continue
            if stripped.startswith(RETIRED_KEY_CMD_PREFIXES):
                out.append((n, "行首命令"))
                continue
            # ③ 只在「这行不是在解释删除」时才判——见 config.RETIRED_KEY_EXPLAIN_WORDS
            if any(w in raw for w in RETIRED_KEY_EXPLAIN_WORDS):
                continue
            for m in _RETIRED_BACKTICK_RX.finditer(raw):
                frag = m.group(1).strip()
                if frag.startswith("--set ") and any(t in frag for t in toks):
                    out.append((n, "反引号里的 `--set ` 参数"))
                    break
        elif (stripped.startswith(RETIRED_KEY_COMMENT_PREFIXES)
              and any(h in raw for h in RETIRED_KEY_EXEC_HINTS)):
            out.append((n, "代码注释里的命令"))
    return out


# 合成夹具（判据的判据）：四条各钉一种形态，**连命中形态一起断言**——只断条数的话，围栏状态机
# 坏掉时夹具 ① 会改由「行首命令」命中而照样通过，规则本体已死而自检全绿。
_RETIRED_KEY_FIXTURES: tuple[tuple[str, bool, list[tuple[int, str]]], ...] = (
    ("```bash\npython3 tools/smoke.py shot --set diagnostics:dump_gbuf=3\n```\n", True,
     [(2, "围栏代码块内")]),
    ("工具侧 `--set diagnostics:dump_gbuf=N` 那枚兼容别名一并删成 `--gbuf N`\n", True, []),
    ("just shot --set llm_debug=true\n", True, [(1, "行首命令")]),
    ("```bash\njust smoke --name base --aa off\n```\n", True, []),
)


def _retired_key_selftest() -> str | None:
    """跑合成夹具 → 不符时返回一句人话（None = 全对）。"""
    for i, (text, markdown, want) in enumerate(_RETIRED_KEY_FIXTURES, 1):
        got = _retired_key_hits(text, markdown=markdown)
        if got != want:
            return (f"夹具 {i}（`{text.splitlines()[0][:56]}`）期望命中 {want}，"
                    f"实得 {got}")
    return None


def _retired_key_files() -> tuple[list[str], str | None]:
    """扫描面 = `doc_pointer_files()` 再减冻结/反例面 → (文件, 失效原因)。"""
    files = doc_pointer_files()
    if not files:
        return [], "`fs.doc_pointer_files()` 返回 0 个文件（扫描面配置坏了？）"
    kept = [r for r in files
            if not r.startswith(RETIRED_KEY_EXCLUDE_DIRS)
            and r not in RETIRED_KEY_EXAMPLE_FILES]
    if not kept:
        return [], (f"减掉排除面 {RETIRED_KEY_EXCLUDE_DIRS} 之后为空"
                    "（排除面写宽了？）")
    return kept, None


def retired_config_key_checks() -> list[Warning]:
    """文档/注释里的**可执行配方**不得还在用已删除的配置键（`config.RETIRED_CONFIG_KEYS`）。

    **立论**：截图通路收敛删了 `llm_debug` / `llm_shot.*` / `diagnostics.dump_gbuf`，键没了，
    抄键的配方还在。§1.7 只查「路径存不存在」，**不认识符号名** ⟹ 一条今天跑不通的 bash 配方
    在全仓零警告下活着（实测抓到 `docs/mdi_plan.md` 的逐通道出图配方、`docs/phase15_plan.md`
    的表格）。运行时确实有响声（`patch_lua` 的「键命中 ≠ 1 即 FAIL」护栏），但那响声发生在**跑的人**
    机器上，而错配方在文档里等着下一个人抄——护栏的取向是「让错的东西编不过 > 让错的东西被看见」，
    这条就是把「被看见」提前到写下的那一刻。

    **只判四种可执行形态**（判定与豁免词 → `_retired_key_hits`；散文与表格历史**不判**的理由写在
    那里，不重复一遍）：均 error 级，消息给出**现代入口**。

    **判据的判据**：规则本体先跑四条合成夹具（围栏命中 / 收账散文放过 / 行首命令命中 / 干净块
    放过），任一不符 ⟹ 直接返回一条 error 声明「本次未做任何对账」。理由：这条规则的失效形态是
    **静默零命中**（状态机坏了就什么都判不出），而"零警告"正是它要保护的东西。

    **失效必须出声**（同 §1.7 / §10 的纪律）：扫描面为空 / 一个围栏代码块都没有 / 某 md 的围栏
    定界行是奇数（后半篇会被读成"全在代码块里"）⟹ error，绝不把"没数"读成"配方都新"。
    """
    SCAN_RETIRED_KEY.clear()  # 🔴 先清：早退路径若留着上一轮的数，读数会被读成「本轮扫过了」
    bad = _retired_key_selftest()
    if bad:
        SCAN_RETIRED_KEY["文件"] = 0
        return [Warning("tools/checks/rules_text.py", 1,
            f"retired_config_key 规则自检失败：{bad}——规则本体已不可信，本次**未做任何对账**"
            "（先修 `_retired_key_hits`，别把「零警告」读成「配方都还跑得通」）", "error")]

    files, why_empty = _retired_key_files()
    if why_empty:
        SCAN_RETIRED_KEY["文件"] = 0
        return [Warning("tools/checks/config.py", 1,
            f"退役配置键配方对账（§1.10）**本次未做任何对账**：{why_empty}"
            "——「零警告」不是「配方都还跑得通」", "error")]

    warnings: list[Warning] = []
    fences = 0
    hits = 0
    unreadable = 0
    for rel in files:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            # 少扫一个文件不是「少一条警告」而是「覆盖面小了一格」——记进读数，别静默跳过
            unreadable += 1
            continue
        markdown = rel.endswith(".md")
        lines = src.splitlines()
        if markdown:
            marks = sum(1 for ln in lines if _FENCE_RX.match(ln))
            fences += marks // 2
            if marks % 2:  # 奇数 ⟹ 状态机从那条定界行起把后半篇全读成"块内"
                warnings.append(Warning(rel, 1,
                    f"围栏定界行（``` / ~~~）共 {marks} 行 = 奇数，有一处没闭合——本规则会把"
                    "它之后的整篇读成「在代码块里」，判定 ①②③ 在这个文件上不可信", "error"))
        for line, kind in _retired_key_hits(src, markdown=markdown):
            hits += 1
            toks = "、".join(f"`{t}`" for t in RETIRED_CONFIG_KEYS
                             if t in lines[line - 1])
            warnings.append(Warning(rel, line,
                f"{kind}还在用已删除的配置键 {toks}——这条配方今天跑不通。{_RETIRED_KEY_MODERN}。"
                "旧键今天会被 `patch_lua` 的「键命中 0 次」拦下（响声会响），**但配方本身已经是错的**",
                "error"))
    SCAN_RETIRED_KEY.update({"文件": len(files),
                             "反例豁免": len(RETIRED_KEY_EXAMPLE_FILES),
                             "排除目录": len(RETIRED_KEY_EXCLUDE_DIRS),
                             "围栏代码块": fences, "读不到": unreadable, "命中": hits})
    if not fences:
        warnings.append(Warning("tools/checks/rules_text.py", 1,
            f"退役配置键配方对账（§1.10）**本次未做任何对账**：扫了 {len(files)} 个文件"
            "却一个围栏代码块都没找到（_FENCE_RX 坏了？判定 ① 当时是瞎的）", "error"))
    return warnings


# ─── 渲染图 Lua 词表对账（债-122 另一半，§11）─────────────────────────────────

SCAN_RG_ENUM_VOCAB: dict[str, str] = {}


def rg_enum_vocab_readout() -> str:
    """五张表的覆盖面读数（`RgAttachmentKind 5/5 · …`）；没跑过 = 空串。"""
    if not SCAN_RG_ENUM_VOCAB:
        return ""
    return " · ".join(f"{k} {v}" for k, v in SCAN_RG_ENUM_VOCAB.items())


def rg_enum_vocab_checks() -> list[Warning]:
    """枚举本体 → Lua 词表右值 **逐个对账**（债-122 另一半）。

    ## 病根（债-122 前一半的真实形态）
    `depthOffscreen` 在 `RgAttachmentKind` 里住很久，词表却没挂号 ⟹「配置里写
    depthOffscreen 报词表错」而内建图用同一个 kind 跑得好好的 = **两条路只通了一条**。
    以后再加 `RgAttachmentKind` / `RgUsage` 档，漏词表只能靠 `parseEnum` 运行期响亮
    报错，没有构建期判据——本条把它变成构建期 ERROR。

    ## 判据（口径 = 右值引用，不是字符串出现）
    - 枚举本体（`RG_ENUM_VOCAB_SOURCE_FILE`）逐个解析 `enum class RgXxx { … };` 的
      枚举子名单（先 `strip_comments` 再切分：吃掉行内注释与 `= 值` 形态；
      `RgLoadOp`/`RgStoreOp` 是单行体，同一式子覆盖）。
    - 词表侧（`RG_ENUM_VOCAB_TABLE_FILE`）收集 `RgXxx::<enumerator>` 形态的**右值**集合
      （也先剥注释——注释里提一嘴不算挂号）。🔴 不能拿「枚举名当串在文件里找」：
      `RgPassKind::drawMesh` 的 Lua 拼写是 `"draw"`，照串找 = 规则第一天就说谎。
    - 枚举声明了、右值集合没有 = ERROR，点名枚举 + 缺的枚举子 + 两文件 + 词表已覆盖
      名单，症状句写进消息（「两条路只通了一条」）。

    ## 失效必须出声（"没数不是相等"）
    - 两文件任一读不到 ⟹ ERROR。
    - `RG_ENUM_VOCAB_ENUMS` 清单里的枚举在源文件**找不到定义** ⟹ ERROR
      （改名/搬走要红，不许静默少对一张表——清单写死在 config.py 就是为了让它红）。
    - 某枚举体解析出 0 个枚举子 / 某表词表右值扫出 0 条 ⟹ ERROR（格式变了没同步）。

    ## 盲区（写下来不装没看见）
    - **只查「枚举子有没有被右值引用」，不查 Lua 侧拼写本身**——`{"draw", …}` 的键名
      漂了（比如和别的表重名/改拼写）本规则看不见；拼写是 Lua 配置面的 API，改动会
      红在配置解析期（parseEnum 报词表错），不归本条。
    - 反向不查：词表右值引用了枚举里没有的档 = 编译不过（C++ 类型检查），不需要本条。
    - 枚举体里的 `#if` 条件编译档会扫不到（本仓 kdx/*.cppm 无此形态）。
    """
    src = read_text(Path(ROOT) / RG_ENUM_VOCAB_SOURCE_FILE)
    tbl = read_text(Path(ROOT) / RG_ENUM_VOCAB_TABLE_FILE)
    SCAN_RG_ENUM_VOCAB.clear()
    if src is None or tbl is None:
        missing = "、".join(f
                            for f, ok in ((RG_ENUM_VOCAB_SOURCE_FILE, src),
                                          (RG_ENUM_VOCAB_TABLE_FILE, tbl)) if not ok)
        return [Warning("tools/checks/config.py", 0,
            f"渲染图词表对账（债-122）**本次未做任何对账**：扫描面 {missing} 读不到"
            "（改名 / 搬走了？同步改 tools/checks/config.py 的 RG_ENUM_VOCAB_*_FILE）"
            "——「零警告」不是「五张表都齐」", "error")]
    src, tbl = strip_comments(src), strip_comments(tbl)
    warnings: list[Warning] = []
    for enum_name in RG_ENUM_VOCAB_ENUMS:
        m = re.search(rf"enum class {enum_name}\b[^{{;]*\{{([^}}]*)\}}", src)
        if m is None:
            warnings.append(Warning(RG_ENUM_VOCAB_SOURCE_FILE, 1,
                f"清单里的枚举 {enum_name} 在 {RG_ENUM_VOCAB_SOURCE_FILE} 找不到定义"
                f"（改名 / 搬走了？同步改 tools/checks/config.py 的 RG_ENUM_VOCAB_ENUMS，"
                "不许静默少对一张表）", "error"))
            continue
        members: list[str] = []
        for part in m.group(1).split(","):
            ident = part.split("=")[0].strip()
            if ident:
                if not re.fullmatch(r"[A-Za-z_]\w*", ident):
                    warnings.append(Warning(RG_ENUM_VOCAB_SOURCE_FILE, 1,
                        f"{enum_name} 的枚举体切分出非标识符片段 {ident!r}"
                        "（枚举体里出现了本规则没料到的形态，同步改规则）", "error"))
                    break
                members.append(ident)
        if not members:
            warnings.append(Warning(RG_ENUM_VOCAB_SOURCE_FILE, 1,
                f"{enum_name} 的枚举体解析出 0 个枚举子（格式变了？同步改 "
                "tools/checks/rules_text.py::rg_enum_vocab_checks，别让它静默空跑）", "error"))
            continue
        rvals = set(re.findall(rf"\b{enum_name}::(\w+)", tbl))
        if not rvals:
            warnings.append(Warning(RG_ENUM_VOCAB_TABLE_FILE, 1,
                f"{enum_name} 在 {RG_ENUM_VOCAB_TABLE_FILE} 扫出 0 条词表右值"
                f"（词表被搬走 / 右值形态变了？本表 {len(members)} 个枚举子全部对账未发生）",
                "error"))
            continue
        covered = sorted(set(members) & rvals)
        SCAN_RG_ENUM_VOCAB[enum_name] = f"{len(covered)}/{len(members)}"
        missing = [x for x in members if x not in rvals]
        if missing:
            warnings.append(Warning(RG_ENUM_VOCAB_SOURCE_FILE,
                src[:m.start()].count("\n") + 1,
                f"{enum_name} 的枚举子 {'、'.join(missing)} 没有被 {RG_ENUM_VOCAB_TABLE_FILE} "
                f"的任何词表右值 {enum_name}::<档> 引用 = 配置里写不出来这个档，"
                f"而内建图用同一个值跑得好好的 = 两条路只通了一条（债-122 的 "
                f"depthOffscreen 就住在这里）。词表已覆盖："
                f"{'、'.join(covered) if covered else '（空）'}", "error"))
    return warnings


# ─── 生成物聚合初始化必须写指定初始化器（债-118，§12）─────────────────────────

# 覆盖面读数（`struct 34 / 别名 1 / 命中 56 / 位置初始化 24 / 基线 24`）与逐文件命中条数。
# 🔴 SCAN_GENERATED_INIT **只由本规则写**：main.py 的 --update-generated-init-baseline 拿它的
# 空/非空判「本条跑没跑过」，别的规则混进来会让收账命令把「没数」写进基线（护栏变瞎）。
SCAN_GENERATED_INIT: dict[str, str] = {}
LAST_GENERATED_INIT_COUNTS: dict[str, int] = {}

# 别名形态：`using 别名 = <生成物类型>;`（真实形态 = `export using CullFrameInput = CullPush;`）
GENERATED_ALIAS_RE = re.compile(r"\busing\s+([A-Za-z_]\w*)\s*=\s*([A-Za-z_]\w*)\s*;")
# 生成物 struct 体里的字段声明（`std::array<glm::vec4, 6> planes` / `bool x = false` 都吃）
GENERATED_FIELD_RE = re.compile(r"([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*(?:=[\s\S]*)?$")


def generated_init_readout() -> str:
    """生成物聚合初始化护栏的覆盖面读数；没跑过 = 空串（收账命令据此拒绝落笔）。"""
    if not SCAN_GENERATED_INIT:
        return ""
    return " / ".join(f"{k} {v}" for k, v in SCAN_GENERATED_INIT.items())


def generated_init_counts() -> dict[str, int]:
    """最近一次逐文件「位置初始化」条数（收账命令的输入；未跑过 = 空表）。"""
    return dict(LAST_GENERATED_INIT_COUNTS)


def load_generated_init_baseline() -> tuple[dict[str, int], str | None]:
    """读棘轮基线 → ({rel: 允许条数}, 不可用原因)。

    🔴 空表会被下游读成「零位置初始化」⟹ 缺失 / 坏 JSON / 格式不符一律返回原因串
    （同 §9 R-EC4 / §1.7 的纪律，不走 tool_baseline 的「缺失→空表按未登记」）。
    """
    path = Path(ROOT) / GENERATED_INIT_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{GENERATED_INIT_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return {}, f"基线文件读不出来：{GENERATED_INIT_BASELINE_FILE}（{type(e).__name__}: {e}）"
    if not isinstance(data, dict):
        return {}, f"基线顶层不是 JSON 对象：{GENERATED_INIT_BASELINE_FILE}"
    files = data.get("files")
    if not isinstance(files, dict):
        return {}, f"基线缺 `files` 对象（格式不符）：{GENERATED_INIT_BASELINE_FILE}"
    bad = sorted(str(k) for k, v in files.items()
                 if isinstance(v, bool) or not isinstance(v, int))
    if bad:
        return {}, f"基线 `files` 有非整数条数：{GENERATED_INIT_BASELINE_FILE} 的 {bad[:3]}"
    return {str(k): int(v) for k, v in files.items()}, None


def write_generated_init_baseline(counts: dict[str, int]) -> str:
    """按当前条数重写棘轮基线（收账）；返回写入路径。"""
    files = {k: int(v) for k, v in sorted(counts.items())}
    path = Path(ROOT) / GENERATED_INIT_BASELINE_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(
        {"_comment": GENERATED_INIT_BASELINE_COMMENT,
         "total": sum(files.values()), "files": files},
        ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return GENERATED_INIT_BASELINE_FILE


def _brace_body(src: str, open_idx: int) -> str:
    """src[open_idx] == '{' → 返回**不含**外层花括号的体（找不到闭合 = 到文件尾）。"""
    depth = 0
    for i in range(open_idx, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[open_idx + 1:i]
    return src[open_idx + 1:]


def _generated_struct_fields() -> tuple[dict[str, list[str]], str | None]:
    """类型名单真相源 = **生成物本体** → ({struct 名: 字段声明序}, 失效原因)。

    名单不抄进 config 也不抄进规则（抄名单反模式：34 个名字抄一份 = 反射管线加一个 struct
    就静默漏一个）。任一生成物解析出 **0 个** `export struct` = 失效（空跑），单文件与目录
    两级都出声——旧特例「types_generated 是空模块」随债-26 落地已删除。
    """
    base = Path(ROOT) / GENERATED_TRUTH_DIR
    if not base.is_dir():
        return {}, (f"生成物目录 {GENERATED_TRUTH_DIR}/ 读不到（改名 / 搬走了？"
                    "同步改 tools/checks/config.py 的 GENERATED_TRUTH_DIR）")
    fields: dict[str, list[str]] = {}

    def _parse_structs(src: str, out: dict[str, list[str]]) -> int:
        count = 0
        for m in re.finditer(GENERATED_STRUCT_RE, src):
            body = _brace_body(src, m.end() - 1)
            names: list[str] = []
            for stmt in body.split(";"):
                fm = GENERATED_FIELD_RE.search(stmt.strip())
                if fm:
                    names.append(fm.group(1))
            out[m.group(1)] = names
            count += 1
        return count

    for path in sorted(base.glob("*.cppm")):
        src = read_text(path)
        if src is None:
            continue
        src = strip_comments(src)
        file_structs = _parse_structs(src, fields)
        if file_structs == 0:
            # Stage 6：类型迁到中性契约模块的生成物只 `export import <contract>;`，
            # 自身没有 `export struct` 是预期形态（契约类型在下方 GENERATED_CONTRACT_SOURCES
            # 里解析）；其余生成物解析 0 个仍是失效信号（反射管线空跑/形态变了）。
            if re.search(r'export\s+import\s+\w+\s*;', src):
                continue
            return {}, (f"生成物 {rel_posix(path)} 解析出 **0 个** `export struct`"
                        "（生成物形态变了 / 反射管线空跑？同步改 tools/checks/config.py 的 "
                        "GENERATED_STRUCT_RE，别让它静默空跑）")
    for rel in GENERATED_CONTRACT_SOURCES:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            return {}, (f"读不到生成物类型契约模块 {rel}（GENERATED_CONTRACT_SOURCES）"
                        "——类型名单不完整，本次未做任何对账")
        # 契约模块若混有非生成物类型，用 `@generated-types.begin/end` 区段圈出生成物类型
        # （compute_access_log 同时住 access log 的 RgComputeBindingDecl 等手写 struct）；
        # 无区段标记则整份都是生成物类型真相源（compute_exec_contract）。
        region = re.search(r'//\s*@generated-types\.begin\b(.*?)//\s*@generated-types\.end\b',
                           src, re.S)
        body = strip_comments(region.group(1) if region else src)
        if _parse_structs(body, fields) == 0:
            return {}, (f"生成物类型契约模块 {rel} 解析出 **0 个** `export struct`"
                        "（契约形态变了？）")
    if not fields:
        return {}, (f"{GENERATED_TRUTH_DIR}/*.cppm 里解析出 **0 个** `export struct`"
                    f"（生成物形态变了？同步改 tools/checks/config.py 的 GENERATED_STRUCT_RE，"
                    "别让它静默空跑）")
    return fields, None


def _generated_init_scan_files() -> tuple[list[str], str | None]:
    """扫描面 = `GENERATED_INIT_SCAN_DIRS` 下全部 .cppm，排除生成物目录本身。

    `tools/` **不在扫描面**（盲区，见 generated_init_checks 的 docstring）。
    """
    out: list[str] = []
    for d in GENERATED_INIT_SCAN_DIRS:
        base = Path(ROOT) / d
        if not base.is_dir():
            continue
        for p in base.rglob("*.cppm"):
            if not p.is_file():
                continue
            rel = rel_posix(p)
            if rel.startswith(GENERATED_TRUTH_DIR + "/"):
                continue
            # Stage 6：生成物类型契约模块本身是类型真相源（同 generated/），不是消费点；
            # 它文件里的 `export struct X {` 是定义不是位置聚合初始化，跳过扫描面。
            if rel in GENERATED_CONTRACT_SOURCES:
                continue
            out.append(rel)
    if not out:
        return [], ("扫描面为空：" + "、".join(GENERATED_INIT_SCAN_DIRS)
                    + " 下一个 .cppm 都没读到（目录搬走 / 后缀改了？）")
    return sorted(out), None


def generated_init_checks() -> list[Warning]:
    """对反射生成物类型的聚合初始化**必须写指定初始化器**（债-118；存量走棘轮基线）。

    ## 病根（§7.14 实测，这条不是"风格洁癖"）
    把布局换成反射生成物**本身不带来编译期保护**。`git:docs/compute_调研.md` §7.14 的对照表：
    调用点写 `EnvPrefilterPush{level, mipLevels, levelFs}`（位置形态）时，shader 改字段名
    `just build` **退出码 0**、同类型字段换序**也不红**；改成 `.level = …` 后两条都编译失败
    并点名调用点（C++20 要求指定初始化按声明序 ⟹ **一个约定同时堵「改名」与「换序」两个洞**）。
    于是「八枚 push 已全生成物」被读成「布局错配有机器拦」——拦它的是**约定**不是生成物，
    而这条约定此前**没有任何护栏**：新代码写回位置初始化不会有人响，布局仍然单源、生成物
    自带的 static_assert 仍然绿、`just test` 只在字段恰好被测试引用时才红。
    🔴 编译器给不了这条（clang 唯一近邻旗 `-Wmissing-designated-field-initializers` 报的是
    部分 designated init，位置初始化它不报），只能走文本判据。

    ## 判据形态
    - **类型名单真相源 = 生成物本体**（`GENERATED_TRUTH_DIR` 里的 `export struct`），
      外加扫描面里的 `using 别名 = <生成物类型>;`（真实形态 = `CullFrameInput = CullPush`）。
      🔴 别名不收 = 规则漏掉本仓唯一的**重命名**形态，而它恰恰是最需要护栏的那枚
      （BIT-IDENTICAL 的 CPU 读回重放路）。
    - 命中 = `<Type>` + 可选变量名 + `{`（先 `strip_comments`，行号不漂）。
    - **违规** = 花括号后首个非空白字符既不是 `.` 也不是 `}`。`T{}` 空初始化 + 随后逐字段
      赋值是**合法**风格（`izb_shadow_impl.cppm:290` / `meshlet_cull_service_impl.cppm:238`
      就是这个形态），不许报。
    - 存量走棘轮基线（只准降不准升，照 §9 R-EC4）：新增一条 = ERROR，处置是改成 `.字段 =`，
      **不是**来基线登记额度；ERROR 点名文件:行号 + 类型名 + **该类型的字段声明序**（从生成物
      现读，让人不用翻文件）+ 症状句。

    ## 失效必须出声（"没数不是零警告"）
    - 生成物目录读不到 / 任一单文件解析出 **0 个 struct** / 整个目录 0 个 ⟹ ERROR
      「本次未做任何对账」（旧特例「types_generated 是空模块」随债-26 落地已删除）。
    - 扫描面为空 ⟹ 同上。
    - 基线文件缺失 / 顶层或 `files` 不是对象 / 值非整数 ⟹ ERROR 点名基线文件。
    - 覆盖面读数每次构建印一行（`struct N / 别名 M / 命中 K / 位置初始化 P / 基线 B`），
      规则没跑到打「未执行」。

    ## 盲区（写下来不装没看见）
    - **只认字面类型名**：经模板实参（`f<T>()`）、两跳以上的别名链（本规则只收
      `using X = <生成物 struct>;` 一跳）间接出现的类型看不见；`std::array<T, N>{{{…}}}`
      的**内层**花括号（内层不写类型名）看不见；`T v = { … }` 这种**等号形态**也看不见
      （`{` 前面是 `=` 不是类型名）——本条判的是「写了类型名的聚合初始化」这一种最主流形态。
    - **字符串字面量不剥**（`strip_comments` 只剥注释）⟹ `tools/reflection_tool.cpp:163` 的生成器
      模板字符串里就写着 `export struct RgComputeBinding {`，故 `tools/` **不在扫描面**。
      扫描面内的字符串里写出生成物类型名 + `{` 会误报——当前实测 0 条。
    - 注释里提一嘴 `FanoutPush{` 不误报（先剥注释），这也是债挂号时担心的那条脆点，实测不成立。
    - 外层 push data 包装（`MipGenPushData` / `EnvPrefilterPushData`）**不归本条**：它们不是
      生成物类型，不在名单里（§7.14 的裁决）。
    - 基线按**文件**记条数（照 R-EC4）⟹ 同一文件内「删一条位置初始化 + 新写一条」互相抵消、
      不红。换成 `文件::变量名` 那种键（§6.4 R7 形态）能堵，代价是挪代码就得收账。
    """
    fields, bad_truth = _generated_struct_fields()
    if bad_truth:
        SCAN_GENERATED_INIT.clear()
        return [Warning("tools/checks/config.py", 0,
            f"生成物聚合初始化护栏（债-118）**本次未做任何对账**：{bad_truth}"
            "——「零警告」不是「调用点都写了指定初始化器」", "error")]
    rels, bad_scan = _generated_init_scan_files()
    if bad_scan:
        SCAN_GENERATED_INIT.clear()
        return [Warning("tools/checks/config.py", 0,
            f"生成物聚合初始化护栏（债-118）**本次未做任何对账**：{bad_scan}"
            "——「零警告」不是「调用点都写了指定初始化器」", "error")]

    # 别名要收进名单：先扫一遍建 别名 → 生成物类型 的映射（名单 = 生成物 struct ∪ 别名）
    alias_of: dict[str, str] = {}
    bodies: dict[str, str] = {}
    for rel in rels:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        stripped = strip_comments(src)
        bodies[rel] = stripped
        for am in GENERATED_ALIAS_RE.finditer(stripped):
            alias, target = am.group(1), am.group(2)
            if target in fields and alias not in fields:
                alias_of[alias] = target

    names = sorted(set(fields) | set(alias_of), key=lambda x: (-len(x), x))
    hits: dict[str, list[tuple[int, str]]] = {}
    total_hits = 0
    if all(_IDENT_RX.fullmatch(n) for n in names):
        # 反查 `{` 前两个标识符 token（旧正则 = 115 个名字的 alternation 扫全仓，
        # 实测 792 个 .cppm 约 1s；这里只对花括号位置做 O(1) 判定，语义逐条对账过）。
        name_set = set(names)
        for rel, stripped in bodies.items():
            pos = 0
            n = len(stripped)
            while True:
                brace = stripped.find("{", pos)
                if brace < 0:
                    break
                pos = brace + 1
                j = brace - 1
                while j >= 0 and stripped[j].isspace():
                    j -= 1
                if j < 0 or not (stripped[j].isalnum() or stripped[j] == "_"):
                    continue
                s2 = j
                while s2 >= 0 and (stripped[s2].isalnum() or stripped[s2] == "_"):
                    s2 -= 1
                s2 += 1
                c2 = stripped[s2]
                if not ((c2.isascii() and c2.isalpha()) or c2 == "_"):
                    continue
                t2 = stripped[s2:j + 1]
                if t2 in name_set:
                    tname, start = t2, s2
                else:
                    # 两个 token 形态：Type var {（中间必须有空白；旧正则 \s* 不跨 token）
                    k = s2 - 1
                    if k < 0 or not stripped[k].isspace():
                        continue
                    while k >= 0 and stripped[k].isspace():
                        k -= 1
                    if k < 0 or not (stripped[k].isalnum() or stripped[k] == "_"):
                        continue
                    e1 = k
                    s1 = k
                    while s1 >= 0 and (stripped[s1].isalnum() or stripped[s1] == "_"):
                        s1 -= 1
                    s1 += 1
                    c1 = stripped[s1]
                    if not ((c1.isascii() and c1.isalpha()) or c1 == "_"):
                        continue
                    t1 = stripped[s1:e1 + 1]
                    if t1 not in name_set:
                        continue
                    tname, start = t1, s1
                total_hits += 1
                k2 = brace + 1
                while k2 < n and stripped[k2].isspace():
                    k2 += 1
                if k2 < n and stripped[k2] in ".}":
                    continue  # 指定初始化 / 空初始化 = 合法
                hits.setdefault(rel, []).append(
                    (stripped.count("\n", 0, start) + 1, tname))
    else:
        hit_re = re.compile(r"(?<![A-Za-z0-9_])(?P<type>" + "|".join(re.escape(n) for n in names)
                            + r")(?![A-Za-z0-9_])\s*(?:[A-Za-z_]\w*\s*)?\{")
        for rel, stripped in bodies.items():
            for m in hit_re.finditer(stripped):
                total_hits += 1
                if stripped[m.end():].lstrip()[:1] in (".", "}"):
                    continue  # 指定初始化 / 空初始化 = 合法
                hits.setdefault(rel, []).append((stripped[:m.start()].count("\n") + 1,
                                                 m.group("type")))

    counts = {rel: len(v) for rel, v in hits.items()}
    LAST_GENERATED_INIT_COUNTS.clear()
    LAST_GENERATED_INIT_COUNTS.update(counts)
    baseline, bad_base = load_generated_init_baseline()
    SCAN_GENERATED_INIT.clear()
    SCAN_GENERATED_INIT.update({
        "struct": str(len(fields)), "别名": str(len(alias_of)), "命中": str(total_hits),
        "位置初始化": str(sum(counts.values())),
        "基线": str(sum(baseline.values())) if not bad_base else "0"})
    if bad_base:
        return [Warning(GENERATED_INIT_BASELINE_FILE, 0,
            f"生成物聚合初始化棘轮**本次未做任何对账**：{bad_base}"
            f"（当前位置初始化 {sum(counts.values())} 条未比对）——先修基线文件", "error")]

    def msg(tname: str) -> str:
        target = alias_of.get(tname, tname)
        order = "、".join(fields.get(target, [])) or "（生成物里没解析出字段）"
        who = f"{tname}（= 生成物 {target} 的别名）" if tname in alias_of else tname
        return (f"对反射生成物 {who} 写的是**位置**聚合初始化——字段声明序：{order}。"
                "位置聚合初始化 ⟹ shader 改字段名/同类型换序都不红，生成物单源白单"
                "（§7.14 实测）。处置：改成 `.字段 =` 指定初始化器（C++20 还要求按声明序书写 "
                f"⟹ 换序一起红），**不是**来 {GENERATED_INIT_BASELINE_FILE} 登记额度")

    warnings: list[Warning] = []
    for rel in sorted(set(counts) | set(baseline)):
        cur, base = counts.get(rel, 0), baseline.get(rel, 0)
        if rel not in counts:
            if base > 0:
                warnings.append(Warning(rel, 0,
                    f"生成物聚合初始化基线仍记 {base} 条但该文件已清零/不在扫描面——"
                    f"用 `{GENERATED_INIT_UPDATE_CMD}` 收账"))
            continue
        if cur > base:
            for line, tname in hits[rel]:
                warnings.append(Warning(rel, line, msg(tname), "error"))
            if rel not in baseline:
                warnings.append(Warning(rel, 0,
                    f"生成物聚合初始化基线未登记：当前 {cur} 条（新文件必须显式登记进 "
                    f"{GENERATED_INIT_BASELINE_FILE}——但**先确认**它是生成物类型而不是同名"
                    "的手写结构体，且真的没法改成指定初始化器）", "error"))
            else:
                warnings.append(Warning(rel, 0,
                    f"生成物聚合初始化基线上升 {cur} > {base}——处置是把调用点改成 `.字段 =`，"
                    f"**不是**改基线（基线只准降；确实清了才用 `{GENERATED_INIT_UPDATE_CMD}`）",
                    "error"))
        elif cur < base:
            warnings.append(Warning(rel, 0,
                f"生成物聚合初始化可下调 {cur} < {base}——用 `{GENERATED_INIT_UPDATE_CMD}` "
                "收账（悄悄漂移等于没有基线）"))
    return warnings


# ─── imgqa selftest 断言条数三口径 + testXxx 三方对账（债-123，§13）──────────────

# 覆盖面读数（断言三口径 + testXxx 三方条数）。🔴 SCAN_IMGQA_SELFTEST **只由本规则写**
# （同 SCAN_GENERATED_INIT 纪律：main.py 读数段拿空/非空判「本条跑没跑过」，没数打「未执行」）。
SCAN_IMGQA_SELFTEST: dict[str, str] = {}


def imgqa_selftest_readout() -> str:
    """imgqa selftest 对账的覆盖面读数；没跑过 = 空串（main.py 据此打「未执行」）。"""
    if not SCAN_IMGQA_SELFTEST:
        return ""
    s = SCAN_IMGQA_SELFTEST
    return (f"断言 {s['实跑']}（grep {s['grep']} / 剥注释 {s['剥注释']} / 注释 {s['注释']}）"
            f" · 测试 声明 {s['声明']} · 定义 {s['定义']} · 调用 {s['调用']}")


def imgqa_selftest_checks() -> list[Warning]:
    """`imgqa selftest` 的断言条数三口径相等 + testXxx 声明/定义/调用三方集合相等（债-123）。

    ## 病根（挂号原文 → docs/mdi_plan.md §11.5；总账 债-123）
    断言条数此前**只是 `selftest.h` 头注释里的文档约定，没有机器执行**：`chk` 只在失败时
    打印 ⟹ 全绿时 stdout 只有一句「0 条失败」，**丢一条断言不会让任何东西变红**，它只会让
    那句汇总少守一件事。2026-10-12 当天就被加断言改漂过一次（口径还没记录时两个人数出三个数）。

    🔴 testXxx 三方对账的真实病根（这条最有价值的一半）：**定义了却没被 `cmdSelftest`
    路由 = 这条测试静默不跑**，而 `imgqa selftest` 仍然「0 条失败」——与「丢一条断言什么都
    不红」是同一类缺口，只是发生在**整条测试的粒度**上。声明缺 = 编译/链接期就红（本条把它
    提前到构建期）；**调用缺只有本条能抓**（编译链接都看不见，运行期也没有任何信号）。

    ## 设计红线（为什么是静态调用点口径，不是运行期计数——挂号原文的理由，别翻案）
    「运行期计数 vs 写死常量」看着最省，但运行期计数把**循环内断言按执行次数计**，而循环
    上界一旦随数据变（表长、机位数），护栏就在**合法改动**下变红；静态调用点口径虽然土，
    但它**与激励无关**。本条因此全部走文本口径：期望值从 `selftest.h` 头注释的口径命令行
    现读（`# = N`），**数字不抄进规则也不抄进 config**（抄数字 = 造第二条会漂的副本）。

    ## 判据形态
    - **A 三口径相等**：① 逐文件数**含 `c.chk(` 的行数**（= 头注释口径命令 `grep -cE` 的
      语义，**不剥注释**）；② 先 `strip_comments` 再数 `c.chk(` **出现次数**；③ 头注释
      写死的 `# = N`。① ≠ ② ⟹ 「有 `c.chk(` 被注释掉（死断言，grep 口径会算它但它不会跑）
      或一行写了两条」，处置 = 删死断言/拆行，**不是**改注释数字；① == ② ≠ ③ ⟹
      「加/删了断言没更新头注释」，处置 = 更新那一行的 `# = N`。两条文案分开，ERROR 都打全三个数。
    - **B 三方集合相等**（声明 / 定义 / 调用，**双向**，不是单向 ⊆）：声明 = `selftest.h`
      里的 `void testXxx(Checker`；定义 = 九个 `selftest*.cpp` 里的同式子；调用 =
      `cmdSelftest` 函数体内的 `testXxx(c);`（先剥注释——注释掉的声明/定义/调用都不算数，
      注释掉的调用正是「静默不跑」的形态之一）。缺哪侧点名哪侧 + 函数名 + 三处位置。
    - **C 头注释的「N 条…声明」计数标记**（现两处 46）与实数声明条数逐处对账，行号点名。

    ## 失效必须出声（「没数不是零警告」）
    头注释读不到 / glob 出 0 个 TU / 任一 TU 读不到 / 口径命令行解析不出 `# = N`（口径标记
    没了）/ 三口径任一为 0 / `cmdSelftest` 定义找不到 / 声明或定义或调用集合为 0 ⟹ ERROR
    「本次未做任何对账」，并点名要同步改的 config 常量。覆盖面读数每次构建印一行，
    规则没跑到打「未执行」。

    ## 盲区（写下来不装没看见）
    - 字符串字面量不剥（`strip_comments` 只剥注释）⟹ 字符串里写 `c.chk(` 会被 ② 多算——
      当前实测 0 处；① 口径本来就数含 token 的行，与 grep 语义一致，不算漂移。
    - 声明/定义只认 `void testXxx(Checker` 形态、调用只认 `testXxx(c);`：签名大改或经函数
      指针表/循环注册调用会扫不到——但扫不到的表现是**集合不等而红**（点名缺侧），不是静默。
    - 同名函数在两个 TU 各定义一份（ODR 违规）本条看不见（defs 字典后写覆盖）——链接器管。
    - 本条不编译 C++，判不了「声明了但定义在 `#if 0` 里」——selftest TU 无条件编译形态。
    """
    def fail(why: str) -> list[Warning]:
        return [Warning("tools/checks/config.py", 0,
            f"imgqa selftest 对账（债-123）**本次未做任何对账**：{why}"
            "——「零警告」不是「断言条数与测试路由都对上了」", "error")]

    SCAN_IMGQA_SELFTEST.clear()
    hdr = read_text(Path(ROOT) / IMGQA_SELFTEST_HEADER)
    if hdr is None:
        return fail(f"扫描面 {IMGQA_SELFTEST_HEADER} 读不到（改名 / 搬走了？"
                    "同步改 tools/checks/config.py 的 IMGQA_SELFTEST_HEADER）")
    tus = sorted(Path(ROOT).glob(IMGQA_SELFTEST_TU_GLOB))
    if not tus:
        return fail(f"glob `{IMGQA_SELFTEST_TU_GLOB}` 匹配到 0 个 TU（selftest*.cpp 改名 / "
                    "搬走了？同步改 tools/checks/config.py 的 IMGQA_SELFTEST_TU_GLOB，"
                    "别让这条规则静默空跑）")
    bodies: dict[str, str] = {}
    for p in tus:
        rel = rel_posix(p)
        src = read_text(p)
        if src is None:
            return fail(f"扫描面 {rel} 读不到（读不出来 = 本条少数一个文件，不是少一条警告）")
        bodies[rel] = src

    # 期望值 ③：口径命令行的唯一真相源 = 头注释（数字不许抄进规则/config，见 docstring 设计红线）
    em = re.search(IMGQA_SELFTEST_EXPECT_RE, hdr)
    if em is None:
        return [Warning(IMGQA_SELFTEST_HEADER, 0,
            f"imgqa selftest 对账（债-123）**本次未做任何对账**：{IMGQA_SELFTEST_HEADER} "
            "头注释里解析不出口径命令行的 `# = N` 期望值（**口径标记没了**——恢复 "
            "`grep -cE 'c\\.chk\\(' … # = N` 那一行。期望值的唯一真相源就是它，"
            "别把数字抄进 tools/checks/ 的任何文件）"
            "——「零警告」不是「断言条数与测试路由都对上了」", "error")]
    expect_n = int(em.group(1))
    expect_line = hdr[:em.start()].count("\n") + 1

    # 口径 ①：grep -c 语义（逐文件数含 token 的**行数**，不剥注释）；②：剥注释后数**出现次数**
    grep_n = sum(sum(1 for ln in src.splitlines() if IMGQA_SELFTEST_CHK_TOKEN in ln)
                 for src in bodies.values())
    stripped = {rel: strip_comments(src) for rel, src in bodies.items()}
    live_n = sum(src.count(IMGQA_SELFTEST_CHK_TOKEN) for src in stripped.values())
    if grep_n == 0 or live_n == 0 or expect_n == 0:
        return fail(f"三口径出现 0（grep {grep_n} / 剥注释 {live_n} / 注释 {expect_n}）——"
                    f"断言 token `{IMGQA_SELFTEST_CHK_TOKEN}` 或口径标记的形态变了，"
                    "本条什么都没数到")

    hdr_stripped = strip_comments(hdr)
    decls: dict[str, int] = {m.group(1): hdr_stripped[:m.start()].count("\n") + 1
                             for m in re.finditer(IMGQA_SELFTEST_TEST_RE, hdr_stripped)}
    defs: dict[str, tuple[str, int]] = {}
    calls: dict[str, tuple[str, int]] = {}
    routed: set[str] = set()  # 入口实际调用的分段路由名
    for rel, src in stripped.items():
        for m in re.finditer(IMGQA_SELFTEST_TEST_RE, src):
            defs[m.group(1)] = (rel, src[:m.start()].count("\n") + 1)
        for routine in IMGQA_SELFTEST_ROUTINES:
            rm = re.search(rf"\b{routine}\s*\([^)]*\)\s*\{{", src)
            if rm is None:
                continue
            body = _brace_body(src, rm.end() - 1)
            brace_line = src[:rm.end() - 1].count("\n") + 1
            for cm in re.finditer(IMGQA_SELFTEST_CALL_RE, body):
                calls[cm.group(1)] = (rel, brace_line + body[:cm.start()].count("\n"))
            # 记下调用的**分段路由**（入口体内出现 runXxx(c); 才算那一段真的会跑）
            for cm in re.finditer(IMGQA_SELFTEST_ROUTINE_CALL_RE, body):
                if routine == IMGQA_SELFTEST_ROUTINE:
                    routed.add(cm.group(1))
    if not calls:
        return fail(f"在 `{IMGQA_SELFTEST_TU_GLOB}` 里找不到 {IMGQA_SELFTEST_ROUTINE} 的"
                    f"函数体或体内解析出 0 条 `testXxx(c);` 调用（汇总路由改名 / 调用形态变了？"
                    "同步改 tools/checks/config.py 的 IMGQA_SELFTEST_ROUTINES / _CALL_RE）")
    # 分段路由（config 里列出的、入口以外的那些）**必须**被入口调用。漏一行的后果 = 那一段所有
    # 断言静默不跑，而声明/定义/调用三方对账只看 testXxx，看不见这种缺（比丢一条更隐蔽：
    # 丢的是几十条，且「调用 119」这类汇总数也会跟着变小，但没人对比过预期值）。
    for routine in IMGQA_SELFTEST_ROUTINES:
        if routine == IMGQA_SELFTEST_ROUTINE:
            continue
        if routine not in routed:
            return fail(f"分段路由 `{routine}` 在 config 的 IMGQA_SELFTEST_ROUTINES 里挂号了，"
                        f"但入口 `{IMGQA_SELFTEST_ROUTINE}` 没有调用它 ⟹ 那一段的测试**全部静默"
                        "不跑**（自检仍然「0 条失败」）。处置：在 "
                        f"{IMGQA_SELFTEST_ROUTINE} 里补 `{routine}(c);`，或把它从名单里删掉")
    if not decls:
        return fail(f"{IMGQA_SELFTEST_HEADER} 里解析出 0 条 `void testXxx(Checker` 声明"
                    "（声明形态变了？同步改 tools/checks/config.py 的 IMGQA_SELFTEST_TEST_RE）")
    if not defs:
        return fail(f"九个 TU 里解析出 0 条 testXxx 定义（定义形态变了？同步改 "
                    "tools/checks/config.py 的 IMGQA_SELFTEST_TEST_RE）")

    SCAN_IMGQA_SELFTEST.update({
        "实跑": str(live_n), "grep": str(grep_n), "剥注释": str(live_n),
        "注释": str(expect_n), "声明": str(len(decls)), "定义": str(len(defs)),
        "调用": str(len(calls))})
    warnings: list[Warning] = []

    # ── A：三口径相等（① ≠ ② 与 ③ 漂是两种病因，文案必须分开——混写成一条会教人改错地方）──
    if grep_n != live_n:
        warnings.append(Warning(IMGQA_SELFTEST_HEADER, expect_line,
            f"断言三口径分叉：grep 行数 {grep_n} / 剥注释出现次数 {live_n} / 头注释写死 "
            f"{expect_n}。① ≠ ② ⟹ 有 `c.chk(` 被**注释掉了**（死断言：grep 口径会算它，"
            "但它不会跑）或**一行写了两条**（grep 一行只数 1）。处置 = 删掉死断言 / 把两条"
            f"拆成两行，**不是**把 {IMGQA_SELFTEST_HEADER} 的 `# = N` 改成实跑数"
            "——那等于把死断言合法化", "error"))
    elif expect_n != grep_n:
        warnings.append(Warning(IMGQA_SELFTEST_HEADER, expect_line,
            f"断言三口径分叉：grep 行数 {grep_n} = 剥注释出现次数 {live_n} ≠ 头注释写死 "
            f"{expect_n}。③ 与实跑不等 ⟹ 加/删了断言没更新头注释。处置：把 "
            f"{IMGQA_SELFTEST_HEADER}:{expect_line} 的 `# = {expect_n}` 改成 `# = {grep_n}`"
            "（先确认新增断言逐条可红，别拿计数给摆设断言背书）", "error"))

    # ── B：三方集合相等（双向；缺哪侧点名哪侧）──
    for name in sorted(set(decls) | set(defs) | set(calls)):
        missing = [side for side, table in (("声明", decls), ("定义", defs), ("调用", calls))
                   if name not in table]
        if not missing:
            continue
        found = []
        if name in decls:
            found.append(f"声明 {IMGQA_SELFTEST_HEADER}:{decls[name]}")
        if name in defs:
            found.append(f"定义 {defs[name][0]}:{defs[name][1]}")
        if name in calls:
            found.append(f"调用 {calls[name][0]}:{calls[name][1]}")
        why: list[str] = []
        if "调用" in missing:
            why.append(f"但自检的路由（{IMGQA_SELFTEST_ROUTINE} 及其分段 "
                       f"{'/'.join(r for r in IMGQA_SELFTEST_ROUTINES if r != IMGQA_SELFTEST_ROUTINE)}）"
                       "没调用它 = **这条测试静默不跑**，而 "
                       "`imgqa selftest` 仍然「0 条失败」（债-123「丢一条断言什么都不红」"
                       f"的同类缺口，只是发生在整条测试的粒度上；编译链接都正常，**调用缺"
                       "只有本条能抓**）。处置：在 selftest.cpp 里按仪器族归入对应分段补 "
                       f"`{name}(c);`（调用顺序 = 打印顺序；分段判据见各函数头注释）")
        if "定义" in missing:
            why.append(f"但 `{IMGQA_SELFTEST_TU_GLOB}` 里没有它的定义 = 链接期才红"
                       "（本条提前到构建期）。处置：补定义，或确认定义被搬出了扫描面并同步 "
                       "tools/checks/config.py 的 IMGQA_SELFTEST_TU_GLOB")
        if "声明" in missing:
            why.append(f"但 {IMGQA_SELFTEST_HEADER} 里没有它的声明 = cmdSelftest 调不到它"
                       "（编译期就红，本条提前到构建期）。处置：把声明补进头文件的声明块")
        if name in defs:
            loc, line = defs[name]
        elif name in decls:
            loc, line = IMGQA_SELFTEST_HEADER, decls[name]
        else:
            loc, line = calls[name]
        warnings.append(Warning(loc, line,
            f"testXxx 三方集合不等：'{name}' 缺{'与'.join(missing)}侧。已在：{'；'.join(found)}。"
            + "；".join(why), "error"))

    # ── C：头注释的「N 条…声明」计数标记与实数声明条数逐处对账 ──
    occ = [(hdr[:m.start()].count("\n") + 1, int(m.group(1)))
           for m in re.finditer(IMGQA_SELFTEST_DECL_COUNT_RE, hdr)]
    if not occ:
        warnings.append(Warning(IMGQA_SELFTEST_HEADER, 0,
            "imgqa selftest 对账判据 C **本次未执行**：头注释里解析出 0 处「N 条…声明」"
            f"计数标记（{IMGQA_SELFTEST_HEADER} 第 3 行与声明块分隔行的措辞变了？同步改 "
            "tools/checks/config.py 的 IMGQA_SELFTEST_DECL_COUNT_RE，别让这条判据静默空跑）",
            "error"))
    for line, n in occ:
        if n != len(decls):
            warnings.append(Warning(IMGQA_SELFTEST_HEADER, line,
                f"头注释写「{n} 条…声明」，实际 {IMGQA_SELFTEST_HEADER} 里 "
                f"`void testXxx(Checker` 声明有 {len(decls)} 条 ⟹ 加/删了测试没更新这处计数。"
                "处置：改这一行的数字（**先确认** B 的三方集合本来就相等——别拿改数字掩盖缺项）",
                "error"))
    return warnings


# ─── 图事实谓词「无问者即红」（债-129 S1a，§14）─────────────────────────────────

SCAN_GRAPH_FACT_PREDICATES: dict[str, int] = {}
SCAN_GRAPH_FACT_DEAD: list[str] = []


def _balanced_bodies(src: str, names) -> dict[str, str]:
    """取每个名字的**函数体**（花括号配对），供「谓词调谓词」的存活闭包用。

    只认 `name(<不含分号的实参表>) [const] {` 形态 = 定义（声明以 `;` 收尾，`[^;]*?` 吃不过去）。
    取不到体 = 该名字不进闭包（保守：宁可漏判存活、多报一条死谓词让人回答，不可反过来假绿）。
    """
    out: dict[str, str] = {}
    for n in names:
        m = re.search(rf"\b{n}\s*\([^;]*?\)\s*(?:const\s*)?\{{", src)
        if not m:
            continue
        start = src.index("{", m.start())
        depth = 0
        for j in range(start, len(src)):
            if src[j] == "{":
                depth += 1
            elif src[j] == "}":
                depth -= 1
                if depth == 0:
                    out[n] = src[start:j + 1]
                    break
    return out


def graph_fact_predicate_readout() -> str:
    """谓词条数与存活分布读数；没跑过 = 空串（main.py 读数段据此打「未执行」）。"""
    if not SCAN_GRAPH_FACT_PREDICATES:
        return ""
    return (f"谓词 {len(SCAN_GRAPH_FACT_PREDICATES)} 条 / 生产问者最少 "
            f"{min(SCAN_GRAPH_FACT_PREDICATES.values())} 条 / 不在存活链 "
            f"{len(SCAN_GRAPH_FACT_DEAD)} 条")


def graph_fact_predicate_checks() -> list[Warning]:
    """`render_graph` 图事实查询面的每条谓词必须有**生产侧**调用者（债-129 S1a）。

    ## 病根
    查询面建了没人用 = 「机制常驻、收益悬空」。现成反面教材 = `OffGraphSchedule::isSchedulable`：
    接口 + 实现 + 十几条单测都在，生产侧零调用者 ⟹「有查询面」被读成「已收口」，而「图能不能
    调度这个 pass」这件事仍然没人问。本规则要防的正是 S1a 自己变成第二个它——所以判据落成
    护栏而不是文档里一句「必须有调用者」（文档只记录不阻止）。

    ## 判据
    - 谓词名单的真相源 = `render_graph.cppm` 的**命名约定**（`export <返回类型> graph<大写>(`）。
      🔴 名单不抄进任何地方（含 config.py）：抄一份「哪些是谓词」正是本规则要防的副本。
    - 问者 = `kdx/` 下除提供方两文件（接口 + impl 分区）外，**剥注释后**出现 `name(` 的文件。
      剥注释是必须的：接口注释里满是在解释这些谓词的名字，不剥 = 每条都自带一个假问者。
    - 🔴 **tests/ 不在问者扫描面**：测试调用者不算消费者（isSchedulable 的调用者全在 tests，
      一条生产路径也没守住）。
    - **传递存活**：被「已存活的谓词」在**函数体内**调用的谓词算活（`graphHasPassState` 的唯一
      问者是同模块的 `graphHasDeferredLight`，而后者有生产问者）。体边界用花括号配对取，
      不按文件粗算——按文件算会让两条**互相引用而都无人问**的死谓词彼此点亮 = 假绿。
    - 零问者 = ERROR，处置二选一：接上问者，或删掉它（裁决句 → git:docs/archive/配置正交性_plan.md §5.2
      「无消费者的机制删除或降级，不挂号」）。**不是**来登记额度——本规则没有基线文件。
      （本规则落地当天就抓到两条自建的零问者谓词 `graphHasAttachment` / `graphPassIndex`
      ——「先建后找」正是它要拦的动作，S1b/S3 有问者了再长回来。）

    ## 失效必须出声
    源文件读不到 / 解析出 0 条谓词 / 问者面 0 个文件 ⟹ ERROR（"没数"不是"都干净"，
    同 §10 RPC 路由对账的纪律）。命名约定改了（比如全改成 `hasXxx`）会让解析掉到 0 而红——
    那是**期望行为**，不是误报。

    ## 盲区（写下来不装没看见）
    - **只判「有没有」不判「够不够」**：只被一处调用的谓词也过。改成「每条 ≥N 问者」会把
      「先切一处、下一刀再切其余」的正常分阶段施工判红。
    - 经函数指针 / 宏 / 模板间接调用的形态扫不到（本仓当前无此形态）。
    - 名字出现在**字符串字面量**里会被当成问者（`strip_comments` 不剥字面量）——当前无此形态，
      出现即误报，届时收紧而不是放宽本规则。
    """
    src = read_text(Path(ROOT) / GRAPH_FACT_PREDICATE_SOURCE_FILE)
    if src is None:
        return [Warning("tools/checks/config.py", 0,
            f"图事实谓词对账**本次未做任何对账**：{GRAPH_FACT_PREDICATE_SOURCE_FILE} 读不到"
            "（改名 / 搬走了？同步改 tools/checks/config.py 的 GRAPH_FACT_PREDICATE_SOURCE_FILE）"
            "——「零警告」不是「每条谓词都有人问」", "error")]
    names = sorted(set(re.findall(GRAPH_FACT_PREDICATE_RE, strip_comments(src), re.M)))
    if not names:
        return [Warning(GRAPH_FACT_PREDICATE_SOURCE_FILE, 0,
            "图事实谓词对账**本次未做任何对账**：解析出 0 条 "
            f"`export … graph<大写>(` 声明（命名约定改了？同步改 tools/checks/config.py 的 "
            "GRAPH_FACT_PREDICATE_RE，别让这条规则静默空跑）", "error")]
    callers: dict[str, list[str]] = {n: [] for n in names}
    provider_src = ""
    scanned = 0
    for rel in kdx_cppm_files():
        text = strip_comments(read_text(Path(ROOT) / rel) or "")
        if Path(rel).name in GRAPH_FACT_PROVIDER_FILES:
            provider_src += text + "\n"  # 提供方内部引用走下面的「函数体」判据，不算问者
            continue
        scanned += 1
        for n in names:
            if re.search(rf"\b{n}\s*\(", text):
                callers[n].append(rel)
    if scanned == 0:
        return [Warning("tools/checks/config.py", 0,
            "图事实谓词对账**本次未做任何对账**：问者扫描面（kdx/ 的 .cppm）解析出 0 个文件"
            "——「零警告」不是「每条谓词都有人问」", "error")]
    # 传递存活：从「有生产问者」的谓词出发，沿**调用边的反方向**做闭包——
    # 「活的 m 调用了 n」才让 n 活（方向写反 = 被调用者点亮调用者，一条死谓词只要调用了
    # 任何活谓词就永久假绿）。边只在**提供方函数体**内取，不按文件粗算：按文件算会让两条
    # 互相引用、而都无人问的死谓词彼此点亮。
    bodies = _balanced_bodies(provider_src, names)
    live = {n for n in names if callers[n]}
    grew = True
    while grew:
        grew = False
        for n in names:
            if n in live:
                continue
            if any(m in live and m != n and re.search(rf"\b{n}\s*\(", bodies.get(m, ""))
                   for m in names):
                live.add(n)
                grew = True
    SCAN_GRAPH_FACT_PREDICATES.clear()
    SCAN_GRAPH_FACT_PREDICATES.update({n: len(callers[n]) for n in names})
    SCAN_GRAPH_FACT_DEAD[:] = [n for n in names if n not in live]
    return [Warning(GRAPH_FACT_PREDICATE_SOURCE_FILE, 0,
        f"图事实谓词 `{n}` 生产侧零问者、也不在任何存活谓词的调用链上 = 机制常驻、收益悬空"
        "（反面教材 = `OffGraphSchedule::isSchedulable`：接口 + 实现 + 单测都在、生产侧没人问）。"
        "处置二选一：接上问者，或删掉它（→ git:docs/archive/配置正交性_plan.md §5.2「无消费者的机制"
        "删除或降级，不挂号」）。🔴 本规则没有基线可登记——「先建后找」就是本条要防的形态。",
        "error") for n in SCAN_GRAPH_FACT_DEAD]


# ─── 生产装饰器「禁止新增」（长程计划 §4 P2-c 护栏换轨，§15）───────────────────────────

SCAN_PRODUCTION_DECORATORS: dict[str, int] = {}


def production_decorator_readout() -> str:
    """扫描面命中 / allowlist 命中 / 未登记 / 名单落空 四档读数；没跑过 = 空串（main.py 据此打「未执行」）。

    🔴 **四个数一起印**：只报「未登记 0 条」而扫描面掉到 0 会被读成干净（同 §14 的读数纪律）。
    """
    if not SCAN_PRODUCTION_DECORATORS:
        return ""
    d = SCAN_PRODUCTION_DECORATORS
    return (f"生产装饰器入口 {d['found']} 条（allowlist 命中 {d['allowlisted']}"
            f"/登记 {d['registered']} 名）/ 未登记 {d['unregistered']} 条"
            f" / 名单落空 {d['stale']} 条")


def production_decorator_files() -> tuple[list[str], list[str]]:
    """扫描面（`PRODUCTION_DECORATOR_SCAN_DIRS` 下全部 `.cppm`，排除 `generated/`）→ (可读, 读不到)。

    读不到的文件**带回来**而不是静默跳过（口径同 `fs.tests_cppm_files`）：本规则判的是「一枚
    入口有没有登记」，少扫一个文件不是「少一条警告」，是**那条入口整个不在账上**。
    """
    ok: list[str] = []
    bad: list[str] = []
    for d in PRODUCTION_DECORATOR_SCAN_DIRS:
        base = Path(ROOT) / d
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*.cppm")):
            if not p.is_file() or "generated" in p.relative_to(base).parts:
                continue
            rel = rel_posix(p)
            (ok if read_text(Path(ROOT) / rel) is not None else bad).append(rel)
    return sorted(set(ok)), sorted(set(bad))


def production_decorator_checks() -> list[Warning]:
    """生产路径不许新增直接改真实 `RgGraphDesc` 的 `decorate<大写>…Pass`（长程计划 §2 不变量 1）。

    ## 病根（换轨前后各一个，先说清楚为什么换了）
    旧规则 `decoration_order_predicate_checks`（债-129 S3）钉的是「锚 `swapchainColorConsumerIndex`
    的链装饰器必须同时问共用次序判据 `graphDecoratedTooLate`」，因为那时**调用序决定落点**。目录
    `RgImplementationDesc.after/before` + `checkAdoptionOrder` 落地以后，次序改由**申报**决定，行为面
    由 `tests/test_render_graph_order.cppm`（目录边对账 + 7 对两种顺序 + 测试内删边的自敏感变异）
    钉住 ⟹ 旧判据的受约束者到 T7b2b2（`decorateAoApplyPass` 退场，2026-12-08）已归零，留它会
    **空跑**（§4 P2-c 明文不许）。

    换轨后要拦的形态换了：真正的风险不再是「装饰器没问判据」，而是**有人再造一枚生产装饰器**——
    直接原地改 `RgGraphDesc`、不走 catalog + plan + `applyFeaturePlan`。那种入口一旦存在，
    §2 不变量 1（图拓扑只由 plan/ops 来路）就不是不变量而是习惯，且**编译与 compile 都不报**：
    旧装饰器当年就是这样长到 9 枚的。

    ## 判据
    - **扫描面** = `PRODUCTION_DECORATOR_SCAN_DIRS` 下全部 `.cppm`（剥注释后，排除 `generated/`）。
      扫全仓而不是旧的那一个文件：入口搬家不该等于脱离对账。
    - **命中** = 按命名约定（行首 `返回类型 decorate<大写>…Pass(`）认出的名字，且能在**同一文件**里
      取到配对花括号的**函数体**（复用 `_balanced_bodies`：声明以 `;` 收尾，`[^;]*?` 吃不过去 ⟹
      主接口里的声明不会被算成定义，只由它所在分区那条命中）。
    - **allowlist**（`PRODUCTION_DECORATOR_ALLOWLIST`，名字 → 理由）= 在案例外的入口。
      🔴 **终态 = 零入口**（T2，2026-12-09：RTGI trace 那最后一枚形状源也删了）：空名单 + 扫描面
      零定义 = **合法终态**，不是「未做对账」。名单非空时每条仍须写理由（基础图 finalize /
      只改副本的形状源；后者请先改名别占 `decorate*Pass` 这个约定名）。
    - 🔴 **理由为空 = ERROR**：一条没理由的登记既挡不住下一个，review 也判不了真伪。
    - **未登记的新定义 = ERROR**：走 plan/ops；若这是基础图 finalize 或形状源，请改名（别叫
      `decorate*Pass`）并登记进 allowlist 写清理由。
    - **名单里的名字在扫描面里找不到 = ERROR**：它已经退场或改名了而表没缩——删装饰器的那一刀
      必须**同批**缩表（T2 已经这么做过：删 `decorateRtgiTracePass` 与清空名单同批），
      否则这条规则会把"名单比代码长"读成正常状态。
    - 🔴 **零基线、无额度**（同 §14）：给它开登记处 = 把护栏改成额度。

    ## 失效必须出声
    三种"没数"各一条 ERROR，都不许被读成"零警告 = 路径干净"：扫描面目录里一个 `.cppm` 也没有（或
    目录不存在）/ 面里有文件读不到 / 命中了却一个函数体都取不到（定义搬出扫描面了 ⟹ 名单在、账上
    没有）。零命中**不是**失效：它正是终态（此时若 allowlist 非空，逐条报 stale）。

    ## 盲区（写下来不装没看见）
    - **只认命名约定**：一枚改真实 desc 的函数若改叫 `applyFooPassLater` 就扫不到。刻意如此——
      判"它改不改 desc"要跨过程数据流，静态做不动；命名约定是本仓一贯的入口纪律（§13 / §14 同口径），
      review 看得见改名，机器看不见改名。
    - **只扫 `kdx/`**：`tests/` 里的夹具函数不算生产入口（本规则的射程 = 生产路径）。测试侧对旧
      装饰器的调用因此不在账上，那是 §4 P2 各刀的迁移清单要管的事，不是这条。
    - allowlist 的**理由内容**机器不判（只判非空）：写一句废话也算登记。裁决权在 review。
    """
    files, unreadable = production_decorator_files()
    if not files:
        return [Warning("tools/checks/config.py", 0,
            "生产装饰器对账**本次未做任何对账**：扫描面（"
            + " / ".join(f"{d}/**/*.cppm" for d in PRODUCTION_DECORATOR_SCAN_DIRS)
            + "）解析出 0 个文件（目录改名 / 整棵搬走？同步改 tools/checks/config.py 的 "
            "PRODUCTION_DECORATOR_SCAN_DIRS）——「零警告」不是「生产路径没有第二轨」", "error")]
    out: list[Warning] = [Warning(rel, 0,
        "生产装饰器对账**本次未做任何对账**：扫描面里的 .cppm 读不到（权限 / 半写？修好再跑）"
        "——少扫一个文件不是少一条警告，是**那条入口整个不在账上**", "error") for rel in unreadable]
    bodies: dict[str, str] = {}
    mentioned: dict[str, str] = {}
    for rel in files:
        code = strip_comments(read_text(Path(ROOT) / rel) or "")
        for name in sorted(set(re.findall(PRODUCTION_DECORATOR_RE, code, re.M))):
            mentioned.setdefault(name, rel)
            if _balanced_bodies(code, [name]).get(name) is not None and name not in bodies:
                bodies[name] = rel
    registered = set(PRODUCTION_DECORATOR_ALLOWLIST)
    out += [Warning("tools/checks/config.py", 0,
        f"allowlist 里的 `{n}` **没有理由**：一条不写理由的登记既挡不住下一个入口，review 也判不了"
        "真伪。理由要回答两件事：① 它为什么不是第二条生产改图路径（哪条不变量/裁决允许它）"
        "② 哪一刀把它从名单里划掉。", "error")
        for n in sorted(registered) if not str(PRODUCTION_DECORATOR_ALLOWLIST[n]).strip()]
    unregistered = [n for n in sorted(bodies) if n not in registered]
    stale = [n for n in sorted(registered) if n not in bodies]
    SCAN_PRODUCTION_DECORATORS.clear()
    SCAN_PRODUCTION_DECORATORS.update({
        "found": len(bodies), "allowlisted": len(bodies) - len(unregistered),
        "registered": len(registered), "unregistered": len(unregistered), "stale": len(stale)})
    stale_warnings = [Warning("tools/checks/config.py", 0,
        f"allowlist 里的 `{n}` 在扫描面里**找不到对应的函数定义** = 它已退场 / 改名 / 搬走，而名单没"
        "缩。删装饰器的那一刀必须**同一批**把它从 PRODUCTION_DECORATOR_ALLOWLIST 划掉（否则这张表"
        "会一直比代码长，而「名单里有 = 已记账」的读法就废了）。", "error") for n in stale]
    if not mentioned:
        # 终态：扫描面零定义。allowlist 为空 = 合法（本函数返回零警告，读数仍打印五个 0）；
        # 名单非空 = 上面那批 stale 各一条 ERROR。
        return out + stale_warnings
    # 命中了名字却取不到函数体 = 只有声明、定义在扫描面外（搬家）⟹ 它照样是生产入口，但本规则
    # 对它一无所知。宁可红一次让人回答"定义搬哪了"，不可静默放行（同 §14 的保守取向）。
    homeless = [n for n, f in mentioned.items() if n not in bodies]
    out += [Warning(mentioned[n], 0,
        f"生产装饰器对账**本次未做任何对账**：`{n}` 命中命名约定却在 {mentioned[n]} 里取不到函数体"
        "（定义搬出扫描面 / 只剩声明？）——搬家不等于脱离对账：同步改 PRODUCTION_DECORATOR_SCAN_DIRS，"
        "或说明它为什么不再是一枚入口", "error") for n in sorted(homeless)]
    if not bodies:
        out.append(Warning("tools/checks/config.py", 0,
            "生产装饰器对账**本次未做任何对账**：" + str(len(mentioned)) + " 条命名约定命中里 0 条取得"
            "函数体（定义整个不在扫描面内 ⟹ 名单在、账上没有）——先修扫描面，别把「没数」读成"
            "「生产路径干净」", "error"))
        return out
    out += [Warning(bodies[n], 0,
        f"生产装饰器 `{n}` = 直接改真实 `RgGraphDesc` 的图编辑入口，而**特性**的图拓扑只有一条来路 "
        "= catalog 登记 feature id + plan 函数产 `RgEditOp` + `applyFeaturePlan` 落图（长程计划 §2 "
        "不变量 1）。新写一枚链效果请走这条（velocity / contact_shadow / ssr / aa.taa 都是样板）；"
        "若它确实不是特性装饰（基础图 finalize、或只改副本的 plan 形状源），**请改名**（别占 "
        "`decorate*Pass` 这个约定名）并登记进 `tools/checks/config.py` 的 "
        "PRODUCTION_DECORATOR_ALLOWLIST 写清理由。🔴 本规则没有基线可登记——开额度 = 把护栏改成额度。"
        "（次序契约不归本条：目录 `after/before` + `checkAdoptionOrder`，行为矩阵 = "
        "tests/test_render_graph_order.cppm）", "error") for n in unregistered]
    return out + stale_warnings


# ─── 对话黑话冻结（§16；对照表 = skill kdx-glossary）─────────────────────────────

JARGON_SCAN_NOTES: dict[str, str] = {}

_JARGON_ROW_RE = re.compile(r"^\|(.+)\|\s*$")


def jargon_terms() -> tuple[dict[str, str], str | None]:
    """解析 skill `kdx-glossary` 的对照表 → ({术语: 处置}, 失效原因)。

    🔴 **表就是名单的唯一真相源**，config 里不抄词表——抄一份就得再写一条规则去对账两份副本，
    而那正是本项目反复红过的「抄名单」形态（`kdx-doc-placement` §反模式）。表第一列 = 术语
    （` / ` 分隔同义写法，各自独立成条），第三列 = 处置（`config.JARGON_DISPOSITIONS`）。

    失效一律带原因返回：表读不到 / 找不到 `## 对照表` / 解析出 0 条 / 处置不在词表里。本规则的
    判定是**数数**，名单空了不会少一条警告，而是整条规则静默变瞎——而"零警告"会被读成
    "方言没再长大"（同 §1.6 / §10 / §14 的取向）。
    """
    src = read_text(Path(ROOT) / JARGON_GLOSSARY_FILE)
    if src is None:
        return {}, f"读不到 {JARGON_GLOSSARY_FILE}"
    lines = src.splitlines()
    try:
        start = lines.index(JARGON_TABLE_HEAD)
    except ValueError:
        return {}, f"{JARGON_GLOSSARY_FILE} 里找不到「{JARGON_TABLE_HEAD}」小节（改名会让本规则静默变瞎）"
    terms: dict[str, str] = {}
    for line in lines[start + 1:]:
        if line.startswith("##"):
            break
        m = _JARGON_ROW_RE.match(line)
        if not m:
            continue
        cells = [c.strip().strip("`") for c in m.group(1).split("|")]
        if len(cells) < 3 or cells[0] in ("术语", "") or set(cells[0]) <= {"-", ":", " "}:
            continue  # 表头 / 分隔行
        if cells[2] not in JARGON_DISPOSITIONS:
            return {}, (f"「{JARGON_TABLE_HEAD}」表里「{cells[0]}」的处置是 {cells[2]!r}，"
                        f"不在 {JARGON_DISPOSITIONS} 之内（处置写错 = 棘轮面静默变化）")
        for term in (t.strip().strip("`") for t in cells[0].split("/")):
            if term:
                terms[term] = cells[2]
    if not terms:
        return {}, f"「{JARGON_TABLE_HEAD}」解析出 0 条术语（表格式变了而本规则没跟上 = 空跑）"
    return terms, None


def jargon_scan_files() -> tuple[list[str], str | None]:
    """棘轮扫描面 = **驱动对话文体的那一层**（AGENTS + docs + skills 的 .md）。

    不含 `kdx/` 与 `tools/` 的源码注释：那边这套词有局部上下文、单条读得懂，一次性清洗是纯
    churn；而对话文体只由每次开工都进上下文的那一层决定，钉那里才命中成因。
    对照表本体排除——它必须把这些词写出来才能翻译它们（否则它自己就是最大的"违规"文件）。
    """
    if missing := [f for f in JARGON_SCAN_FILES if not (Path(ROOT) / f).is_file()]:
        return [], f"扫描面白名单文件不存在：{missing}"
    out = list(JARGON_SCAN_FILES)
    for d in JARGON_SCAN_DIRS:
        base = Path(ROOT) / d
        if not base.is_dir():
            return [], f"扫描面目录不存在：{d}/"
        out += [rel_posix(p) for p in base.rglob("*")
                if p.is_file() and p.suffix in JARGON_SCAN_SUFFIXES]
    if not (out := sorted(set(out) - set(JARGON_SCAN_EXCLUDE))):
        return [], "扫描面为空"
    return out, None


def jargon_scan() -> tuple[dict[str, str], dict[str, str], str | None]:
    """跑一遍扫描面 → ({术语: 处置}, {文件: 文本}, 失效原因)；顺带记读数供收账命令自检。"""
    JARGON_SCAN_NOTES.clear()
    terms, err = jargon_terms()
    if err:
        return {}, {}, err
    files, err = jargon_scan_files()
    if err:
        return {}, {}, err
    texts: dict[str, str] = {}
    for rel in files:
        if (src := read_text(Path(ROOT) / rel)) is None:
            return {}, {}, f"扫描面文件读不到：{rel}"
        texts[rel] = src
    ratchet = sorted(t for t, d in terms.items() if d == JARGON_DISPOSITION_REPLACE)
    JARGON_SCAN_NOTES["scan"] = (f"{len(texts)} 个文件 / 棘轮词 {len(ratchet)} 条")
    return terms, texts, None


def jargon_readout() -> str:
    """最近一次扫描的覆盖面读数（空 = 扫描面没跑起来，收账命令据此**拒绝落笔**）。"""
    return JARGON_SCAN_NOTES.get("scan", "")


def jargon_counts() -> dict[str, int]:
    """逐文件计数 → `{"文件::词": 次数}`（只数处置为「换掉」的词，零次不登记）。"""
    terms, texts, _ = jargon_scan()
    ratchet = {t for t, d in terms.items() if d == JARGON_DISPOSITION_REPLACE}
    return {f"{rel}::{t}": n for rel, src in texts.items() for t in ratchet if (n := src.count(t))}


def load_jargon_baseline() -> tuple[dict[str, int], str | None]:
    """读黑话棘轮基线 → ({`文件::词`: 允许条数}, 不可用原因)。

    空表 / 坏格式一律返回原因串而不是当"零额度"用——同 `load_doc_pointer_baseline`：
    把"没数"读成"干净"就是假绿。
    """
    path = Path(ROOT) / JARGON_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{JARGON_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return {}, f"基线文件读不出来：{JARGON_BASELINE_FILE}（{type(e).__name__}: {e}）"
    if not isinstance(data, dict) or not isinstance(data.get("files"), dict):
        return {}, f"基线顶层或缺 `files` 对象（格式不符）：{JARGON_BASELINE_FILE}"
    files = data["files"]
    if bad := sorted(str(k) for k, v in files.items()
                     if isinstance(v, bool) or not isinstance(v, int)):
        return {}, f"基线 `files` 有非整数条数：{JARGON_BASELINE_FILE} 的 {bad[:3]}"
    return {str(k): int(v) for k, v in files.items()}, None


def write_jargon_baseline(counts: dict[str, int]) -> str:
    """按当前条数重写棘轮基线（收账）；返回写入路径。"""
    files = {k: int(v) for k, v in sorted(counts.items())}
    path = Path(ROOT) / JARGON_BASELINE_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(
        {"_comment": JARGON_BASELINE_COMMENT,
         "total": sum(files.values()), "files": files},
        ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return JARGON_BASELINE_FILE


def jargon_ratchet_checks() -> list[Warning]:
    """冻结本项目自造隐喻的增长（warning 级）+ 护栏自己失效（error 级）。

    **立论**：这套方言不是"模型爱装"。AGENTS.md + skills 每次开工都进上下文，模型照那个文体
    回话 ⟹ **文档是方言的生成器**；而 AGENTS 的预算制（"写结论 + 指针不写论证"）让一个已付过
    钱的隐喻比一句白话便宜 ⟹ 激励正好在造词：写文档省下的力气，全部转成用户**每一次对话**的解码
    成本，且没有任何规则给这笔账定价。本条把这笔账的**增量**挂回写文档的人身上。

    **判定**（warning 级，两条）：
    ① **棘轮**：处置为「换掉」的词（纯隐喻、无代码 / 命令 / 配置锚点）在某文件的出现次数
       **> 基线** → 点名。存量钉死只准降不准升，所以今天不必清洗 866 处「红线」，但**谁也别再加**。
    ② **死词**：对照表登记了、扫描面里却 0 次 → 点名。表里留一条没人用的词 = 下一个会话照旧
       拿它当权威解释，而它解释的东西可能已经不存在（同 §1.9「副本必然漂」）。

    **失效出声**（error 级）：对照表读不到 / 小节改名 / 解析出 0 条 / 处置写错 / 扫描面起不来 /
    基线不可用——本规则是数数的，"没数"必须区别于"零新增"。

    **不判什么**：对话里的用词（回复不是仓库文件，写不出断言）。那条住全局
    `~/.config/opencode/AGENTS.md`，是注释不是防线，本条不假装它能管到对话。
    """
    terms, texts, err = jargon_scan()
    if err:
        return [Warning(JARGON_GLOSSARY_FILE, 1,
            f"黑话冻结**无法执行**（{err}）——这不是「方言没再长大」", "error")]
    warnings: list[Warning] = []
    for term, disp in sorted(terms.items()):
        if not any(term in src for src in texts.values()):
            warnings.append(Warning(JARGON_GLOSSARY_FILE, 1,
                f"对照表登记「{term}」（处置 {disp}），但扫描面 0 次——这个词已没人用（删这条）"
                "或写法变了（改表）；表里留一条没人用的词，下一个会话仍会拿它当权威解释"))
    baseline, err = load_jargon_baseline()
    if err:
        warnings.append(Warning(JARGON_GLOSSARY_FILE, 1,
            f"黑话棘轮基线不可用（{err}）——此时「零警告」不代表没新增黑话；"
            f"用 `{JARGON_UPDATE_CMD}` 重建", "error"))
        return warnings
    for rel, src in sorted(texts.items()):
        for term in sorted(t for t, d in terms.items() if d == JARGON_DISPOSITION_REPLACE):
            if (n := src.count(term)) > (allowed := baseline.get(f"{rel}::{term}", 0)):
                warnings.append(Warning(rel, 1,
                    f"新增对话黑话「{term}」：{allowed} → {n} 次。这个词在对照表里的处置是「换掉」"
                    "（纯隐喻、无代码锚点，删掉不丢信息）——**改写成本句的白话**，不是来基线里"
                    f"登记额度；白话写法 → skill kdx-glossary（真清掉一批后 `{JARGON_UPDATE_CMD}` 收账）"))
    return warnings


# ─── 每帧渲染输入的热重载覆盖性（债-175，§17）────────────────────────────────────

# 🔴 SCAN_HOT_RELOAD **只由 R-HR1 写**：main.py 的读数行读它——没跑过规则就必须是空，
# 否则「每帧字段 0」会被读成「覆盖性 100%」。
SCAN_HOT_RELOAD: dict[str, int] = {}

def _scene_env_fields() -> set[str]:
    """SceneEnv 的字段名（从声明处抽，不抄名单——抄一次漂一次）。"""
    src = strip_comments(read_text(Path(ROOT) / HOT_RELOAD_CTX_FILE) or "")
    at = src.find(HOT_RELOAD_CTX_STRUCT)
    if at < 0:
        return set()
    end = src.find("\n};", at)
    body = src[at:end if end > 0 else None]
    out: set[str] = set()
    for line in body.splitlines():
        m = re.match(r"\s*(?:bool|float|double|int|uint\d+_t|glm::[A-Za-z0-9_]+"
                     r"|ShBandGain|std::[A-Za-z_]+)\s+([A-Za-z_][A-Za-z0-9_]*)", line)
        if m:
            out.add(m.group(1))
    return out


def _slice_watch_callback(src: str, anchor: str) -> str:
    """截出 scene.lua 那条 watch 回调的**函数体**（从锚点到下一条 watch）。

    为什么必须截而不是全文数：白名单的语义是"**这条**回调套了哪些字段"。全文数会把别的
    watch（camera.lua / log_level.json）与文件里其他 env 读写混进来，把"漏接"读成"接了"。
    """
    at = src.find(anchor)
    if at < 0:
        return ""
    nxt = src.find("watch(sourceDir /", at + len(anchor))
    return src[at:nxt if nxt > 0 else None]


def _hot_param_mirror_fields() -> dict[str, str]:
    """参数名 → SceneEnv 字段名，从 scene_param_mirror 的映射表抽（不抄第二份表）。

    S5 起 scene.lua 回调里 ao.strength 经 applyHotParam 写入，不再是字面 `env.x =`；
    护栏若不认这条路径，会把「已经接上」误报成「没接」，诱导人去基线登记假理由。
    """
    src = strip_comments(read_text(Path(ROOT) / HOT_RELOAD_PARAM_MIRROR_FILE) or "")
    return {m.group(1): m.group(2) for m in re.finditer(
        r'\{\s*"[^"]+"\s*,\s*"([^"]+)"\s*,\s*Target::([A-Za-z_][A-Za-z0-9_]*)', src)}

def _hot_reload_frame_reads() -> dict[str, set[str]]:
    """射程内每个文件读到的 `env.<字段>` 集合（剥注释后）。

    为什么是**多文件求并**而不是单文件（2026-11-07 拆区）：每帧填 scene data 的代码原先全住
    `render_list:impl`，尾区填充七枚搬进兄弟分区 `render_list:scene_tail` 之后只数前者会让那
    七枚读的字段静默掉出射程——判据不会喊，它只是少查了几个字段（覆盖面塌了还被读成"零警告"）。
    返回按文件分开的表（而不是直接给并集）：报错要点名**哪个文件**读到的那个字段。
    """
    return {f: set(re.findall(r"\benv\.([A-Za-z_][A-Za-z0-9_]*)",
                              strip_comments(read_text(Path(ROOT) / f) or "")))
            for f in HOT_RELOAD_FRAME_FILES}


def hot_reload_coverage_checks() -> list[Warning]:
    """R-HR1：每帧渲染路径读到的 SceneEnv 字段，必须**要么**可热重载**要么**写明理由。

    真实失效形态（本条的存在理由）：新加一枚影响画面的旋钮，把它放在"改一次要重开一次进程"
    的位置上。代价不是错，是**慢**——实测引擎启动 12.1s、同进程内每多一拍 0.29s，于是"扫一张
    38 档的表"从 35 秒变成 8.1 分钟；慢到没人扫 = 旋钮白加（债-175 的这一次就是这么撞上的）。

    射程（**只此一路**，别把它读成"所有配置键都查了"）：scene.lua → `SceneEnv` ctx →
    `renderListSystem` 每帧拷进 scene data 那条路。装载期才用的键（资产路径、图形态开关）
    不在这里，它们由基线那侧的 reason 说明。
    """
    warnings: list[Warning] = []
    fields = _scene_env_fields()
    frame_reads = _hot_reload_frame_reads()
    wiring_src = strip_comments(read_text(Path(ROOT) / HOT_RELOAD_WIRING_FILE) or "")
    if not fields or not any(frame_reads.values()) or not wiring_src:
        return [Warning(HOT_RELOAD_WIRING_FILE, 0,
                "热重载覆盖性护栏（R-HR1）**本次未做任何对账**："
                f"SceneEnv 字段 {len(fields)} 条 / 每帧文件 "
                f"{[f for f in HOT_RELOAD_FRAME_FILES if not frame_reads[f]]} 抽不到东西 / "
                f"接线文件 {len(wiring_src)} 字符 ——「零警告」不代表覆盖性没问题", "error")]
    callback = _slice_watch_callback(wiring_src, HOT_RELOAD_WATCH_KEY)
    if len(callback) < 200:
        return [Warning(HOT_RELOAD_WIRING_FILE, 0,
                f"热重载覆盖性护栏（R-HR1）**本次未做任何对账**：截不到 scene.lua 的重载回调"
                f"（锚点 `{HOT_RELOAD_WATCH_KEY}` 还在吗）——「零警告」不代表覆盖性没问题",
                "error")]

    per_frame = set().union(*frame_reads.values())
    wired = set(re.findall(r"\benv\.([A-Za-z_][A-Za-z0-9_]*)\s*=(?!=)", callback))
    # S5 参数面：hot 参数经唯一映射 applyHotParam 写入（scene.lua 回调不再直接写字段）。
    mirror = _hot_param_mirror_fields()
    for param in re.findall(
            r'applyHotParam\(\s*"[^"]+"\s*,\s*RgParamValue\{\s*\.name\s*=\s*"([^"]+)"',
            callback):
        if param in mirror:
            wired.add(mirror[param])
    # 报错要点名**哪个文件**读到的那个字段（多个文件都在射程里，含糊的"每帧文件"没法跳）
    def reader_of(name: str) -> str:
        return next((f for f in HOT_RELOAD_FRAME_FILES if name in frame_reads[f]),
                    HOT_RELOAD_FRAME_FILES[0])
    # 抽取自检：每帧侧若读到**不是** SceneEnv 字段的名字，说明那个 `env` 是别的局部量，
    # 本条规则的射程当场失效（出声，别让它安静地按半套字段判"覆盖性没问题"）。
    strays = per_frame - fields
    if strays:
        first = reader_of(sorted(strays)[0])
        warnings.append(Warning(first, 0,
            f"热重载覆盖性护栏（R-HR1）在 {first} 里读到非 SceneEnv 字段 "
            f"{sorted(strays)}——那里的 `env` 可能不是 SceneEnv，本条判据的抽取已失真", "error"))
        per_frame &= fields
    # 白名单完整性：回调写的字段必须是真字段（拼错的赋值 = 静默不生效，正是"改了没反应"）
    for name in sorted(wired - fields):
        warnings.append(Warning(HOT_RELOAD_WIRING_FILE, 0,
            f"scene.lua 热重载回调写了 `env.{name}`，但 SceneEnv 里没有这个字段——"
            "赋值静默不生效（拼错 / 字段已删），这个键其实**不可热重载**", "error"))

    baseline, err = _load_hot_reload_baseline()
    if err:
        return warnings + [Warning(HOT_RELOAD_BASELINE_FILE, 0,
            f"热重载覆盖性基线不可用（{err}）——此时「零警告」不代表没漏接；"
            f"用 `{HOT_RELOAD_UPDATE_CMD}` 重建", "error")]
    SCAN_HOT_RELOAD.update({"每帧字段": len(per_frame), "可热重载": len(per_frame & wired),
                            "基线": len(baseline)})
    for name in sorted(per_frame - wired):
        reason = baseline.get(name, "")
        if name not in baseline:
            warnings.append(Warning(reader_of(name), 0,
                f"每帧渲染输入 `SceneEnv::{name}` 不可热重载，也没在基线里登记理由——"
                "要么接进 scene.lua 的重载回调（扫描成本 0.29s/档），要么登记"
                f"`{HOT_RELOAD_BASELINE_FILE}` 说明为什么只准装载期生效。"
                "漏了它不会报错，只会让下一张扫描表慢 20 倍（实测 35s → 8.1min）", "error"))
        elif len(reason.strip()) < 8:
            warnings.append(Warning(HOT_RELOAD_BASELINE_FILE, 0,
                f"基线条目 `{name}` 的理由为空或太短（{reason!r}）——登记的理由就是这条规则"
                "唯一的文档产出，空着等于没登记", "error"))
    for name in sorted(set(baseline) - per_frame):
        warnings.append(Warning(HOT_RELOAD_BASELINE_FILE, 0,
            f"热重载基线仍登记 `{name}` 但它已不在每帧渲染输入里（字段改名/删除？）——"
            f"用 `{HOT_RELOAD_UPDATE_CMD}` 收账"))
    return warnings


def _load_hot_reload_baseline() -> tuple[dict[str, str], str]:
    """读基线（字段名 → 理由）。返回 (表, 失效原因)；原文件里的 `_comment` 一类下划线键忽略。"""
    path = Path(ROOT) / HOT_RELOAD_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{HOT_RELOAD_BASELINE_FILE}"
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (json.JSONDecodeError, OSError) as exc:
        return {}, f"基线文件读不出来：{type(exc).__name__}: {exc}"
    if not isinstance(raw, dict):
        return {}, "基线顶层不是对象（应为 {字段名: 理由}）"
    out = {k: v for k, v in raw.items() if not k.startswith("_")}
    bad = sorted(k for k, v in out.items() if not isinstance(v, str))
    if bad:
        return {}, f"这些条目的理由不是字符串：{bad}"
    return out, ""


def write_hot_reload_baseline() -> tuple[int, str]:
    """重写基线：**保留既有条目的理由**，只增删字段键。新出现的字段拒绝静默登记。"""
    old, err = _load_hot_reload_baseline()
    fields = _scene_env_fields()
    frame_reads = _hot_reload_frame_reads()
    wiring_src = strip_comments(read_text(Path(ROOT) / HOT_RELOAD_WIRING_FILE) or "")
    callback = _slice_watch_callback(wiring_src, HOT_RELOAD_WATCH_KEY)
    if not fields or not callback:
        return 0, f"抽取失败（SceneEnv 字段 {len(fields)} 条 / 回调 {len(callback)} 字符），未改写"
    per_frame = set().union(*frame_reads.values()) & fields
    wired = set(re.findall(r"\benv\.([A-Za-z_][A-Za-z0-9_]*)\s*=(?!=)", callback))
    need = sorted(per_frame - wired)
    missing = [n for n in need if n not in old]
    data = {k: v for k, v in old.items() if not k.startswith("_") and k in need}
    data = {"_comment": HOT_RELOAD_BASELINE_COMMENT, **data}
    Path(ROOT).joinpath(HOT_RELOAD_BASELINE_FILE).write_text(
        json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if missing:
        return len(data), ("这些字段每帧被读却没接进热重载回调，已**拒绝**替你登记（理由得你写）："
                           f"{missing}")
    return len(data), "ok"


# ─── 纯文本：墙钟读取面 = 允许名单（确定性 T0；docs/风格检查规则.md §20）─────────

_WALLCLOCK_REGEXES = tuple(
    (tok, re.compile(rf"(?<!\w){re.escape(tok)}(?!\w)"))
    for tok in WALLCLOCK_TOKENS
)
# 最近一次扫描的覆盖面读数与逐文件命中（读数不空 = 规则确实跑过）
WALLCLOCK_SCAN_NOTES: dict[str, int] = {}
WALLCLOCK_LAST_COUNTS: dict[str, int] = {}


def _scan_wallclock(files: dict[str, str]) -> dict[str, list[tuple[int, str]]]:
    """规则本体：吃 {仓库相对路径: 源码}，剥注释后按标识符边界命中 → {文件: [(行号, token)]}。

    🔴 不碰磁盘，所以射程锚点（`wallclock_scope_checks`）能直接喂合成输入进来——
    锚与规则因此共用同一份实现，锚不可能验的是一条已经没人走的路径。
    """
    hits: dict[str, list[tuple[int, str]]] = {}
    for rel, src in files.items():
        found = [(i, tok) for i, line in enumerate(strip_comments(src).splitlines(), 1)
                 for tok, rx in _WALLCLOCK_REGEXES if rx.search(line)]
        if found:
            hits[rel] = found
    return hits


def wallclock_checks() -> list[Warning]:
    """§20：墙钟 token 只允许在 `config.WALLCLOCK_ALLOWED_FILES` 里出现；新增即 error。

    与棘轮（§16/§19）的根本区别：这不是额度表，名单里的文件**不按条数放行**——
    T0 要的是「谁在读墙钟」可枚举，名单外多一处就红。文件必须实际存在才可进名单：
    名单里的旧路径若被删掉，读数会把"允许 N 个文件"印成 N，但扫描面只会命中 N-1 个，
    这个差额本身就是审计线索（与规则失效一起看）。
    """
    paths = kdx_cppm_files()
    files = {rel: src for rel in paths if (src := read_text(Path(ROOT) / rel)) is not None}
    hits = _scan_wallclock(files)
    allowed_hits = sum(len(v) for rel, v in hits.items() if rel in WALLCLOCK_ALLOWED_FILES)
    outside = sum(len(v) for rel, v in hits.items() if rel not in WALLCLOCK_ALLOWED_FILES)
    WALLCLOCK_SCAN_NOTES.clear()
    WALLCLOCK_SCAN_NOTES.update({
        "文件": len(files),
        "允许": len(WALLCLOCK_ALLOWED_FILES),
        "命中": sum(len(v) for v in hits.values()),
        "允许命中": allowed_hits,
        "名单外": outside,
    })
    WALLCLOCK_LAST_COUNTS.clear()
    WALLCLOCK_LAST_COUNTS.update({rel: len(v) for rel, v in hits.items()})
    warnings: list[Warning] = []
    # 失效必须出声：扫描面为空 / 名单为空 / 名单里一个命中都没有，都不能被读成"干净"
    if not files:
        warnings.append(Warning("tools/checks/config.py", 0,
            "墙钟读取面检查**未执行**：扫描面为空——这不是「名单外 0 条」", "error"))
    if not WALLCLOCK_ALLOWED_FILES:
        warnings.append(Warning("tools/checks/config.py", 0,
            "墙钟读取面检查**未执行**：允许名单为空——这不是「没有合法读者」", "error"))
    if files and not allowed_hits:
        warnings.append(Warning("tools/checks/config.py", 0,
            f"墙钟读取面检查**未执行**：扫了 {len(files)} 个 .cppm，允许名单里一个命中都没有"
            "（名单路径写错 / 规则静默失效？），别把「名单外 N 条」读成「只有新增在报」", "error"))
    for rel, found in sorted(hits.items()):
        if rel in WALLCLOCK_ALLOWED_FILES:
            continue
        for lineno, tok in found:
            warnings.append(Warning(rel, lineno,
                f"{tok}——{WALLCLOCK_MSG}（完整名单与理由见 {WALLCLOCK_DOC_ANCHOR}）", "error"))
    return warnings


def wallclock_readout() -> str:
    """覆盖面读数；空串 = 扫描面没跑起来（main 据此印「本次未执行」）。"""
    n = WALLCLOCK_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return (f"允许 {WALLCLOCK_SCAN_NOTES['允许']} 个文件 / "
            f"命中 {WALLCLOCK_SCAN_NOTES['命中']} 条 / "
            f"名单外 {WALLCLOCK_SCAN_NOTES['名单外']} 条")


# 锚点形如 (名字, {路径: 源码}, 是否必须报)。第一条 = 规则自身的阳性对照。
_WALLCLOCK_ANCHORS: tuple[tuple[str, dict[str, str], bool], ...] = (
    ("名单外文件读墙钟必须报（阳性对照）",
     {"kdx/scene/probe.cppm": "void f() { SDL_GetTicks(); }\n"}, True),
    ("唯一采样入口放行",
     {"kdx/frame/ecs/ecs_impl.cppm": "void f() { SDL_GetTicks(); }\n"}, False),
    ("其他合法读者放行",
     {"kdx/base/debug/profiler_impl.cppm": "void f() { std::chrono::steady_clock::now(); }\n"}, False),
    ("注释里的 token 不算（剥注释生效）",
     {"kdx/scene/probe.cppm": "// SDL_GetTicks();\n/* steady_clock */\n"}, False),
    ("名单不许放宽到任意 *Ticks 名",
     {"kdx/scene/probe.cppm": "void f() { SDL_GetTicksXYZ(); }\n"}, False),
)


def wallclock_scope_checks() -> list[Warning]:
    """§20 护栏的护栏：名单没被放宽、token 边界与剥注释没被改坏（合成输入喂规则本体）。"""
    out: list[Warning] = []
    for name, files, want in _WALLCLOCK_ANCHORS:
        bad = {rel for rel in _scan_wallclock(files)
               if rel not in WALLCLOCK_ALLOWED_FILES}
        if want and not bad:
            out.append(Warning(WALLCLOCK_DOC_ANCHOR, 0,
                f"墙钟读取面锚点失效：「{name}」没报——名单被放宽或规则静默失效", "error"))
        if not want and bad:
            out.append(Warning(WALLCLOCK_DOC_ANCHOR, 0,
                f"墙钟读取面锚点失效：「{name}」误报——名单或剥注释被改坏", "error"))
    return out


# ─── 纯文本：坐标原点减法只在唯一换算模块（债-219 刀C；docs/风格检查规则.md §22）─────

# 以 `.value` 结尾的成员链（`.value` 后面紧跟 `(` 的是 optional / expected 的方法调用，不算）。
_VALUE_CHAIN_RX = re.compile(
    r"\b[A-Za-z_]\w*(?:\s*(?:\.|->)\s*[A-Za-z_]\w*)*\s*(?:\.|->)\s*value\b(?!\s*\()")
# 减号运算符（二元 `-` 与复合赋值 `-=`）：不认箭头 `->`、自减 `--`。
_MINUS_AFTER_RX = re.compile(r"^\s*(?:-=|-(?![>=-]))")
_MINUS_BEFORE_RX = re.compile(r"(?:-=|(?<!-)-(?![>=-]))\s*$")

# 最近一次扫描的覆盖面读数（空读数 = 扫描面没跑起来）
COORDINATE_SCAN_NOTES: dict[str, int] = {}


def _origin_receiver_kind(chain: str) -> str | None:
    """成员链（以 `.value` 结尾）→ 命中的原点词；不是「原点身份访问」返回 None。"""
    members = [m for m in re.split(r"\s*(?:\.|->)\s*", chain.strip()) if m]
    if len(members) < 2 or members[-1] != "value":
        return None
    recv = members[:-1]
    if recv[-1] in COORDINATE_ORIGIN_FIELD_SUFFIXES:
        return recv[-1]
    if recv[0] in COORDINATE_ORIGIN_BASE_NAMES:
        return recv[0]
    return None


def _scan_coordinate_subtraction(files: dict[str, str]) -> dict[str, list[tuple[int, str]]]:
    """规则本体：吃 {仓库相对路径: 源码} → {文件: [(行号, 链)]}，判「原点身份访问 ± 减号」。

    🔴 不碰磁盘，所以射程锚点（`coordinate_subtraction_scope_checks`）能直接喂合成输入
    进来——锚与规则共用同一份实现。整份 clean 文本 + offset 算行号：跨行减法
    （`p\\n - origin.value`）与单行同判；注释先由 `strip_comments` 剥掉（行号不漂）。

    允许名单**不在这里**消费（由调用方 / 锚点过滤）：本体只回答「哪里出现了这个形态」，
    这样「名单里的文件也有命中」才能被数出来（= 规则没瞎的有效性读数）。
    """
    hits: dict[str, list[tuple[int, str]]] = {}
    for rel, src in files.items():
        code = strip_comments(src)
        found: list[tuple[int, str]] = []
        for m in _VALUE_CHAIN_RX.finditer(code):
            if _origin_receiver_kind(m.group(0)) is None:
                continue
            if (_MINUS_BEFORE_RX.search(code[:m.start()]) is None
                    and _MINUS_AFTER_RX.match(code[m.end():]) is None):
                continue
            found.append((code[:m.start()].count("\n") + 1, m.group(0).strip()))
        if found:
            # 同一行同一链只报一次（`origin.value - origin.value` 两侧各命中一次）
            hits[rel] = list(dict.fromkeys(found))
    return hits


def coordinate_subtraction_checks() -> list[Warning]:
    """§22（债-219 刀C）：名单外文件里 `Origin<Tag>.value` 参与减法 = error（--strict 红）。

    失效必须出声：扫描面为空 / 允许名单为空 / 名单里的文件一个命中都没有 ⟹ error。
    最后一条是关键：coordinate_rebase 是唯一换算模块，它里面必然有减法；数到 0 =
    正则被改坏或文件搬走了，此时「名单外 0 条」是假的干净。
    """
    paths = kdx_cppm_files()
    files = {rel: src for rel in paths if (src := read_text(Path(ROOT) / rel)) is not None}
    hits = _scan_coordinate_subtraction(files)
    allowed_hits = sum(len(v) for rel, v in hits.items()
                       if rel in COORDINATE_SUBTRACTION_ALLOWED_FILES)
    outside = {rel: v for rel, v in hits.items()
               if rel not in COORDINATE_SUBTRACTION_ALLOWED_FILES}
    COORDINATE_SCAN_NOTES.clear()
    COORDINATE_SCAN_NOTES.update({
        "文件": len(files),
        "允许": len(COORDINATE_SUBTRACTION_ALLOWED_FILES),
        "命中": sum(len(v) for v in hits.values()),
        "允许命中": allowed_hits,
        "名单外": sum(len(v) for v in outside.values()),
    })
    warnings: list[Warning] = []
    if not files:
        warnings.append(Warning("tools/checks/config.py", 0,
            "坐标减法守卫**未执行**：扫描面为空——这不是「名单外 0 条」", "error"))
    if not COORDINATE_SUBTRACTION_ALLOWED_FILES:
        warnings.append(Warning("tools/checks/config.py", 0,
            "坐标减法守卫**未执行**：允许名单为空——这不是「没有换算模块」", "error"))
    if files and not allowed_hits:
        warnings.append(Warning("tools/checks/config.py", 0,
            "坐标减法守卫**未执行**：允许名单里的文件一个原点减法都没数到"
            "（正则坏了 / 换算模块搬走了？）——别把「名单外 0 条」读成干净", "error"))
    for rel, found in sorted(outside.items()):
        for lineno, chain in found:
            warnings.append(Warning(rel, lineno,
                f"{chain} 参与减法——{COORDINATE_SUBTRACTION_MSG}"
                f"（判据与识别范围见 {COORDINATE_SUBTRACTION_DOC_ANCHOR}）", "error"))
    return warnings


def coordinate_subtraction_readout() -> str:
    """覆盖面读数；空串 = 扫描面没跑起来（main 据此印「本次未执行」）。"""
    n = COORDINATE_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return (f"允许 {COORDINATE_SCAN_NOTES['允许']} 个文件 / "
            f"命中 {COORDINATE_SCAN_NOTES['命中']} 条 / "
            f"名单外 {COORDINATE_SCAN_NOTES['名单外']} 条")


# 锚点形如 (名字, {路径: 源码}, 名单外是否必须报, 原始命中下限)。
# 第一条 = 规则自身的阳性对照（没它，后面几条「没报」无法与「规则根本没跑」区分）；
# raw_min 让「允许文件放行」必须建立在**规则确实认出了它**之上，而不是规则失明。
_COORDINATE_ANCHORS: tuple[tuple[str, dict[str, str], bool, int], ...] = (
    ("名单外 origin.value 作被减数必须报（阳性对照）",
     {"kdx/scene/probe.cppm": "void f() { auto d = origin.value - p; }\n"}, True, 0),
    ("名单外 origin.value 作减数必须报（另一侧）",
     {"kdx/scene/probe.cppm": "void f() { auto d = p - origin.value; }\n"}, True, 0),
    ("跨行减法必须报（整份 clean 文本判定）",
     {"kdx/scene/probe.cppm": "void f() {\n\tauto d = p\n\t\t- origin.value;\n}\n"}, True, 0),
    ("字段后缀形态必须报（snapshot->origin.value）",
     {"kdx/scene/probe.cppm": "void f() { auto d = snapshot->origin.value - p; }\n"}, True, 0),
    ("唯一换算模块内放行（原始命中 ≥1：是名单放行，不是没认出来）",
     {"kdx/base/model/coordinate_rebase.cppm":
      "glm::dvec3 h(const Origin<SpaceRender>& origin, const Origin<SpaceWet>& anchor) {\n"
      "\treturn origin.value - anchor.value;\n}\n"}, False, 1),
    ("注释里的减法不报（剥注释生效）",
     {"kdx/scene/probe.cppm": "// origin.value - p\nvoid f() {}\n"}, False, 0),
    ("普通非原点 .value 不报（ActionValue / optional 方法）",
     {"kdx/scene/probe.cppm":
      "void f() { auto d = action.value - 1.0f; auto e = opt.value() - 1; }\n"}, False, 0),
)


def coordinate_subtraction_scope_checks() -> list[Warning]:
    """§22 护栏的护栏：允许名单没被放宽、名字表/剥注释没被改坏（合成输入喂规则本体）。"""
    out: list[Warning] = []
    for name, files, want, raw_min in _COORDINATE_ANCHORS:
        hits = _scan_coordinate_subtraction(files)
        raw = sum(len(v) for v in hits.values())
        bad = sorted(rel for rel in hits
                     if rel not in COORDINATE_SUBTRACTION_ALLOWED_FILES)
        if want and not bad:
            out.append(Warning(COORDINATE_SUBTRACTION_DOC_ANCHOR, 0,
                f"坐标减法守卫锚点失效：「{name}」没报——识别被改坏或规则静默失效", "error"))
        if not want and bad:
            out.append(Warning(COORDINATE_SUBTRACTION_DOC_ANCHOR, 0,
                f"坐标减法守卫锚点失效：「{name}」误报 {bad[0]}"
                "——识别范围被放宽，会把正确写法判成违规", "error"))
        if raw < raw_min:
            out.append(Warning(COORDINATE_SUBTRACTION_DOC_ANCHOR, 0,
                f"坐标减法守卫锚点失效：「{name}」原始命中 {raw} < {raw_min}"
                "——规则根本没认出这个形态，阴性用例是假绿", "error"))
    return out


# ─── 文件 IO 唯一出口（2026-12-29；docs/风格检查规则.md §26）────────────────────────

# 流族：C++ iostream 的文件流（`ifstream` / `ofstream` / `fstream`，含 `std::` 前缀形态）。
_FILE_IO_STREAM_RX = re.compile(r"\b(?:ifstream|ofstream|fstream)\b")
# stdio 族：只有**调用形态**才算（`fopen(` / `fread(` …），外加 `std::FILE` 与 `FILE *`。
# 不收裸 `fopen` 字样：那是本文件与文档里的正常引用词，判红它们只会淹没真信号。
_FILE_IO_STDIO_RX = re.compile(
    r"\b(?:fopen|freopen|fread|fwrite|fclose)\s*\(|\bstd::FILE\b|\bFILE\s*\*")

# 最近一次扫描的覆盖面读数（空读数 = 扫描面没跑起来）
FILE_IO_SCAN_NOTES: dict[str, int] = {}


def _file_io_scan_paths() -> list[str]:
    """扫描面 = `FILE_IO_SCAN_DIRS` 下的引擎 / 测试源码（生成物与 tools/ 不在内）。"""
    paths = list(kdx_cppm_files()) + list(kdx_tree_files(".cpp"))
    paths += list(project_cppm_files(tuple(d for d in FILE_IO_SCAN_DIRS if d != "kdx")))
    return sorted(set(paths))


def _scan_file_io(files: dict[str, str]) -> dict[str, list[tuple[int, str]]]:
    """规则本体：吃 {仓库相对路径: 源码} → {文件: [(行号, 命中 token)]}。

    🔴 不碰磁盘（射程锚点 `file_io_scope_checks` 直接喂合成输入，锚与规则共用同一份实现）。
    注释先由 `strip_comments` 剥掉：`kdx/base` 里大量文件头在解释 IO 口径（"为什么不用
    ifstream"），把它们判红等于让规则惩罚自己。

    允许名单**不在这里**消费（由调用方 / 锚点过滤）：本体只回答「谁自己开了流」，
    「名单里的文件也有命中」才能被数出来 = 规则没瞎的有效性读数。
    """
    hits: dict[str, list[tuple[int, str]]] = {}
    for rel, src in files.items():
        code = strip_comments(src)
        found: list[tuple[int, str]] = []
        for i, line in enumerate(code.splitlines(), 1):
            m = _FILE_IO_STREAM_RX.search(line) or _FILE_IO_STDIO_RX.search(line)
            if m:
                found.append((i, m.group(0).strip()))
        if found:
            hits[rel] = list(dict.fromkeys(found))
    return hits


def file_io_home_checks() -> list[Warning]:
    """§26（2026-12-29）：文件流只准活在 `kdx/base/core/file_io.cppm`，其余文件一处即 error。

    失效必须出声：扫描面为空 / 允许名单不是一格 / 允许文件一个命中都没有 ⟹ error。
    最后一条是关键：file_io.cppm 是唯一实现，它里面必然有 ifstream/ofstream；数到 0 =
    正则被改坏或文件搬走了，此时「名单外 0 条」是假的干净。
    """
    paths = _file_io_scan_paths()
    files = {rel: src for rel in paths if (src := read_text(Path(ROOT) / rel)) is not None}
    hits = _scan_file_io(files)
    allowed_hits = sum(len(v) for rel, v in hits.items()
                       if rel in FILE_IO_ALLOWED_FILES)
    outside = {rel: v for rel, v in hits.items() if rel not in FILE_IO_ALLOWED_FILES}
    FILE_IO_SCAN_NOTES.clear()
    FILE_IO_SCAN_NOTES.update({
        "文件": len(files),
        "允许": len(FILE_IO_ALLOWED_FILES),
        "命中": sum(len(v) for v in hits.values()),
        "允许命中": allowed_hits,
        "名单外": sum(len(v) for v in outside.values()),
    })
    warnings: list[Warning] = []
    if not files:
        warnings.append(Warning("tools/checks/config.py", 0,
            "文件 IO 出口守卫**未执行**：扫描面为空——这不是「名单外 0 条」", "error"))
    if len(FILE_IO_ALLOWED_FILES) != 1:
        warnings.append(Warning("tools/checks/config.py", 0,
            f"文件 IO 出口守卫**未执行**：允许名单有 {len(FILE_IO_ALLOWED_FILES)} 格"
            "（应只有唯一实现那一格）——放宽名单等于取消这条判据", "error"))
    if files and not allowed_hits:
        warnings.append(Warning("tools/checks/config.py", 0,
            "文件 IO 出口守卫**未执行**：唯一实现文件里一个流都没数到"
            "（正则坏了 / 文件搬走了？）——别把「名单外 0 条」读成干净", "error"))
    for rel, found in sorted(outside.items()):
        for lineno, token in found:
            warnings.append(Warning(rel, lineno,
                f"`{token}` {FILE_IO_MSG}（判据与口径见 {FILE_IO_DOC_ANCHOR}）", "error"))
    return warnings


def file_io_readout() -> str:
    """覆盖面读数；空串 = 扫描面没跑起来（main 据此印「本次未执行」）。"""
    n = FILE_IO_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return (f"扫描 {n} 个文件 / 命中 {FILE_IO_SCAN_NOTES['命中']} 条 / "
            f"允许 {FILE_IO_SCAN_NOTES['允许']} 个（{FILE_IO_SCAN_NOTES['允许命中']} 条）/ "
            f"名单外 {FILE_IO_SCAN_NOTES['名单外']} 条")


# 锚点 = (名字, {路径: 源码}, 名单外是否必须报, 原始命中下限)。
# 第一条 = 规则自身的阳性对照（没它，「放行」无法与「规则根本没跑」区分）；
# raw_min 让「唯一实现文件放行」必须建立在规则确实认出了它之上。
_FILE_IO_ANCHORS: tuple[tuple[str, dict[str, str], bool, int], ...] = (
    ("名单外 ofstream 必须报（阳性对照）",
     {"kdx/scene/probe.cppm": "void f(const std::string& p) { std::ofstream out(p); }\n"},
     True, 0),
    ("名单外 ifstream 必须报",
     {"kdx/base/probe.cppm": "void f(const char* p) { std::ifstream in(p); }\n"}, True, 0),
    ("名单外 fopen/fwrite 必须报（C stdio 族）",
     {"kdx/gfx/probe.cppm":
      "void f() { std::FILE* h = std::fopen(\"x\", \"wb\"); std::fwrite(p, 1, n, h); }\n"},
     True, 0),
    ("tests/ 也在射程内（测试夹具不许自己开流）",
     {"tests/test_probe.cppm":
      "void f(const std::string& p) { std::ofstream out(p, std::ios::binary); }\n"},
     True, 0),
    ("唯一实现放行（原始命中 ≥1：是名单放行，不是没认出来）",
     {"kdx/base/core/file_io.cppm":
      "std::optional<Bytes> readBytes(const path& p) { std::ifstream in{p}; return {}; }\n"},
     False, 1),
    ("注释里的流不报（剥注释生效）",
     {"kdx/scene/probe.cppm": "// std::ofstream out(p);\n/* ifstream */\nvoid f() {}\n"},
     False, 0),
    ("同名近似标识符不报（边界是判据的一部分）",
     {"kdx/scene/probe.cppm":
      "void f() { int myifstreamCount = 0; auto ofstreamState = 1; }\n"},
     False, 0),
)


def file_io_scope_checks() -> list[Warning]:
    """§26 护栏的护栏：名单没被放宽、token 边界与剥注释没被改坏（合成输入喂规则本体）。"""
    out: list[Warning] = []
    for name, files, want, raw_min in _FILE_IO_ANCHORS:
        hits = _scan_file_io(files)
        raw = sum(len(v) for v in hits.values())
        bad = sorted(rel for rel in hits if rel not in FILE_IO_ALLOWED_FILES)
        if want and not bad:
            out.append(Warning(FILE_IO_DOC_ANCHOR, 0,
                f"文件 IO 出口守卫锚点失效：「{name}」没报——识别被改坏或规则静默失效", "error"))
        if not want and bad:
            out.append(Warning(FILE_IO_DOC_ANCHOR, 0,
                f"文件 IO 出口守卫锚点失效：「{name}」误报 {bad[0]}"
                "——识别范围被放宽，会把合规写法判成违规", "error"))
        if raw < raw_min:
            out.append(Warning(FILE_IO_DOC_ANCHOR, 0,
                f"文件 IO 出口守卫锚点失效：「{name}」原始命中 {raw} < {raw_min}"
                "——规则根本没认出这个形态，阴性用例是假绿", "error"))
    return out


# ─── 测试夹具禁手拼 JSON 文档字面量（债-230；docs/风格检查规则.md §27）──────────────

# 字符串字面量抽取：raw string 先认（`R"delim(...)delim"`，delim 可为空），再把 raw 段抹掉
# 之后认普通 `"..."`（含转义）。顺序重要：raw 段里的 `"` 会被普通规则误认成两个空串。
_JSON_RAW_RX = re.compile(r'R"([^()\\ ]*)\((.*?)\)\1"', re.S)
_JSON_NORMAL_RX = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
# 成员形态：raw 里是 `"key":`，普通字面量里是 `\"key\":`。
_JSON_MEMBER_RAW_RX = re.compile(r'"[A-Za-z_][\w.]*"\s*:')
_JSON_MEMBER_ESC_RX = re.compile(r'\\"[A-Za-z_][\w.]*\\"\s*:')

# 最近一次扫描的覆盖面读数（空读数 = 扫描面没跑起来）
TEST_JSON_SCAN_NOTES: dict[str, int] = {}


def _string_literals(code: str) -> list[tuple[int, str]]:
    """从**已剥注释**的源码里抽 (1-based 行号, 字面量内容)；raw 与普通两种形态都认。"""
    out: list[tuple[int, str]] = []
    masked = list(code)
    for m in _JSON_RAW_RX.finditer(code):
        line = code.count("\n", 0, m.start()) + 1
        out.append((line, m.group(2)))
        for i in range(m.start(), m.end()):
            if masked[i] != "\n":
                masked[i] = " "
    flat = "".join(masked)
    for m in _JSON_NORMAL_RX.finditer(flat):
        line = flat.count("\n", 0, m.start()) + 1
        out.append((line, m.group(1)))
    return out


def _scan_test_json_literals(files: dict[str, str]) -> dict[str, list[int]]:
    """规则本体：吃 {仓库相对路径: 源码} → {文件: [行号…]}，判「整段 JSON 文档被手拼成字面量」。

    **只认整段文档**：字面量 trim 后以 `{` / `[` 开头，且内含至少一个 `"key":` 成员。
    这条边界是被真实误报逼出来的——断言里的片段（`line.find("\\"frame\\":1234")`）、
    日志期望（`"reply ok=1 status=200 body={...}"`）、Lua 表（`{ a = 1 }`）、三元选择
    （`x ? "a" : "b"`）都不以 `{`/`[` 开头或没有成员形态，全部放行。

    🔴 不碰磁盘（射程锚点 `test_json_literal_scope_checks` 喂合成输入，锚与规则共用这份实现）。
    """
    hits: dict[str, list[int]] = {}
    for rel, src in files.items():
        code = strip_comments(src)
        found: list[int] = []
        for line, content in _string_literals(code):
            trimmed = content.lstrip()
            if not trimmed.startswith(("{", "[")):
                continue
            if _JSON_MEMBER_RAW_RX.search(trimmed) or _JSON_MEMBER_ESC_RX.search(trimmed):
                found.append(line)
        if found:
            hits[rel] = sorted(set(found))
    return hits


def test_json_literal_checks() -> list[Warning]:
    """§27（债-230）：`tests/` 里手拼 JSON 文档字面量 = error（用 nlohmann::json 构造）。

    失效必须出声：扫描面为空、或扫了上百个文件却一个字符串字面量都没认出来（正则／
    字面量抽取被改坏）⟹ error——「零命中」必须能与「规则没跑」区分开。
    """
    paths = list(project_cppm_files((TEST_JSON_SCAN_DIR,)))
    files = {rel: src for rel in paths if (src := read_text(Path(ROOT) / rel)) is not None}
    literals = sum(len(_string_literals(strip_comments(src))) for src in files.values())
    hits = _scan_test_json_literals(files)
    TEST_JSON_SCAN_NOTES.clear()
    TEST_JSON_SCAN_NOTES.update({
        "文件": len(files),
        "字面量": literals,
        "命中": sum(len(v) for v in hits.values()),
    })
    warnings: list[Warning] = []
    if not files:
        warnings.append(Warning("tools/checks/config.py", 0,
            "测试夹具禁手拼 JSON 守卫**未执行**：扫描面为空——这不是「没人手拼」", "error"))
    elif literals == 0:
        warnings.append(Warning("tools/checks/config.py", 0,
            "测试夹具禁手拼 JSON 守卫**未执行**：一个字符串字面量都没认出来"
            "（字面量抽取被改坏？）——别把「0 命中」读成干净", "error"))
    for rel, lines in sorted(hits.items()):
        for lineno in lines:
            warnings.append(Warning(rel, lineno,
                f"{TEST_JSON_MSG}（判据与识别范围见 {TEST_JSON_DOC_ANCHOR}）", "error"))
    return warnings


def test_json_literal_readout() -> str:
    """覆盖面读数；空串 = 扫描面没跑起来（main 据此印「本次未执行」）。"""
    n = TEST_JSON_SCAN_NOTES.get("文件", 0)
    if not n:
        return ""
    return (f"扫描 {n} 个测试 .cppm / 字符串字面量 {TEST_JSON_SCAN_NOTES['字面量']} 个 / "
            f"手拼 JSON 文档 {TEST_JSON_SCAN_NOTES['命中']} 处")


# 锚点 = (名字, {路径: 源码}, 是否必须报)
_TEST_JSON_ANCHORS: tuple[tuple[str, dict[str, str], bool], ...] = (
    ("raw string 手拼整段 glTF 必须报（阳性对照）",
     {"tests/test_probe.cppm":
      'void f() { std::string j = R"({"asset":{"version":"2.0"}})"; }\n'}, True),
    ("转义引号手拼整段必须报（另一族写法）",
     {"tests/test_probe.cppm":
      'void f() { std::string j = "{\\"meshes\\":[{\\"primitives\\":[]}]}"; }\n'}, True),
    ("nlohmann 构造放行",
     {"tests/test_probe.cppm":
      'void f() { nlohmann::json j = {{"asset", {{"version", "2.0"}}}}; }\n'}, False),
    ("断言里的 JSON 片段放行（不是整段文档）",
     {"tests/test_probe.cppm":
      'void f(const std::string& line) { CHECK(line.find("\\"frame\\":1234") != 0); }\n'},
     False),
    ("日志期望串里的 JSON 放行（外层有别的文本）",
     {"tests/test_probe.cppm":
      'void f() { CHECK(log.find("reply ok=1 body={\\"ok\\":true}") != 0); }\n'}, False),
    ("注释里的 JSON 不报（剥注释生效）",
     {"tests/test_probe.cppm": '// std::string j = R"({"a":1})";\nvoid f() {}\n'}, False),
    ("Lua 表字面量放行（无 JSON 成员形态）",
     {"tests/test_probe.cppm":
      'void f() { std::string lua = R"(return { a = 1, b = {"x"} })"; }\n'}, False),
    ("三元选择不是 JSON 成员（冒号在字面量外）",
     {"tests/test_probe.cppm":
      'void f(bool d) { auto s = d ? "d32_sfloat" : "rgba8_unorm"; }\n'}, False),
)


def test_json_literal_scope_checks() -> list[Warning]:
    """§27 护栏的护栏：判据没被放宽、字面量抽取没被改坏（合成输入喂规则本体）。"""
    out: list[Warning] = []
    for name, files, want in _TEST_JSON_ANCHORS:
        hits = _scan_test_json_literals(files)
        if want and not hits:
            out.append(Warning(TEST_JSON_DOC_ANCHOR, 0,
                f"测试夹具禁手拼 JSON 锚点失效：「{name}」没报——识别被改坏或规则静默失效",
                "error"))
        if not want and hits:
            out.append(Warning(TEST_JSON_DOC_ANCHOR, 0,
                f"测试夹具禁手拼 JSON 锚点失效：「{name}」误报"
                "——识别范围被放宽，会把合规写法判成违规", "error"))
    return out
