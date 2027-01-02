"""库分层闭合规则（批 12.2d）—— 把「kdxbase 整层无设备依赖」从注释变成机器可验的断言。

## 问法（这一版的关键）

旧问法是「这个模块 import 了 Vulkan 吗」。这个问法**错**在两处：

- `import kdxvk` 是**编译期类型依赖**（要 `vk::Format` 这类枚举），
  `需要一个 VkDevice 才能跑` 才是**运行期依赖**。两者不等价。
  `render_graph` / `state_kit` 都 import kdxvk，却一个设备都不碰，
  它们的纯逻辑在 `just test` 里就能测。
- 它只盯 Vulkan 一个名字，抓不到「kdxbase import 了一个同样不碰 Vulkan 但归属
  kdxgfx 的模块」这种**层级越界**——而那才是真正会让库划分散架的病。

新问法只有一条，且完全静态可判：

    **一条 import 边，只能从高层指向同层或更低层。**

层级序（与 kdx/CMakeLists.txt 的七份清单同源，见 config.LIB_LAYER_ORDER）：

    kdxbase(0) ← kdxgfx(1) ← kdxscene(2) ← kdxframe(3) ← kdxgame(4) ← kdxeditor(5) ← kdx(6)

`libcore_closure` 是这条规则在「kdxbase 不得 import kdxgfx 的任何成员」上的特例，
而 kdxgfx 恰好拥有 kdxvk / VmaRaii / vulkan_utils，所以**无需再单独点名 Vulkan**：
设备依赖是被「它住在哪一层」间接封住的。

## 为什么值得单独一条规则

四库划分落地时（批 12.2c），唯一的逆向边是 `param_pages:impl → ecs`，
它是在**编译期链接阶段**才炸的，症状是「某个符号找不到」，离真因三跳。
这条规则把它挪到 checks：一行 `文件:行号 + 逆向边 A(layer) → B(layer)`。

分区实现单元（`module X:impl;`）按主模块 `X` 的层归属；纯实现单元同样要扫，
因为上面那条逆向边正是从分区实现单元发出来的。

## 同一文件的第二条规则：渲染闭包（`render_closure_checks`）

`docs/物理模块化_plan.md` §3 第一行：`kdxgfx` / `kdxframe` 的**传递** import 闭包里不许出现
`physics*` 模块。它住这里而不是新开一个文件，理由与上面那条同源——**归属解析只有这一套**
（`parse_layer_of_file` + 七份清单 + `parse_module_file`）；另起一套「哪些模块算渲染侧」
就是开第二个真相源，而第二个真相源一定漂。两条规则的问法不同：那条看「一条边的方向跨没跨层」，
这条看「从渲染层出发够不够得着物理」。

口径里最容易错、也真的错过的一条：**分区实现单元的 import 并入主模块**
（`module ecs:impl;` 里的 `import physics_scene;` 就是 `ecs` 的依赖）。阶段 1 的第一版手工
核对脚本只从主模块名出发，于是把当时唯一那条承重边读成"渲染侧 0 处物理依赖"——**假绿**，
且是"看起来已完工"那一类。本规则的两条阳性锚点（写进 §8）就是为了让这个洞不能再自己长回来：
一条给 kdxgfx 主模块加物理 import，一条给 **kdxframe 的分区实现单元**加。

2026-12-28 起 `parse_module_file().imps` 统一收录 `export import`（此前只认行首 `import`，
旧 `lib_layering_checks` 因此对 `export import` 边结构性失明）；两条闭包规则与分层规则
现在吃同一套边集合。
"""

import json
import re
from collections import deque

from config import (GRAPH_COMPILER_BOUNDARY_DOC_ANCHOR,
                    GRAPH_COMPILER_FORBIDDEN_PREFIXES, GRAPH_COMPILER_OWN_LIST_VARS,
                    GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES,
                    GRAPH_COMPILER_TRAINING_LIST_VARS,
                    IMPORT_CLOSURE_BASELINE_COMMENT, IMPORT_CLOSURE_BASELINE_FILE,
                    IMPORT_CLOSURE_MAX_MODULES, IMPORT_CLOSURE_NEW_UNIT_BUDGET,
                    IMPORT_CLOSURE_UPDATE_CMD, LIB_LAYER_EXTRA_LIST_VARS,
                    LIB_LAYER_LIST_VARS, LIB_LAYER_ORDER, ROOT)
from fs import kdx_cppm_files, read_text
from models import Warning
from rules_text import parse_module_file, strip_comments

# CMake 清单条目形如：    "${CMAKE_CURRENT_SOURCE_DIR}/camera.cppm"
_CMAKE_LIST_ENTRY = re.compile(r'^\s*"?\$\{CMAKE_CURRENT_SOURCE_DIR\}/([\w./-]+\.cppm)"?')
# 模块声明：export module X; / module X; / module X:part;
_MODULE_DECL = re.compile(r"^\s*(?:export\s+)?module\s+([\w]+)\s*(?::[\w]+)?\s*;")


def parse_layer_of_file() -> dict[str, int]:
    """从 kdx/CMakeLists.txt 抽「源文件 → 层序号」（**归属唯一真相源**，coverage_layers 共用）。

    清单是**唯一真相源**（configure 期另有一道「每个 .cppm 恰好登记一次」的闸门）。
    这里刻意不反向用「GLOB 全部 cppm 减掉已登记」——那会让漏登记的文件静默落进
    最上层，正好掩盖它想守的性质。

    @return 仓库相对路径（kdx/xxx.cppm）→ 层序号（越小越底层）
    """
    cmake = read_text(f"{ROOT}/kdx/CMakeLists.txt")
    if cmake is None:
        return {}
    layer_of_file: dict[str, int] = {}
    list_layers = [(var, layer) for layer, var in enumerate(LIB_LAYER_LIST_VARS)]
    list_layers.extend(LIB_LAYER_EXTRA_LIST_VARS)
    for var, layer in list_layers:
        # 抓 set(VAR ... ) 整块（允许内部有注释与空行）
        m = re.search(rf"set\(\s*{var}\b(.*?)\n\s*\)", cmake, re.S)
        if not m:
            continue
        for line in m.group(1).splitlines():
            entry = _CMAKE_LIST_ENTRY.match(line)
            if entry:
                layer_of_file[f"kdx/{entry.group(1)}"] = layer
    return layer_of_file


def module_names(layer_of_file: dict[str, int]) -> dict[str, tuple[int, str]]:
    """建「模块名 → (层序号, 声明它的文件)」。分区按其主模块归层。

    与 `parse_layer_of_file` 一起被 `coverage_layers` 复用（债-15 的归属面）——**分层归属
    只有这一套解析**，另起一套 = 两个真相源，正是本仓最忌讳的事。
    """
    names: dict[str, tuple[int, int]] = {}
    file_of: dict[str, str] = {}
    for rel, layer in sorted(layer_of_file.items()):
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            continue
        for line in src.splitlines():
            m = _MODULE_DECL.match(line)
            if m:
                # module X:part; → 主模块名 X（层随 X）
                names[m.group(1)] = (layer, 0)
                file_of[m.group(1)] = rel
                break
    return {k: (v[0], file_of[k]) for k, v in names.items()}


