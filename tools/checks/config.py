"""阈值与名单（checks 规则参数的唯一真相源，零逻辑）。

各规则的语义与本机实测坑见对应模块 docstring：
- libclang 绑定与坑 5/7（LLVM 22 结构体布局、Indexer 与 export 可见性）→ clangbind.py
- 编译命令清理与坑 1/2/3/4b/4c（@response 展开/resource-dir/BMI 预检/竞态稳定）→ cmdclean.py
- libclang 指标规则 → rules_metrics.py；纯文本规则 → rules_text.py；Doxygen → rules_doxygen.py
- Warning/阈值/metrics TypedDict → models.py；路径遍历 → fs.py
"""

from pathlib import Path

# 本包目录与仓库根（main.py 从 tools/checks/ 以脚本方式启动，ROOT 上两级）
HERE = Path(__file__).resolve().parent
ROOT = str((HERE / ".." / "..").resolve())

# 检查排除项：生成物目录与 Vulkan 包装层不参与样式规则
EXCLUDE_SUBDIRS = ("/kdx/generated/",)
EXCLUDE_FILES = ("kdx/gfx/vk_api/kdxvk.cppm",)

# 缓存版本：指标结构变化时 +1（自动失效旧缓存）。
# v2→v3：函数指标 nesting → cognitive（认知复杂度替换嵌套深度）
# v3→v4：lambda 独立计分（宿主不再叠加 lambda 体；lambda 收录为独立条目）
# v4→v5：TOK_COMMENT 5→4 修正（注释 token 此前未被过滤，代码行数普遍虚高）
# v5→v6：单 parse+Indexer 管线（2026-09-23）——schema 增 decls（doc 声明表）；
#         export 包裹的类内方法/字段首次进入 functions/fields（此前游标树
#         不可见 = 样式规则盲区）；FUNC_SPELLINGS 修正（下）连带构造/析构/
#         转换函数开始被收录与正确停止嵌套计分。
# v6→v7：functions[] 增 returns_expected/throws（throw 折中版 A 消费，
#         2026-09-24 风格检查两轮扩展，见 docs/风格检查规则.md）。
# v7→v8：缓存移出 build/ 持久化，条目带依赖签名（导入 PCM + 实际 include 头文件的
#         stat），命中前逐条校验；旧裸 metrics JSON 缺 format/deps 按 miss 重解析。
CACHE_VERSION = "v8"

DEFAULT_FILE_THRESHOLD = 500
DEFAULT_FUNC_THRESHOLD = 120
DEFAULT_COGNITIVE_THRESHOLD = 15
# 认知复杂度 error 级（超此值打红粗体 ERROR，仍不阻断——仅 --strict 随警告 exit 1）
DEFAULT_COGNITIVE_ERROR_THRESHOLD = 30
DEFAULT_IMPL_THRESHOLD = 100

# ─── 工具侧（tools/）样式检查（批次 A：imgqa 纳入样式规则；2026-10-12 ★0-a：meshlet_pack 纳入）──
# 工具单元 = compile_commands 里落在 TOOL_UNIT_PREFIXES 下、后缀在 TOOL_UNIT_SUFFIXES
# 里的编译命令（imgqa / meshlet_pack 是 EXCLUDE_FROM_ALL 的 C++ 工具，configure 期仍导出
# 编译命令，故 checks 无需它们被构建就能解析——命令里没有 -fmodule-file，不依赖 BMI）。
# **新工具进 TOOL_UNIT_PREFIXES 时零基线起步**（不登 tool_baseline.json）：imgqa 那份基线是
# 历史包袱，不是范例；工具不进样式面 = 会烂（与"不进 build-tools 就没人发现编译红"同一条教训）。
# **Doxygen 规则不纳入工具侧**：imgqa 的注释是散文式不是 Doxygen 式，套 doc 规则 =
# 265 条 d2/d4/d6 噪声（打印 helper 各缺 5 份注释），main.py 的 doc 段跳过工具单元。
TOOL_UNIT_PREFIXES = ("tools/imgqa/", "tools/meshlet_pack/", "tools/mutation/")
TOOL_UNIT_SUFFIXES = (".cpp", ".h")

# 工具侧阈值：起步与 kdx 现值对齐，但**各写一份**（后续单独收紧工具侧时不牵动 kdx，
# 反之亦然）。impl 阈值对工具侧无意义（impl_slim 已关），故不列。
TOOL_FILE_THRESHOLD = 500
TOOL_FUNC_THRESHOLD = 120
TOOL_COGNITIVE_THRESHOLD = 15
TOOL_COGNITIVE_ERROR_THRESHOLD = 30

# 工具侧关闭的规则名（evaluate_metrics 的 disabled 参数消费；名字 = 规则函数名去掉
# rule_ 前缀）。impl_slim 的消息是「迁入 xxx_impl.cppm（接口 BMI 不含函数体）」——
# C++20 modules 专属语义，对纯 .cpp 工具无意义（实测套上去 = 24 条纯噪声）。
TOOL_DISABLED_RULES = frozenset({"impl_slim"})

# 工具侧 PCH（纯性能优化，不改检查语义）：imgqa 278 个 .cpp 每个都重复解析 OpenCV/
# nlohmann/std 头，占 source_checks 冷解析约六成 CPU 时间。按同一组编译 flags 给工具单元
# 生成一份 PCH，libclang 解析时加 -include-pch；PCH 条目带依赖 stat 校验，头文件变即重建。
# 只有同 flags 组内文件数 >= TOOL_PCH_MIN_GROUP 才生成（避免为 1-2 个文件白建 30MB PCH）。
TOOL_PCH_PREFIXES = ("tools/imgqa/",)
TOOL_PCH_VERSION = "v1"
TOOL_PCH_MIN_GROUP = 8
TOOL_PCH_HEADERS = (
    "algorithm", "array", "cmath", "cstdint", "cstdio", "cstring",
    "filesystem", "fstream", "functional", "iostream", "iterator",
    "limits", "map", "memory", "optional", "set", "sstream", "stdexcept",
    "string", "string_view", "unordered_map", "utility", "vector",
    "nlohmann/json.hpp",
    "opencv2/core.hpp", "opencv2/core/utility.hpp",
    "opencv2/imgproc.hpp", "opencv2/imgcodecs.hpp",
)

# 工具侧样式基线（「只准降不准升」，非阻断）：{文件: 允许条数} + 便于人读的总数。
# 处置上升 = 拆函数/拆文件；下调基线 = main.py --update-tool-baseline。
TOOL_BASELINE_FILE = "tools/checks/tool_baseline.json"

# ─── libclang 游标 kind 拼写集合（clang_getCursorKindSpelling 返回串，LLVM 22 实查）──

# **v6 修正**（2026-09-23 实测 kind_spelling 值）：构造/析构/转换函数的 LLVM 22
# 拼写是 CXXConstructor/CXXDestructor/CXXConversion——旧表里 Constructor/
# Destructor/ConversionFunction 三个名从匹配不上（v5 前 ctor/dtor 函数指标
# 隐形、认知复杂度 stop 集亦漏这三类）。metrics 主判定已走 Indexer ekind，
# 本表供 cognitive_complexity 游标遍历的"独立嵌套单元"边界。
FUNC_SPELLINGS = {"FunctionDecl", "CXXMethod", "CXXConstructor", "CXXDestructor",
                  "CXXConversion"}
CTRL_SPELLINGS = {"IfStmt", "WhileStmt", "DoStmt", "ForStmt", "CXXForRangeStmt",
                  "SwitchStmt", "CXXCatchStmt", "LambdaExpr"}
# CXToken_Comment 枚举值 = 4（CXTokenKind: Punctuation=0/Keyword=1/Identifier=2/
# Literal=3/Comment=4，LLVM 22 实测 tokenize 对 //、/*、/** 均产出 kind 4——包括
# parse options=0）。**曾误写 5**：注释 token 全部漏过滤、每条注释首行被算进
# 代码行，本高注释库的行数类规则大面积虚高（2026-09-12 修正，缓存 v5 随之）。
TOK_COMMENT = 4

# 认知复杂度（SonarSource 风格，算法 = clangbind.cognitive_complexity）：
# 结构 +1+nesting 且子树递增 nesting 的一族（含三元；**不含 lambda**——
# lambda 是独立计分单元，宿主不叠加，见下 LAMBDA_SPELLING）
COGNITIVE_STRUCT_SPELLINGS = {"IfStmt", "ForStmt", "CXXForRangeStmt", "WhileStmt",
                              "DoStmt", "CXXCatchStmt", "ConditionalOperator"}
# lambda = "函数中的函数"：宿主认知复杂度不叠加其体（walk 遇 LambdaExpr 即停），
# metrics 收录为独立条目、从 lambda 自身起单独计分（nesting 0 起算）
LAMBDA_SPELLING = "LambdaExpr"
# +1 但子树 nesting 不变
SWITCH_SPELLINGS = {"SwitchStmt"}
BINARY_OPERATOR_SPELLING = "BinaryOperator"
IF_SPELLING = "IfStmt"
ELSE_TOKEN = "else"
LOGICAL_OPERATOR_TOKENS = frozenset({"&&", "||"})

# ─── 分层依赖名单（AGENTS.md"构造依赖图"：只允许下层 import 上层）───────────────

# 底层渲染层/纯配置零 entt：不得 import ecs / import kdxentt，GMF 不得 #include <entt>
# （entt 经 GMF #include 暴露；包装模块 kdxentt 导出 entt 名字，两条 import 路径与 GMF
# include 都要拦——2026-12-28 迁移包装模块后只拦 ecs/GMF 会留盲区）
ZERO_ENTT_MODULES = {
    "kdxvk", "vkerror", "vulkan_utils", "features", "queue_family_manager",
    "VmaRaii", "vk_instance", "vk_device", "vk_swapchain", "vulkan_window",
    "vk_resources", "shader", "shader_registry", "state_kit", "gpu_cull",
    "vk_indirect_commands", "frame_session", "frame_capture", "cull_driver",
    "frame_draw_list", "render_graph", "render_graph_config", "diagnostics",
    "gpu_canary", "runtime_config", "camera_config", "scene_config",
    "image_codec", "profiler", "gpu_profiler", "present_timing",
}
# 主接口已拆成接口分片（main.cppm → main:contract_*）的模块：这些模块的分区按需
# import 具体分片，不再 `import 主接口;`（那会把整份分片闭包重新拉回来）。
# §1.2 规则对它们不强制 `import 主接口`（是否缺声明由编译器兜底）；其它模块照旧要求显式。
# 同时规则显式拦「分区 import 整份主接口」（见 _module_structure_checks）：
# 拆片后若有人把 `import main;` 写回来，闭包预算会立刻涨回全部 17 个分片。
SPLIT_INTERFACE_MODULES = {"main"}
# AGENTS.md 点名的假边：配置模块不依赖执行模块；ecs 不依赖截图落盘出口（出图由 RPC 请求触发，
# 不需要 import 它——这两条边一旦长出就是假边：调用方向是 RPC 层 import 它们，不是反过来）
FORBIDDEN_EDGES = {
    "camera_config": {"capture_sink"},
    "ecs": {"capture_sink"},
}

# ─── 重型第三方头 GMF 白名单（编译峰值内存护栏；规则 = rules_text.gmf_header_whitelist_checks，§23）
# 背景：glm/fmt/entt/nlohmann/spdlog 这类重型模板头若进各 .cppm 的 GMF，每份接口 PCM 都会
# 重复序列化整棵头 AST（实测 entt 单 TU 20MB+，fmt 6MB+），24 并发峰值内存随之爆炸。
# 做法 = 每个重型头只住一个**包装模块**的 GMF，其余模块 import 包装模块。
# 前缀 → 报错时建议的替代（spdlog 无独立包装模块，消费方 import kdxlogger）。
GMF_HEAVY_THIRD_PARTY_PREFIXES = {
    "glm/": "kdxglm",
    "fmt/": "kdxfmt",
    "entt/": "kdxentt",
    "nlohmann/": "kdxxjson",
    "spdlog/": "kdxlogger（spdlog 包装模块尚未拆；当前仅 kdxlogger 自身可 include）",
}
# 唯一允许在 GMF include 上述头的文件 → 允许的包前缀。逐文件精确匹配，**不是后缀通配**：
# 往 kdx/ 再丢一个包装文件仍会被点名（口径同 C_ABI_BRIDGE_HEADERS）。
# logger/kdxlogger.cppm 尚未拆 spdlog/fmt/json 包装模块，显式登记为唯一允许面（消费方 import kdxlogger）。
GMF_WRAPPER_ALLOWLIST = {
    "kdxstd/kdxglm.cppm": ("glm/",),
    "kdxstd/kdxfmt.cppm": ("fmt/",),
    "kdxstd/kdxentt.cppm": ("entt/",),
    "kdxstd/kdxxjson.cppm": ("nlohmann/",),
    "logger/kdxlogger.cppm": ("fmt/", "nlohmann/", "spdlog/"),
}
GMF_HEAVY_THIRD_PARTY_SCAN_DIRS = ("kdx", "tests", "tools", "plugins", "kdxstd", "logger")
GMF_HEAVY_THIRD_PARTY_DOC_ANCHOR = "docs/风格检查规则.md §23"

