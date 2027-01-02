#!/usr/bin/env python3
"""lua_graph_api — Lua 图 plan 对象模型的生成物 + 数据档 lint（stdlib-only）。

三份真相来源，职责不重叠：

  * **API 面**：`tools/lua_graph_plan_api.hpp`（类/方法/参数名/字符串分类）。
  * **图词表**：`kdx/scene/render_graph/render_graph_contracts.cppm` 的 `k*Name` 常量、
    `kdx/base/core/gbuffer_contract.cppm` 的 G-buffer 通道名、
    `kdx/base/core/pass_vocabulary.cppm` 的 `kAllPassStates` / `kComputePassStates`、
    `kdx/scene/render_graph/render_graph_formats.cppm` 的格式表。
  * **扩展词表**：训练子系统自持的扩展词表（`training_graph_vocabulary.cppm` 的
    `// @lua-graph-extension-vocabulary names|features` 与 `training_pass_states.cppm` 的
    `// @lua-graph-extension-vocabulary states` 标记块；names 的标识符常量来自训练自持
    `training_graph_attachments.cppm`——Stage 5 起自 contracts 迁出）。只参与数据档 lint 的
    允许词表，不写进内建生成物（防止训练词表回潮进 OFF 编译器用的
    `lua_graph_vocabulary.gen.cppm`）。
  * **绑定语义**：lua_cpp 的 `apigen.py`（所有权注解、字符串政策、逐字节生成）。

生成物（全部进仓库；`--check` 重新生成并逐字节比对）：

  * `kdx/scene/lua_plan/lua_graph_vocabulary.gen.cppm`：`rg.name` 的 C++ 常量来源
    （只列常量名，键 = 值本身，不抄第二份字面量；格式表没有具名常量 ⟹ 字面量是
    派生的，由逐字节 check 守住）。
  * `kdx/scene/lua_plan/lua_graph_plan_bindings.gen.cppm`：Borrowable/Method 注册（apigen）。
  * `tools/lua/lua_graph_plan_api.lua`：`---@meta` stub（apigen）。
  * `tools/lua/lua_graph_plan_api.meta.json`：数据档 lint 的机器元数据（apigen）。

另有两道判据：

  * **标识符注解必须指到真东西**：API 头里每个 `@ffi string:identifier X`
    要么是 `rg.name/state/format` 表，要么是 C++ 里真实存在的 `k*` 常量。
  * **数据档不许手打裸字面量**：`kdx/data/*.lua` 里 builder 调用的字符串实参
    必须命中生成常量表；给枚举参数传字符串 = error。

用法：

    python3 tools/lua_graph_api.py             # 重新生成全部
    python3 tools/lua_graph_api.py --check     # 逐字节 + 注解 + 数据档 lint（进 gates）
    python3 tools/lua_graph_api.py --negctl    # 本脚本自己的负对照
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"

CONTRACTS = "kdx/scene/render_graph/render_graph_contracts.cppm"
GBUFFER = "kdx/base/core/gbuffer_contract.cppm"
STATES = "kdx/base/core/pass_vocabulary.cppm"
TRAINING_STATES = "kdx/base/upscale_training/training_pass_states.cppm"
TRAINING_NAMES = "kdx/frame/upscale/training_graph_attachments.cppm"
TRAINING_VOCAB = "kdx/app/subsystems/training/training_graph_vocabulary.cppm"
FORMATS = "kdx/scene/render_graph/render_graph_formats.cppm"
API_HEADER = "tools/lua_graph_plan_api.hpp"
APIGEN = "third_party/lua_cpp/tools/ffi/apigen.py"
GEN_VOCAB = "kdx/scene/lua_plan/lua_graph_vocabulary.gen.cppm"
GEN_BINDINGS = "kdx/scene/lua_plan/lua_graph_plan_bindings.gen.cppm"
GEN_STUB = "tools/lua/lua_graph_plan_api.lua"
GEN_META = "tools/lua/lua_graph_plan_api.meta.json"
DATA_DIR = "kdx/data"

VOCAB_MODULE = "lua_graph_vocabulary"
BINDINGS_MODULE = "lua_graph_plan_bindings"
BINDINGS_FUNCTION = "registerGraphPlanBindings"
BINDINGS_IMPORT = "lua_graph_plan_builder,math_view,render_graph,render_graph_features"


class ApiError(Exception):
    pass


# ---------------------------------------------------------------- C++ 来源解析
_CONST_RE = re.compile(
    r'export\s+inline\s+constexpr\s+std::string_view\s+(k\w+)\s*=\s*"([^"]*)"\s*;')
_IMAGE_FORMAT_RE = re.compile(
    r'\{ImageFormat::(\w+),\s*"([^"]+)",\s*vk::Format::\w+\}')
_DEPTH_FORMAT_RE = re.compile(
    r'\{DepthFormat::(\w+),\s*"([^"]+)",\s*vk::Format::\w+\}')
_ALL_STATE_RE = re.compile(r'\{\s*"([^"]+)",\s*RgStateScope::')
_COMPUTE_BLOCK_RE = re.compile(r"kComputePassStates\{\{(.*?)\}\};", re.S)
_IMPL_ID_RE = re.compile(r'RgImplementationDesc\{\.id = "([^"]+)"')
_DRAW_BLOCK_RE = re.compile(r"kAllDrawSources\{\{(.*?)\}\};", re.S)
_DRAW_ENTRY_RE = re.compile(r'\{\s*"([^"]+)",\s*RgDrawSourceMatch::')
_QUOTED_RE = re.compile(r'"([^"]+)"')
CATALOG = "kdx/scene/render_graph/render_graph_features_catalog.cppm"

# 扩展词表标记块（训练子系统自持；只有被标记块认领的训练项才允许从内建生成物排除）。
_EXT_MARKER_RE = re.compile(
    r"^[ \t]*//[ \t]*@lua-graph-extension-vocabulary[ \t]+(\w+)[ \t]*$", re.M)
_EXT_ARRAY_RE = re.compile(
    r"std::array\s*<[^>]*>\s*(k\w+)\s*\{\{(.*?)\}\}\s*;", re.S)
_EXT_KINDS = ("names", "states", "features")
_EXT_LITERAL_RE = re.compile(r'^"((?:[^"\\]|\\.)*)"$')
_EXT_IDENT_RE = re.compile(r"^[A-Za-z_]\w*$")


def _read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def _strip_cpp_comments(text):
    """剥 // 与 /* */ 注释（保留字符串字面量与换行）——扩展标记块解析用。"""
    out = []
    i, n = 0, len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == '"':
                    j += 1
                    break
                j += 1
            out.append(text[i:j])
            i = j
            continue
        if text.startswith("//", i):
            j = text.find("\n", i)
            if j < 0:
                break
            i = j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            end = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, end))
            i = end
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _split_ext_items(inner):
    """按顶层逗号切扩展数组项（尊重字符串与括号；返回去掉空项的原文片段）。"""
    items, depth, start, i = [], 0, 0, 0
    n = len(inner)
    while i < n:
        ch = inner[i]
        if ch == '"':
            j = i + 1
            while j < n:
                if inner[j] == "\\":
                    j += 2
                    continue
                if inner[j] == '"':
                    j += 1
                    break
                j += 1
            i = j
            continue
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            items.append(inner[start:i])
            start = i + 1
        i += 1
    items.append(inner[start:])
    return [it.strip() for it in items if it.strip()]