def lib_layering_checks() -> list[Warning]:
    """扫全部 kdx/*.cppm 的 import 边，报**逆向依赖**（低层 import 高层）。

    @return 每条逆向边一个 error 级 Warning（行号 = import 那一行）
    """
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        # 清单读不到 = 规则失效。失效必须出声，否则「零警告」会被读成「分层干净」。
        return [Warning("kdx/CMakeLists.txt", 0,
            "libcore_closure: 读不到库分层清单（LIB_LAYER_LIST_VARS 与 "
            "CMakeLists 的 set() 名不匹配？），本规则未执行", "error")]

    module_layer = module_names(layer_of_file)
    warnings: list[Warning] = []
    for rel in kdx_cppm_files():
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            continue
        scan = parse_module_file(src)
        here = layer_of_file.get(rel)
        if here is None:
            continue  # 未登记的文件由 configure 期闸门点名，这里不重复报
        for imp, line in scan.imps.items():
            base = imp.split(":")[0]
            target = module_layer.get(base)
            if target is None:
                continue  # 外部模块（kdxstd / kdxlogger / doctest / 第三方）不参与分层
            tlayer, tfile = target
            if tlayer > here:
                warnings.append(Warning(rel, line,
                    f"逆向依赖：{LIB_LAYER_ORDER[here]}(第 {here} 层) import "
                    f"{LIB_LAYER_ORDER[tlayer]}(第 {tlayer} 层) 的 '{base}'"
                    f"（{tfile}）。依赖只能同层或向下——把逻辑挪到职责归属正确的那一层，"
                    f"或把被依赖的部分下沉；不要为了让分层好看而扭曲逻辑归属", "error"))
    return warnings


# ─── 渲染闭包（docs/物理模块化_plan.md §3 第一行 → §4 第 4 段）─────────────────────
# 「`kdxgfx` / `kdxframe` 的**传递** import 闭包里不许出现 `physics*` 模块」= 物理模块化三条
# 不变量里唯一静态可判的那条（另两条要真设备/真链接，属 `just gates` 与第 3 段）。

# LIB_LAYER_ORDER 的下标：kdxgfx(1) 与 kdxframe(3)。写死下标而不是名字，是因为本文件的
# 层序号唯一真相源就是 config.LIB_LAYER_LIST_VARS 的**清单顺序**（与 module_names 同源）。
RENDER_CLOSURE_LAYERS = (1, 3)
# 物理模块按**前缀**认。阶段 1 特意把 `procedural_presets_physics` 改名成 `physics_presets`
# 就是为了让这条规则不需要维护「哪些模块算物理」的名单（名单 = 第二个真相源，必漂）。
PHYSICS_MODULE_PREFIX = "physics"

# `export import X;` 也是一条真 import 边（`parse_module_file` 2026-12-28 起统一收录）。
# 这里保留 `_import_edges_of` 作为「base 粒度的边表」单一入口：分区 `import X:part;` 与
# 相对分区 `import :part;` 都取基名，后者基名为空串（由调用方丢弃——不是跨模块边）。
# 覆盖面读数（main.py 每次构建印一行）：没跑过 = 空 dict → 打印「**本次未执行**」
SCAN_RENDER_CLOSURE: dict[str, str] = {}


def _import_edges_of(src: str) -> dict[str, int]:
    """一个 .cppm 的全部 import 边 → {模块基名: 首次出现的行号}（含 `export import`）。"""
    scan = parse_module_file(src)
    edges: dict[str, int] = {}
    for imp, line in scan.imps.items():
        edges.setdefault(imp.split(":")[0], line)
    return edges


def build_module_graph(layer_of_file: dict[str, int]) -> tuple[
        dict[str, dict[str, tuple[str, int]]], dict[str, tuple[int, str]], list[str]]:
    """七份清单 → 「模块基名 → import 边」图（**分区实现单元并入主模块**）。

    🔴 口径就是一条：`module ecs:impl;` 里的 import 也是 `ecs` 的依赖。阶段 1 的第一版手工
    脚本只从主模块名出发、漏了分区边，于是把仍然存在的 `ecs:impl → physics_scene` 读成"0 处"
    （假绿）。本函数按基名合并，分区与主接口谁写的边都算在主模块头上。

    @return (邻接表 {基名: {目标基名: (声明这条边的文件, 行号)}},
             {基名: (层序号, 首次声明它的文件)}, 失效原因列表)
    """
    adj: dict[str, dict[str, tuple[str, int]]] = {}
    where: dict[str, tuple[int, str]] = {}
    broken: list[str] = []
    for rel, layer in sorted(layer_of_file.items()):
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            broken.append(f"{rel} 读不到")
            continue
        scan = parse_module_file(src)
        if scan.name is None:
            broken.append(f"{rel} 没有具名 module 声明（解析不出模块名）")
            continue
        # module X:part; → 主模块名 X（层与边都记在 X 头上）
        base = scan.name.split(":")[0]
        where.setdefault(base, (layer, rel))
        edges = adj.setdefault(base, {})
        for target, line in _import_edges_of(src).items():
            if not target or target == base:
                continue  # 匿名分区 import（`import :impl;`）= 自己，不是跨模块边
            edges.setdefault(target, (rel, line))  # 同名边取字典序最小的文件
    return adj, where, broken