# ─── import 闭包预算（编译峰值内存护栏；规则 = rules_layers.import_closure_checks，§24）─────
# 模块接口里的 import 会进 PCM 的 import 表，importer 加载时把整个传递闭包拉进内存
# （实测：空壳 `import main;` ~636MB RSS，无 import 81MB）。口径 = 按**文件/分区**粒度
# （`module X:part` 是独立节点，相对导入 `import :part;` 解析到 `X:part`），不是只按
# 主模块 base 合并——`main:*` 43 个分区各自的闭包正是拆接口时要盯的量。
# 存量按文件记入基线棘轮（只准降不准升）；新文件给更小的默认预算；另有绝对上限。
IMPORT_CLOSURE_BASELINE_FILE = "tools/checks/import_closure_baseline.json"
IMPORT_CLOSURE_UPDATE_CMD = "python3 tools/checks/main.py --update-import-closure-baseline"
IMPORT_CLOSURE_BASELINE_COMMENT = (
    "import 闭包预算棘轮基线（§24：按 .cppm 文件记传递闭包模块数，含自身与外部叶模块）。"
    "只准降不准升：新增过大闭包或让现有单元闭包变大即 error；处置是按需 import 接口分片 / "
    "拆接口，不是来这里登记额度；确实清掉一批后用 "
    f"`{IMPORT_CLOSURE_UPDATE_CMD}` 收账。判据与盲区 → docs/风格检查规则.md §24。")
IMPORT_CLOSURE_MAX_MODULES = 210          # 当前最大 main_scene_world 203（留少量余量）
IMPORT_CLOSURE_NEW_UNIT_BUDGET = 60       # 不在基线里的新单元默认闭包预算

# ─── 构建格式与 PCM 体积预算（编译峰值内存护栏；规则 = rules_build.*，§25）───────────────
# Clang 的 `--precompile -o` 即使传 -fmodules-reduced-bmi 也产出 Full BMI（实测 PCM 放大
# ~10 倍）；CMake 必须保持单阶段 `-fmodule-output` 路径。build_flags_checks 核对 CMake 源与
# compile_commands；pcm_budget_checks 对 PCM 总量/单文件设绝对预算（覆盖 just build 稳定产出
# 的 kdx/kdxstd/logger 三个 CMakeFiles 树，避免 tests/tools 是否构建过导致读数漂移；不做逐文件
# 棘轮——任何代码改动都会改变 PCM 字节数）。
BUILD_CMAKE_SCAN_FILES = (
    "CMakeLists.txt", "kdx/CMakeLists.txt", "kdxstd/CMakeLists.txt",
    "logger/CMakeLists.txt", "tests/CMakeLists.txt", "tools/CMakeLists.txt",
    "plugins/audio/CMakeLists.txt", "plugins/rpc/CMakeLists.txt",
    "third_party/fsr/CMakeLists.txt",
)
BUILD_CMAKE_SCAN_GLOBS = ("cmake/*.cmake",)
BUILD_REDUCED_BMI_FLAG = "-fmodules-reduced-bmi"
BUILD_BANNED_MODULE_FLAGS = (
    "--precompile", "-fprecompile", "-fprecompile-module", "-fno-modules-reduced-bmi",
)
PCM_BUDGET_DIRS = ("kdx/CMakeFiles", "kdxstd/CMakeFiles", "logger/CMakeFiles")
PCM_SINGLE_MAX_BYTES = 64 * 1024 * 1024    # 当前最大 kdxvk.pcm ~57.9MB（wx 大头 ~46MB）
PCM_TOTAL_MAX_BYTES = 1280 * 1024 * 1024   # 当前 kdx+kdxstd+logger 合计 ~1072MiB

# 债-226：编辑器 ImGui 语义只许住 kdxeditor（game/editor），kdx/app 零 ImGui 依赖（include/类型/宏）。
APP_IMGUI_SCAN_DIR = "kdx/app"
APP_IMGUI_MSG = "kdx/app 不许 include/使用 ImGui——编辑器 UI 住 game/editor 的 editor::imgui 包装（kdxeditor），app 只接线"

# ─── 库分层闭合（批 12.2d；规则 = rules_layers.lib_layering_checks）──────────────
# 与 kdx/CMakeLists.txt 的七份清单**同源**：清单顺序即层级序（0 = 最底层）。
# 判据只有一条「import 边只能同层或向下」，它把「kdxbase 整层无设备依赖」间接包住
# ——设备依赖（kdxvk / VmaRaii / vulkan_utils）都住在 kdxgfx，低层 import 不到。
# 改名/加库时这里与 CMakeLists 必须同步；不同步的后果是规则**静默失效**，
# 故 rules_layers 在读不到清单时直接报 error 而不是返回空。
LIB_LAYER_LIST_VARS = (
    "KDX_BASE_MODULE_SOURCES",
    "KDX_GFX_MODULE_SOURCES",
    "KDX_SCENE_MODULE_SOURCES",
    "KDX_FRAME_MODULE_SOURCES",
    "KDX_GAME_MODULE_SOURCES",
    "KDX_EDITOR_MODULE_SOURCES",
    "KDX_APP_MODULE_SOURCES",
)
# kdxgame（游戏领域）在 kdxframe 之上，kdxeditor（编辑器生产/UI）在 kdxgame 之上，kdx(app) 在最上：
# game 只许 import 内核层/kdxbase；editor 可 import game + 内核；内核与 game 不得反向 import 上层。
# RENDER_CLOSURE_LAYERS 写死的下标 1(kdxgfx)/3(kdxframe) 不受影响（新层加在 kdxgame 之后）。
LIB_LAYER_ORDER = ("kdxbase", "kdxgfx", "kdxscene", "kdxframe", "kdxgame", "kdxeditor", "kdx")
# 阶段 4a：从七份层清单拆出的子系统共享目标清单（文件仍在 app zone，编译归属到独立目标
# kdxsub_contracts / kdxsub_playground）。显式登记层归属；不纳入这里 = parse_layer_of_file
# 只认七份旧清单，这两个清单里的模块会被静默跳过（分层/zone/闭包全部失明 = 假绿）。
LIB_LAYER_EXTRA_LIST_VARS = (
    ("KDX_SUB_CONTRACT_MODULE_SOURCES", 6),
    ("KDX_SUB_PLAYGROUND_MODULE_SOURCES", 6),
    # 阶段 4b：training 子系统共享库三份清单（文件仍住 base/frame/app 原 zone；层归属按目录）
    ("KDX_SUB_TRAINING_BASE_MODULE_SOURCES", 0),
    ("KDX_SUB_TRAINING_FRAME_MODULE_SOURCES", 3),
    ("KDX_SUB_TRAINING_APP_MODULE_SOURCES", 6),
    # 阶段 4c：图编译器两个独立共享库目标（文件仍住 scene zone；层归属 = kdxscene）
    ("KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES", 2),
    ("KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES", 2),
)

# ─── 图编译器边界（docs/引擎分层细化_规范.md §4.3 硬验收；规则 = rules_layers.graph_compiler_boundary_checks）──
# 已登记 .cppm 里哪些清单 = 编译器两个目标自己（不参与「非编译器不得 import 编译器实现」扫描面）。
GRAPH_COMPILER_OWN_LIST_VARS = (
    "KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES",
    "KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES",
)
# 执行层/非编译器 scene/frame/app/base/gfx/game/editor 禁止 import 的模块基名前缀：
# 编译器实现模块（含全部分区）只准经公共入口 graph_compiler / graph_compiler_plans /
# graph_compiler_recipe 消费；中性图契约 render_graph / render_graph_features / 运行期槽位
# render_graph_rt_slots / 纯值计划 render_graph_runtime_plan / render_graph_slot_compat 允许
# （§4.3 禁名单字面范围）。Stage 4 起无训练白名单：所有非编译器模块（含子系统库）一视同仁。
GRAPH_COMPILER_FORBIDDEN_PREFIXES = (
    "render_graph_feature_compiler",
    "lua_graph_plan",
    "lua_plan_provider",
    "render_graph_compiler",
)
GRAPH_COMPILER_BOUNDARY_DOC_ANCHOR = "docs/引擎分层细化_规范.md §4.3"

# ─── 层内 zone（docs/引擎分层细化_规范.md §2；规则 = rules_zones.py）──────────
# 与 LIB_LAYER_LIST_VARS 顺序对齐；每层一个有序 zone 表（低 tier → 高 tier），
# CMake set() 本体是唯一真相源。zone 路径第一段必须命中本层表；generated 是受控叶区例外。
LIB_LAYER_ZONE_VARS = (
    "KDX_BASE_ZONES",
    "KDX_GFX_ZONES",
    "KDX_SCENE_ZONES",
    "KDX_FRAME_ZONES",
    "KDX_GAME_ZONES",
    "KDX_EDITOR_ZONES",
    "KDX_APP_ZONES",
)
ZONE_BASELINE_FILE = "tools/checks/zone_baseline.json"
ZONE_FORBIDDEN_NAMES = frozenset({"misc", "other", "common"})
ZONE_BASELINE_COMMENT = (
    "阶段 0/1 的层内 zone 存量棘轮基线（同层 SCC + 跨 zone 越级边）：只允许下降，阶段 2 清零，"
    "不是长期豁免名单。SCC 按层记录已知组件成员；跨 zone 违例按稳定签名 "
    "layer|源文件名|源zone->目标zone|目标模块名 记录（忽略目录与行号，避免阶段 1 搬目录失配）。"
    "阶段 1 搬移某层进 zone 目录后该层才启用基线段对账；阶段 2 消除全部条目并收账。"
    "判据与读数 → docs/引擎分层细化_规范.md §2、tools/checks/rules_zones.py。")

# ─── 分层测试覆盖量具（债-15；工具 = coverage_layers.py）─────────────────────────
# **只出数不裁决** ⟹ 本工具没有阈值、没有"覆盖率下限"，唯一报 error 的条件是
# 「扫描面为空 / 清单解析不到 / 有文件读不进去」——数不出来 ≠ 数出来是 0（同
# rules_layers / rules_reflection 的失效必须出声）。口径定义（direct / offline）
# 的唯一真相源 = coverage_layers.py 模块 docstring，本文与 docs 都不抄。
COVERAGE_TEST_DIRS = ("tests",)   # 消费者扫描面：递归收 *.cppm 的目录（归属面复用七份清单）
COVERAGE_GPU_SUITE = "gpu"        # 设备级 doctest 套件名（`just test` 默认 --test-suite-exclude 它）

# ─── 模块优先（kdx/ 下 .h/.hpp/.hh 全禁，.cpp 仅单头库实现单元）─────────────────
# （tinygltf/VMA 是单头 C 库，实现宏只能放普通 .cpp——既有例外，勿删；
#  入口 = main.cppm 模块实现单元（module main;，main() 合法于实现单元），
#  2026-09-14 由 .cpp 转 .cppm 起纳入 stylecheck/doccheck 全规则管理）
ALLOWED_CPP = {"tinygltf_impl.cpp", "vam_impl.cpp", "basisu_bridge.cpp",
               "physics_jolt_bridge.cpp"}

# ─── C ABI 边界头（kdx/ 下唯一的 .h 例外）──────────────────────────────────────
# 为什么这是一条例外而不是一条违规：**basisu 是 C++17 库**（README 明说不支持新标准），
# 而引擎侧全是 C++23 + modules。把它的 include 塞进任何 .cppm 的 GMF，就会把整套 C++17 头
# 序列化进 BMI 并污染整条 import 链（含全部 tests/）。唯一不污染的做法是**跨标准边界用 C ABI**：
# 一个 C++17 静态库目标（kdx_basisu_bridge）+ 一份只含 <stdint.h>/<stddef.h> 的 C 头。
# 这与 GFSDK_Aftermath 那两个头是同一族（第三方 SDK 的 C ABI 边界，见 main_impl.cppm 的 include），
# 区别只是 Aftermath 在仓库外、本头必须在仓库内（它是我们自己写的）。
# 🔴 逐文件名精确匹配，**不是后缀通配**：往 kdx/ 再丢一个 .h 照样点名。加条目的唯一正当理由是
# "又出现一个第三方库，它的头或编译选项不能进任何 .cppm 的 GMF"，且必须同时说明为什么不能做成
# .cppm。现有两例：basisu（C++17 头）、Jolt（target 接口挂 -mavx2/-mfma/-pthread，与模块 PCM
# 配置冲突且会改整层浮点收缩 → kdx/physics_jolt_bridge.cpp 隔离）。
C_ABI_BRIDGE_HEADERS = {"basisu_bridge.h", "physics_jolt_bridge.h"}

# ─── GMF 的 STL 白名单（AGENTS.md"优先使用 kdxstd"）─────────────────────────────
# STL 头只许三个例外，其余一律走 import kdxstd（缺名补入 kdxstd.cppm）；第三方头不受此限
STL_HEADERS = {
    "algorithm", "any", "array", "atomic", "bit", "bitset", "charconv",
    "chrono", "compare", "complex", "concepts", "condition_variable",
    "coroutine", "deque", "exception", "execution", "expected",
    "filesystem", "forward_list", "fstream", "functional", "future",
    "generator", "iomanip", "ios", "iosfwd", "iostream", "istream", "latch",
    "limits", "list", "locale", "map", "memory", "mutex", "new", "numbers",
    "numeric", "optional", "ostream", "queue", "random", "ranges", "regex",
    "set", "semaphore", "source_location", "span", "sstream", "stack",
    "stdfloat", "stdexcept", "streambuf", "string", "string_view",
    "stride", "syncstream", "thread", "tuple", "type_traits", "typeindex",
    "typeinfo", "unordered_map", "unordered_set", "variant", "vector",
    "version",
    "cassert", "ccomplex", "cctype", "cerrno", "cfloat", "cfenv",
    "cinttypes", "climits", "clocale", "cmath", "csetjmp", "csignal",
    "cstdarg", "cstdbool", "cstddef", "cstdint", "cstdio", "cstdlib",
    "cstring", "ctgmath", "ctime", "cuchar", "cwchar", "cwctype",
}
STL_GMF_EXCEPTIONS = {"ranges", "filesystem", "chrono"}