def parse_extension_block(text, kind, consts):
    """解析 `// @lua-graph-extension-vocabulary <kind>` 标记块 → (标识符列表, 值列表)。

    数组项可为常量标识符（用 consts 解析）或字符串字面量。标记缺失 / 重复 / 种类未知、
    标记后缺数组、空列表、未知标识符、无法解析的项 = ApiError（不许静默空跑）。
    可直接喂合成文本（负对照用）。
    """
    if kind not in _EXT_KINDS:
        raise ApiError(f"未知扩展词表标记种类 {kind!r}")
    markers = [(m.group(1), m.start(), m.end()) for m in _EXT_MARKER_RE.finditer(text)]
    counts = {}
    for k, _s, _e in markers:
        if k not in _EXT_KINDS:
            raise ApiError(f"扩展词表标记种类 {k!r} 未知（合法：{', '.join(_EXT_KINDS)}）")
        counts[k] = counts.get(k, 0) + 1
    for k, c in counts.items():
        if c > 1:
            raise ApiError(f"扩展词表标记 `{k}` 出现 {c} 次（每个标记块只允许一次）")
    hits = [(s, e) for k, s, e in markers if k == kind]
    if not hits:
        raise ApiError(f"找不到扩展词表标记 `// @lua-graph-extension-vocabulary {kind}`")
    start, end = hits[0]
    nxt = min((s for _k, s, _e in markers if s > start), default=len(text))
    tail = _strip_cpp_comments(text[end:nxt])
    m = _EXT_ARRAY_RE.search(tail)
    if m is None:
        raise ApiError(f"扩展词表标记 `{kind}` 后没有 `std::array<...> k...{{{{...}}}};` 数组")
    array_name, inner = m.group(1), m.group(2)
    items = _split_ext_items(inner)
    if not items:
        raise ApiError(f"扩展词表 `{kind}` 数组 {array_name} 为空")
    syms, values = [], []
    for item in items:
        lm = _EXT_LITERAL_RE.match(item)
        if lm:
            values.append(lm.group(1).replace('\\"', '"').replace("\\\\", "\\"))
            continue
        if not _EXT_IDENT_RE.match(item):
            raise ApiError(f"扩展词表 `{kind}` 数组 {array_name} 的项 {item!r} 无法解析")
        val = consts.get(item)
        if val is None:
            raise ApiError(f"扩展词表 `{kind}` 数组 {array_name} 引用未知标识符 {item}")
        syms.append(item)
        values.append(val)
    return syms, values


def _looks_training_name_const(name, value):
    return name.startswith("kTraining") or value.startswith("training_")


def _looks_training_state(value):
    return value.startswith("training_")


def _looks_training_feature(value):
    return value == "upscale.train" or value.startswith("training.")


def _dedupe(items):
    seen, out = set(), []
    for item in items:
        if item not in seen:
            seen.add(item)
            out.append(item)
    return out


