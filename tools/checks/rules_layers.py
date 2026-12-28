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

🔴 已知盲区（本刀不修，已交付报告点名）：上面那条 `lib_layering_checks` 吃的是
`parse_module_file().imps`，而它不认 `export import`（全仓 28 处，含 `physics.cppm:31`
的 `export import physics_types;`）⟹ 逆向边若写成 `export import` 就看不见。本规则自己
补扫了 `export import`（`_import_edges_of`），那条规则没有。
"""

import re
from collections import deque

from config import LIB_LAYER_LIST_VARS, LIB_LAYER_ORDER, ROOT
from fs import kdx_cppm_files, read_text
from models import Warning
from rules_text import parse_module_file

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
    for layer, var in enumerate(LIB_LAYER_LIST_VARS):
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

# `export import X;` 也是一条真 import 边，而 parse_module_file 的 IMPORT_RE 只认行首
# `import`、**不收 export 前缀**。实测全仓 28 处 `export import`，其中就有
# `kdx/base/physics.cppm:31` 的 `export import physics_types;` ⟹ 本规则若只吃 scan.imps，
# 「某渲染模块 export import 了一个物理模块」这种越界会**结构性看不见** = 假绿。
# （上面那条分层规则今天也有同一个盲区；那是另一笔账，本刀不动它，见交付报告。）
_EXPORT_IMPORT_RE = re.compile(r"^\s*export\s+import\s+([\w:]+)\s*;")

# 覆盖面读数（main.py 每次构建印一行）：没跑过 = 空 dict → 打印「**本次未执行**」
SCAN_RENDER_CLOSURE: dict[str, str] = {}


def _import_edges_of(src: str) -> dict[str, int]:
    """一个 .cppm 的全部 import 边 → {模块基名: 首次出现的行号}（含 `export import`）。

    分区写法 `import X:part;` 与匿名分区 `import :part;` 都取基名；后者基名为空串，
    由调用方按「指向自己」处理（不算跨模块边）。
    """
    scan = parse_module_file(src)
    edges: dict[str, int] = {}
    for imp, line in scan.imps.items():
        edges.setdefault(imp.split(":")[0], line)
    for i, ln in enumerate(src.splitlines(), 1):
        m = _EXPORT_IMPORT_RE.match(ln)
        if m:
            edges.setdefault(m.group(1).split(":")[0], i)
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
    "kdx/app/main_scene_world.cppm",
    "kdx/app/main_wiring.cppm",
    "kdx/app/main_scene_host.cppm",
    "kdx/app/main_impl.cppm",
    "kdx/app/main_assets.cppm",
    "kdx/app/main_rtgi_boot.cppm",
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