# ─── 禁用旧式 Vulkan API（纯文本回归护栏，判定 = rules_text.forbidden_vulkan_checks）──
# 项目已全面转向现代 Vulkan：descriptor heap / shader object / dynamic rendering
# （AGENTS.md）。以下经典 API 不得再引入。名单刻意精确（标识符边界匹配见 rules_text.py）：
# - 绝不匹配裸 DescriptorSet——现代在用的 VkDescriptorSetAndBindingMappingEXT
#   含子串 DescriptorSet，只匹配下列精确串（VkDescriptorSetLayout 与
#   VkDescriptorSetAndBindingMappingEXT 不同串，安全）；
# - 不加 vk::DescriptorSet 单独串（会命中现代 mapping 别名）；
# - 不加宽泛串（如裸 VkPipeline——会命中 VkPhysicalDevice*Pipeline*Features 等
#   现代 feature 结构体）。
# - 以 '*' 结尾的 token = 前缀匹配（无右边界，rules_text.py 实现）：用于结构体族与
#   sync2 变体（vkCmdBindVertexBuffers2 等），**勿给现代机制加前缀串**——
#   vkCmdBindDescriptorBuffersEXT（descriptor buffer）是 descriptor 的当代用法，
#   绝不能被 "bindDescriptorBuffers*" 之类误伤。
FORBIDDEN_VULKAN_APIS = [
    # 经典描述符模型 → VK_EXT_descriptor_heap
    "VkDescriptorPool", "vk::DescriptorPool",
    "vkCreateDescriptorPool", "vkDestroyDescriptorPool", "vkResetDescriptorPool",
    "vkAllocateDescriptorSets", "vkFreeDescriptorSets", "allocateDescriptorSet",
    "vkUpdateDescriptorSets", "updateDescriptorSet",
    "vkCmdBindDescriptorSets", "bindDescriptorSets",
    "VkDescriptorSetLayout", "vk::DescriptorSetLayout", "vkCreateDescriptorSetLayout",
    "VkWriteDescriptorSet", "VkCopyDescriptorSet",
    # 管线对象 → VK_EXT_shader_object
    "vkCreateGraphicsPipelines", "vkCreateComputePipelines",
    "vkCmdBindPipeline", "bindPipeline",
    "vkCreatePipelineLayout", "vkDestroyPipelineLayout",
    "VkPipelineLayout", "vk::PipelineLayout",
    # 经典 push constants → vkCmdPushDataEXT
    "vkCmdPushConstants", "pushConstants(",
    # render pass → VK_KHR_dynamic_rendering
    "VkRenderPass", "vk::RenderPass", "vkCreateRenderPass",
    "vkCmdBeginRenderPass", "vkCmdEndRenderPass",
    # 经典输入装配（vertex/index 绑定与输入状态）→ mesh shader 路线
    # （2026-09-24 用户确认 mesh shader 兼容性兜底不再需要，此路径封死）
    "vkCmdBindVertexBuffers*", "bindVertexBuffers*",
    "vkCmdBindIndexBuffer*", "bindIndexBuffer*",
    "VkVertexInput*", "vk::VertexInput*",
    "VkPipelineVertexInputStateCreateInfo", "vk::PipelineVertexInputStateCreateInfo",
]
FORBIDDEN_VULKAN_MSG = ("旧式 Vulkan API，已被现代替代（descriptor heap / shader "
                        "object / dynamic rendering / mesh shader；见 AGENTS.md）")

# ─── 本名单的**技术边界**：ray tracing pipeline 没有现代替代（GT 刀 6-A 立）──────────
# 上面那段立论的前提是"现代替代存在"。这句话对 **RT pipeline 的绑定面**不成立，且不是
# "我们还没迁"，而是**规范里没有那条路**：
#  · `VK_EXT_shader_object` 没有 raygen / closesthit / miss 这三档 stage——shader object 路线
#    根本表达不了一条 RT 管线；
#  · `vkCmdTraceRaysKHR` 要求一条绑在 `VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR` 上的 `VkPipeline`，
#    而 `VkRayTracingPipelineCreateInfoKHR::layout` 是**必填**的 `VkPipelineLayout`；
#  · TLAS 进 RT 管线只有经典 `VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR`（载荷是**句柄数组**）
#    这一条已验证通路；descriptor heap + RT pipeline 的组合无文档、无先例（→ kdx/rt_gt.cppm
#    头注释"决策 1"记着为什么不押它）。
# ⟹ 名单照原样生效 = 宣布"本项目不做 RT"。所以这里**收窄名单的射程**，而不是给某个文件开豁免：
#
# 🔴 判据是**该文件自己创建 RT 管线**（剥注释后出现 `RayTracingPipelineCreateInfoKHR`），
#    不是文件名白名单。三条理由：
#    ① 文件名名单扩一格不需要任何技术事实变化，而这条判据扩一格必须真的有人建了 RT 管线；
#    ② 判据**自动收窄**：哪天 RT 管线从该文件移走（或整个模块删掉），豁免当场消失——不依赖
#       "后来人记得去名单里删一行"（那种名单一定会漂成一片无人认领的豁免）；
#    ③ 想拿它换经典 graphics/compute 管线的豁免，得往一个 graphics 管线文件里塞一行
#       `RayTracingPipelineCreateInfoKHR`——那是一件在 diff 里自己会站起来的事。
# 而且豁免**只覆盖 RT 结构上必需的那些 token**（下面 `RT_BOUND_TOKENS`）：render pass、
# 经典输入装配（vertex/index 绑定、VkVertexInput*）、以及 `vkCreateGraphicsPipelines` /
# `vkCreateComputePipelines` 本身**照旧全量禁止**——RT 与它们没有任何关系，建 RT 管线的文件
# 里出现它们一样红。
RT_PIPELINE_MARKER = "RayTracingPipelineCreateInfoKHR"
RT_BOUND_TOKENS = frozenset({
    # 描述符模型（RT 管线只能吃经典 set）
    "VkDescriptorPool", "vk::DescriptorPool",
    "vkCreateDescriptorPool", "vkDestroyDescriptorPool", "vkResetDescriptorPool",
    "vkAllocateDescriptorSets", "vkFreeDescriptorSets", "allocateDescriptorSet",
    "vkUpdateDescriptorSets", "updateDescriptorSet",
    "vkCmdBindDescriptorSets", "bindDescriptorSets",
    "VkDescriptorSetLayout", "vk::DescriptorSetLayout", "vkCreateDescriptorSetLayout",
    "VkWriteDescriptorSet", "VkCopyDescriptorSet",
    # 管线对象与绑定（RT 没有 shader object 形态）
    "vkCmdBindPipeline", "bindPipeline",
    "vkCreatePipelineLayout", "vkDestroyPipelineLayout",
    "VkPipelineLayout", "vk::PipelineLayout",
    # push constants（RT 管线的 push 只能经 pipeline layout + vkCmdPushConstants；
    # vkCmdPushDataEXT 是 shader object / descriptor heap 那条路的入口，与管线互斥）
    "vkCmdPushConstants", "pushConstants(",
})

# ─── 裸 Vulkan 资源生命周期 C API：只允许在 VAM 包装层（§19）───────────────────
# 与 FORBIDDEN_VULKAN_APIS 的分工：那条管**旧式管线模型**（descriptor pool/set、pipeline、
# render pass、vertex input），本条管**资源生命周期**（VkBuffer/VkDeviceMemory 的
# create/destroy/allocate/free/map/bind 与 VMA 的 create/destroy）。两份名单不重叠，
# 同一处调用只会被其中一条报（自检锚点会钉住这一点）。
#
# 🔴 豁免 = **精确文件名**，不是后缀通配，也不是"include 了 vk_mem_alloc.h"——后者在本仓
# 有 40+ 个文件（多数只为 usage 宏），拿它当判据等于没有判据。名单每扩一格必须在 diff 里
# 站得住：新文件真的持有 VmaAllocator 并对外提供 RAII 包装，不是"想少写几行 wrapper"。
# 🟢 反过来，**新增一个真正的 RAII 包装层时把它加进名单是正当操作，不是绕过门禁**——本条
# 拦的是"绕过 RAII 自己管资源"，不是"在别的文件里做 RAII"。最容易被误伤的形态是业务文件
# 里一个局部 ScopeBuffer（析构里 vkDestroyBuffer）：那恰恰做对了，此时处置是扩名单（并在
# commit 里说明它管什么资源、为什么不能住进 VmaBuffer.cppm），不是删规则或登记基线额度。
VAM_WRAPPER_FILES = frozenset({"kdx/gfx/vk/VmaBuffer.cppm", "kdx/vam_impl.cpp"})

# 只列**生命周期**函数：拿资源、释放资源、映射/绑定资源。不列 vmaFlushAllocation /
# vmaCalculateStatistics / vmaBuildStatsString 这类查询与刷新函数——它们命中 40+ 文件，
# 塞进来只会把基线撑大、把真正的"谁在裸管资源"信号淹掉（盲区写进 docs/风格检查规则.md §19）。
RAW_VULKAN_RESOURCE_APIS = (
    "vkCreateBuffer", "vkDestroyBuffer",
    "vkCreateImage", "vkDestroyImage",
    "vkAllocateMemory", "vkFreeMemory",
    "vkMapMemory", "vkUnmapMemory",
    "vkBindBufferMemory", "vkBindImageMemory",
    "vmaCreateBuffer", "vmaDestroyBuffer",
    "vmaCreateImage", "vmaDestroyImage",
    "vmaCreateAllocator", "vmaDestroyAllocator",
)
RAW_VULKAN_MSG = ("资源生命周期 C API 只允许在 VAM 包装层（VmaBuffer.cppm / vam_impl.cpp）调用"
                  "——其余位置走 RAII（VmaBuffer / VmaImage / vk::raii::*）")
RAW_VULKAN_BASELINE_FILE = "tools/checks/raw_vulkan_baseline.json"
RAW_VULKAN_UPDATE_CMD = "python3 tools/checks/main.py --update-raw-vulkan-baseline"
RAW_VULKAN_BASELINE_COMMENT = (
    "裸 Vulkan 资源生命周期 C API 的存量棘轮基线（§19：剥注释后、标识符边界匹配的命中条数，"
    "按文件记）。这些是存量，只准降不准升：新增一条 = 有人绕开 RAII 直接管 VkBuffer/VkDeviceMemory，"
    "代价是生命周期错误编译器一个字都不报。处置是把调用点改成 VmaBuffer / vk::raii::*，"
    f"清完一批后用 `{RAW_VULKAN_UPDATE_CMD}` 收账。"
    "豁免名单 VAM_WRAPPER_FILES 与判据参数 → tools/checks/config.py；提示 → skill kdx-vulkan。")

# C++ 头仅 Vulkan 包装层可 include（其余走 import kdxvk；vulkan.h/vulkan_core.h 仍允许）
VULKAN_HPP_INCLUDE_FILES = {"kdx/gfx/vk_api/kdxvk.cppm"}

# AGENTS.md 文档指针反查（rules_text.agents_doc_index_checks，§1.6）：
# ⚠ 原 `AGENTS_INDEX_EXEMPT_DIRS`（正查的索引豁免目录）已随正查一起退役（2026-10-15，
# 用户拍板「AGENTS.md 不需要索引」）——别把它改回来，它服务的那半边判据不存在了。
AGENTS_FILE = "AGENTS.md"

# AGENTS「其他文档」条目禁进度摘要（rules_text.agents_index_status_checks，§1.9）：
# 条目里写日期 / 批次 / 进度 = 同一状态开第二份副本 ⟹ 文档一推进就静默变错（实测抓到两条已漂，
# 方向是误导）。§1.6 只对账文件名 ⟹ 加条目有奖励、摘要过期零惩罚 = 单向棘轮，本条把「摘要会漂」
# 从节规变成机器判据。
# 只扫 bullet 行：`>` 引言块是**规则说明区**，那里写日期属于论证不属于状态（豁免靠形态不靠名单）。
AGENTS_DOC_INDEX_SECTION = "其他文档"
# 进度状态词：描述「这份文档/这条线走到哪了」的词。刻意不含「已删除/已回退/定案」这类
# 对**稳定事实**的描述（`docs/*_已删除.md` 那种写法不会误报）。
AGENTS_INDEX_STATUS_WORDS = ("已落地", "未开工", "挂起", "冻结", "未实施", "已结案",
                             "已反转", "已降级", "迁移完成", "立项开工", "不阻塞")

# 判据契约表出处指针（rules_text.judgments_pointer_checks，§1.8）：判据表把「这条判据钉在
# 哪个文件的哪段注释」抄成字符串打印在 imgqa check 里 ⟹ 拆文件/搬数据档后锚点会搬空（文件还在、
# 符号没了，§1.7 查不到）。glob 只圈判据表本体，不圈全部 imgqa 源码（那里的注释由 §1.7 与人工
# 评审管）。2026-11-12 起判据表本体是 **Lua 数据档**（`data/judgments.lua`），与旧 C++ 表
# 两种形态都要扫——只扫 `*.cpp` 会让数据档里的出处指针整片失去对账。
JUDGMENTS_TABLE_GLOBS = ("judgments_table*.cpp", "data/judgments*.lua")

# 文档指针有效性（rules_text.doc_pointer_checks，§1.7）：
# 扫描面 = 下列目录（按后缀白名单）+ 下列散文件；排除目录 = 生成物 / 依赖 / 日志 / 离线文献。
DOC_POINTER_DIRS = ("docs", "kdx", "tests", "tools", "cmake", "configs", "qa",
                    "third_party", "script_spike", ".opencode", "just")
DOC_POINTER_FILES = ("AGENTS.md", "Justfile")
DOC_POINTER_SUFFIXES = frozenset({
    ".md", ".py", ".cpp", ".cppm", ".h", ".hpp", ".slang", ".lua", ".cmake",
    ".txt", ".json", ".jsonl", ".toml", ".yaml", ".yml", ".just",
})
# tools/checks/ 不参与：规则自身与本文档必然写出被禁名（写了才拦得住别人）。
# qa/log/ 是历史调用台账（追加式日志，指针当时为真、不回改）。
# docs/参考资料/ 是离线文献索引；third_party/ 是第三方依赖（含 git submodule 自带的
# 文档），它们不是本仓维护面，指针失效不该由本仓的检查器判红。
# docs/archive/ 已于 2026-11-22 整体删除（内容只在 git 历史里）；排除项保留，防止从 git
# 恢复的旧目录被当成现行文档重新扫（归档指针按 `git:docs/archive/…` 引用）。
DOC_POINTER_EXCLUDE_DIRS = ("tools/checks/", ".opencode/node_modules/", "qa/log/",
                            "docs/参考资料/", "docs/archive/", "third_party/")