def parse_vocabulary():
    """C++ 单一来源 → 词表与常量表。解析不到锚点 = 抛（空语料与没写检查一样）。"""
    contracts = _read(CONTRACTS)
    consts = {m.group(1): m.group(2) for m in _CONST_RE.finditer(contracts)}
    if not consts:
        raise ApiError(f"{CONTRACTS}: 一条 `inline constexpr std::string_view k*` 都没解析到")
    # G-buffer 通道名住叶子模块 gbuffer_contract（render_graph 转出口）；漏了它，
    # rg.name 里就没有 gbuffer_normal 这类名字，plan 只能手打裸字面量。
    gbuffer = {m.group(1): m.group(2) for m in _CONST_RE.finditer(_read(GBUFFER))}
    if not gbuffer:
        raise ApiError(f"{GBUFFER}: 一条 `inline constexpr std::string_view k*` 都没解析到")
    consts.update(gbuffer)

    states_src = _read(STATES)
    state_consts = {m.group(1): m.group(2) for m in _CONST_RE.finditer(states_src)}
    all_states = [m.group(1) for m in _ALL_STATE_RE.finditer(states_src)]
    block = _COMPUTE_BLOCK_RE.search(states_src)
    if not all_states or block is None:
        raise ApiError(f"{STATES}: 解析不到 kAllPassStates / kComputePassStates")
    compute_states = _QUOTED_RE.findall(block.group(1))
    state_values = _dedupe(all_states + compute_states)

    formats_src = _read(FORMATS)
    image_formats = _dedupe(_IMAGE_FORMAT_RE.findall(formats_src))
    depth_formats = _dedupe(_DEPTH_FORMAT_RE.findall(formats_src))
    if not image_formats or not depth_formats:
        raise ApiError(f"{FORMATS}: 解析不到 ImageFormat/DepthFormat 表项（表格式变了？）")

    # 特性 id：只认 RgImplementationDesc 的 `.id`（RgImplementationSlot / 特性描述里也有
    # `.id`，按 `RgImplementationDesc{` 前缀排除）。draw source：kAllDrawSources 表项。
    catalog_src = _read(CATALOG)
    feature_values = _dedupe(_IMPL_ID_RE.findall(catalog_src))
    draw_block = _DRAW_BLOCK_RE.search(states_src)
    if draw_block is None:
        raise ApiError(f"{STATES}: 解析不到 kAllDrawSources")
    draw_values = _dedupe(_DRAW_ENTRY_RE.findall(draw_block.group(1)))

    # ── 扩展词表（训练子系统自持，标记块解析）──
    training_states_src = _read(TRAINING_STATES)
    training_names_src = _read(TRAINING_NAMES)
    training_vocab_src = _read(TRAINING_VOCAB)
    training_state_consts = {m.group(1): m.group(2)
                             for m in _CONST_RE.finditer(training_states_src)}
    training_name_consts = {m.group(1): m.group(2)
                            for m in _CONST_RE.finditer(training_names_src)}
    training_vocab_consts = {m.group(1): m.group(2)
                             for m in _CONST_RE.finditer(training_vocab_src)}
    if not training_state_consts:
        raise ApiError(f"{TRAINING_STATES}: 一条 `inline constexpr std::string_view k*` "
                       "都没解析到")
    if not training_name_consts:
        raise ApiError(f"{TRAINING_NAMES}: 一条 `inline constexpr std::string_view k*` "
                       "都没解析到")
    if not training_vocab_consts:
        raise ApiError(f"{TRAINING_VOCAB}: 一条 `inline constexpr std::string_view k*` "
                       "都没解析到")
    ext_consts = {**consts, **training_state_consts, **training_name_consts,
                  **training_vocab_consts}
    # 跨两份扩展源文件核对：三种标记块各必须恰好出现一次（重复/缺失都判红）。
    marker_counts = {}
    for m in _EXT_MARKER_RE.finditer(training_states_src + "\n" + training_vocab_src):
        marker_counts[m.group(1)] = marker_counts.get(m.group(1), 0) + 1
    for kind in _EXT_KINDS:
        if marker_counts.get(kind, 0) != 1:
            raise ApiError(
                f"扩展词表标记 `{kind}` 出现 {marker_counts.get(kind, 0)} 次"
                "（names/states/features 各必须恰好一次；检查两个扩展源文件）")
    ext_name_syms, ext_names = parse_extension_block(training_vocab_src, "names", ext_consts)
    _ext_state_syms, ext_states = parse_extension_block(
        training_states_src, "states", ext_consts)
    _ext_feature_syms, ext_features = parse_extension_block(
        training_vocab_src, "features", ext_consts)
    ext_names = _dedupe(ext_names)
    ext_states = _dedupe(ext_states)
    ext_features = _dedupe(ext_features)

    name_consts = {k: v for k, v in consts.items() if k.endswith("Name")}
    if not name_consts:
        raise ApiError(f"{CONTRACTS}: 没有 k*Name 常量")

    # 防回潮：内建词表不得出现训练项；出现即必须被扩展标记块认领（认领后从内建生成物排除）。
    ext_name_sym_set = set(ext_name_syms)
    for k, v in name_consts.items():
        if _looks_training_name_const(k, v) and k not in ext_name_sym_set:
            raise ApiError(f"{CONTRACTS}: 训练名常量 {k}={v!r} 未被扩展 names 标记块认领"
                           "（训练词表不得回潮进内建生成物）")
    name_consts = {k: v for k, v in name_consts.items() if k not in ext_name_sym_set}

    ext_state_set = set(ext_states)
    for s in state_values:
        if _looks_training_state(s) and s not in ext_state_set:
            raise ApiError(f"{STATES}: 训练 state {s!r} 未被扩展 states 标记块认领"
                           "（训练词表不得回潮进内建生成物）")
    state_values = [s for s in state_values if s not in ext_state_set]

    ext_feature_set = set(ext_features)
    for f in feature_values:
        if _looks_training_feature(f) and f not in ext_feature_set:
            raise ApiError(f"{CATALOG}: 训练 feature {f!r} 未被扩展 features 标记块认领"
                           "（训练词表不得回潮进内建生成物）")
    feature_values = [f for f in feature_values if f not in ext_feature_set]

    # rg.name = 图里能出现的名字：附件名（k*Name）+ pass 名（与 state 名同源）。
    name_values = _dedupe([v for v in name_consts.values()] + state_values)
    leaked = [v for v in name_values if _looks_training_state(v)]
    if leaked:
        raise ApiError(f"内建名字词表仍含训练项：{leaked}（防回潮检查泄漏）")

    # 锚点：解析器必须真的看见了生产文件里的东西（换写法会让正则静默变空）。
    for anchor in ("scene_hdr", "depth", "water_out", "gbuffer_normal"):
        if anchor not in name_values:
            raise ApiError(f"{CONTRACTS}: 锚点 {anchor!r} 不在名字词表里（解析器失效？）")
    for anchor in ("tonemap", "water"):
        if anchor not in state_values:
            raise ApiError(f"{STATES}: 锚点 {anchor!r} 不在状态词表里（解析器失效？）")
    if ("rgba16Sfloat", "rgba16_sfloat") not in image_formats:
        raise ApiError(f"{FORMATS}: 锚点 ('rgba16Sfloat', 'rgba16_sfloat') 不在 ImageFormat 表里"
                       "（解析器失效？）")
    if ("d32Sfloat", "d32_sfloat") not in depth_formats:
        raise ApiError(f"{FORMATS}: 锚点 ('d32Sfloat', 'd32_sfloat') 不在 DepthFormat 表里"
                       "（解析器失效？）")
    for anchor in ("aa.taa", "ssr", "ao_apply"):
        if anchor not in feature_values:
            raise ApiError(f"{CATALOG}: 锚点 {anchor!r} 不在实现 id 里（解析器失效？）")
    for anchor in ("opaque", "transparent"):
        if anchor not in draw_values:
            raise ApiError(f"{STATES}: 锚点 {anchor!r} 不在 draw source 词表里（解析器失效？）")

    # 注解/数据档 lint 的常量查找面覆盖内建 + 扩展源文件的常量（训练 state/名字/特性 id）。
    ext_const_map = {**training_state_consts, **training_name_consts, **training_vocab_consts}
    return {
        "consts": {**consts, **ext_const_map},
        "state_consts": {**state_consts, **ext_const_map},
        "name_consts": name_consts,
        "name_values": name_values,
        "state_values": state_values,
        "image_formats": image_formats,
        "depth_formats": depth_formats,
        "image_format_values": [name for _member, name in image_formats],
        "depth_format_values": [name for _member, name in depth_formats],
        "feature_values": feature_values,
        "draw_values": draw_values,
        "extension": {
            "names": ext_names,
            "states": ext_states,
            "features": ext_features,
        },
    }