def render_closure_checks() -> list[Warning]:
    """从 `kdxgfx` / `kdxframe` 的全部模块出发做传递闭包，命中 `physics*` 即 error。

    去重口径 = **每条坏边报一条**（源模块 → 物理模块），不是每个渲染起点报一条：阶段 1 实测
    基线有 25 个渲染模块经同一条 `ecs:impl → physics_scene` 吃到物理，按起点报就是 25 条同文
    警告，而修的人只需要看一条。

    失效必须出声（同本文件 lib_layering_checks 的纪律）：清单读不到 / 图里一个模块都没有 /
    两个渲染层各自找不到模块 / 有文件解析不出模块名 / 一条边都没有 ⟹ 都报 error，
    不许静默返回 0 条（"零警告"会被读成"闭包干净"）。

    @return 每条越界边一个 error 级 Warning（文件:行号 = 那条 import 语句本身）
    """
    warnings: list[Warning] = []
    SCAN_RENDER_CLOSURE.clear()
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "render_closure: 读不到库分层清单（LIB_LAYER_LIST_VARS 与 CMakeLists 的 set() "
            "名不匹配？），渲染闭包规则本次**未执行**——这条 error 的含义是护栏没跑，"
            "不是闭包干净", "error"))
        return warnings

    adj, where, broken = build_module_graph(layer_of_file)
    if broken:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"render_closure: {len(broken)} 个已登记模块解析失败 ⟹ 闭包**不完整**"
            f"（前 3 条：{'；'.join(broken[:3])}）", "error"))
    if not where:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "render_closure: 七份清单里一个模块名都没解析出来（模块声明形态改了？），"
            "渲染闭包规则本次未执行", "error"))
        SCAN_RENDER_CLOSURE.clear()
        return warnings

    roots = sorted(base for base, (layer, _f) in where.items()
                   if layer in RENDER_CLOSURE_LAYERS)
    if not roots:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"render_closure: 找不到任何渲染层模块（kdxgfx / kdxframe 的清单为空或层序号对不上 "
            f"LIB_LAYER_ORDER={LIB_LAYER_ORDER}），规则未执行", "error"))
        SCAN_RENDER_CLOSURE.clear()
        return warnings
    # 逐层各自要有着落：某一层整体找不到（清单变量改名 / set() 块解析失败）时，
    # 「另一层还有一堆模块」会让上面的 `if not roots` 骗过去 ⟹ 半个扫描面静默失明。
    missing_layers = [LIB_LAYER_ORDER[layer] for layer in RENDER_CLOSURE_LAYERS
                      if not any(l == layer for _b, (l, _f) in where.items())]
    if missing_layers:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"render_closure: 渲染层 {'、'.join(missing_layers)} 在本仓一个模块都没找到"
            "（清单变量或层序号与 CMakeLists 脱钩？），那一层的闭包本次**没查**", "error"))

    # 起点自身就是物理模块（层登记错了）⟹ 当场点名，别让它混进 BFS 变成"可达集里有物理"
    for base in roots:
        if base.startswith(PHYSICS_MODULE_PREFIX):
            warnings.append(Warning(where[base][1], 0,
                f"render_closure: 渲染层 {LIB_LAYER_ORDER[where[base][0]]} 里登记着物理模块 "
                f"'{base}'——起点集合本身含物理，闭包判据失去意义（层归属按职责改回物理那侧）",
                "error"))

    # 多源 BFS（每个渲染起点深度 0）。🔴 **不进物理模块的邻接表**：一旦落进第一个物理模块就停，
    # 于是每条报告的最后一跳一定是「非物理模块 → 物理模块」，报出来的行号才有修的价值
    # （`physics_scene → physics_types` 那种物理内部边不该由渲染闭包规则管）。
    parent: dict[str, str | None] = {base: None for base in roots}
    queue = deque(roots)
    while queue:
        cur = queue.popleft()
        for target in sorted(adj.get(cur, {})):
            if target in parent:
                continue
            parent[target] = cur
            if not target.startswith(PHYSICS_MODULE_PREFIX):
                queue.append(target)

    # 越界边：可达集内每条「非物理 → 物理」的直接边，按 (源, 目标) 去重
    bad_edges: list[tuple[str, str, str, int]] = []
    for src in sorted(parent):
        if src.startswith(PHYSICS_MODULE_PREFIX):
            continue
        for dst, (rel, line) in sorted(adj.get(src, {}).items()):
            if dst.startswith(PHYSICS_MODULE_PREFIX):
                bad_edges.append((src, dst, rel, line))
    for src, dst, rel, line in bad_edges:
        chain = [src]
        node = parent.get(src)
        while node is not None:
            chain.append(node)
            node = parent.get(node)
        chain.reverse()
        root = chain[0]
        warnings.append(Warning(rel, line,
            f"渲染闭包越界：{LIB_LAYER_ORDER[where[root][0]]} 的 '{root}'（{where[root][1]}）"
            f"的传递 import 闭包含物理模块 '{dst}'"
            f"{'（' + where[dst][1] + '）' if dst in where else ''}。"
            f"直接边 = {' → '.join(chain)} → {dst}，语句在 {rel}:{line}。"
            f"渲染侧不许认识物理（docs/物理模块化_plan.md §3）：帧内时序走 "
            f"`frame_hooks` 的两个通用槽（组合根注册），契约类型走 `physics*_types` 下沉",
            "error"))

    SCAN_RENDER_CLOSURE.clear()
    SCAN_RENDER_CLOSURE.update({
        "模块": str(len(where)),
        "边": str(sum(len(v) for v in adj.values())),
        "渲染起点": str(len(roots)),
        "闭包内物理模块": str(len({dst for _s, dst, _r, _l in bad_edges})),
        "越界边": str(len(bad_edges)),
    })
    return warnings


def render_closure_readout() -> str:
    """扫描面读数；没跑过 = 空串（main.py 据此打「未执行」）。

    留这一行的理由同反射/RPC 那几条：**「闭包干净」与「闭包根本没查」的输出必须一眼可分**。
    """
    if not SCAN_RENDER_CLOSURE:
        return ""
    return (f"模块 {SCAN_RENDER_CLOSURE['模块']} 个基名 / import 边 "
            f"{SCAN_RENDER_CLOSURE['边']} 条（含分区与 export import）/ 渲染起点 "
            f"{SCAN_RENDER_CLOSURE['渲染起点']} 个（kdxgfx+kdxframe，分区并入主模块）/ "
            f"闭包内物理模块 {SCAN_RENDER_CLOSURE['闭包内物理模块']} 个 / 越界边 "
            f"{SCAN_RENDER_CLOSURE['越界边']} 条")


# ─── 音频闭包（docs/音频系统_plan.md §2 不变量 1）─────────────────────────────
# 「kdxgfx / kdxframe / kdxgame 的传递 import 闭包里不许出现 audio* 模块」。渲染/游戏层不认识
# 音频实现；游戏逻辑只经中性的 game_events 发事件，音频挂载点住 kdx/app + plugins/audio。
AUDIO_CLOSURE_LAYERS = (1, 3, 4)  # kdxgfx / kdxframe / kdxgame（层序 = LIB_LAYER_ORDER）
AUDIO_MODULE_PREFIX = "audio"
SCAN_AUDIO_CLOSURE: dict[str, str] = {}