# 路径形如 `<root>/…` 的引用（rules_text 用它拼正则）——只认仓库根起的项目目录
DOC_POINTER_REF_ROOTS = ("docs", "tools", "tests", "kdx", "qa", "cmake", "configs",
                         "third_party", "script_spike", ".opencode", "just")
# ─── 反引号内的项目路径 / 命令名（rules_text.doc_pointer_checks 判定 ③④，债-111）────
# 判据形态与**排除形态**的理由 → docs/风格检查规则.md §1.7（本文只放参数，不抄判据）。
# 斜杠路径允许的首段 = 指针可能指向的仓库顶层目录。刻意**不含** build/ 与 vcpkg 安装树：
# 构建产物随机器与构建状态变化，拿它判存在性 = 造一条"换台机器就红"的假判据。
DOC_POINTER_PATH_ROOTS = DOC_POINTER_REF_ROOTS + ("kdxstd", "logger", "assets")
# 斜杠路径的"无扩展名文件指针"补全表：`tests/test_scene_config` 指的就是
# tests/test_scene_config.cppm，只按字面判存在性会误报。
DOC_POINTER_PATH_EXTS = (".cppm", ".cpp", ".h", ".hpp", ".md", ".py", ".lua",
                         ".slang", ".cmake", ".json", ".txt", ".toml", ".yaml", ".yml")
# 裸名（不含 `/`）判据只认**项目自有扩展名**。`.h` / `.hpp` / `.cpp` / `.glsl` / `.json`
# 的裸名在本仓大量指上游与 SDK 文件（`ShadowMap.cpp` = Filament、`vulkan_core.h` = SDK、
# `callbacks_glsl.h` = FSR vendor、`accumulate.h` 同理），磁盘上本来就没有 ⟹ 判它们悬空
# 是纯误报（实测 100+ 条，且没有"上游文件白名单"这种不漂的真相源可写）。
DOC_POINTER_BARE_EXTS = frozenset({".cppm", ".slang", ".md", ".lua", ".cmake", ".py"})
# 判定 ③④ 的**反例豁免文件**：规则全景文档必须把被禁形态原样写出来才讲得清（`docs/风格检查规则.md`
# §1.7 要举 `tools/meshlet_gen/` 这类编造名字当例子）。同 `tools/checks/` 整目录排除的理由，
# 但只免 ③④——①②（.md 悬空 / 退役名）在该文件里照管，它同样写满真文档指针。
DOC_POINTER_EXAMPLE_FILES = ("docs/风格检查规则.md",)
# 命令名判据（判定 ④）的真相源本体——**别在文档或代码里抄配方/子命令名单**（抄名单反模式）。
# Justfile 按域拆成 `just/*.just` 后（2026-12-07 治理），真相源是根文件 + 各域文件的并集；
# 只指单文件会把搬走的配方报成「没有这一条」= 规则说谎（同 imgqa 注册表拆文件的先例）。
DOC_POINTER_JUSTFILE = ("Justfile", "just/*.just")
# imgqa 注册表**拆过文件**（cli_table.cpp + cli_table_diffblock.cpp + cli_table_diffstruct.cpp），
# 故真相源是 glob 不是单文件：实测只指单文件会漏掉 diffstruct / diffblock 两条真子命令，
# 被规则报成"注册表里没有这一条" = 规则说谎比漏报更贵。
DOC_POINTER_IMGQA_CLI_TABLE = "tools/imgqa/cli_table*.cpp"
# 存量棘轮基线（机制先例 = tool_baseline.py / byte_offset_baseline.json；只准降不准升）
DOC_POINTER_BASELINE_FILE = "tools/checks/doc_pointer_baseline.json"
# 判定 ③ 的「目录搬迁口径」棘轮段（同一基线文件里的 `moved`）：指针写的是**搬家前**的目录，
# 基名在同一个根下唯一命中所以导航得到，但字面路径已经不存在。存在性判据**刻意容忍**搬迁
# （2026-11-12 分层搬迁时用户拍板"不改文档"，351 处指针一次性放行），容忍的代价 = 读的人
# 看不出这条指针旧了、搬第二次就成悬空。故单独计数、只准降：新写一条旧口径即红。
DOC_POINTER_MOVED_KEY = "moved"
# 判定 ⑥ 的「/tmp 口径」棘轮段（同一基线文件里的 `tmp`，债-176）：反引号里写成
# `/tmp/...` 的机器本地路径。`/tmp` 是临时盘（重启即蒸发），而文档习惯把它当读数出处 /
# 变异工装 / 原始日志的证据指针 ⟹ 下一个会话按它复核时一条都读不到，最坏是唯一物证消失
# （devcoredump blob、一次性判据脚本）。存量只准降：新增一条即红。
# 证据产物的持久盘约定（「给出路」的那一半，规则文案也指向它）：
#   · 小文本 / 读数表 → **进仓库**（就地写进任务文档或台账）；
#   · 大产物 / 图片 / 日志 → `~/program/kdx-artifacts/<日期>_<主题>/`，文档里写**相对主题名**
#     而不是绝对路径（绝对路径绑的是这台机器）。
DOC_POINTER_TMP_KEY = "tmp"
# 判定 ⑦ 的「文档小节号」棘轮段（同一基线文件里的 `sections`）：指针形如
# `docs/x.md §3.2`，目标文档存在、但 §3.2 那一节已经不在里面。压缩/重排文档（2026-12 的
# 那批清理就是）会改小节号，而§1.7 的 ①③ 只判**路径**存在性 ⟹「指针不悬空但翻空」——
# 读的人按 §3.2 找不到东西，误以为是自己没找到。判据 = 目标 .md 的编号标题集合
# （`## 3. / ### 3.2 / ## 十四、` 都认）里必须有这个号；`git:` 前缀 = 指旧版本，跳过；
# `§576 行` 是行号惯用法（本仓真实存在），跳过。存量只准降。
DOC_POINTER_SECTION_KEY = "sections"
DOC_POINTER_UPDATE_CMD = "python3 tools/checks/main.py --update-doc-pointer-baseline"
DOC_POINTER_BASELINE_COMMENT = (
    "反引号指针棘轮基线（§1.7 判定 ③④：反引号里写成项目路径 / `just 配方` / `imgqa 子命令`"
    "却磁盘上不存在或不在真相源里的条数，按文件记）。这些是**存量**——历史台账里写过的已删工具、"
    "上游文件、计划中未落地的文件名；只准降不准升：新增一条 = 有人凭记忆写了不存在的指针，"
    f"处置是改指针，不是来这里登记额度。确实清掉一批后用 `{DOC_POINTER_UPDATE_CMD}` 收账。"
    f"`{DOC_POINTER_MOVED_KEY}` 段 = 判定 ⑤「目录搬迁口径」（指针写的是搬家前的目录、基名唯一命中），"
    "同样只准降——它单独计数的理由见 config 里 DOC_POINTER_MOVED_KEY 的注释。"
    f"`{DOC_POINTER_TMP_KEY}` 段 = 判定 ⑥「/tmp 口径」，`{DOC_POINTER_SECTION_KEY}` 段 = 判定 ⑦"
    "「文档小节号」（`docs/x.md §N` 指向不存在的编号标题，压缩/重排文档后最容易漂）——同为零存量，"
    "只准降。判据与排除形态 → docs/风格检查规则.md §1.7。")

# ─── markdown 表格列数护栏（md_table_checks，债-174）────────────────────────────
# 扫描面 = doc_pointer_files() 里的 .md（同一套目录/排除面；规则与存量处置 → 模块 docstring）。
# 存量棘轮基线（机制先例 = jargon_baseline.json）：按文件记坏行数，只准降不准升。
MD_TABLE_BASELINE_FILE = "tools/checks/md_table_baseline.json"
MD_TABLE_UPDATE_CMD = "python3 tools/checks/main.py --update-md-table-baseline"
# 规则全景文档必须原样写出被禁形态才讲得清判据（同 DOC_POINTER_EXAMPLE_FILES 的理由）：
# 演示「坏表长什么样」的示例会被规则当成真坏行，故整份豁免（其余 .md 照管）。
MD_TABLE_EXAMPLE_FILES = ("docs/风格检查规则.md",)
MD_TABLE_BASELINE_COMMENT = (
    "markdown 表格列数棘轮基线（债-174：坏表行按文件记）。这些是**存量**——历史文档里"
    "代码跨度裸竖线 / 表头被绝对值记号撑开 / 裸换行拆行留下的坏行；只准降不准升："
    "新增一条 = 新写的表列数不一致，处置是修表，不是来这里登记额度。"
    f"确实清掉一批后用 `{MD_TABLE_UPDATE_CMD}` 收账。判据三条口径 → tools/checks/md_table_checks.py 的 docstring。")

# 退役文档：文件名（含后缀）→ 退役理由 + 现在的归宿。名字**再次出现**即 error——
# 删一份文档只有在全仓指针清零后才成立，而"从 git 里捞回来重建一份"是最容易复发的形态。
# 归档目录已于 2026-11-22 整体删除（内容留 git）；引用形态 = `git:docs/archive/<文件>.md`，
# 带 `git:` 前缀的路径不做存在性检查（见 rules_text.doc_pointer_checks 判定 1）。
RETIRED_DOC_NAMES = {
    "调试历史.md": "全局调试时间线已于 2026-10-08 删除（原文 "
                   "`git log --all --first-parent -- <该文件>`）；教训就近写**当前任务文档**"
                   "（可改写：被实测推翻的旧教训直接删，只留正确做法），能落成测试/护栏的必须落成；"
                   "引用历史条目写 `git:调试历史 <日期>`",
    "Lua渲染图_提议.md": "2026-12-31 随阶段 3A 文档退场定稿删除（原文 `git:docs/Lua渲染图_提议`）；"
                         "现行操作姿势/对象 builder → skill `kdx-render-feature` §0.1/§1.6；"
                         "shader 单一真相源与四层边界 → 同 skill §1.6；"
                         "开放项（内置图 source、错误行号、热重载）→ `docs/还债总账.md` 债-240/241；",
    "Lua渲染管线_水面试点.md": "2026-12-31 随阶段 3A 文档退场定稿删除（原文 "
                               "`git:docs/Lua渲染管线_水面试点`）；水面 v0 现行实现/参数/编辑器 → "
                               "代码（`kdx/data/plans/water_plan.lua`、water 着色器契约、"
                               "`kdx/frame/debug/param_pages_impl.cppm`）与 skill `kdx-render-feature`；",
    "渲染图重构_长程计划.md": "2026-12-31 随阶段 3A 文档退场定稿删除（原文 "
                             "`git:docs/渲染图重构_长程计划`）；图不变量 → skill `kdx-render-feature` §0.4；"
                             "开放项（loadOp/storeOp 不对称、P4b 别名暂停）→ `docs/还债总账.md` 债-238/239；",
}

# ─── 已退役配置键的「可执行配方」对账（rules_text.retired_config_key_checks，§1.10）─────
# 被禁 token **只在这里列一处**（规则本体与 docs 都不抄名单）。动机：截图通路收敛删掉了
# `llm_debug` / `llm_shot.*` / `diagnostics.dump_gbuf`（统一到 RPC `/shot`），而 §1.7 只查
# **路径存在性**、不认识符号名 ⟹ 文档里抄了就能跑的旧配方（`docs/mdi_plan.md` 的 bash 配方、
# `docs/phase15_plan.md` 的表格）在全仓零警告下留着。它今天会被 `patch_lua` 的「键命中 0 次」
# 拦下（响声会响），但抄它的人已经拿到一条错配方。
RETIRED_CONFIG_KEYS = ("llm_debug", "llm_shot", "dump_gbuf")
# 判定 ② 的「行首就是命令」前缀（围栏外）。刻意不含 `kdx` / `cat` / `grep` 这类首词——它们
# 大量出现在散文与实测记录里（「cat configs/runtime.lua 里还有 llm_shot×3」），加进来就是误报面。
RETIRED_KEY_CMD_PREFIXES = ("just", "python", "python3", "./", "build/", "cmake")
# 判定 ③ 的「正在解释这次删除」豁免词：同一行含任一即放过。收账文字**必须能原样写出被删的键**
# （「`--set diagnostics:dump_gbuf=N` 那枚兼容别名一并删成 `--gbuf N`」），否则这条规则会惩罚
# 唯一正确的行为：把旧键写进删除记录。
RETIRED_KEY_EXPLAIN_WORDS = ("删", "已删", "别名", "退役", "收敛", "历史")
# 判定 ④ 的两个条件（代码文件注释行）：行首注释符 + 行内出现「可执行」线索之一
RETIRED_KEY_COMMENT_PREFIXES = ("//", "#", "--")
RETIRED_KEY_EXEC_HINTS = ("--set", "just ")
# 扫描面 = `fs.doc_pointer_files()`（含 docs 与代码注释，已排除 tools/checks/ 自身）再减下列：
# - `docs/archive/` = **已整体删除的历史记录**（2026-11-22，内容留 git）。排除项保留，防止
#   从 git 恢复的旧目录被当成现行配方扫描。那里的配方是
#   「当时为真」的实测凭据，回改等于篡改记录（同 §1.7 排除 `qa/log/` 的理由：追加式台账不回改）；
#   本规则只作用于**会被复制粘贴的现行配方**——两条动机（`mdi_plan` / `phase15_plan`）都是现行文档。
#   实测（本机，落地当天）：不排除时命中 3 条，全部在 archive 的两个 ``` 块内（两条 cpp 设计草图
#   注释 + 一条 bash 里的 `cat … # … llm_shot×3` 尾注），无一是今天能跑的配方。
RETIRED_KEY_EXCLUDE_DIRS = ("docs/archive/",)
# 规则全景文档必须原样写出被禁形态才讲得清判据（同 `DOC_POINTER_EXAMPLE_FILES` 的理由）
RETIRED_KEY_EXAMPLE_FILES = ("docs/风格检查规则.md",)