# ---------------------------------------------------------------- 生成物：词表模块
def gen_vocabulary(vocab):
    lines = [
        "// 由 tools/lua_graph_api.py 从 C++ 单一来源生成；**不要手改**。",
        f"// 来源：{CONTRACTS}（k*Name）、{GBUFFER}（G-buffer 通道名）、",
        f"//       {STATES}（kAllPassStates / kComputePassStates / kAllDrawSources）、",
        f"//       {FORMATS}（格式表）、{CATALOG}（实现 id）",
        "// 重新生成：python3 tools/lua_graph_api.py",
        "//",
        "// 表项只写**常量名**（有常量时）：键 = 值本身，prelude 在运行期取值，不抄第二份",
        "// 字面量。格式/特性/draw source 词表没有具名常量 ⟹ 这里的字面量是派生的，",
        "// 由 `just lua-graph-api-check` 逐字节守住。",
        f"export module {VOCAB_MODULE};",
        "",
        "import kdxstd;",
        "import render_graph;",
        "",
        "namespace Knodax {",
        "",
        "/** 图里的附件名（`k*Name` 常量；pass 名与 state 同源，prelude 再并进 state）。 */",
        "export inline constexpr std::string_view kRgNameVocabulary[] = {",
    ]
    for name in vocab["name_consts"]:
        lines.append(f"\t{name},")
    lines += [
        "};",
        "",
        "/** 颜色附件格式词表（`kImageFormatTable` 的派生副本；prelude 用它建 rg.image_format）。 */",
        "export inline constexpr std::pair<std::string_view, ImageFormat> kRgImageFormatVocabulary[] = {",
    ]
    for member, value in vocab["image_formats"]:
        lines.append(f'\t{{"{value}", ImageFormat::{member}}},')
    lines += [
        "};",
        "",
        "/** 深度附件格式词表（`kDepthFormatTable` 的派生副本；prelude 用它建 rg.depth_format）。 */",
        "export inline constexpr std::pair<std::string_view, DepthFormat> kRgDepthFormatVocabulary[] = {",
    ]
    for member, value in vocab["depth_formats"]:
        lines.append(f'\t{{"{value}", DepthFormat::{member}}},')
    lines += [
        "};",
        "",
        "/** 特性 id 词表（`RgImplementationDesc::id` 的派生副本；键在 prelude 里把 `.` 换成 `_`）。 */",
        "export inline constexpr std::string_view kRgFeatureVocabulary[] = {",
    ]
    for value in vocab["feature_values"]:
        lines.append(f'\t"{value}",')
    lines += [
        "};",
        "",
        "/** FrameDrawList 段名词表（`kAllDrawSources` 的派生副本）。 */",
        "export inline constexpr std::string_view kRgDrawVocabulary[] = {",
    ]
    for value in vocab["draw_values"]:
        lines.append(f'\t"{value}",')
    lines += ["};", "", "}  // namespace Knodax", ""]
    return "\n".join(lines)


# ---------------------------------------------------------------- sig_dump / apigen
def ensure_sig_dump():
    exe = BUILD / "third_party" / "lua_cpp" / "sig_dump"
    if not exe.is_file():
        subprocess.run(["cmake", "--build", str(BUILD), "--target", "sig_dump",
                        "--parallel", str(os.cpu_count() or 4)], check=True)
    if not exe.is_file():
        raise ApiError(f"找不到 {exe}（libclang 缺失？configure 不会失败，但这里必须响）")
    out = BUILD / "sig_dump"
    out.write_bytes(exe.read_bytes())
    return out