def audio_closure_checks() -> list[Warning]:
    """从 `kdxgfx` / `kdxframe` / `kdxgame` 的全部模块出发做传递闭包，命中 `audio*` 即 error。

    口径与 `render_closure_checks` 相同（归属解析唯一、分区并入主模块、export import 算边、
    失效必须出声）；起点多收 kdxgame —— 游戏逻辑必须只发中性事件，不许 import 音频契约/配置。
    每条坏边报一条（不是每个起点报一条），给最短链与直接边 `文件:行号`。

    @return 每条越界边一个 error 级 Warning；失效形态报 error，绝不静默返回 0 条。
    """
    warnings: list[Warning] = []
    SCAN_AUDIO_CLOSURE.clear()
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "audio_closure: 读不到库分层清单（LIB_LAYER_LIST_VARS 与 CMakeLists 的 set() "
            "名不匹配？），音频闭包规则本次**未执行**——这条 error 的含义是护栏没跑，"
            "不是闭包干净", "error"))
        return warnings

    adj, where, broken = build_module_graph(layer_of_file)
    if broken:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"audio_closure: {len(broken)} 个已登记模块解析失败 ⟹ 闭包**不完整**"
            f"（前 3 条：{'；'.join(broken[:3])}）", "error"))
    if not where:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "audio_closure: 七份清单里一个模块名都没解析出来（模块声明形态改了？），"
            "音频闭包规则本次未执行", "error"))
        return warnings

    roots = sorted(base for base, (layer, _f) in where.items()
                   if layer in AUDIO_CLOSURE_LAYERS)
    if not roots:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"audio_closure: 找不到任何渲染/游戏层模块（kdxgfx / kdxframe / kdxgame 清单为空或"
            f"层序号对不上 LIB_LAYER_ORDER={LIB_LAYER_ORDER}），规则未执行", "error"))
        return warnings
    missing_layers = [LIB_LAYER_ORDER[layer] for layer in AUDIO_CLOSURE_LAYERS
                      if not any(l == layer for _b, (l, _f) in where.items())]
    if missing_layers:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"audio_closure: 渲染/游戏层 {'、'.join(missing_layers)} 在本仓一个模块都没找到"
            "（清单变量或层序号与 CMakeLists 脱钩？），那一层的闭包本次**没查**", "error"))

    for base in roots:
        if base.startswith(AUDIO_MODULE_PREFIX):
            warnings.append(Warning(where[base][1], 0,
                f"audio_closure: 渲染/游戏层 {LIB_LAYER_ORDER[where[base][0]]} 里登记着音频模块 "
                f"'{base}'——起点集合本身含音频，闭包判据失去意义（音频模块应只住 base 契约层"
                f"或 kdx/app，不登记进 kdxgfx/kdxframe/kdxgame）", "error"))

    parent: dict[str, str | None] = {base: None for base in roots}
    queue = deque(roots)
    while queue:
        cur = queue.popleft()
        for target in sorted(adj.get(cur, {})):
            if target in parent:
                continue
            parent[target] = cur
            if not target.startswith(AUDIO_MODULE_PREFIX):
                queue.append(target)

    bad_edges: list[tuple[str, str, str, int]] = []
    for src in sorted(parent):
        if src.startswith(AUDIO_MODULE_PREFIX):
            continue
        for dst, (rel, line) in sorted(adj.get(src, {}).items()):
            if dst.startswith(AUDIO_MODULE_PREFIX):
                bad_edges.append((src, dst, rel, line))
    for src, dst, rel, line in bad_edges:
        chain = [src]
        node = parent.get(src)
        while node is not None:
            chain.append(node)
            node = parent.get(node)
        chain.reverse()
        root = chain[0]
        warnings.append(Warning(rel, line,
            f"音频闭包越界：{LIB_LAYER_ORDER[where[root][0]]} 的 '{root}'（{where[root][1]}）"
            f"的传递 import 闭包含音频模块 '{dst}'"
            f"{'（' + where[dst][1] + '）' if dst in where else ''}。"
            f"直接边 = {' → '.join(chain)} → {dst}，语句在 {rel}:{line}。"
            f"渲染内核与游戏层不许认识音频（docs/音频系统_plan.md §2）：游戏逻辑只发中性事件 "
            f"`game_events`，音频契约/配置/插件只在 kdxbase 契约与 kdx/app + plugins/audio",
            "error"))

    SCAN_AUDIO_CLOSURE.clear()
    SCAN_AUDIO_CLOSURE.update({
        "模块": str(len(where)),
        "边": str(sum(len(v) for v in adj.values())),
        "起点": str(len(roots)),
        "闭包内音频模块": str(len({dst for _s, dst, _r, _l in bad_edges})),
        "越界边": str(len(bad_edges)),
    })
    return warnings


def audio_closure_readout() -> str:
    """音频闭包扫描面读数；没跑过 = 空串（main.py 据此打「未执行」）。"""
    if not SCAN_AUDIO_CLOSURE:
        return ""
    return (f"模块 {SCAN_AUDIO_CLOSURE['模块']} 个基名 / import 边 "
            f"{SCAN_AUDIO_CLOSURE['边']} 条（含分区与 export import）/ 起点 "
            f"{SCAN_AUDIO_CLOSURE['起点']} 个（kdxgfx+kdxframe+kdxgame，分区并入主模块）/ "
            f"闭包内音频模块 {SCAN_AUDIO_CLOSURE['闭包内音频模块']} 个 / 越界边 "
            f"{SCAN_AUDIO_CLOSURE['越界边']} 条")


# ─── 音频链接面（docs/音频系统_plan.md §2 不变量 2）────────────────────────────
# 主程序不链接音频后端：kdx 可执行目标不许直接链 kdxaudio / 假插件 / miniaudio；
# 后端必须是独立 SHARED 动态库（kdxaudio），由 main:audio 在运行时按需 dlopen。
AUDIO_PLUGIN_TARGET = "kdxaudio"
AUDIO_LINK_FORBIDDEN_IN_KDX = ("kdxaudio", "kdx_audio_fake_plugin", "miniaudio")


def _strip_cmake_comments(text: str) -> str:
    """剥掉 CMake 行注释（# 开头到行尾；本项目没有含 # 的字符串字面量）。"""
    return "\n".join(line.split("#", 1)[0] for line in text.splitlines())


def _cmake_call_blocks(text: str, pattern: str) -> list[str]:
    """抓 CMake 命令调用的括号体（非嵌套；本仓相关调用都是平铺参数）。"""
    return re.findall(pattern, text, re.S)


def audio_link_surface_checks() -> list[Warning]:
    """主程序/后端链接面静态对账（error 级；失效必须出声）。

    @return 越界或 CMake 文件读不到时的 error Warning；通过 = 空表。
    """
    warnings: list[Warning] = []
    kdx_cmake = read_text(f"{ROOT}/kdx/CMakeLists.txt")
    plugin_cmake = read_text(f"{ROOT}/plugins/audio/CMakeLists.txt")
    if kdx_cmake is None or plugin_cmake is None:
        return [Warning("plugins/audio/CMakeLists.txt", 0,
            "audio_link_surface: 读不到 kdx/CMakeLists.txt 或 plugins/audio/CMakeLists.txt，"
            "链接面规则本次**未执行**——这条 error 不是链接面通过", "error")]
    kdx_clean = _strip_cmake_comments(kdx_cmake)
    plugin_clean = _strip_cmake_comments(plugin_cmake)
    kdx_blocks = _cmake_call_blocks(
        kdx_clean, r"target_link_libraries\s*\(\s*kdx\b(.*?)\)")
    if not kdx_blocks:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "audio_link_surface: 找不到 target_link_libraries(kdx ...) 调用，链接面规则未执行",
            "error"))
    kdx_line = 1
    for idx, line in enumerate(kdx_cmake.splitlines(), 1):
        if "target_link_libraries(kdx" in line:
            kdx_line = idx
            break
    for block in kdx_blocks:
        for token in AUDIO_LINK_FORBIDDEN_IN_KDX:
            if re.search(rf"(?<![\w-]){re.escape(token)}(?![\w-])", block):
                warnings.append(Warning("kdx/CMakeLists.txt", kdx_line,
                    f"音频链接面越界：kdx 可执行目标链接了 '{token}'。主程序只允许链接 "
                    f"kdxaudio_host（宿主支持库，不含 miniaudio）；音频后端必须留在独立 "
                    f"SHARED 插件 kdxaudio 中，由 main:audio 运行时按需 dlopen", "error"))
    if not re.search(r"add_library\s*\(\s*kdxaudio\s+SHARED\b", plugin_clean):
        warnings.append(Warning("plugins/audio/CMakeLists.txt", 0,
            "音频链接面：kdxaudio 必须是独立 SHARED 动态库目标（add_library(kdxaudio SHARED)）",
            "error"))
    plugin_blocks = _cmake_call_blocks(
        plugin_clean, r"target_link_libraries\s*\(\s*kdxaudio\b(.*?)\)")
    for block in plugin_blocks:
        if re.search(r"(?<![\w-])kdx(?![\w-])", block):
            warnings.append(Warning("plugins/audio/CMakeLists.txt", 0,
                "音频链接面越界：kdxaudio 链接了 kdx 可执行目标（后端插件必须独立构建，"
                "不得依赖宿主可执行）", "error"))
        if re.search(r"(?<![\w-])kdxaudio_host(?![\w-])", block):
            warnings.append(Warning("plugins/audio/CMakeLists.txt", 0,
                "音频链接面越界：kdxaudio 链接了 kdxaudio_host（宿主与插件只能共享纯值 "
                "audio_api 契约，不能共享宿主生命周期实现）", "error"))
    return warnings