# 现代 C++ 零违规回归护栏：(正则, 提示)——剥注释后按行匹配（rules_text.modern_cpp_checks）
MODERN_BANNED = [
    (r"\bgoto\b", "禁 goto——用结构化控制流"),
    (r"\bfriend\b", "禁 friend——用成员/访问器表达关系"),
    (r"\bdynamic_cast\b", "禁 dynamic_cast——项目无 RTTI/继承分层风格"),
    (r"\bconst_cast\b", "禁 const_cast——修正 const 正确性"),
    (r"\btypeid\s*\(", "禁 typeid——项目无 RTTI"),
    (r"\btypedef\b", "用 using 别名，不用 typedef"),
    (r"(?<!VK_)\bNULL\b", "用 nullptr，不用 NULL（VK_NULL_HANDLE 不受限）"),
    (r"\benum\s+(?!class)\w+", "用 enum class，不用裸 enum"),
    (r"\bmalloc\s*\(", "禁 malloc——走 RAII / VmaBuffer"),
    (r"(?<![\w.>])\bfree\s*\(", "禁 free——走 RAII / VmaBuffer"),
    (r"\bprintf\s*\(|\bputs\s*\(", "走 kdxlogger，不用 printf/puts"),
    (r"\bstd::cout\b", "走 kdxlogger，不用 std::cout"),
]

# new/delete 表达式豁免（= delete 特殊成员删除不命中；名单 = 分配器/C API 包装）
# wx 控件/定时器由父控件或 wxApp 接管生命周期（框架所有权语义，不是 RAII 漏网）；
# 逐个包 unique_ptr 反而会双重释放。同一理由适用于 wxApp::SetInstance。
NEW_DELETE_EXEMPT = {"kdx/gfx/vk/VmaBuffer.cppm", "kdx/app/shell/main_wx.cppm"}

# using namespace 豁免（仅入口模块合法；见 AGENTS.md 入口约定）
USING_NAMESPACE_EXEMPT = {"kdx/app/runtime/main_impl.cppm"}

# export namespace 豁免（kdxvk 的 vk re-export 字典；且 kdxvk 在 EXCLUDE_FILES）
EXPORT_NAMESPACE_EXEMPT = {"kdx/gfx/vk_api/kdxvk.cppm"}

# ─── 反射三方对账（债-12；规则 = rules_reflection.reflection_contract_checks）────
# 对账面、与 reflection_check SHA1 护栏的分工、不覆盖面 → **rules_reflection.py 模块
# docstring**（本文档不抄判据，抄一次漂一次）。本节只放参数。

# 管线配对清单的**唯一真相源**：`cmake/KdxReflection.cmake` 里的
# `kdx_reflect_slang(<slang> <schema> <module>)` 调用（条数与构成以该文件为准，这里不抄数字
# ——曾写死「六条」而管线早长到十几条，抄一次漂一次）。刻意不在本文件抄「哪条管线配哪个
# schema」——抄名单反模式（AGENTS 明文），改名即静默漏检。
REFLECTION_PIPELINE_CMAKE = "cmake/KdxReflection.cmake"

# scalar block layout 的字段字节表（**slang 侧类型名**为键）。口径与
# tools/schema_loader.cppm::vertexAttrSize 一致：vec3 = 12B、零 padding。
# ⚠ 这是同一口径的第二份拼写（Python 读不了 C++ 常量）。它**漂了会吵**：面 4 手算的偏移
#   会同时与 schema 声明和 generated 常量两侧对不上 ⟹ 现状 0 条立刻变红。
REFLECTION_SCALAR_TYPE_SIZE = {
    "float": 4, "int": 4, "uint": 4,
    "float2": 8, "int2": 8, "uint2": 8,
    "float3": 12, "int3": 12, "uint3": 12,
    "float4": 16, "int4": 16, "uint4": 16,
    # 契约 enum（材质类别收敛刀 A）：默认 tag = int = 4B，scalar layout 同 int。
    "MaterialClass": 4,
}

# schema 侧类型名 → 生成物里的 C++ 类型（与 schema_loader.cppm::vertexAttrCppType 同口径）。
# 数组形态 "T[N]" 由规则递归映射成 std::array<T', N>；嵌套契约 struct 名原样透传。
REFLECTION_SCHEMA_TO_CPP_TYPE = {
    "float": "float",
    "vec2": "glm::vec2", "vec3": "glm::vec3", "vec4": "glm::vec4",
    "ivec2": "glm::ivec2", "ivec3": "glm::ivec3", "ivec4": "glm::ivec4",
    "int": "int32_t", "uint": "uint32_t",
    # 契约 enum（材质类别收敛刀 A）：生成物里是 enum class，名字原样透传。
    "MaterialClass": "MaterialClass",
}

# descriptorSlots 的 shape → 可接受的 .slang 声明类型（面 6）。
# byteAddressBuffer 放行 RW 变体：schema 用 shape 描述「怎么被读」，读写同类型族。
REFLECTION_SHAPE_TO_SLANG_TYPES = {
    "byteAddressBuffer": ("ByteAddressBuffer", "RWByteAddressBuffer"),
    "texture2D": ("Texture2D",),
    "samplerState": ("SamplerState",),
    "constantBuffer": ("ConstantBuffer",),
    "storageBuffer": ("StructuredBuffer", "RWStructuredBuffer"),
}

# 面 3（schema 常量 ↔ .slang 字面量）的豁免 schema。
# meshlet_cull_schema.lua 的 constants 已由 rules_text.meshlet_spec_checks 覆盖，且它还多
# 两条**关系**对账（3×kTaskTris ≤ kMeshletMaxOutputVertices、numthreads ≤ 设备下限）。
# 同一处漂移报两遍只会训练人忽略警告 ⟹ 本面对它整份让位，不是漏了它。
REFLECTION_CONSTANTS_SHADER_EXEMPT = ("kdx/shaders/meshlet_cull_schema.lua",)

# ─── 数学视图 mathOps 清单对账（阶段 1 第 5 小步，docs/数学视图_规范.md；规则 =
# rules_math_view.math_ops_manifest_checks，判据全景 → docs/风格检查规则.md §28）─────
# 两侧唯一来源：schema = 提取清单 + 交叉校验期望值（`just reflect` 的 mathops 子命令吃它），
# JSON = 入库生成物（SHA1 护栏只哈希输入、看不见产物被手改 ⟹ 逐字段对账由本规则做）。
MATH_OPS_SCHEMA = "kdx/shaders/math_ops_schema.lua"
MATH_OPS_JSON = "kdx/generated/math_ops.json"

# ─── 固定梯度表 manifest（docs/FSR纳入自身_规范.md §3.4；规则 =
# rules_math_view.upscale_grad_manifest_checks，判据全景 → docs/风格检查规则.md §29）──
# 单一真相源 = kdx/upscale_grad_manifest.lua（role schema shader；`just reflect` 的 render --lua
# 吃它渲染生成视图 md，同时把 shader 锚点输入进 SHA1 护栏）。规范文档 §3.4 只保留口径与指针，
# 不得再手抄表格；生成 md 被手改 / manifest 锚漂 / 文档回抄表都由本规则抓。
UPSCALE_GRAD_MANIFEST = "kdx/upscale_grad_manifest.lua"
UPSCALE_GRAD_MANIFEST_MD = "kdx/generated/upscale_grad_manifest.md"
UPSCALE_GRAD_TEMPLATE = "tools/templates/upscale_grad_manifest_md.inja"
FSR_SPEC_MD = "docs/FSR纳入自身_规范.md"

# ─── MathRecipe 目录对账（阶段 3 P3 + 阶段 4 P4-A，docs/数学视图_规范.md；规则 =
# rules_math_view.math_recipe_checks，判据全景 → docs/风格检查规则.md §30）─────────────
# recipe 表数据（含 BoundaryOpSpec 注册表）住训练自持三份数据文件（Stage 4 债-242 迁出
# 图编译器）的 `@recipe-data` 标记区（rcas = rcas 参考臂 + loss/reduction 声明；mask =
# pass5/6 遮罩 seed 链；accum = pass7 双伴随）；对账面 = math_ops.json /
# upscale_grad_manifest.lua / 视图目录（内建 impl + 训练 view 表）/ 契约常量文件（含
# math_recipe.cppm 的角色占位名）/ 参数注册表实现分区。三份文件的常量表并成一个数据面
# （数组名全局唯一、可跨文件引用）。
MATH_RECIPE_CATALOGS = ("kdx/app/subsystems/training/training_recipe_catalog_rcas.cppm",
                        "kdx/app/subsystems/training/training_recipe_catalog_mask.cppm",
                        "kdx/app/subsystems/training/training_recipe_catalog_accum.cppm")
MATH_RECIPE_VIEW_CATALOGS = ("kdx/scene/math/math_view_catalog_impl.cppm",
                              "kdx/app/subsystems/training/training_view_catalog.cppm")
MATH_RECIPE_CONSTANT_FILES = ("kdx/scene/render_graph/render_graph_contracts.cppm",
                              "kdx/base/core/pass_vocabulary.cppm",
                              # 训练 pass state 常量与数组来源（Stage 3 债-242 从 pass_vocabulary 迁出）。
                              "kdx/base/upscale_training/training_pass_states.cppm",
                              # 训练附件/pass 名常量来源（Stage 5 债-242 从 contracts 迁出训练自持）。
                              "kdx/frame/upscale/training_graph_attachments.cppm",
                              "kdx/base/core/gbuffer_contract.cppm",
                              "kdx/base/core/math_view.cppm",
                              "kdx/base/core/math_recipe.cppm")
UPSCALE_PARAM_REGISTRY_IMPL = "kdx/base/upscale_training/upscale_param_registry_impl.cppm"
# Stage 3（债-242）：反向完备性声明表从 :impl 拆到独立实现分区（训练 state 依赖不污染 :impl 闭包）；
# 参数名扫描仍读 :impl，反向表对账读本分区，两条口径拼成同一份 param_registry_text。
UPSCALE_PARAM_REGISTRY_BACKWARD = "kdx/base/upscale_training/upscale_param_registry_backward.cppm"
# P4-B1：反射执行元数据（compute-push 同源 JSON）+ compute binding 接口表 + push 规范上下文
# （与上采样帧常量契约）。
MATH_RECIPE_EXEC_METADATA_JSON = "kdx/generated/compute_exec_metadata.json"
MATH_RECIPE_COMPUTE_BINDINGS_CPPM = "kdx/generated/compute_bindings_generated.cppm"
# Stage 6（债-242）：训练自持 compute 反射表（disjoint 名单，经训练扩展登记进编译器注册表；
# 配方对账读基础+训练两份并合并 shader 字典）。
MATH_RECIPE_TRAINING_EXEC_METADATA_JSON = "kdx/generated/training_compute_exec_metadata.json"
MATH_RECIPE_TRAINING_COMPUTE_BINDINGS_CPPM = "kdx/generated/training_compute_bindings_generated.cppm"
UPSCALE_PUSH_CONTEXT_CPPM = "kdx/base/upscale_training/upscale_push_context.cppm"
UPSCALE_TYPES_CPPM = "kdx/base/upscale_training/upscale_types.cppm"

# ─── ECS 规范护栏（债-14；规则 = rules_ecs.ecs_*_checks，判据全景 → docs/风格检查规则.md §9）──
# 五条规范里静态可判的片段与**不可判**的裁决全部写在 rules_ecs.py 模块 docstring
# （规范 1 与 3 的 config 腿、5 的「下标 vs ID」区分静态判不了——别在这里加规则凑数）。

# 组件定义位 = **契约模块集合**（叶子值类型层）。R-EC1 的扫描面 = 这些文件的 export struct；
# R-EC2 把「被当组件用的类型」钉回这些文件，否则纯度检查对新组件静默漏检。
# 🔴 集合里每个文件都必须**至少解析出一个 export struct**，读不到/解析空的模块一律 error 出声
# （扫描面缩水 = 假绿）。加一格的唯一正当理由 = 那里确实住了组件：
#  · scene_context.cppm = 渲染场景契约（Transform / MeshRef / Bounds / …）
#  · physics_types.cppm = 刚体组件 RigidBody（2026-11-20 物理模块化第 1 段搬过去；它零 entt
#    依赖，而 scene_context 不该再 import 物理 —— 不把它加进扫描面，R-EC1 就对 RigidBody 失明）
ECS_COMPONENT_MODULES = ("kdx/base/model/scene_context.cppm", "kdx/base/physics/physics_types.cppm",
                         "kdx/base/physics/physics_scene_types.cppm")

# 规范 2 括号里的拍板：显式 system 列表，不用 entt::scheduler（process 调度器执行顺序
# 无保证，ecs_compliance_review 处置记录 2026-08-24）。名单为空 = 规则被掏空 ⟹ error。
ECS_BANNED_TOKENS = ("entt::scheduler", "entt::basic_scheduler", "entt::scheduling")

# R-EC4（namespace 作用域可变全局）的存量棘轮基线（机制先例 = doc_pointer §1.7；只准降不准升）。
# 存量 = profiler 的帧累加器（匿名 namespace，非场景状态）。新增一条的处置是改代码
# （进 context/参数/成员），不是登记额度。
ECS_GLOBAL_BASELINE_FILE = "tools/checks/ecs_global_baseline.json"