def dump_sig(header=API_HEADER):
    ensure_sig_dump()
    # libclang 不会像 clang 驱动那样自动找 compiler resource dir（Gentoo LLVM 的 clang 资源头
    # 在 /usr/lib/clang/<ver>/include）⟹ 缺 stddef.h 时 std::string_view 会被错误恢复成 int。
    # 这里显式补 -I <resource>/include（查不到也不拦，交给 sig_dump 的原始报错）。
    resource_include: list[str] = []
    clang = shutil.which("clang++") or shutil.which("clang")
    if clang:
        probe = subprocess.run([clang, "-print-resource-dir"], capture_output=True, text=True)
        if probe.returncode == 0:
            inc = Path(probe.stdout.strip()) / "include"
            if (inc / "stddef.h").is_file():
                resource_include = ["-I", str(inc)]
    r = subprocess.run([str(BUILD / "sig_dump"), *resource_include, str(ROOT / header)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise ApiError(f"sig_dump {header} 失败：\n{r.stdout}{r.stderr}")
    return json.loads(r.stdout)


def run_apigen(mode, extra):
    env = dict(os.environ, LUACPP_BUILD=str(BUILD))
    clang = shutil.which("clang++") or shutil.which("clang")
    if clang:
        probe = subprocess.run([clang, "-print-resource-dir"], capture_output=True, text=True)
        if probe.returncode == 0:
            inc = Path(probe.stdout.strip()) / "include"
            if (inc / "stddef.h").is_file():
                prior = env.get("CPLUS_INCLUDE_PATH", "")
                env["CPLUS_INCLUDE_PATH"] = str(inc) + (os.pathsep + prior if prior else "")
    cmd = [sys.executable, str(ROOT / APIGEN), mode,
           "--header", str(ROOT / API_HEADER), *extra]
    r = subprocess.run(cmd, cwd=str(ROOT), env=env)
    if r.returncode != 0:
        raise ApiError(f"apigen {mode} 失败（rc={r.returncode}）")
    if "--stub-out" in extra:
        stub_path = Path(extra[extra.index("--stub-out") + 1])
        role_header = "--!role meta stub\n"
        text = stub_path.read_text(encoding="utf-8")
        if not text.startswith(role_header):
            stub_path.write_text(role_header + text, encoding="utf-8")


# ---------------------------------------------------------------- 标识符注解判据
_ANN_RE = re.compile(r"@ffi string:(\S+)(?:\s+(.*))?")
_STRING_CATEGORIES = ("freeform", "path", "external-id", "identifier")
# entry = 运行期词表：条目名由 variantStateName 从 builtinRuntimeResourcePlan 派生，
# Python 侧不重算命名规则（那会变成第二份真相源）；成员存在性由 C++ 测试对账。
_KNOWN_TABLES = ("name", "state", "entry", "feature", "draw")
DYNAMIC_TABLE = object()


def _iter_annotations(sig):
    """遍历 AST 里真实声明上的注解 → (where, line, target, category, detail)。"""
    for fn in sig.get("functions", []):
        if fn.get("skip"):
            continue
        for m in _ANN_RE.finditer(fn.get("comment", "") or ""):
            head, detail = m.group(1), (m.group(2) or "").strip()
            target, _, cat = head.rpartition(":")
            yield f"function {fn['name']}", fn.get("line", 0), target or "*", cat, detail
    for cls in sig.get("classes", []):
        for meth in cls.get("methods", []):
            if meth.get("skip"):
                continue
            for m in _ANN_RE.finditer(meth.get("comment", "") or ""):
                head, detail = m.group(1), (m.group(2) or "").strip()
                target, _, cat = head.rpartition(":")
                yield (f"{cls['name']}:{meth.get('lua') or meth['name']}",
                       meth.get("line", 0), target or "*", cat, detail)


def check_identifier_annotations(sig, vocab):
    """每个 string 注解的类别/细节必须成立；identifier 必须指到真常量或真表。"""
    errors = []
    for where, line, target, cat, detail in _iter_annotations(sig):
        pos = f"{API_HEADER}:{line}"
        if cat not in _STRING_CATEGORIES:
            errors.append(f"{pos}: {where} '{target}': 未知字符串类别 string:{cat}")
            continue
        if cat in ("external-id", "identifier") and not detail:
            errors.append(f"{pos}: {where} '{target}': string:{cat} 必须点名细节")
            continue
        if cat != "identifier":
            continue
        if detail.startswith("rg."):
            if detail[3:] not in _KNOWN_TABLES:
                errors.append(
                    f"{pos}: {where} '{target}': {detail} 不是生成的词表"
                    f"（允许：{', '.join('rg.' + t for t in _KNOWN_TABLES)}）")
        elif detail not in vocab["consts"] and detail not in vocab["state_consts"]:
            errors.append(
                f"{pos}: {where} '{target}': string:identifier 指向的 C++ 常量 "
                f"{detail} 不存在（{CONTRACTS} / {STATES} / 训练扩展常量源里都没有）")
    return errors


# ---------------------------------------------------------------- 数据档 lint
def parse_meta(meta):
    """apigen 的 meta JSON → Lua 方法名 → 参数表（同名方法参数不同 = 歧义，判红）。"""
    methods = {}
    ambiguous = set()
    for cls in meta.get("classes", []):
        for meth in cls.get("methods", []):
            key = meth["lua"]
            if key in methods and methods[key] != meth["params"]:
                ambiguous.add(key)
            else:
                methods[key] = meth["params"]
    for key in ambiguous:
        methods.pop(key, None)
    return methods, ambiguous


def _skip_string(src, i):
    quote = src[i]
    i += 1
    while i < len(src):
        if src[i] == "\\":
            i += 2
            continue
        if src[i] == quote:
            return i + 1
        i += 1
    return i


def _skip_long_bracket(src, i):
    m = re.match(r"\[(=*)\[", src[i:])
    if not m:
        return None
    close = "]" + m.group(1) + "]"
    j = src.find(close, i + m.end())
    return len(src) if j < 0 else j + len(close)


def scan_calls(src):
    """产出 `:method(...)` 调用 (方法名, 实参文本, 行号)；跳过注释与字符串。"""
    i, n, line = 0, len(src), 1
    while i < n:
        ch = src[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if src.startswith("--", i):
            end = _skip_long_bracket(src, i + 2)
            if end is None:
                j = src.find("\n", i)
                end = n if j < 0 else j
            line += src.count("\n", i, end)
            i = end
            continue
        if ch in "\"'":
            i = _skip_string(src, i)
            continue
        if ch == "[":
            end = _skip_long_bracket(src, i)
            if end is not None:
                line += src.count("\n", i, end)
                i = end
                continue
        m = re.match(r":([A-Za-z_]\w*)\s*\(", src[i:])
        if m:
            open_at = i + m.end() - 1
            args_text, end = _read_balanced(src, open_at)
            yield m.group(1), args_text, line
            line += src.count("\n", i, end)
            i = end
            continue
        i += 1


def _read_balanced(src, open_at):
    depth, i = 0, open_at
    while i < len(src):
        ch = src[i]
        if ch in "\"'":
            i = _skip_string(src, i)
            continue
        if src.startswith("--", i):
            j = src.find("\n", i)
            i = len(src) if j < 0 else j
            continue
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return src[open_at + 1:i], i + 1
        i += 1
    return src[open_at + 1:], len(src)


def split_args(text):
    out, depth, start, i = [], 0, 0, 0
    while i < len(text):
        ch = text[i]
        if ch in "\"'":
            i = _skip_string(text, i)
            continue
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            out.append(text[start:i])
            start = i + 1
        i += 1
    tail = text[start:]
    if tail.strip() or out:
        out.append(tail)
    return out


_LITERAL_RE = re.compile(r'^"((?:[^"\\]|\\.)*)"$|^\'((?:[^\'\\]|\\.)*)\'$')


def literal_value(arg):
    """纯字符串字面量 → 值；拼接/变量/常量访问 → None（不猜）。"""
    m = _LITERAL_RE.match(arg.strip())
    if not m:
        return None
    raw = m.group(1) if m.group(1) is not None else m.group(2)
    return raw.replace('\\"', '"').replace("\\'", "'").replace("\\n", "\n") \
        .replace("\\\\", "\\")


def _allowed_set(detail, vocab):
    ext = vocab["extension"]
    if detail == "rg.name":
        return (set(vocab["name_values"]) | set(ext["names"]) | set(ext["states"]))
    if detail == "rg.state":
        return set(vocab["state_values"]) | set(ext["states"])
    if detail == "rg.entry":
        return DYNAMIC_TABLE
    if detail == "rg.feature":
        return set(vocab["feature_values"]) | set(ext["features"])
    if detail == "rg.draw":
        return set(vocab["draw_values"])
    if detail in vocab["consts"]:
        return {vocab["consts"][detail]}
    if detail in vocab["state_consts"]:
        return {vocab["state_consts"][detail]}
    return None


def _strip_lua_trivia(src):
    """去掉注释与字符串内容（保留换行与代码骨架），供词表引用扫描不与注释里的例子误报。"""
    out = []
    i, n = 0, len(src)
    while i < n:
        ch = src[i]
        if src.startswith("--", i):
            end = _skip_long_bracket(src, i + 2)
            if end is None:
                j = src.find("\n", i)
                end = n if j < 0 else j
            out.append("\n" * src.count("\n", i, end))
            i = end
            continue
        if ch in "\"'":
            end = _skip_string(src, i)
            out.append("\n" * src.count("\n", i, end))
            i = end
            continue
        if ch == "[":
            end = _skip_long_bracket(src, i)
            if end is not None:
                out.append("\n" * src.count("\n", i, end))
                i = end
                continue
        out.append(ch)
        i += 1
    return "".join(out)


_ENUM_REF_RE = re.compile(
    r"rg\.(image_format|depth_format)(?:\.([A-Za-z_]\w*)"
    r"|\s*\[\s*[\"']([^\"']+)[\"']\s*\])")


def lint_enum_refs(src, vocab, label="<lua>"):
    """枚举化后的表键存在性静态检查 + 旧 `rg.format` 字符串表禁用。

    字符串注解去掉后，`rg.image_format.<key>` / `rg.depth_format.<key>` 是普通表访问，
    数据档 lint 的 `string:identifier` 面看不见它们 ⟹ 需要这一层键存在性对账。
    """
    errors, readings = [], []
    clean = _strip_lua_trivia(src)
    for m in _ENUM_REF_RE.finditer(clean):
        table = m.group(1)
        key = m.group(2) if m.group(2) is not None else m.group(3)
        line = clean.count("\n", 0, m.start()) + 1
        allowed = set(vocab["image_format_values" if table == "image_format"
                             else "depth_format_values"])
        pos = f"{label}:{line}"
        if key in allowed:
            readings.append(f"{pos}: rg.{table}.{key}")
        else:
            errors.append(f"{pos}: 枚举表 rg.{table} 的键 {key!r} 不在生成词表里")
    for m in re.finditer(r"rg\.format\b", clean):
        line = clean.count("\n", 0, m.start()) + 1
        errors.append(f"{label}:{line}: rg.format 字符串表已移除（用 rg.image_format / "
                      "rg.depth_format 强类型枚举）")
    return errors, readings


def lint_source(methods, src, vocab, label="<lua>"):
    """一份 Lua 源里的 builder 调用对账 → (errors, readings)。"""
    errors, readings = [], []
    for name, args_text, line in scan_calls(src):
        if name not in methods:
            continue
        params = methods[name]
        for idx, arg in enumerate(split_args(args_text)):
            lit = literal_value(arg)
            if lit is None or idx >= len(params):
                continue
            p = params[idx]
            pos = f"{label}:{line}"
            if p["lua"] != "string":
                errors.append(
                    f"{pos}: {name} 的第 {idx} 个参数 '{p['name']}' 是 {p['lua']}"
                    f"（枚举/标量），却传了字符串 {lit!r}——用 rg.* 常量或类型化值")
                continue
            cat = p.get("string") or ""
            cat_name, _, detail = cat.partition(":")
            if not cat_name:
                errors.append(
                    f"{pos}: {name} 的参数 '{p['name']}' 是裸字符串 {lit!r}"
                    "（API 头没给 string 分类）")
            elif cat_name in ("freeform", "path", "external-id"):
                readings.append(f"{pos}: {name} '{p['name']}' = string:{cat_name} {lit!r}")
            elif cat_name == "identifier":
                allowed = _allowed_set(detail, vocab)
                if allowed is DYNAMIC_TABLE:
                    readings.append(
                        f"{pos}: {name} '{p['name']}' = {detail}.{lit}（运行期词表）")
                elif allowed is None:
                    errors.append(f"{pos}: {name} 的参数 '{p['name']}' 引用了未知常量表 {detail}")
                elif lit not in allowed:
                    errors.append(
                        f"{pos}: 标识符 {lit!r} 不在生成常量表 {detail} 里"
                        "（Lua 脚本用 rg.* 常量，不手打裸字面量）")
                else:
                    readings.append(f"{pos}: {name} '{p['name']}' = {detail}.{lit}")
            else:
                errors.append(f"{pos}: {name} 的参数 '{p['name']}': 未知分类 {cat}")
    return errors, readings


def lint_data_files(meta_text, vocab):
    methods, ambiguous = parse_meta(json.loads(meta_text))
    errors, readings = [], []
    # 顶层 kdx/data/*.lua + 全部图 plan（kdx/data/plans/**，含 base/）。脚本/预设不是
    # 图 plan，不进 builder 调用面 lint（字符串字面量语义不同）。
    paths = set((ROOT / DATA_DIR).glob("*.lua"))
    plans_dir = ROOT / DATA_DIR / "plans"
    if plans_dir.is_dir():
        paths |= set(plans_dir.rglob("*.lua"))
    for path in sorted(paths):
        rel = str(path.relative_to(ROOT))
        src = path.read_text(encoding="utf-8")
        for name, _, line in scan_calls(src):
            if name in ambiguous:
                errors.append(f"{rel}:{line}: 方法 {name} 在多个类上同名且参数不同，lint 无法判定")
        e, r = lint_source(methods, src, vocab, label=rel)
        errors += e
        readings += r
        e, r = lint_enum_refs(src, vocab, label=rel)
        errors += e
        readings += r
    return errors, readings


# ---------------------------------------------------------------- check
def _diff(expected, actual, what):
    exp, act = expected.splitlines(), actual.splitlines()
    for i in range(max(len(exp), len(act))):
        e = exp[i] if i < len(exp) else "<缺行>"
        a = act[i] if i < len(act) else "<多行>"
        if e != a:
            return (f"{what} 第 {i + 1} 行不一致：\n  仓库里：{e!r}\n  重新生成：{a!r}")
    return f"{what} 长度不一致"


def _compare(path, expected, failures, what):
    try:
        old = (ROOT / path).read_text(encoding="utf-8")
    except FileNotFoundError:
        old = None
    if old != expected:
        failures.append(_diff(old or "", expected, f"{what}（{path}）"))


def check():
    vocab = parse_vocabulary()
    sig = dump_sig()
    failures = []

    _compare(GEN_VOCAB, gen_vocabulary(vocab), failures, "词表模块")

    # apigen 重新生成三份绑定产物并与仓库里的比。
    tmp = BUILD / "lua_graph_api_check"
    tmp.mkdir(parents=True, exist_ok=True)
    run_apigen("bind", [
        "--module", BINDINGS_MODULE, "--function", BINDINGS_FUNCTION,
        "--imports", BINDINGS_IMPORT, "--namespace", "Knodax",
        "--cpp-out", str(tmp / "bindings.gen.cppm"),
        "--stub-out", str(tmp / "api.lua"),
        "--meta-out", str(tmp / "api.meta.json"),
        "--strict-strings"])
    for path, name in ((GEN_BINDINGS, "bindings.gen.cppm"),
                       (GEN_STUB, "api.lua"), (GEN_META, "api.meta.json")):
        _compare(path, (tmp / name).read_text(encoding="utf-8"), failures, "绑定生成物")

    errors = check_identifier_annotations(sig, vocab)
    meta_text = (ROOT / GEN_META).read_text(encoding="utf-8")
    lint_errors, readings = lint_data_files(meta_text, vocab)

    for r in readings:
        print(f"[data-lint] {r}")
    for e in errors + lint_errors:
        print(f"[data-lint] ✗ {e}")
        failures.append(e)

    ext = vocab["extension"]
    print(f"  扩展词表：names {len(ext['names'])} / states {len(ext['states'])}"
          f" / features {len(ext['features'])}")
    for f in failures:
        print("  ✗ " + f)
    if failures:
        return 1
    print(f"  ✓ 词表/绑定/stub/元数据逐字节一致；注解与 {DATA_DIR}/*.lua 全绿"
          f"（{len(readings)} 条读数）")
    return 0


# ---------------------------------------------------------------- 负对照
def negctl():
    fails = []
    total = 0

    def cell(tag, ok):
        nonlocal total
        total += 1
        print(f"  {'✓' if ok else '✗'} {tag}")
        if not ok:
            fails.append(tag)

    vocab = parse_vocabulary()

    def sig_with(comment):
        return {"classes": [{
            "name": "G", "ownership": "borrowed", "line": 1,
            "comment": "/// @ffi ownership borrowed",
            "methods": [{"name": "m", "lua": "m", "returns": "void", "line": 2,
                         "comment": comment,
                         "params": [{"name": "s", "type": "std::string_view",
                                     "line": 2}]}]}]}

    # N1 标识符注解指向不存在的常量 ⇒ 必须报
    cell("N1 identifier 指向不存在的常量",
         bool(check_identifier_annotations(
             sig_with("/// @ffi string:identifier kNoSuchConstant"), vocab)))
    # N2 rg.<未知表> ⇒ 必须报
    cell("N2 identifier 指向未知 rg 表",
         bool(check_identifier_annotations(
             sig_with("/// @ffi string:identifier rg.nope"), vocab)))
    # N3 合法注解 ⇒ 不报
    cell("N3 合法 identifier 注解",
         not check_identifier_annotations(
             sig_with("/// @ffi string:identifier rg.name"), vocab))

    def methods(params):
        return {"new_pass": params, "refuse": [
            {"name": "code", "type": "RgRefusalCode", "lua": "RgRefusalCode",
             "string": None},
            {"name": "message", "type": "std::string_view", "lua": "string",
             "string": "freeform"}]}

    name_param = [{"name": "name", "type": "std::string_view", "lua": "string",
                   "string": "identifier:rg.name"},
                  {"name": "kind", "type": "RgPassKind", "lua": "RgPassKind",
                   "string": None}]
    # N4 枚举参数写裸字符串 ⇒ 必须报（"compute" 不是 RgPassKind）
    errs, _ = lint_source(methods(name_param),
                          'g:new_pass("water", "compute")\n', vocab)
    cell("N4 枚举参数写裸字符串", bool(errs))
    # N5 标识符字面量不在生成常量表 ⇒ 必须报
    errs, _ = lint_source(methods(name_param),
                          'g:new_pass("watre", rg.pass.compute)\n', vocab)
    cell("N5 标识符不在常量表", bool(errs))
    # N6 合法标识符 ⇒ 不报
    errs, _ = lint_source(methods(name_param),
                          'g:new_pass(rg.name.water, rg.pass.compute)\n', vocab)
    cell("N6 合法标识符", not errs)
    # N7 合法 freeform（日志消息）⇒ 不报 error，只留读数
    errs, readings = lint_source(methods(name_param),
                                 'g:refuse(rg.refusal.invalidEdit, "boom")\n', vocab)
    cell("N7 合法 freeform 只留读数", not errs and len(readings) == 1)

    # N8 特性 id 不在 kRgFeatureVocabulary ⇒ 必须报
    feature_param = [{"name": "feature", "type": "std::string_view", "lua": "string",
                      "string": "identifier:rg.feature"}]
    errs, _ = lint_source({"active_feature": feature_param},
                          'g:active_feature("nope")\n', vocab)
    cell("N8 特性 id 不在常量表", bool(errs))
    # N9 draw source 写裸字符串且不在词表 ⇒ 必须报
    draw_param = [{"name": "name", "type": "std::string_view", "lua": "string",
                   "string": "identifier:rg.draw"}]
    errs, _ = lint_source({"draw_source": draw_param},
                          'p:draw_source("nope")\n', vocab)
    cell("N9 draw source 不在常量表", bool(errs))
    # N10 词表内容一变，生成物就变 ⇒ 逐字节 check 会红（不重生成 = 漂移）
    drift = dict(vocab)
    drift["feature_values"] = vocab["feature_values"] + ["zz.new"]
    cell("N10 词表漂移 = 生成物漂移", gen_vocabulary(drift) != gen_vocabulary(vocab))

    # N11 枚举表键存在性：未知 key ⇒ 必须报；合法 key ⇒ 不报
    errs, _ = lint_enum_refs("local f = rg.image_format.not_a_format\n", vocab)
    cell("N11 枚举表未知 key 必须报", bool(errs))
    errs, _ = lint_enum_refs("local f = rg.image_format.rgba16_sfloat\n", vocab)
    cell("N12 枚举表合法 key 放行", not errs)
    # N13 旧 rg.format 字符串表引用 ⇒ 必须报（迁移漏网不许静默）
    errs, _ = lint_enum_refs("local f = rg.format.rgba16_sfloat\n", vocab)
    cell("N13 旧 rg.format 引用必须报", bool(errs))

    # 扩展词表标记块解析（合成文本直喂 parse_extension_block，不碰磁盘）
    synth_consts = {"kSynthAName": "training_a", "kSynthBName": "training_b"}
    synth_block = (
        "// @lua-graph-extension-vocabulary names\n"
        "constexpr std::array<std::string_view, 2> kSynthNames{{\n"
        "\tkSynthAName,\n\tkSynthBName,\n}};\n")

    def ext_parse(text, kind="names"):
        try:
            return parse_extension_block(text, kind, synth_consts)
        except ApiError:
            return None

    got = ext_parse(synth_block)
    cell("N14 合法扩展标记块（标识符解析）通过",
         got is not None and got[1] == ["training_a", "training_b"])
    cell("N15 缺扩展标记必须报",
         ext_parse("constexpr std::array<std::string_view, 1> kX{{ kSynthAName }};\n") is None)
    cell("N16 扩展数组未知标识符必须报",
         ext_parse(synth_block.replace("kSynthBName", "kNoSuchConst")) is None)
    cell("N17 扩展数组为空必须报",
         ext_parse("// @lua-graph-extension-vocabulary names\n"
                   "constexpr std::array<std::string_view, 0> kSynthNames{{}};\n") is None)
    cell("N18 扩展标记重复必须报", ext_parse(synth_block + synth_block) is None)

    if fails:
        print(f"== lua_graph_api 负对照：{len(fails)} 格不符（共 {total} 格） ==")
        return 1
    print(f"== lua_graph_api 负对照：{total}/{total} 判定正确 ==")
    return 0


# ---------------------------------------------------------------- main
def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="重新生成并逐字节比对 + 注解/数据档判据")
    parser.add_argument("--negctl", action="store_true", help="本脚本自己的负对照")
    args = parser.parse_args(argv)

    try:
        if args.negctl:
            return negctl()
        if args.check:
            return check()
        vocab = parse_vocabulary()
        (ROOT / GEN_VOCAB).write_text(gen_vocabulary(vocab), encoding="utf-8")
        print(f"lua-graph-api: 写入 {GEN_VOCAB}")
        run_apigen("bind", [
            "--module", BINDINGS_MODULE, "--function", BINDINGS_FUNCTION,
            "--imports", BINDINGS_IMPORT, "--namespace", "Knodax",
            "--cpp-out", str(ROOT / GEN_BINDINGS),
            "--stub-out", str(ROOT / GEN_STUB),
            "--meta-out", str(ROOT / GEN_META),
            "--strict-strings"])
        return 0
    except ApiError as e:
        print(f"lua-graph-api: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