# ─── 子系统边界（主路径只经通用挂点，不直连子系统实现）─────────────────────────
# 主路径（场景装配/宿主/资产/RTGI 启动驱动）不认识 CellMap 业务类型与固定调用点：
# 是否加载完全由 subsystems.lua 声明决定，实际分发集中在 main:subsystems。本规则用轻量
# 文本扫描守住这条机械边界；它不替代编译期模块边界（导入实现模块即会在这 6 个文件报红）。
SUBSYSTEM_MAIN_PATH_FILES = (
    "kdx/app/runtime/main_scene_world.cppm",
    "kdx/app/runtime/main_wiring.cppm",
    "kdx/app/runtime/main_scene_host.cppm",
    "kdx/app/runtime/main_impl.cppm",
    "kdx/app/runtime/main_assets.cppm",
    "kdx/app/render_features/main_rtgi_boot.cppm",
)
_SUBSYSTEM_FORBIDDEN_PATTERNS = (
    (re.compile(r"import\s+:cell_"), "子系统实现分区 import"),
    (re.compile(r"import\s+mesh_cell"), "子系统实现模块 import"),
    (re.compile(r"import\s+placement_catalog"), "子系统实现模块 import"),
    (re.compile(r"\bwireCellMap"), "子系统固定调用"),
    (re.compile(r"\bprecheckCellMap"), "子系统预检固定调用"),
    (re.compile(r"\bcellMapDocPresent\b"), "子系统文档判据"),
    (re.compile(r"\bCellMapDocPath\b"), "子系统文档路径类型"),
    (re.compile(r"\bcaptureCellStyleBaseline\b"), "子系统风格基线调用"),
    (re.compile(r"\bapplyCellMapStyle\b"), "子系统风格应用调用"),
    (re.compile(r"\binstallCellStyleVisibilityProjection\b"), "子系统可见性投影调用"),
    (re.compile(r"\bsetCellStyleRtgiSkyFrozen\b"), "子系统天空表冻结调用"),
    (re.compile(r"\bcellStyleEnvSource\b"), "子系统环境来源查询"),
    (re.compile(r"\bbuildPlacementCatalogFromSidecars\b"), "子系统资产目录构建调用"),
)
SCAN_SUBSYSTEM_BOUNDARY: dict[str, str] = {}


def subsystem_boundary_checks() -> list[Warning]:
    """扫描主路径文件，禁止出现 CellMap 专属 import / 调用 / 类型（error 级）。

    文件读不到 / 清单为空 / 扫描面为空都必须报 error，绝不静默通过（同本文件各条规则的
    「失效必须出声」纪律）。
    """
    warnings: list[Warning] = []
    SCAN_SUBSYSTEM_BOUNDARY.clear()
    if not SUBSYSTEM_MAIN_PATH_FILES:
        return [Warning("kdx/app", 0,
            "subsystem_boundary: 主路径文件清单为空，规则本次未执行——这条 error 不是边界通过",
            "error")]
    scanned_files = scanned_lines = hits = 0
    for rel in SUBSYSTEM_MAIN_PATH_FILES:
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            warnings.append(Warning(rel, 0,
                "subsystem_boundary: 读不到主路径文件，规则本次未完整执行——这条 error 不是边界通过",
                "error"))
            continue
        scanned_files += 1
        for line_no, line in enumerate(src.splitlines(), 1):
            scanned_lines += 1
            for pattern, label in _SUBSYSTEM_FORBIDDEN_PATTERNS:
                match = pattern.search(line)
                if match:
                    hits += 1
                    warnings.append(Warning(rel, line_no,
                        f"子系统边界越界：主路径出现 CellMap 专属标识/调用 '{match.group(0)}'"
                        f"（{label}）；主路径只许经 main:subsystems 的通用挂点/子系统清单分发，"
                        f"禁止直接 import 或固定调用子系统实现", "error"))
    if scanned_files == 0 or scanned_lines == 0:
        warnings.append(Warning("kdx/app", 0,
            "subsystem_boundary: 扫描面为空（0 文件 / 0 行），规则本次未执行——这条 error 不是边界通过",
            "error"))
    SCAN_SUBSYSTEM_BOUNDARY.update({
        "文件": f"{scanned_files}/{len(SUBSYSTEM_MAIN_PATH_FILES)}",
        "行": str(scanned_lines),
        "命中": str(hits),
    })
    return warnings


def subsystem_boundary_readout() -> str:
    """子系统边界扫描面读数；没跑过 = 空串（main.py 据此打「未执行」）。"""
    if not SCAN_SUBSYSTEM_BOUNDARY:
        return ""
    return (f"主路径文件 {SCAN_SUBSYSTEM_BOUNDARY['文件']} / 扫描行 "
            f"{SCAN_SUBSYSTEM_BOUNDARY['行']} / 越界命中 {SCAN_SUBSYSTEM_BOUNDARY['命中']} 条")


# ─── import 闭包预算（§24；编译峰值内存护栏）────────────────────────────────────
# 问法：**每个 .cppm 单元自己的传递 import 闭包有多大**（含自身，外部模块记作叶节点）。
# 与上面 `build_module_graph` 的关键差别：那里把一个模块的分区全部并入主模块 base（分层/闭包
# 规则只需要归属层），这里**按文件/分区粒度**建图——`module main:scene` 与 `main:contract_rtgi`
# 是两个节点，相对导入 `import :contract_rtgi;` 解析到 `main:contract_rtgi`。否则
# `main.cppm` 的 export import 会把所有分片合并成一个节点，拆片后每个分区的闭包根本量不出来。
SCAN_IMPORT_CLOSURE: dict[str, int] = {}
IMPORT_CLOSURE_LAST_COUNTS: dict[str, int] = {}