ECS_GLOBAL_UPDATE_CMD = "python3 tools/checks/main.py --update-ecs-global-baseline"
ECS_GLOBAL_BASELINE_COMMENT = (
    "ECS 全局可变状态棘轮基线（§9 R-EC4：kdx/*.cppm 列 0 的 namespace 作用域可变变量条数，"
    "按文件记）。存量 = profiler 帧累加器（非场景状态）。只准降不准升：新增一条 = 有人"
    "在拿全局变量携带状态，处置是搬进 registry context/函数参数/类成员，不是来这里登记额度。"
    f"确实清掉一批后用 `{ECS_GLOBAL_UPDATE_CMD}` 收账。判据与盲区 → docs/风格检查规则.md §9。")

# ─── RPC 能力单源对账（债-125 的账在此收；规则 = rules_rpc.rpc_schema_checks，§10）──
# 唯一真相源 = kdx/rpc_schema.lua，两份生成物同一次 just reflect 产出（.cppm 给 C++、
# .json 给非 C++ 客户端）。构建期的 SHA1 守卫只哈希**输入**，产物被手改 / 只重生成一份它
# 看不见 ⟹ 面 1 三方逐条对账；面 2 拦"绕过 schema 在代码里写路由/字段事实"；面 3 拦
# "生成物里的字段常量没人读"（= schema 静默变装饰）。判据与盲区 → rules_rpc.py 模块
# docstring 与 docs/风格检查规则.md §10（本文件不抄判据）。
RPC_SCHEMA_FILE = "kdx/rpc_schema.lua"
RPC_SCHEMA_CPPM = "kdx/generated/rpc_schema_generated.cppm"
RPC_SCHEMA_JSON = "kdx/generated/rpc_schema.json"
# 批 3：人工可读协议参考（第三条 render、同一份输入；模板 tools/templates/rpc_schema_md.inja）。
RPC_SCHEMA_MD = "kdx/generated/rpc_schema.md"
# 响应字段 kind 词表（批 3）。这是**文档口径**的词表，不是运行期校验的档位（请求侧的
# RpcFieldKind 才是那份）——两边刻意不共用：响应没有运行期判据本体，词表只保证 md 参考
# 里的类型写法统一。加一档必须同时给 rpc_schema_md.inja 的渲染口径，别只扩这里。
RPC_RESPONSE_KINDS = ("boolean", "uint32", "number", "string", "vec3",
                      "string[]", "object", "object[]", "json")
# 消费文件必须真的 import 生成模块：找不到这一行 = 分发/注册不再查表 = 这条面已经瞎了，
# 而"零警告"会被读成"单源还在"（失效必须出声）。改名/搬文件同理。
# 批 2 起含 debug_rpc_shape（形状校验 = 生成表的新消费点）。
RPC_SCHEMA_CONSUMER_FILES = ("kdx/frame/debug/debug_rpc_exec_impl.cppm",
                             "kdx/base/debug/debug_rpc_payload.cppm", "kdx/base/debug/debug_rpc_shape.cppm",
                             "kdx/base/debug/debug_rpc_burst.cppm")
# 判据 = **语句形态**（行首 import），不是"文件里出现过这串字"：实测把 import 注释掉
# （`// import rpc_schema_generated;`）时子串仍在 ⟹ 规则全绿，而消费点已经没了（注入 5e 抓到）。
RPC_SCHEMA_IMPORT_MODULE = "rpc_schema_generated"
# 面 2/3 的扫描面 = 引擎模块树，生成物目录除外（生成物里当然写着路径字面量）。
# 🔴 复用样式规则的"生成物不参与源码规则"那一条口径，不再抄一份"什么算生成物"。
RPC_SCHEMA_SCAN_DIRS = ("kdx",)
RPC_SCHEMA_SCAN_EXCLUDE_DIRS = EXCLUDE_SUBDIRS
RPC_SCHEMA_SCAN_SUFFIXES = (".cppm",)
# ── 面 7（能力观测批 4）：`/decorate` 的 refusedAt 词表三方对账 + 特征表吃生成常量 ──
# 词表的运行期唯一来源 = debug_rpc_decorate.cppm 的 kRefusedXxx 档常量；文档口径 = schema
# refusedAt note 里的「固定词表：a | b | c」一句；kRefusedVocabulary 数组是运行期消费的那份。
# 三方任一处加档而其余没跟上 = 本面红；「加一档没有生产者」由单测的词表覆盖用例红兜
# （tests/test_debug_rpc_decorate.cppm），两侧合起来才封死「装饰性枚举值」这个形态。
RPC_DECORATE_MODULE = "kdx/frame/debug/debug_rpc_decorate.cppm"
RPC_DECORATE_ENDPOINT_ID = "decorate"
RPC_REFUSED_CONST_RX = r'(kRefused[A-Za-z]+)\s*=\s*"([a-z][a-z-]*)"'
RPC_REFUSED_VOCAB_ARRAY_RX = r"kRefusedVocabulary[^=]*=\s*\{([^}]*)\}"
RPC_REFUSED_NOTE_RX = r"固定词表：([a-z][a-z\-]*(?:\s*\|\s*[a-z][a-z\-]*)*)"
# 特征表必须逐条吃 rpc_value::decorate::feature::<取值> 生成常量（schema 加 feature
# 不补表 = 红；改回字面量 = 红，与面 3 的字段常量口径同形）。
RPC_DECORATE_FEATURE_CONST_PREFIX = "rpc_value::decorate::feature::"
# 注册字面量：httplib 的注册方法 + 紧跟其后的字符串字面量。`server` 锚定是必要的——
# 同文件里的端口探测写的是 `probe.Get("/")`（那是客户端探测，不是路由注册）。
# 生成表驱动的注册循环写的是 `server.Get(std::string(route.path), …)`，不吃字面量。
RPC_ROUTE_LITERAL_RE = r'\bserver\.(?:Get|Post|Put|Delete|Head|Options|Trace|Connect)\s*\(\s*"'
# 分发字面量：按路径比较挑处理者（== 与 != 两种写法都算，同原 §10 的口径）。
RPC_ROUTE_PATH_COMPARE_RE = r'\brequest\.path\s*(?:==|!=)\s*"'
# 路由字符串字面量（`"GET /x"` 形态）：路由回包曾经是这种副本，现在从生成表拼装。
# 只认双引号紧跟方法名的形态——注释里的 `GET /state` 用反引号，不算。
RPC_ROUTE_METHOD_TEXT_RE = r'"(?:GET|POST|PUT|DELETE|HEAD|OPTIONS|TRACE) /'
# 请求字段名字面量（批 2）：读请求体的模块里再出现 body.at("x") / body.contains("x")，
# 就意味着有人绕过生成表的字段名常量写了一份副本——改 schema 里的字段名时它不会红。
# 两条（at / contains）分开存，是为了报错时能点名"是哪种写法"。只扫读请求体的文件（口径
# 与限定理由 → rules_rpc._is_rpc_request_file）。
RPC_FIELD_LITERAL_RES = (
    r'\bbody\s*\.\s*(?:at|contains)\s*\(\s*"',
    r'\bbody\s*\[\s*"',
)
# 生成物侧的路由行（与 tools/templates/rpc_schema_cppm.inja 的产出式同源）。
# method 在生成物里是 RpcRouteMethod::GET / Delete（Delete 用混合大小写：小写 delete 是 C++ 关键字，大写 DELETE 撞 Vulkan 头的同名宏），对账前统一成大写再比。
# 批 2 起行尾多两枚：manualShape 档 + 该端点的字段表变量名（字段级对账的挂载点）。
RPC_SCHEMA_ROUTE_RE = (
    r'RpcRouteDef\{\s*RpcRouteId::(?P<id>\w+)\s*,\s*RpcRouteMethod::(?P<method>\w+)\s*,\s*'
    r'"(?P<methodText>[^"]*)"\s*,\s*"(?P<path>[^"]*)"\s*,\s*"(?P<summary>(?:\\.|[^"\\])*)"'
    r'\s*,\s*(?P<timeout>\d+)u\s*,\s*(?P<manual>true|false)\s*,\s*kRequestFields_(?P<fid>\w+)\s*\}')

# ─── 渲染图 Lua 词表对账（债-122 另一半；规则 = rules_text.rg_enum_vocab_checks，§11）──
# 枚举本体是真相源，本清单只钉「哪几张表要对账」——**枚举改名/搬走必须红**（清单里的名字
# 在源文件找不到定义 = error，不许静默少对一张表）。右值口径见规则 docstring：
# `RgXxx::<enumerator>` 形态的词表右值，**不是**「枚举名当串在文件里找」
# （RgPassKind::drawMesh 的 Lua 拼写是 "draw"，照串找一上来就误报）。
# 2026-12-08 `:model` 拆分（长程计划 §4 P1-b / §7 T2）把五枚枚举本体从 `render_graph.cppm`
# 主接口搬进**接口分区** `render_graph:model` ⟹ 本指针跟着搬（不是放宽：判据强度一字未改，
# 下次再搬走/枚举漂了照红；五枚枚举现在**只**在 :model 里，所以钉一份就够，钉两份反而会让
# 「同一名抄两处」从红变成对账两次）。
# 2027-01-01 阶段 3 P1 再搬：`render_graph_config` 移除 attachments/passes 数据表后不再做
# 枚举字符串解析；Lua plan 的枚举面改为 `lua_graph_plan_impl.cppm::makeEnumPrelude()` 里的
# 强类型 `rg.kind/rg.usage/...` 包装器（右值 = `RgXxx::<枚举子>`，仍逐个对账）。
RG_ENUM_VOCAB_SOURCE_FILE = "kdx/scene/render_graph/render_graph_model.cppm"
RG_ENUM_VOCAB_TABLE_FILE = "kdx/scene/lua_plan/lua_graph_plan_impl.cppm"
RG_ENUM_VOCAB_ENUMS = ("RgAttachmentKind", "RgUsage", "RgLoadOp", "RgStoreOp", "RgPassKind")

# ─── 生成物聚合初始化必须写指定初始化器（债-118；规则 = rules_text.generated_init_checks，§12）──
# 🔴 **类型名单不在本文件抄**（抄名单反模式，AGENTS 明文；且本条的名单有 34 个、随反射管线长）：
# 真相源 = `GENERATED_TRUTH_DIR` 下生成物里的 `export struct` 声明本身，规则每次跑现读。
# 目录常量在此，是为了「目录改名/搬走 ⟹ 规则必须红」而不是静默扫空。
GENERATED_TRUTH_DIR = "kdx/generated"
# 名单解析式（顺带取到 `{` 的位置——字段声明序要从体里读，打进 ERROR 让人不用翻生成物）。
GENERATED_STRUCT_RE = r"export struct\s+(\w+)\s*\{"
# Stage 6（债-242）：基础/训练两批 generated compute 表把值类型迁进已有底层模块
# （binding 表类型住 `compute_access_log`，执行元数据类型住 `compute_exec_contract`；
# 生成物只 `export import <module>;`）。这些模块是生成物类型名单的第二真相源位置
# （手写、非 generated），`_generated_struct_fields` 会一并解析它们，并允许只 re-export
# 类型、不含 `export struct` 的生成物模块（否则「解析 0 个 struct」会把它们误判成空跑）。
GENERATED_CONTRACT_SOURCES = (
    "kdx/base/core/compute_access_log.cppm",
    "kdx/base/core/compute_exec_contract.cppm",
)
# 扫描面：真相源目录**之外**的这两棵树（`tools/` 不在内 = 生成器模板字符串里就写着
# `export struct RgComputeBinding {`，`strip_comments` 不剥字符串字面量 ⟹ 必然误报）。
GENERATED_INIT_SCAN_DIRS = ("kdx", "tests")

# 存量棘轮基线（机制先例 = §9 R-EC4 / §1.7；只准降不准升）。新增一条位置初始化的处置是
# 改成 `.字段 =`，**不是**来这里登记额度。
GENERATED_INIT_BASELINE_FILE = "tools/checks/generated_init_baseline.json"
GENERATED_INIT_UPDATE_CMD = "python3 tools/checks/main.py --update-generated-init-baseline"
GENERATED_INIT_BASELINE_COMMENT = (
    "生成物聚合初始化棘轮基线（§12：扫描面里对 `kdx/generated/` 的 `export struct` 类型"
    "（含其 `using` 别名）做**位置**聚合初始化的条数，按文件记）。存量 = 早期迁移留下的调用点。"
    "只准降不准升：新增一条 = 有人把调用点写回位置初始化，shader 改字段名/同类型换序都不红"
    "（§7.14 实测），处置是改成 `.字段 =`，不是来这里登记额度。"
    f"确实清掉一批后用 `{GENERATED_INIT_UPDATE_CMD}` 收账。判据与盲区 → docs/风格检查规则.md §12。")

# ─── imgqa selftest 断言条数三口径 + testXxx 三方对账（债-123；规则 = rules_text.imgqa_selftest_checks，§13）──
# 🔴 **断言条数的期望值不在本文件抄**——口径命令与其 `# = N` 的唯一真相源 =
# `IMGQA_SELFTEST_HEADER` 头注释（规则每次跑现读；抄数字 = 造第二条会漂的副本，
# 抄 config 也一样）。本文件只钉「扫哪些文件、用什么式子数」——改名/搬走必须红。
# ⚠ 设计红线（挂号原文 → docs/mdi_plan.md §11.5）：判据是**静态调用点口径**，
#   别改成「运行期计数 vs 写死常量」——运行期计数把循环内断言按执行次数计，循环上界
#   随数据变（表长、机位数）时护栏就在合法改动下变红；静态口径**与激励无关**。
IMGQA_SELFTEST_HEADER = "tools/imgqa/selftest.h"
IMGQA_SELFTEST_TU_GLOB = "tools/imgqa/selftest*.cpp"
# 断言调用点 token（= 头注释口径命令 `grep -cE 'c\.chk\('` 的模式本体，字面量匹配）
IMGQA_SELFTEST_CHK_TOKEN = "c.chk("
# 头注释里定位口径命令行的式子：`grep -cE … # = N`，N = 人写的期望值（`.` 不吃换行 ⟹ 行内匹配）
IMGQA_SELFTEST_EXPECT_RE = r"grep -cE.*#\s*=\s*(\d+)"
# testXxx 三方集合：声明（.h）与定义（.cpp）同式子（两侧都先 strip_comments——注释里的不算）
IMGQA_SELFTEST_TEST_RE = r"void\s+(test\w+)\s*\(\s*Checker"
# 调用 = cmdSelftest 函数体内的 `testXxx(c);`（体外用不算路由——本仓实测调用只写在体内）
IMGQA_SELFTEST_CALL_RE = r"\b(test\w+)\s*\(\s*c\s*\)\s*;"
# 自检的路由函数：**入口 + 分段**。分段是护栏逼出来的（cmdSelftest 加到 119 条调用 = 124 代码行
# > 120 的函数上限），缝 = 输入形态（`runCoreChecks` 全吃进程内合成的输入；`runSurfaceChecks`
# 看的是工具对外接口的东西：CLI 表 / stdout / 台账 / 解析面 / 场景与 RTGI 表），
# 定义在 tools/imgqa/selftest.cpp，顺序与调用关系由下面那条 ROUTINE_CALL_RE 守。
IMGQA_SELFTEST_ROUTINE = "cmdSelftest"
IMGQA_SELFTEST_ROUTINES = ("cmdSelftest", "runCoreChecks", "runSurfaceChecks")
# 分段路由必须被入口调用，否则那一段**静默不跑**（正是要防的那类假绿，债-123 同族）。
IMGQA_SELFTEST_ROUTINE_CALL_RE = r"\b(run\w+)\s*\(\s*c\s*\)\s*;";
# 头注释里「N 条…声明」的计数标记（跨行形态：第 3 行「46 条」+ 第 4 行「testXxx 声明」，
# 所以 `条` 与「声明」之间允许 ≤24 个任意字符含换行；判据 C 逐处与实数对账）
IMGQA_SELFTEST_DECL_COUNT_RE = r"(\d+)\s*条[\s\S]{0,24}?(?:testXxx 声明|测试的声明)"

# ─── 图事实谓词「无问者即红」（债-129 S1a；规则 = rules_text.graph_fact_predicate_checks，§14）──
# 谓词名单的真相源 = `render_graph.cppm` 的**命名约定**（导出自由函数 `graph<大写>(`）。
# 🔴 名单不在本文件抄（抄名单反模式，AGENTS 明文）：抄一份「哪些是谓词」正是本规则要防的副本。
# 反面教材 = `OffGraphSchedule::isSchedulable`：接口 + 实现 + 十几条单测都在，生产侧零调用者
# ⟹「有查询面」被读成「已收口」。裁决句 → git:docs/archive/配置正交性_plan.md §5.2。
GRAPH_FACT_PREDICATE_SOURCE_FILE = "kdx/scene/render_graph/render_graph.cppm"
# 声明式（跨行）：`export <返回类型> graph<大写>(`。返回类型段不许吃 `;{}` ⟹ 防跨语句过匹配。
GRAPH_FACT_PREDICATE_RE = r"^export\s+[^;{}]*?\b(graph[A-Z]\w*)\s*\("
# 提供方自己的文件不算问者（接口声明、impl 分区、:facts 分区的定义都在里面）。
# 🔴 漏掉 `render_graph_facts.cppm` 会让谓词**自己给自己发问者**（`graphFsrColorInput` 调
# `graphAttachmentSlot` 就在它里面）——传递存活那一半会整个失效。
GRAPH_FACT_PROVIDER_FILES = ("render_graph.cppm", "render_graph_impl.cppm", "render_graph_facts.cppm")

# ─── 生产装饰器「禁止新增」（长程计划 §4 P2-c 护栏换轨；规则 = rules_text.production_decorator_checks，§15）──
# 病根换了 ⟹ 判据换了。旧规则 `decoration_order_predicate_checks`（债-129 S3）钉的是「链上装饰器
# 必须问共用次序判据」；目录 `after/before` + `checkAdoptionOrder` 接管次序之后（行为矩阵 =
# `tests/test_render_graph_order.cppm`，§7 T7b2a）它的受约束者归零 ⟹ 留它 = 空跑。今天真正要拦的
# 形态是：**有人再造一枚直接改真实 `RgGraphDesc` 的 `decorate<大写>…Pass`**，绕开 catalog + plan +
# `applyFeaturePlan` 这条特性图编辑的唯一来路（长程计划 §2 不变量 1）。
# 🔴 **没有基线文件、没有登记额度**：allowlist 是「在案例外」名单（每条必须写理由），不是额度。
#   新增未登记的名字 / 登记却不写理由 / 名单里的名字在扫描面里消失却没缩表 —— 三种都是 ERROR。
PRODUCTION_DECORATOR_SCAN_DIRS = ("kdx",)  # 全部 .cppm（排除 generated/），口径同 fs.kdx_cppm_files
# 函数定义 = 行首「返回类型 decorate<大写>…Pass(」。🔴 字符类里只放**字面空格**不放 `\s`：
# 放了就能跨过 `;` 后的换行，把「上一语句末尾 + 下一行调用点」粘成假定义。
# ⚠ 同一个式子也吃得到主接口里的 `export bool decorateXxxPass(…);` **声明**：本规则按**名字**对账
#   （声明与定义同名），所以不为此分叉；「确实有定义」由 `_balanced_bodies` 判，取不到体 → 出声。
PRODUCTION_DECORATOR_RE = r"^[A-Za-z_][A-Za-z0-9_:<>&* ]* (decorate[A-Z]\w*Pass)\s*\("
# allowlist = 扫描面里**允许存在**的 `decorate*Pass` 定义 → 为什么允许。
# 🔴 终态是**零入口**（T2，2026-12-09：RTGI trace 那最后一枚形状源也删了）：空名单 + 零定义 =
#   合法终态。名单只准随退场缩小；再出现任何定义 = 当场有人开了第二条改图路径，规则直接 ERROR
#   （要留一枚基础图 finalize / 形状源，先改名别占 `decorate*Pass` 这个约定名，再在这里登记理由）。
PRODUCTION_DECORATOR_ALLOWLIST: dict[str, str] = {}

# ─── 对话黑话冻结（规则 = rules_text.jargon_ratchet_checks，§16）───
# 病根不是"模型爱装"：AGENTS.md + skills 每次开工都进上下文，模型照那个文体回话 ⟹ **文档是这套
# 方言的生成器**。而 AGENTS 的预算制（"写结论 + 指针不写论证"）让一个已付过钱的隐喻比一句白话更
# 便宜 ⟹ 激励正好在造词：写文档省下的力气全部转成用户每次对话的解码成本，且没有任何规则给这笔账
# 定价。本规则管两件能机器判的事：① 方言**不再长大**（处置=换掉的词，逐文件只准降不准升）
# ② 表里的词全仓没人用 = 表漂了 → 点名。外加"护栏自己失效必须出声"（表读不到 / 小节改名 /
# 解析出 0 条 / 处置写错 / 扫描面起不来 / 基线不可用 → error）。对话语域本身写不出断言，
# 那条住全局 `~/.config/opencode/AGENTS.md`（注释，不是防线，本规则不假装它是）。
JARGON_GLOSSARY_FILE = ".opencode/skills/kdx-glossary/SKILL.md"
# 🔴 术语名单与"哪些词该换掉"**都不在这里抄一份**——抄一份就得再写一条规则去对账两份副本，
# 而那正是本项目反复红过的「抄名单」形态。唯一真相源 = 对照表的 markdown 表格本身：
# 第一列 = 术语（` / ` 分隔同义写法），第三列 = 处置（下面三个标记之一）。config 只拿判据参数。
JARGON_TABLE_HEAD = "## 对照表"
JARGON_DISPOSITION_REPLACE = "换掉"   # → 进棘轮：扫描面里该词次数只准降不准升
JARGON_DISPOSITION_KEEP = "保留"      # → 不棘轮，但仍受死词检查（表里有、全仓没人用 = 表漂了）
JARGON_DISPOSITION_AMBIGUOUS = "两义"  # → 一词指两件事，同 保留；表里必须写清是哪两件
JARGON_DISPOSITIONS = (JARGON_DISPOSITION_REPLACE, JARGON_DISPOSITION_KEEP,
                       JARGON_DISPOSITION_AMBIGUOUS)
# 棘轮扫描面 = **驱动对话文体的那一层**（AGENTS + skills + docs），不含 kdx/ 与 tools/ 源码注释：
# 那边 判据 1713 / 门 1438 次，一次性清洗是纯 churn，且注释里的用法有局部上下文、读得懂。
JARGON_SCAN_FILES = ("AGENTS.md",)
JARGON_SCAN_DIRS = ("docs", ".opencode/skills")
JARGON_SCAN_SUFFIXES = (".md",)
# 对照表本体与**规则全景文档**必须把这些词点出来才能治理它们 ⟹ 从扫描面排除（否则它们自己就是
# 最大的违规文件）。边界：只有「以这套词为对象」的文档可进这里；写正文时想用某个词，改用白话。
JARGON_SCAN_EXCLUDE = (JARGON_GLOSSARY_FILE, "docs/风格检查规则.md")
JARGON_BASELINE_FILE = "tools/checks/jargon_baseline.json"
JARGON_UPDATE_CMD = "python3 tools/checks/main.py --update-jargon-baseline"
JARGON_BASELINE_COMMENT = (
    "对话黑话棘轮基线（§16：对照表里处置为「换掉」的词在 AGENTS / docs / skills 的出现次数，"
    "按 文件×词 记）。这些是**存量**，只准降不准升：新增一条 = 有人用隐喻省掉了一句白话，"
    "而这句话的成本改由下一个读它的人付。处置是改写，不是来这里登记额度；确实清掉一批后用 "
    "`python3 tools/checks/main.py --update-jargon-baseline` 收账。白话写法 → skill kdx-glossary。")

# ─── 每帧渲染输入的热重载覆盖性（债-175；判定 = rules_text.hot_reload_coverage_checks）─────
# 真实失效形态：新加一枚影响画面的旋钮，却把它放在**改一次要重开一次进程**的位置上。
# 代价不是错，是慢——实测引擎启动 12.1s、同进程内每多一拍 0.29s，于是"扫一张 38 档的表"
# 从 35 秒变成 8.1 分钟（tools/cfgscan.py 的 docstring 记着这次测量）。慢到没人扫 = 旋钮白加。
# 口径只取**机器可判**的那一半：每帧渲染路径读到的 SceneEnv 字段，必须要么出现在 scene.lua
# 的热重载回调里，要么在基线里写明"为什么只准装载期生效"。
HOT_RELOAD_WIRING_FILE = "kdx/app/runtime/main_wiring.cppm"     # 白名单本体 = wireHotReload 的 scene.lua 回调
HOT_RELOAD_WATCH_KEY = 'watch(sourceDir / "scene.lua"'  # 回调体的定位锚（截到下一个 watch）
# 每帧填 scene data 的地方 = 射程来源。**名单而不是单文件**（2026-11-07 拆区）：scene data 尾区
# 填充七枚从 render_list:impl 搬进兄弟分区 render_list:scene_tail，只数 :impl 会让那七枚读的
# SceneEnv 字段静默掉出射程（表现 = 基线反过来报「已不在每帧渲染输入里」，诱导人去
# `--update-hot-reload-baseline` 收账 = 把护栏的覆盖面削掉）。正确反应是把搬去的文件补进这里。
HOT_RELOAD_FRAME_FILES = ("kdx/scene/scene_runtime/render_list_impl.cppm",
                          "kdx/scene/scene_runtime/render_list_scene_tail.cppm")
# S5 参数面：scene.lua 回调里 hot 参数经 scene_param_mirror 的唯一映射写入（不是直接
# `env.x =`）。护栏必须认出这条路径，否则「接了却被报没接」会诱导人去基线登记假理由。
HOT_RELOAD_PARAM_MIRROR_FILE = "kdx/base/config/scene_param_mirror.cppm"
HOT_RELOAD_CTX_FILE = "kdx/base/model/scene_context.cppm"       # SceneEnv 字段声明 = 抽取结果的自检表
HOT_RELOAD_CTX_STRUCT = "export struct SceneEnv {"
HOT_RELOAD_BASELINE_FILE = "tools/checks/hot_reload_baseline.json"
HOT_RELOAD_UPDATE_CMD = "python3 tools/checks/main.py --update-hot-reload-baseline"
HOT_RELOAD_BASELINE_COMMENT = (
    "每帧渲染输入里**不可热重载**的那部分（§17：render_list_impl 每帧读的 SceneEnv 字段，"
    "减去 main_wiring 的 scene.lua 热重载回调写的字段）。每条的值 = 为什么它只准装载期生效"
    "（派生量 / 决定图形态 / 已有别的实时调节面）。**新增字段先想接不接进回调**，接不进去才"
    "来这里登记理由；登记了却不写理由 = error。收账用 "
    f"`{HOT_RELOAD_UPDATE_CMD}`（它会拒绝空理由）。")

# ─── 墙钟读取允许名单（确定性 T0；判定 = rules_text.wallclock_checks）────────────
# 把「谁在读墙钟」从注释变成机器可枚举的清单：kdx/ 下 .cppm 剥注释后的代码命中
# WALLCLOCK_TOKENS、且文件不在 WALLCLOCK_ALLOWED_FILES 里 = error。
# 🔴 这是**允许名单，不是基线额度**：名单外新增一处就红；名单内的存量不按条数放行。
WALLCLOCK_TOKENS = ("SDL_GetTicks", "SDL_GetTicksNS", "steady_clock",
                    "system_clock", "high_resolution_clock")