def _scan_import_closure_sources(files: dict[str, str]) -> tuple[
        dict[str, int], dict[str, dict[str, tuple[str, int]]],
        dict[str, set[str]], list[str]]:
    """规则本体（不碰磁盘）：{相对路径: 源码} → (各文件闭包大小, 邻接表, 外部叶, 失效原因)。

    模块名唯一（同名声明 = 失效）；相对导入 `:part` 解析到 `<本模块 base>:part`；相对导入
    或指向已知模块 base 的 `X:missing` 解析不到 = 失效（不是外部模块）；其余未知模块
    （kdxstd / kdxlogger / kdxglm / kdxfmt / lua_core 等）记作外部叶节点，计入闭包大小。
    """
    name_to_rel: dict[str, str] = {}
    parsed: dict[str, tuple[str, dict[str, int]]] = {}
    broken: list[str] = []
    for rel, src in sorted(files.items()):
        scan = parse_module_file(strip_comments(src))
        if scan.name is None:
            broken.append(f"{rel} 没有具名 module 声明（解析不出模块名）")
            continue
        if scan.name in name_to_rel:
            broken.append(f"{rel} 与 {name_to_rel[scan.name]} 声明了同名模块 {scan.name}")
            continue
        name_to_rel[scan.name] = rel
        parsed[scan.name] = (rel, scan.imps)
    adj: dict[str, dict[str, tuple[str, int]]] = {n: {} for n in name_to_rel}
    external: dict[str, set[str]] = {n: set() for n in name_to_rel}
    known_bases = {n.split(":")[0] for n in name_to_rel}
    for name, (rel, imps) in parsed.items():
        src_base = name.split(":")[0]
        for imp, line in imps.items():
            target = (src_base + imp) if imp.startswith(":") else imp
            if target == name:
                continue
            if target in name_to_rel:
                adj[name].setdefault(target, (rel, line))
            elif imp.startswith(":") or target.split(":")[0] in known_bases:
                broken.append(f"{rel}:{line} import {imp} 的目标模块 '{target}' 不存在")
            else:
                external[name].add(target)
    counts: dict[str, int] = {}
    for name, rel in name_to_rel.items():
        seen = {name}
        queue = deque([name])
        while queue:
            cur = queue.popleft()
            for target in adj.get(cur, ()):
                if target not in seen:
                    seen.add(target)
                    queue.append(target)
        leaves: set[str] = set()
        for member in seen:
            leaves |= external.get(member, set())
        counts[rel] = len(seen | leaves)
    return counts, adj, external, broken


def import_closure_scan() -> list[Warning]:
    """扫描 kdx 全部已登记 .cppm（含 generated/）→ 填逐文件闭包计数与读数；返回失效 error。"""
    warnings: list[Warning] = []
    SCAN_IMPORT_CLOSURE.clear()
    IMPORT_CLOSURE_LAST_COUNTS.clear()
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        return [Warning("kdx/CMakeLists.txt", 0,
            "import_closure: 读不到库分层清单（LIB_LAYER_LIST_VARS 与 CMakeLists 的 set() "
            "名不匹配？），闭包预算规则本次**未执行**——这条 error 的含义是护栏没跑，"
            "不是闭包合规", "error")]
    files: dict[str, str] = {}
    for rel in sorted(layer_of_file):
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            warnings.append(Warning(rel, 0,
                "import_closure: 读不到已登记模块文件 ⟹ 闭包**不完整**", "error"))
            continue
        files[rel] = src
    counts, adj, external, broken = _scan_import_closure_sources(files)
    for b in broken:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"import_closure: {b} ⟹ 闭包**不完整**（模块名/分区目标解析失败）", "error"))
    if not counts:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "import_closure: 一个模块单元都没解析出来（扫描面为空），规则本次**未执行**", "error"))
        return warnings
    IMPORT_CLOSURE_LAST_COUNTS.update(counts)
    max_rel = max(counts, key=lambda r: (counts[r], r))
    all_leaves: set[str] = set()
    for leaves in external.values():
        all_leaves |= leaves
    SCAN_IMPORT_CLOSURE.update({
        "单元": len(counts),
        "import 边": sum(len(v) for v in adj.values()),
        "最大闭包": counts[max_rel],
        "最大闭包文件": max_rel,
        "外部叶": len(all_leaves),
        "超预算": 0,
    })
    return warnings


def import_closure_readout() -> str:
    """闭包预算读数；空串 = 扫描面没跑起来（main.py 据此打「未执行」）。"""
    if not SCAN_IMPORT_CLOSURE:
        return ""
    return (f"单元 {SCAN_IMPORT_CLOSURE['单元']} 个 / import 边 "
            f"{SCAN_IMPORT_CLOSURE['import 边']} 条（按文件/分区粒度，含 export import）/ "
            f"最大闭包 {SCAN_IMPORT_CLOSURE['最大闭包']} "
            f"（{SCAN_IMPORT_CLOSURE['最大闭包文件']}）/ 外部叶 "
            f"{SCAN_IMPORT_CLOSURE['外部叶']} 个 / 超预算 "
            f"{SCAN_IMPORT_CLOSURE['超预算']} 条")


def load_import_closure_baseline() -> tuple[dict[str, int], str | None]:
    """读闭包预算棘轮基线 → ({相对路径: 允许闭包大小}, 不可用原因)。"""
    path = f"{ROOT}/{IMPORT_CLOSURE_BASELINE_FILE}"
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except OSError:
        return {}, f"基线文件不存在或读不出来：{IMPORT_CLOSURE_BASELINE_FILE}"
    except ValueError as e:
        return {}, f"基线文件 JSON 不可解析：{IMPORT_CLOSURE_BASELINE_FILE}（{e}）"
    units = data.get("units") if isinstance(data, dict) else None
    if not isinstance(units, dict):
        return {}, f"基线缺 `units` 对象（格式不符）：{IMPORT_CLOSURE_BASELINE_FILE}"
    bad = sorted(str(k) for k, v in units.items()
                 if isinstance(v, bool) or not isinstance(v, int) or v < 0)
    if bad:
        return {}, f"基线 `units` 有非整数/负值：{IMPORT_CLOSURE_BASELINE_FILE} 的 {bad[:3]}"
    return {str(k): int(v) for k, v in units.items()}, None


def write_import_closure_baseline(counts: dict[str, int]) -> str:
    """按当前闭包大小重写棘轮基线（收账）；返回写入路径。"""
    units = {k: int(v) for k, v in sorted(counts.items())}
    path = f"{ROOT}/{IMPORT_CLOSURE_BASELINE_FILE}"
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"_comment": IMPORT_CLOSURE_BASELINE_COMMENT,
                   "total": sum(units.values()), "units": units},
                  f, ensure_ascii=False, indent=2)
        f.write("\n")
    return IMPORT_CLOSURE_BASELINE_FILE


def _import_closure_warnings(counts: dict[str, int],
                             baseline: dict[str, int]) -> list[Warning]:
    """闭包大小 vs 基线/新单元预算/绝对上限；纯函数（自检锚点直接喂合成表）。"""
    warnings: list[Warning] = []
    for rel, n in sorted(counts.items()):
        reasons: list[str] = []
        if n > IMPORT_CLOSURE_MAX_MODULES:
            reasons.append(f"超过绝对上限 {IMPORT_CLOSURE_MAX_MODULES}")
        if rel in baseline:
            if n > baseline[rel]:
                reasons.append(f"超过基线 {baseline[rel]}")
        elif n > IMPORT_CLOSURE_NEW_UNIT_BUDGET:
            reasons.append(f"新单元闭包超过默认预算 {IMPORT_CLOSURE_NEW_UNIT_BUDGET}")
        if reasons:
            warnings.append(Warning(rel, 0,
                f"import 闭包超预算：{n} 个模块（{'；'.join(reasons)}）——按需 import 接口分片 / "
                f"拆接口，别把整份主接口重新拉回来；收账命令 {IMPORT_CLOSURE_UPDATE_CMD}"
                f"（只准在真的清掉一批后使用）", "error"))
    return warnings


def import_closure_checks() -> list[Warning]:
    """§24：每个 .cppm 的传递 import 闭包 ≤ 基线（存量）/ 新单元预算 / 绝对上限。"""
    warnings = import_closure_scan()
    if not IMPORT_CLOSURE_LAST_COUNTS:
        return warnings
    baseline, err = load_import_closure_baseline()
    if err:
        warnings.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
            f"import 闭包预算检查**未执行**（{err}）——这不是「闭包合规」；用 "
            f"`{IMPORT_CLOSURE_UPDATE_CMD}` 重建基线", "error"))
        return warnings
    budget_warnings = _import_closure_warnings(IMPORT_CLOSURE_LAST_COUNTS, baseline)
    SCAN_IMPORT_CLOSURE["超预算"] = len(budget_warnings)
    warnings.extend(budget_warnings)
    return warnings


# 合成图夹具：相对导入 :b + export import x + 传递链 x→y（闭包大小必须精确 = 4 / 2）
_CLOSURE_FIXTURE: dict[str, str] = {
    "kdx/app/main_a.cppm":
        "module;\nexport module main:a;\nimport :b;\nexport import kdxfmt;\n",
    "kdx/app/main_b.cppm":
        "module;\nexport module main:b;\nimport :a;\nimport x;\n",
    "kdx/x.cppm": "module;\nexport module x;\nimport y;\n",
    "kdx/y.cppm": "module;\nexport module y;\n",
}


def import_closure_scope_checks() -> list[Warning]:
    """§24 护栏的护栏：图按文件/分区粒度解析 + 预算三条判据都真的会红。"""
    out: list[Warning] = []
    counts, _adj, _ext, broken = _scan_import_closure_sources(_CLOSURE_FIXTURE)
    if broken:
        out.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
            f"import 闭包图锚点失效：合成夹具解析出失效 {broken}——相对导入/模块名解析坏了",
            "error"))
    got_a = counts.get("kdx/app/main_a.cppm")
    # main:a 闭包 = {main:a, main:b, x, y, kdxfmt} = 5（外部叶也计入）
    if got_a != 5:
        out.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
            f"import 闭包图锚点失效：main:a 闭包应为 5（含相对分区/export import/外部叶），"
            f"实得 {got_a}", "error"))
    got_x = counts.get("kdx/x.cppm")
    if got_x != 2:
        out.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
            f"import 闭包图锚点失效：x 闭包应为 2（x→y），实得 {got_x}", "error"))
    miss_counts, _a, _e, miss_broken = _scan_import_closure_sources({
        "kdx/app/main_a.cppm": "module;\nexport module main:a;\nimport :missing;\n"})
    if not miss_broken:
        out.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
            "import 闭包图锚点失效：相对导入指向不存在的分区没有报失效（会静默少算闭包）",
            "error"))

    cases: tuple[tuple[str, dict[str, int], dict[str, int], bool], ...] = (
        ("现有单元闭包超过基线必须报（阳性对照）",
         {"kdx/a.cppm": 6}, {"kdx/a.cppm": 5}, True),
        ("新单元闭包超过默认预算必须报",
         {"kdx/new.cppm": IMPORT_CLOSURE_NEW_UNIT_BUDGET + 1}, {}, True),
        ("闭包超过绝对上限必须报",
         {"kdx/a.cppm": IMPORT_CLOSURE_MAX_MODULES + 1}, {"kdx/a.cppm": 1}, True),
        ("等于基线放行（棘轮存量）", {"kdx/a.cppm": 5}, {"kdx/a.cppm": 5}, False),
        ("新单元在默认预算内放行", {"kdx/new.cppm": 10}, {}, False),
    )
    for name, c, b, want in cases:
        ws = _import_closure_warnings(c, b)
        if want and not ws:
            out.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
                f"import 闭包预算锚点失效：「{name}」没报——预算判据变成恒真", "error"))
        if not want and ws:
            out.append(Warning(IMPORT_CLOSURE_BASELINE_FILE, 0,
                f"import 闭包预算锚点失效：「{name}」误报——会把合规闭包判成超预算", "error"))
    return out

# ─── 图编译器边界（docs/引擎分层细化_plan.md §3.6 硬验收）──────────────────────────
# 口径：全部已登记 kdx .cppm 减去图编译器两个目标自己的清单（contracts + compiler），
# 即执行层 / 非编译器 scene / frame / app / base / gfx / game / editor；tests 不扫
# （测试允许直接 import compiler 模块）。禁止 import 的模块基名前缀唯一真相源 =
# config.GRAPH_COMPILER_FORBIDDEN_PREFIXES；中性契约（render_graph / render_graph_features /
# graph_compiler 公共入口 / render_graph_rt_slots / runtime_plan / slot_compat）显式放行。
# 失效必须出声：读不到 CMake、任一清单解析为空、扫描面为空都报 error（同本文件纪律）。
SCAN_GRAPH_COMPILER_BOUNDARY: dict[str, str] = {}


def _cmake_list_files(cmake_text: str, var: str) -> set[str] | None:
    """抽 `set(<var> ...)` 的 .cppm 相对路径集合；变量缺失 = None（失效，不是空集）。"""
    m = re.search(rf"set\(\s*{re.escape(var)}\b(.*?)\n\s*\)", cmake_text, re.S)
    if not m:
        return None
    out: set[str] = set()
    for line in m.group(1).splitlines():
        entry = _CMAKE_LIST_ENTRY.match(line)
        if entry:
            out.add(f"kdx/{entry.group(1)}")
    return out


def _graph_compiler_banned_hits(files: dict[str, str],
        allowed_prefixes: dict[str, tuple[str, ...]] | None = None) -> tuple[
        list[Warning], int, int]:
    """纯扫描本体：{相对路径: 源码} → (warnings, 文件数, import 边数)。

    空扫描面 = 规则失效报 error（不许静默 0 命中）；合成夹具自检直接喂它。
    `allowed_prefixes`（阶段 4b，可选）逐文件放行显式前缀（kdxsub_training 三份清单允许
    `math_recipe_compiler`；其余禁名前缀照常红）。默认 None = 原口径全禁。
    """
    warnings: list[Warning] = []
    if not files:
        return ([Warning("kdx/CMakeLists.txt", 0,
            "graph_compiler_boundary: 扫描面为空（0 个非编译器 .cppm），"
            "规则本次未执行——这条 error 不是边界通过", "error")], 0, 0)
    edges = 0
    for rel in sorted(files):
        scan = parse_module_file(files[rel])
        allowed = (allowed_prefixes or {}).get(rel, ())
        for imp, line in sorted(scan.imps.items()):
            base = imp.split(":")[0]
            edges += 1
            hit = next((p for p in GRAPH_COMPILER_FORBIDDEN_PREFIXES
                        if base.startswith(p)), None)
            if hit is not None and not any(base.startswith(p) for p in allowed):
                warnings.append(Warning(rel, line,
                    f"图编译器边界越界：非编译器模块 import 了编译器实现 '{base}'"
                    f"（禁名前缀 '{hit}'）。执行层/非编译器只准经中性图契约 "
                    f"`render_graph` 或窄公共入口 `graph_compiler` 消费编译器，"
                    f"不得直接 import 编译器实现/plan 模块"
                    f"（{GRAPH_COMPILER_BOUNDARY_DOC_ANCHOR}）", "error"))
    return warnings, len(files), edges