WALLCLOCK_DOC_ANCHOR = "docs/风格检查规则.md §20"
WALLCLOCK_MSG = (
    "墙钟读取未在允许名单登记——确定性 T0 规定业务 system 只能消费 frame_time 产出的 "
    "FrameTime，墙钟只在 ecs_impl 单点采样；合法读者（帧统计 / profiler / IO 命名 / "
    "UI 节流 / GPU timestamp 校准等）见 docs/风格检查规则.md §20，登记前先确认它不进模拟状态")
WALLCLOCK_ALLOWED_FILES = {
    "kdx/frame/ecs/ecs_impl.cppm": "帧循环唯一采样点（循环前基准 + 每帧 advanceFrame 入参）；T0 单一时间入口",
    "kdx/frame/ecs/ecs_frame_diag.cppm": "FrameStatsTracker 帧尾时刻（SDL_GetTicksNS），只进帧时长统计",
    "kdx/game/editor/imgui/editor_imgui_impl.cppm": "ImGui 宿主帧间隔维护（外部 surface 路径），只服务 UI，不进画面/模拟决策",
    "kdx/frame/renderer/capture_sink_impl.cppm": "system_clock 只用于截图落盘文件名去重（IO 命名）",
    "kdx/frame/renderer/shader_hot_reload_impl.cppm": "steady_clock 只做临时目录唯一后缀（文件名防碰撞）",
    "kdx/base/debug/profiler.cppm": "profile zone 的时间单位是 steady_clock ns（观测通道的类型注释）",
    "kdx/base/debug/profiler_impl.cppm": "CPU zone 计时 + dump 文件命名（观测/IO，不进模拟）",
    "kdx/base/debug/blackbox.cppm": "黑匣子事件时间戳的单位/格式契约（观测通道）",
    "kdx/base/debug/blackbox_impl.cppm": "黑匣子事件时间戳采样（诊断旁路，不进画面）",
    "kdx/base/core/timing_util.cppm": "单调时钟 ns 基元（VK_EXT_calibrated_timestamps 的 mono 域换算）",
    "kdx/gfx/backends/fsr_upscaler_impl.cppm": "FSR vendor 要求的 frameTimeDelta 标量（帧间墙钟，进画面参数；确定性档另案）",
    "kdx/frame/upscale/upscale_own_record.cppm": "自家 FSR 实现与 vendor 同口径的 frameTimeDelta 标量（帧间墙钟，进画面参数；同上，确定性档另案）",
    "kdx/gfx/debug/gpu_profiler.cppm": "GPU timestamp ↔ steady 域的仿射换算（观测通道）",
    "kdx/gfx/debug/gpu_profiler_impl.cppm": "双读 steady_clock 夹取 GPU 读回时刻求偏移（观测通道）",
    "kdx/gfx/pipeline/shader.cppm": "shader 编译耗时日志（诊断旁路）",
    "kdx/scene/assets/texture_pool.cppm": "纹理解码耗时日志（诊断旁路）",
    "kdx/scene/render_graph/render_graph_editor_service_impl.cppm": "RgEdit trial 的 CPU 耗时统计（trialNs，只进性能读数，不进画面/模拟决策）",
}

# ─── 程序化图案：三因子必须透传 + 底色禁绝对颜色常量（规则 = rules_text.procedural_pattern_checks，§21）──
# 图案本体只有一个文件，两条判据都吃它（skill kdx-procedural-texture §1 的 PBR 通道契约 → 机器判据）：
# ① 每个 `struct XxxPattern : IPattern` 的 eval **函数体**必须引用材质给的三个因子。
#    背景教训：Thatch 曾把粗糙度写死 0.85+0.15×噪声、metallic 写死 0，图案测试全绿，
#    而图案等于拒绝了材质作者的值——图案只该决定空间结构，不该改写 PBR 因子。
# ② 底色禁止绝对颜色常量：float3 数值三元组三分量全落在 [下限, 上限] 内 = 绝对色。
#    设计依据：合法的相对派生乘子至少有一个分量 ≥1（(1.03,1.00,0.95) 暖偏、(1.05,0.60,0.38)
#    锈红移），纯几何常数 (0,0,1) 分量含 0 被下限排除。写死 (0.16,0.15,0.14) 这类数在红屋顶上
#    会得到比红漆还亮的绿分量 = 斑点发灰发绿像动物皮斑（skill §1 第四条）。
PROCEDURAL_PATTERNS_FILE = "kdx/shaders/procedural_patterns.slang"
# ① eval 必须引用的因子名（逐个按标识符边界对函数体计数，不数形参声明行）。
PROCEDURAL_PATTERN_FACTORS = ("baseColor", "roughness", "metallic")
# ① 具名豁免：图案名 → 语义上确实不该用某个因子的理由。
# 🔴 空表 = 当前 12 个图案全部用满三因子。加一格必须写清「哪个因子、为什么不透传」，
#    不许拿它当「先让它绿」的出口（Thatch 的教训就是这么来的）。
PROCEDURAL_PATTERN_FACTOR_EXEMPT: dict[str, str] = {}
# ② 的判定区间：三分量都在 [下限, 上限] 内 ⟹ 绝对颜色。
PROCEDURAL_COLOR_MIN = 0.03
PROCEDURAL_COLOR_MAX = 0.98
# ② 的结构排除：字面量是这些调用的实参时是权重/方向，不是颜色。
# 亮度权重 dot(baseColor, float3(0.299, 0.587, 0.114)) 是当前唯一形态；排除按**外层调用名**
# 而不是按行或逐条名单 ⟹ 同一行里另一个真正的绝对色照样报，也不存在"豁免名单"这条路。
PROCEDURAL_COLOR_WEIGHT_CALLS = ("dot",)

# ─── 坐标原点减法守卫（债-219 刀C；规则 = rules_text.coordinate_subtraction_checks，§22）───
# 「绝对 − 原点」的减法只允许发生在唯一换算模块 coordinate_rebase.cppm；其余文件必须经
# toRelative / toRelativeDouble / originDelta 这些入口，不许自己拆 `Origin<Tag>.value` 再减。
# 🔴 这是**允许名单，不是基线额度**：名单外新增一处就红；名单只有一格 = 唯一换算模块。
COORDINATE_SUBTRACTION_ALLOWED_FILES = frozenset({"kdx/base/model/coordinate_rebase.cppm"})
COORDINATE_SUBTRACTION_DOC_ANCHOR = "docs/风格检查规则.md §22"
COORDINATE_SUBTRACTION_MSG = (
    "原点减法只允许在 coordinate_rebase.cppm 里发生（债-219 刀C）——这里拆了 "
    "`Origin<Tag>.value` 又做减法；改用 toRelative / toRelativeDouble / originDelta")
# 识别范围（文本规则没有类型信息，只能按命名约定认「这是不是一枚原点」）：
# ① 成员链最内层名字 ∈ 下表（`origin.value` / `anchor.value` / `from.value - to.value`）；
# ② 成员链最外层字段 ∈ 下表（`snapshot->origin.value` / `origin.position.value` /
#    `tuning.rtOrigin.value` / `taa.prevOrigin.value`）。
# 盲区：不在两张表里的原点名（如把原点叫 `o`）、先取分量再减（`origin.value.x - p`）、
# 括号包一层（`abs(origin.value) - p`）不报。加新接缝字段 / 改名时同步这两张表。
COORDINATE_ORIGIN_BASE_NAMES = (
    "origin", "anchor", "prevOrigin", "previousOrigin", "currentOrigin",
    "rasterOrigin", "tlasOrigin", "rtOrigin", "renderOrigin", "wetOrigin",
    # originDelta 的形参名：helper 被复制到别处时照样抓得住（普通同名变量会误报，改名即可）
    "from", "to",
)
COORDINATE_ORIGIN_FIELD_SUFFIXES = (
    "position", "origin", "rtOrigin", "prevOrigin", "previousOrigin",
    "currentOrigin", "rasterOrigin", "tlasOrigin", "renderOrigin", "wetOrigin",
    "anchor",
)

# ─── 文件 IO 唯一出口（2026-12-29；规则 = rules_text.file_io_home_checks，§26）────────
# 散落的 `std::ifstream` / `std::ofstream` / `std::fopen` 收口到 `kdx/base/core/file_io.cppm`。
# 收口前的现场：整读有四种写法（ate+tellg / istreambuf_iterator / 4096 缓冲循环 / fseek）、
# 原子写有四种（各自拼 `.tmp` 名，有的干脆直接截断）、"文件在不在"用 `ifstream probe` 探了八遍。
# 单看没有一份是错的，但它们**会各自漂**——原子写（同目录唯一 tmp + rename）恰恰是"半张图被
# 读成命中变少 / 判据静默不产出"那类错法的唯一防线，多一份副本就可能少一份。
# 🔴 允许名单**只有一格**（唯一实现），不是基线额度：名单外出现一处流 IO 就红。
FILE_IO_ALLOWED_FILES = {
    "kdx/base/core/file_io.cppm": "唯一实现：读/写/原子写/流式 Reader·Writer + 两族字节 reinterpret 都在这里",
}
FILE_IO_DOC_ANCHOR = "docs/风格检查规则.md §26"
FILE_IO_MSG = (
    "自己开文件流——全仓唯一的文件 IO 出口是 base/file_io.cppm（readBytes / readText / "
    "readable / writeBytes / writeBytesAtomic / writeIfChanged / Reader / Writer）；"
    "原子写、空文件≠缺文件、失败口径只有那一份")
# 扫描面 = kdx/（.cppm/.cpp，生成物除外）+ tests/（.cppm）。
# 不扫 tools/：imgqa 等 C++ 工具不链 kdxbase（AGENTS「工具语言」），OpenCV 自己的
# imread/imwrite 是工具侧的正确形态；把它们拉进来只会逼工具链引擎库。
FILE_IO_SCAN_DIRS = ("kdx", "tests")

# ─── 测试夹具禁手拼 JSON（债-230；规则 = rules_text.test_json_literal_checks，§27）────────
# `nlohmann::json` 已是测试依赖（RPC / 协议 / 图编辑几十个文件在用），而 glTF 夹具里手写
# `json += R"("meshes":[...)"` 的写法会被新夹具照抄传染（债-230 就是这么来的：照抄旧夹具，
# 被一眼判为风格退化）。判据只认**整段 JSON 文档字面量**（见 rules_text 的本体注释），
# 所以断言里的片段（`line.find("\"frame\":1234")`）与 Lua 表不会误伤。
TEST_JSON_DOC_CHARS = ("{", "[")   # 字面量 trim 后以它开头 = 整个文档（不是片段）
TEST_JSON_DOC_ANCHOR = "docs/风格检查规则.md §27"
TEST_JSON_MSG = (
    "手拼 JSON 文档字面量——测试夹具一律用 nlohmann::json 构造（仓库既有依赖）："
    "手拼没收益（省不了行数）且易漏逗号/转义，还会被新夹具照抄传染（债-230）")
TEST_JSON_SCAN_DIR = "tests"

# ─── Lua 角色头与资产路径闭合（docs/Lua角色与资产路径治理_规范.md；规则 = rules_lua.*）──
# 单一真相源 = kdx/lua_roles.lua；生成物 kdx/generated/lua_roles_generated.cppm 由
# tools/lua_roles.py 产出。规则只负责按同一份表裁决，不另抄角色/路径名单。
LUA_ROLES_SCHEMA_FILE = "kdx/lua_roles.lua"
LUA_ROLES_GENERATED_FILE = "kdx/generated/lua_roles_generated.cppm"
LUA_ROLE_DOC_ANCHOR = "docs/Lua角色与资产路径治理_规范.md"
# 资产/脚本引用闭合与债-161 可机械化投影的只减基线（M4）。
LUA_CLOSURE_BASELINE_FILE = "tools/checks/lua_closure_baseline.json"
LUA_CLOSURE_UPDATE_CMD = "python3 tools/checks/main.py --update-lua-closure-baseline"
LUA_CLOSURE_BASELINE_COMMENT = (
    "Lua 资产/脚本引用闭合与债-161 可机械化投影的只减基线"
    "（docs/Lua角色与资产路径治理_规范.md §4）。"
    "`unverified_external_models` = config 场景/地形 sidecar 引用但源树 assets/ 没有的模型"
    "（程序化 QA 场景与本地创作资产）；`assets_without_sidecar` = assets/*.glb 里尚无同名 "
    "sidecar 的存量；`config_scene_model_unit_scale_0.01` = config 场景 type=\"model\" 仍用 "
    "scale≈0.01 做厘米→米单位修正的存量；`material_styles` 键禁令的存量（基线 0，只准 0）。"
    "只准降不准升：新增引用/新资产/新单位修正必须走角色与 sidecar，不是来这里登记额度。"
    "确实清掉一批后用 `python3 tools/checks/main.py --update-lua-closure-baseline` 收账。")
# 纯数据档（Lib::None / lua.data 消费面）禁止调用运行时宿主 FFI。
LUA_DATA_FORMS = ("config", "sidecar", "doc", "descriptor", "schema", "table")
# 运行时宿主 FFI 名字（脚本侧可见的 extern；数据档里出现调用即越权）。
LUA_RUNTIME_FFI_CALLS = (
    "spawn_box", "spawn_sphere", "apply_impulse", "apply_impulse_at",
    "set_velocity", "teleport", "set_active", "body_position", "body_count",
    "camera_position", "camera_forward", "physics_throw", "physics_push",
    "physics_reset", "err_at", "log", "self_animation", "emit_event",
    "graph_new", "rg_kind", "rg_pass", "rg_usage", "rg_load", "rg_store",
    "rg_refusal", "rg_lookup",
)
# 现行允许发起受控 import 的形态（lib 自身也要允许互相引用；纯数据档一律禁）。
LUA_IMPORT_ALLOWED_FORMS = ("script", "plan", "lib")