def graph_compiler_boundary_checks() -> list[Warning]:
    """§3.6 静态边界：非编译器模块 import 编译器实现模块必须红。"""
    warnings: list[Warning] = []
    SCAN_GRAPH_COMPILER_BOUNDARY.clear()
    cmake = read_text(f"{ROOT}/kdx/CMakeLists.txt")
    if cmake is None:
        return [Warning("kdx/CMakeLists.txt", 0,
            "graph_compiler_boundary: 读不到 kdx/CMakeLists.txt，规则本次**未执行**"
            "——这条 error 不是边界通过", "error")]
    own: set[str] = set()
    for var in GRAPH_COMPILER_OWN_LIST_VARS:
        files = _cmake_list_files(cmake, var)
        if not files:
            warnings.append(Warning("kdx/CMakeLists.txt", 0,
                f"graph_compiler_boundary: 解析不到 {var}（清单变量改名/为空？）⟹ "
                f"扫描面归属失效，规则本次**未执行**", "error"))
        else:
            own |= files
    if warnings:
        return warnings
    training_files: set[str] = set()
    for var in GRAPH_COMPILER_TRAINING_LIST_VARS:
        files = _cmake_list_files(cmake, var)
        if not files:
            warnings.append(Warning("kdx/CMakeLists.txt", 0,
                f"graph_compiler_boundary: 解析不到 {var}（训练清单变量改名/为空？）⟹ "
                f"训练白名单归属失效，规则本次**未执行**", "error"))
        else:
            training_files |= files
    if warnings:
        return warnings
    allowed_prefixes = {rel: GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES
                        for rel in training_files}
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        return [Warning("kdx/CMakeLists.txt", 0,
            "graph_compiler_boundary: 读不到库分层清单，规则本次**未执行**", "error")]
    surface: dict[str, str] = {}
    for rel in sorted(layer_of_file):
        if rel in own:
            continue
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            warnings.append(Warning(rel, 0,
                "graph_compiler_boundary: 读不到已登记模块文件 ⟹ 边界扫描**不完整**", "error"))
            continue
        surface[rel] = src
    ws, nfiles, edges = _graph_compiler_banned_hits(surface, allowed_prefixes)
    warnings.extend(ws)
    if nfiles > 0:
        SCAN_GRAPH_COMPILER_BOUNDARY.update({
            "扫描面": str(nfiles),
            "排除编译器own": str(len(own)),
            "import 边": str(edges),
            "命中": str(sum(1 for w in ws if "越界" in w.msg)),
        })
    return warnings


def graph_compiler_boundary_readout() -> str:
    """图编译器边界扫描面读数；没跑过 = 空串（main.py 据此打「未执行」）。"""
    if not SCAN_GRAPH_COMPILER_BOUNDARY:
        return ""
    d = SCAN_GRAPH_COMPILER_BOUNDARY
    return (f"非编译器 .cppm {d['扫描面']} 个（排除编译器目标 {d['排除编译器own']} 个）/ "
            f"import 边 {d['import 边']} 条 / 禁名命中 {d['命中']} 条")


def graph_compiler_boundary_scope_checks() -> list[Warning]:
    """§3.6 护栏的护栏：合成夹具证明禁名红、允许绿、规则失效 error。"""
    out: list[Warning] = []
    if not GRAPH_COMPILER_FORBIDDEN_PREFIXES:
        out.append(Warning("tools/checks/config.py", 0,
            "graph_compiler_boundary 锚点失效：禁名前缀表为空 → 规则恒绿", "error"))
        return out
    banned_cases = {
        "kdx/frame/bad_feature.cppm":
            "module;\nexport module f;\nimport render_graph_feature_compiler;\n",
        "kdx/scene/bad_plan.cppm":
            "module;\nexport module f;\nimport lua_graph_plan_builder;\n",
        "kdx/app/bad_math.cppm":
            "module;\nexport module f;\nimport math_recipe_compiler;\n",
        "kdx/frame/bad_provider.cppm":
            "module;\nexport module f;\nimport lua_plan_provider;\n",
        "kdx/scene/bad_compiler.cppm":
            "module;\nexport module f;\nimport render_graph_compiler;\n",
    }
    for rel, src in banned_cases.items():
        ws, _n, _e = _graph_compiler_banned_hits({rel: src})
        if not any("越界" in w.msg for w in ws):
            out.append(Warning(rel, 0,
                f"graph_compiler_boundary 锚点失效：禁名合成夹具 {rel} 没报红", "error"))
    allowed_src = (
        "module;\nexport module ok;\n"
        "import render_graph;\n"
        "import render_graph_features;\n"
        "import graph_compiler;\n"
        "import render_graph_rt_slots;\n"
        "import render_graph_runtime_plan;\n"
        "import render_graph_slot_compat;\n"
    )
    ws, _n, _e = _graph_compiler_banned_hits({"kdx/frame/ok.cppm": allowed_src})
    if ws:
        out.append(Warning("kdx/frame/ok.cppm", 0,
            f"graph_compiler_boundary 锚点失效：允许的 import 被误报（{ws[0].msg}）", "error"))
    ws_empty, _n, _e = _graph_compiler_banned_hits({})
    if not any(w.severity == "error" for w in ws_empty):
        out.append(Warning("kdx/CMakeLists.txt", 0,
            "graph_compiler_boundary 锚点失效：空扫描面没有报 error（规则静默失效）", "error"))
    if _cmake_list_files("set(OTHER_VAR x)\n", "KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES") is not None:
        out.append(Warning("tools/checks/config.py", 0,
            "graph_compiler_boundary 锚点失效：缺失清单变量没有返回 None（失效被吞成空集）",
            "error"))
    # 阶段 4b 训练白名单锚点：显式允许的 math_recipe_compiler 放行、其它禁名前缀仍红；
    # 不给白名单映射时同一条 import 仍红（默认口径未被放宽）。
    if not GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES:
        out.append(Warning("tools/checks/config.py", 0,
            "graph_compiler_boundary 锚点失效：训练允许前缀表为空", "error"))
    training_rel = "kdx/app/subsystems/training/training_feature_body.cppm"
    training_allowed = {training_rel: GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES}
    ws_tr_ok, _n, _e = _graph_compiler_banned_hits(
        {training_rel: "module;\nexport module f;\nimport math_recipe_compiler;\n"},
        training_allowed)
    if any("越界" in w.msg for w in ws_tr_ok):
        out.append(Warning(training_rel, 0,
            f"graph_compiler_boundary 锚点失效：训练白名单 math_recipe_compiler 被误报"
            f"（{ws_tr_ok[0].msg}）", "error"))
    ws_tr_ban, _n, _e = _graph_compiler_banned_hits(
        {training_rel: "module;\nexport module f;\nimport render_graph_compiler;\n"},
        training_allowed)
    if not any("越界" in w.msg for w in ws_tr_ban):
        out.append(Warning(training_rel, 0,
            "graph_compiler_boundary 锚点失效：训练白名单放过了其它禁名前缀", "error"))
    ws_tr_default, _n, _e = _graph_compiler_banned_hits(
        {training_rel: "module;\nexport module f;\nimport math_recipe_compiler;\n"})
    if not any("越界" in w.msg for w in ws_tr_default):
        out.append(Warning(training_rel, 0,
            "graph_compiler_boundary 锚点失效：默认口径（无白名单）没有拦住 math_recipe_compiler",
            "error"))
    return out
