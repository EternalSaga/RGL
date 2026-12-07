#!/usr/bin/env just

# RGL Project — Cross-platform build recipes

# Windows 上 just 默认要从 PATH 找 sh.exe 来执行 backtick 和配方；PowerShell 里
# Git for Windows 的 usr\bin 通常不在 PATH ⟹ "could not find the shell: program not found"
#（Git Bash 里恰好在 PATH 所以一直没暴露）。用绝对路径钉住，两个终端都不再依赖 PATH。
set windows-shell := ['C:/Program Files/Git/usr/bin/sh.exe', '-cu']
set shell := ['sh', '-cu']

# ─── 变量定义 ──────────────────────────────────────────────────────────────────
# just 启动时急切求值所有 backtick——用 sh.exe（Windows）/ sh（Linux）都能跑的命令
# 机器相关参数走环境变量（债-29，三机轮换）：VCPKG_ROOT 未设时 Windows 落回
# E:/program/vcpkg（原硬编码值 = 默认，不设也不走错路）；Linux 落回 PATH 上的 vcpkg。
WORKSPACE := `python -c "import os; print(os.getcwd().replace(chr(92),'/'))"`
BUILD := WORKSPACE / "build"
VCPKG_DIR := `python -c "import os,shutil; w=shutil.which('vcpkg'); print((os.environ.get('VCPKG_ROOT') or ('E:/program/vcpkg' if os.name=='nt' else (os.path.dirname(w) if w else ''))).replace(chr(92),'/'))"`
# LLVM_DIR 同样可被同名环境变量覆盖（未设 = 原硬编码默认值，行为逐字节不变；债-29 最后一小半）
LLVM_DIR := `python -c "import os; print((os.environ.get('LLVM_DIR') or ('C:/Program Files/LLVM' if os.name=='nt' else '')).replace(chr(92),'/'))"`
NPROC := `python -c "import os; print(os.cpu_count() or 4)"`
# vcpkg 自带 ninja 的路径随 VCPKG_ROOT 走（同根派生，不另设第二个硬编码）；找不到落回 PATH 上的 ninja（原语义）
NINJA_EXE := `python -c "import os; root=os.environ.get('VCPKG_ROOT') or 'E:/program/vcpkg'; p=os.path.join(root,'downloads','tools','ninja','1.13.1-windows','ninja.exe'); print((p if os.path.isfile(p) else 'ninja').replace(chr(92),'/'))"`
# Vulkan WSI Layer（NVIDIA 上伪造 VK_EXT_headless_surface；源码 vendored，MIT）
WSI_LAYER_SRC := WORKSPACE / "third_party" / "vulkan-wsi-layer"
WSI_LAYER_BUILD := BUILD / "wsi-layer"

# Windows 控制台默认编码是 GBK（cp936）：构建期 Python 判据打印中文与 Unicode 符号
# （如 U+2212 减号）会 UnicodeEncodeError 直接判失败。UTF-8 模式在 Linux 上是 no-op。
export PYTHONUTF8 := "1"

# ─── CMake 配置 ───────────────────────────────────────────────────────────────
# 用法:
#   just config              → Release (Linux: clang, Windows: clang++)
#   just config Debug        → Debug
#   just config gcc          → gcc (Linux only)
#   just config msvc         → MSVC / Visual Studio generator (Windows only)
config COMPILER="default" BUILD_TYPE="Release":
    #!/usr/bin/env python
    import os, sys, subprocess
    compiler = "{{ COMPILER }}"
    build_type = "{{ BUILD_TYPE }}"
    workspace = "{{ WORKSPACE }}"
    build = "{{ BUILD }}"
    vcpkg = "{{ VCPKG_DIR }}"
    llvm = "{{ LLVM_DIR }}"
    is_win = os.name == 'nt'

    # 参数位置互换检测
    if build_type in ("clang", "gcc", "msvc"):
        compiler, build_type = build_type, compiler
    if compiler in ("Debug", "Release", "RelWithDebInfo", "MinSizeRel"):
        build_type, compiler = compiler, "default"

    print("=== CMake Configure (%s, %s) ===" % (build_type, compiler))

    def fwd(path):
        """统一正斜杠，避免反斜杠被 shell 转义"""
        return path.replace("\\", "/")

    toolchain = fwd(os.path.join(vcpkg, "scripts", "buildsystems", "vcpkg.cmake"))
    if not os.path.isfile(toolchain):
        print("Error: vcpkg toolchain not found: %s (set VCPKG_ROOT or put vcpkg on PATH)" % toolchain)
        sys.exit(1)
    triplets = fwd(os.path.join(workspace, "custom-triplets"))
    # 单一 port 的版本钉死走 overlay（不 pull 整个 vcpkg 仓库 = 不触发其它 port 升版与全量重编）：
    # third_party/vcpkg-ports/ 里只放我们需要超前 baseline 的那几个 port（当前 = meshoptimizer 1.3，
    # 簇化打包工具依赖；baseline 里只有 1.2，缺 clusterlod.h 需要的 simplify flag）。
    ports = fwd(os.path.join(workspace, "third_party", "vcpkg-ports"))

    cmake_cmd = [
        "cmake", "-S", workspace, "-B", build,
        "-DCMAKE_TOOLCHAIN_FILE=" + toolchain,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        "-DVCPKG_MANIFEST_MODE=ON",
        "-DVCPKG_OVERLAY_TRIPLETS=" + triplets,
        "-DVCPKG_OVERLAY_PORTS=" + ports,
        "-DVCPKG_APPLOCAL_DEPS=ON",
        "-DX_VCPKG_APPLOCAL_DEPS_INSTALL=ON",
        "-DVCPKG_VERBOSE=ON",
    ]

    if is_win:
        if compiler == "msvc":
            cmake_cmd += ["-G", "Visual Studio 18 2026", "-A", "x64"]
        else:
            cc = fwd(os.path.join(llvm, "bin", "clang.exe"))
            cxx = fwd(os.path.join(llvm, "bin", "clang++.exe"))
            rc = fwd(os.path.join(llvm, "bin", "llvm-rc.exe"))
            cmake_cmd += [
                "-G", "Ninja",
                "-DCMAKE_MAKE_PROGRAM=" + fwd("{{ NINJA_EXE }}"),
                "-DCMAKE_C_COMPILER=" + cc,
                "-DCMAKE_CXX_COMPILER=" + cxx,
                "-DCMAKE_RC_COMPILER=" + rc,
                "-DCMAKE_BUILD_TYPE=" + build_type,
                "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG",
                "-DVCPKG_TARGET_TRIPLET=x64-windows-static",
                "-DVCPKG_HOST_TRIPLET=x64-windows-static",
            ]
    else:
        compiler_map = {
            "default": ("clang", "clang++"),
            "gcc": ("gcc", "g++"),
            "clang": ("clang", "clang++"),
        }
        cc, cxx = compiler_map.get(compiler, (compiler, compiler + "++"))
        cmake_cmd += [
            "-G", "Ninja",
            "-DCMAKE_C_COMPILER=" + cc,
            "-DCMAKE_CXX_COMPILER=" + cxx,
            "-DCMAKE_BUILD_TYPE=" + build_type,
            "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG",
            "-DVCPKG_TARGET_TRIPLET=x64-linux-native",
            "-DVCPKG_HOST_TRIPLET=x64-linux-native",
        ]

    print("  cmd: %s" % " ".join(cmake_cmd))
    result = subprocess.run(cmake_cmd)
    sys.exit(result.returncode)

# ASan/UBSan 诊断构建的开关（债-140 取证批；开关本体在根 CMakeLists 的 RGL_ASAN）。
# 为什么单独成配方而不是文档里写一行 `cmake -B build -DRGL_ASAN=ON`：这条命令跑出来的
# 报告是"抓到了"还是"没抓到"的唯一依据，而它只有在构建确实全量插桩时才成立——做成一门
# 可复制的命令，比让每个人手拼 flags 少一种错法。
# 🔴 跑引擎/测试要带运行期配置（vcpkg 依赖非插桩 ⟹ 必须关泄漏检测）：
#   ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:abort_on_error=1:detect_stack_use_after_return=1 \
#   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1  just test
asan-on:
    @cmake -B {{ BUILD }} -DRGL_ASAN=ON
asan-off:
    @cmake -B {{ BUILD }} -DRGL_ASAN=OFF

build:
    # ⚠ 退出码必须透传（`config` 一直是 `sys.exit(result.returncode)`，本配方此前漏了）：
    # 原先 `subprocess.call(...)` 的返回值没人接，**编译失败也返回 0**，于是任何
    # 「让构建失败」的护栏（如 vendor 的 -Werror=absolute-value，见 third_party/fsr/PATCHES.md P14）
    # 都退化成"打印一行没人必须读的输出"。判据不拦住 = 判据不存在。
    @python -c "import os,sys,subprocess; b='{{ BUILD }}'; \
        (os.path.exists(os.path.join(b,'build.ninja')) or (print('Error: Run just config first.'), sys.exit(1))); \
        sys.exit(subprocess.call(['cmake','--build',b,'--parallel','{{ NPROC }}']))"

# 单元测试（tests/）：**默认只跑无设备子集**（无 GPU、无窗口、毫秒级）。
#
# 批 12.2d 起链接面是全部四层（rlbase/rlscene/rlframe + rlgfx），因为
# **「import rlvk」是编译期依赖、「需要一个 VkDevice」才是运行期依赖**——
# render_graph / state_kit 都 import rlvk 却一个设备都不碰，没理由不让它们进
# 无 GPU 子集。分流靠 **doctest 测试套件**（不是链接面、也不是 tag：本项目
# doctest 2.5.3 的 TEST_CASE 宏只接受一个参数，tag 形态不存在）：
#   设备级用例写在 TEST_SUITE("gpu") { … } 里 → 本命令自动排除
# 代价（明确记录）：测试二进制现在**链接**了 Vulkan/SDL3/VMA，nm 不再为 0。
# tests 是 EXCLUDE_FROM_ALL 的子目录，故这里要显式构建其 target。
# 透传参数给 doctest：just test -- --test-case="*级联*" / -s（打印成功断言）
test *ARGS="":
    @cmake --build {{ BUILD }} --target rgl_tests
    {{ BUILD }}/tests/rgl_tests --test-suite-exclude=gpu {{ ARGS }}

# 全部单元测试（含 gpu 套件：真设备 + VK_LAYER_KHRONOS_validation）。
# **无设备时这些用例是 FAIL 不是 SKIP**——静默跳过 = 假绿，正是本项目反复吃亏的
# 「上次跑过」≠「这次验的是同一组输入」。要验的是回读链路本身，没设备就没有答案。
test-all *ARGS="":
    @cmake --build {{ BUILD }} --target rgl_tests
    {{ BUILD }}/tests/rgl_tests {{ ARGS }}

# 只跑设备级用例（回读原语层；改帧捕获 / 附件回读 / 格式编码后用）
test-gpu *ARGS="":
    @cmake --build {{ BUILD }} --target rgl_tests
    {{ BUILD }}/tests/rgl_tests --test-suite=gpu {{ ARGS }}

# 闭式解探针：算「某个像素**该**是多少」，与实机渲染逐字节对拍。不需要基线图像，
# 也不比 SSIM——它抓的是整条链的数值系统性偏移。
#
# 引擎侧**零改动**：链上每一项都已有配置门（env.intensity / skybox / light.ambient /
# ao.strength / exposure / shadow.lua 的 mode），全套见 qa/configs/analytic/scene.lua
# 的逐项注释。原计划加的 `analytic = true` 开关经实测判定为多余。
# 12.3b 起由 imgqa probe 接管（原 tools/analytic_ref.py 退役删除；参考实现移入 imgqa
# judge.cpp，闭式解与字节判据同一份代码、同一次编译）。
analytic:
    @cmake --build {{ BUILD }} --target imgqa rgl
    @python tools/qa_scenes.py --out {{ BUILD }}/rgl/models --only cornell_box
    {{ BUILD }}/tools/imgqa/imgqa probe

# RPC 回包与 schema 的实机对拍（docs/rpc_单源_plan.md 批 3）：自己起引擎，逐端点真实请求一次，
# 把回包顶层键集合与 `rgl/rpc_schema.lua` 声明的响应字段逐条比对（含条件性字段的反向用例）。
# 🔴 它守的是「schema **少声明**了引擎真会回的字段」这一侧：`just checks` 的面 6 只比 md↔schema，
# 两边一起漏就看不出来——实测注入该缺陷（删掉 /resize 的 `frame` 声明 + `just reflect`）后
# `checks --strict` 全绿，只有本脚本红且点名「实际 = [frame,height,ok,width] / 声明全量 = [height,ok,width]」。
# 要真设备 + 起引擎（~20s）⟹ **不进 just gates**（gates 是收尾门，只收 headless 一次性检查；
# 这条是逐端点交互式对拍，改处理函数回包后手敲）。
rpc-live:
    @cmake --build {{ BUILD }} --target rgl
    @python3 tools/rpc_endpoints_live.py

# 动态能力探针矩阵读数（能力观测批 4，git:docs/archive/能力观测_plan.md §3.7）：add/del × 全部 feature
# 跑两遍，逐格记 done / refusedAt / 快照差异；阳性对照（del/add highlight 必须真成）与
# 可复现（两遍逐格相同）是量具自带判据，红 = 退出码 1 且读数不入账。输出进追加式台账
# qa/log/decorate_matrix.jsonl（与 imgqa_calls.jsonl 同族）。
# 🔴 不进 just gates：要真设备 + 起引擎的**矩阵扫描**（多轮），而 gates 只收一次性 headless 检查；
# 入口在此，可发现。
# ⚠ 读 add 列之前先读输出里那句 caveat：「没实现」与「做不到」在矩阵读数里塌成同一个值。
decorate-matrix:
    @cmake --build {{ BUILD }} --target rgl
    @python3 tools/decorate_matrix.py

# ssr_rig 闭式反射靶（Phase 15 批 15.0）：生成靶 + 用 qa/configs/ssr_rig 出一张图。
# 判据本体 = 该场景 manifest 的 probe.reflectionHullPx / pillarHullPx（闭式倒影凸包，
# 推导见 tools/qa_scenes.py 的「场景 8：ssr_rig」段头）。SSR 关时凸包内（剥掉柱身）
# 必须全黑，SSR 开起来后同一批像素必须变亮 = 阳性锚点。
# 两个变体都要生成：ssr_rig_empty 是**负对照**（无柱 ⟹ 闭式凸包为空集）。
ssr-target:
    @python tools/qa_scenes.py --out {{ BUILD }}/rgl/models --only ssr_rig
    @python tools/qa_scenes.py --out {{ BUILD }}/rgl/models --only ssr_rig_empty
    @python tools/smoke.py shot --config-base qa/configs/ssr_rig --name ssr_rig

# SSR 闭式靶判据算子（批 15.1）——区域来自 manifest 几何、比较 SSR 开/关**差分**。
# A 阳性锚点 = 闭式倒影凸包内必须变亮（覆盖率下限抓"部分像素整条射线没命中"）；
# B 因果泄漏恒等式 = 凸包外逐位不变（±4px 边界豁免 = 15.3B 半分辨率 footprint + 模糊半径，理由见脚本 docstring）。
# 与 ssr-target 的分工：那个只生成场景 + 门关图，这个才是判据本体。
ssr-check:
    @python tools/ssr_hull_check.py

# imgqa —— 区域归因的图像判据工具箱（C++ + vcpkg；判据的区域来自几何：objectID 反解
# 可见 piece / 闭式解逐面预测 vs 观测亮度簇 / 开关影响域；每条判据的容差理由与 guard 出处见 check）。
# 例：just imgqa selftest | just imgqa attribution --camera near_anchor | just imgqa faces --piece anchor_cube_near
imgqa *ARGS="":
    @cmake --build {{ BUILD }} --target imgqa
    {{ BUILD }}/tools/imgqa/imgqa {{ ARGS }}

# rtgi-hits —— RTGI 批 2 刀 4b-1：逐像素闭式对拍（imgqa rtgi-hits 的具名入口，要真设备：
# 它自己开着 rtgi.enabled 起跑一次引擎再读探针 bin）。默认 = qa/configs/proc_scene 全量对拍
# （正半 9 万射线 + 反半字节注入）；`just rtgi-hits --config configs` = 出厂 bistro 弱判据。
# 判什么/判不了什么 → `imgqa -h rtgi-hits`；容差理由 → `imgqa check`。
rtgi-hits *ARGS="":
    @cmake --build {{ BUILD }} --target imgqa
    {{ BUILD }}/tools/imgqa/imgqa rtgi-hits {{ ARGS }}

# rtgi-grid —— RTGI 批 2 刀 5：世界空间 SH9 探针网格的闭式对拍（imgqa rtgi-grid 的具名入口，
# 要真设备：它自己开着 rtgi.enabled 起跑**三次**引擎——基线 / 改预设色 / 门关——再读烘焙产物）。
# 默认 = qa/configs/proc_scene（网格参数显式写在它的 runtime.lua `rtgi.grid` 里）。
# 判什么/判不了什么 → `imgqa -h rtgi-grid`；容差理由 → `imgqa check`。
rtgi-grid *ARGS="":
    @cmake --build {{ BUILD }} --target imgqa
    {{ BUILD }}/tools/imgqa/imgqa rtgi-grid {{ ARGS }}


# 重跑反射管线（**条数不在这里抄**——本行曾写「10 条」而 cmake 那处写「11 条」，同一件事两份
# 副本漂了一个数，没人发现；清单的唯一真相源 = 本文件下方 rgl_reflect_* 调用）。
# 改动 shaders/*.slang / *_schema.lua / tools/templates / features_config.json /
# param_semantics.json 后必须执行；产物 rgl/generated/ 已入版本控制需随改动一并提交，
# 否则 reflection_check 守卫会拦构建）
reflect:
    @cmake --build {{ BUILD }} --target reflect

# 源码检查统一入口（样式 + Doxygen；每次 just build 已随 source_checks 目标跑、
# 只警告。单 parse 共享缓存，--only 只过滤规则求值不影响解析）。透传参数见
# tools/checks/main.py --help（--only style|doc / --strict / --max-gap N /
# --file-threshold N / --verbose 等）
checks *ARGS="":
    @python "{{ WORKSPACE }}/tools/checks/main.py" --build-dir "{{ BUILD }}" {{ ARGS }}
    @python "{{ WORKSPACE }}/tools/checks/restir_spec_checks.py"
    @python "{{ WORKSPACE }}/tools/checks/cleanroom_gate.py"

# Doxygen 注释检查（= checks --only doc，兼容旧调用位）
doc-check *ARGS="":
    @python "{{ WORKSPACE }}/tools/checks/main.py" --build-dir "{{ BUILD }}" --only doc {{ ARGS }}

# 文件/函数结构检查（= checks --only style，兼容旧调用位）
style-check *ARGS="":
    @python "{{ WORKSPACE }}/tools/checks/main.py" --build-dir "{{ BUILD }}" --only style {{ ARGS }}

# 工具层自检（债-133）：编 imgqa + 跑它的自检 + 编 meshlet_pack。**无引擎、无设备、亚秒级**。
#
# 为什么这条必须存在**且必须有人自动跑**：imgqa / meshlet_pack 都是 EXCLUDE_FROM_ALL，
# `just build` 根本不编它们，编译失败会一直躺着，直到某个人显式跑 `just imgqa` 才发现
# （真实踩过：`clipArmName` 与 `case 11` 撞 duplicate case，潜伏到下次 analytic 才炸）。
# selftest 同理：**只在某个工具里自检的护栏，必须有人自动跑它**（2026-10-09 实测：给判据
# 注册表加两条却没抬 selftest 里写死的总数 ⟹ 护栏本身是红的，而提交者听不见）。
#
# 🔴 本条已进 `just gates`（债-133 的结案形态）。进 gates 的实测代价：imgqa 目标无改动
# **≈0s**、改一个源文件 **3s**、十个 TU 加链接 **5s**、`imgqa selftest` **<1s**。
# 反面先例（本条立项的由来）：刀1 的 ac90a61 把 `deferred_styles` 的读取改成走解析 helper
# ⟹ imgqa 的键名校验器抽不到那种写法 ⟹ **反向误报**一个合法键 ⟹ `imgqa selftest` 异常退出、
# 其后测试一条不跑，潜伏 4 个提交，期间 `just gates` 连编三次全绿。
#
# 注意方向：**checks 本身不去编译 imgqa**——source_checks 是 just build 的内建步骤，
# 检查步骤里再触发编译会形成递归并拖慢每次构建。checks 只要 compile_commands.json
# 里的编译命令（configure 期即导出），imgqa 未构建也能解析它。
tools-check:
    @cmake --build {{ BUILD }} --target imgqa
    @{{ BUILD }}/tools/imgqa/imgqa selftest
    @python3 tools/pyscene_materials_selftest.py
    @cmake --build {{ BUILD }} --target meshlet_pack
    @just lua-stub-check

# 工具层全套 = 上面的自检 + 一遍非严格 checks（改完 tools/ 用这条；收尾验收用 just gates）
build-tools:
    just tools-check
    just checks

# ── Lua 骨架生成（lua_cpp `third_party/lua_cpp/tools/ffi/apigen.py`）──────────────────────────────
# 两个来源、职责不重叠（lua_cpp 的 apigen 设计）：
#   * 语义（脚本名/arity/返回值/可失败/所有权/has_context）= **运行时契约清单**
#     （`build/tools/ffi_contract_dump --dump-contract`；注册表是唯一真相源）；
#   * 参数名 = C++ AST（`tools/physics_script_api.hpp`；函数指针类型里没有名字）。
# 生成物 `tools/lua/physics_demo_api.lua` 是 `---@meta` stub（编辑器补全 / 人读；
# 引擎不加载它）。`sig_dump` 由 lua_cpp 子目录在 libclang 可见时构建；拷到
# `build/` 是让生成物 banner 里的路径保持机器无关（apigen 原样打印 --producer）。
#   just lua-stub         重新生成（改了 FFI 注册点或 api 头之后）
#   just lua-stub-check   重新生成并逐字节比对（进 tools-check = 进 gates）
lua-stub:
    @cmake --build {{ BUILD }} --target ffi_contract_dump play_ffi_contract_dump sig_dump --parallel {{ NPROC }}
    @cp {{ BUILD }}/third_party/lua_cpp/sig_dump {{ BUILD }}/sig_dump
    @LUACPP_BUILD={{ BUILD }} python3 third_party/lua_cpp/tools/ffi/apigen.py stub --header tools/physics_script_api.hpp --stub tools/lua/physics_demo_api.lua --producer tools/ffi_contract_dump --out tools/lua/physics_demo_api.lua
    @LUACPP_BUILD={{ BUILD }} python3 third_party/lua_cpp/tools/ffi/apigen.py stub --header tools/play_script_api.hpp --stub tools/lua/play_demo_api.lua --producer tools/play_ffi_contract_dump --out tools/lua/play_demo_api.lua

lua-stub-check:
    @cmake --build {{ BUILD }} --target ffi_contract_dump play_ffi_contract_dump sig_dump --parallel {{ NPROC }}
    @cp {{ BUILD }}/third_party/lua_cpp/sig_dump {{ BUILD }}/sig_dump
    @LUACPP_BUILD={{ BUILD }} python3 third_party/lua_cpp/tools/ffi/apigen.py stub --header tools/physics_script_api.hpp --stub tools/lua/physics_demo_api.lua --producer tools/ffi_contract_dump --out {{ BUILD }}/physics_demo_api.gen.lua
    @diff -u tools/lua/physics_demo_api.lua {{ BUILD }}/physics_demo_api.gen.lua || { echo "🔴 Lua stub 与运行时契约/AST 不一致（跑 just lua-stub 重新生成）"; exit 1; }
    # P3-play 试玩控制器的第二份 FFI 面：同一条判据，换一份 API（清单来自 play_script 的
    # registerFfi 现量，参数名来自 tools/play_script_api.hpp 的 AST）。少校验一份 = 新 FFI
    # 静默游离在契约对账之外（正是这条门禁存在的理由）。
    @LUACPP_BUILD={{ BUILD }} python3 third_party/lua_cpp/tools/ffi/apigen.py stub --header tools/play_script_api.hpp --stub tools/lua/play_demo_api.lua --producer tools/play_ffi_contract_dump --out {{ BUILD }}/play_demo_api.gen.lua
    @diff -u tools/lua/play_demo_api.lua {{ BUILD }}/play_demo_api.gen.lua || { echo "🔴 试玩 Lua stub 与运行时契约/AST 不一致（跑 just lua-stub 重新生成）"; exit 1; }
    @echo "[lua-stub] 两份生成物（physics_demo / play_demo）与运行时契约清单 + C++ AST 一致"

# 变异工装（Boost.DLL 插件路径，2026-11-15 从 mut_boost_spike 搬进仓库）：改一处 C++ →
# 只重编插件那一个 TU → 秒级出「哪条断言为哪个变异变红」。为什么这条回路成立、它快在哪
# → tools/mutation/README.md（**先读「边界」一节**：红的对象是探针进程，不是 rgl_tests、
# 不是引擎；所以它不进 gates，也不替代任何 tests/ 文件）。
#   just mutation                              跑 9 条示例变异整轮（含两道护栏自检）
#   just mutation -- --list                    列出变异与各自预期红的 (列,断言)
#   just mutation -- --only M6 --repeat 3      只跑模块体变异，取三把读数
#   just mutation -- --baseline                只重编 + 跑基线（确认工装自己没坏）
# 台账（红/绿 + build_ms/host_ms 同一行）→ build/tools/mutation/mutation_ledger.tsv
# 刻意不并进 just gates / tools-check：它的价值是"随手可跑"，挂进门禁就会有人为了绿而改预期。
mutation *ARGS="":
    @cmake --build {{ BUILD }} --target rgl_mutation rgl_mutation_taa
    @python "{{ WORKSPACE }}/tools/mutation/mutate.py" --build-dir "{{ BUILD }}" {{ ARGS }}

# 分层测试覆盖量具（债-15）：rlbase/rlgfx/rlscene/rlframe 哪些模块有 tests/ 消费者。
# **只出数不裁决**：没有阈值、永远不会"红"，补谁不补谁是人的裁决（口径 direct/offline 的
# 唯一真相源 = tools/checks/coverage_layers.py 的模块 docstring，本文不抄）。
#   just coverage           按层汇总表 + 逐模块清单
#   just coverage --json    机器可读形态（自己排序/切片）
# 为什么不并进 just checks：checks 每次 just build 都跑，一张没人裁决的表每次构建都印 =
# 训练人跳过它（噪声判据比没有判据更贵）。但"完全没人跑的工具会静默烂掉"是债-10 同一种病，
# 所以 checks 里留**一行读数** + 扫描面为空报 error，全表按需出。
coverage *ARGS="":
    @python "{{ WORKSPACE }}/tools/checks/coverage_layers.py" {{ ARGS }}

# ─── 护栏接执行者（债-10）───────────────────────────────────────────────────────
# pre-push 钩子 = push 前跑 `just test`（毫秒级无设备回归）。**钩子本体住仓里**
# （tools/hooks/pre-push，可评审、可 diff、跟着分支走），而 .git/hooks/ 不进版本库
# ⟹ 换机器 / 重新 clone / 新建 worktree 之后要再跑一次 install-hooks（这就是"依赖人记得"
#  的本体，能做的只是让"记得"变成一条命令）。
#   just install-hooks             装；已存在的钩子**绝不静默覆盖**（本仓那一位原本是
#                                  Git LFS 的，覆盖 = push 不再上传 LFS 对象）
#   just install-hooks FORCE=1     接管：原钩子另存成 pre-push.local，测试通过后原样接力
#   just pre-push                  当命令跑一遍（不 push）——验收与日常自检用
# 🔴 钩子里只有 just test（构建也只到 --target rgl_tests）：慢钩子 = 人人心跳
#    --no-verify = 护栏死亡。要加东西先进 just test，别直接塞进钩子。
# 与 Git LFS 的相处（实测）：git lfs install 撞上本钩子会**拒绝覆盖**并打印
#   "Hook already exists: pre-push"（它也不礼貌地抢位置）；反过来 git lfs update --force
#   会把本钩子换掉——届时重跑 just install-hooks 即可（幂等，且会重新接上 pre-push.local）。
install-hooks *ARGS="":
    @python "{{ WORKSPACE }}/tools/hooks/install_hooks.py" {{ ARGS }}

pre-push:
    @python "{{ WORKSPACE }}/tools/hooks/pre-push" --no-stdin origin local-dryrun

# 🔴 **五道门禁一条命令，逐条取退出码**（收尾 / 每组验收用）。为什么要有这条：
# `just checks 2>&1 | grep 汇总` 把退出码**吞成 grep 的 0**——管道只返回最后一段的状态，
# 而"0 警告"那行无论有没有 ERROR 都会被 grep 打到（汇总行本身就在），于是红树看起来是绿的。
# 2026-10-14 通宵单实测踩过：据此把一条 3-ERROR 的树 commit 了出去（后 amend 修）。
# 正确姿势要么 `cmd >log 2>&1; echo rc=$?`，要么直接 `just gates`。
#
# 第四步 `tools-check`（债-133）= 编 imgqa / meshlet_pack + 跑 `imgqa selftest`。
# **为什么它必须在门禁里而不是"记得就跑"**：那两个目标都是 EXCLUDE_FROM_ALL，
# 而 imgqa 的 selftest 一旦异常退出会**连带其后所有测试一起不跑**——实测它坏过 4 个提交，
# 期间三道门禁全绿。放 pre-push 钩子里不合适（钩子文档明写"慢钩子 = 人人心跳
# `--no-verify`，别往我身上加东西"），所以进 gates：无改动时实测 ≈0s。
# 第五步 `rtgi-gate-on`（2026-11-01）= 门开冒烟。**为什么它必须在门禁里**：三枚逐位锚
# 全是"门关逐位不变"，门开路径不在任何门里——债-172 结案后实测抓到 counter buffer 缺
# `eStorageBuffer`（VVL 11462、`errors=1`），而当时四步全绿。两个场景：bistro 出厂
# （实时烘焙）+ proc_scene（烘焙 + 天空表 + GT 全链路）。要真设备（缺 = FAIL 不 SKIP，
# 与 test-gpu 同口径）。
# 2026-11-02 追加：门开态**逐位锚**（交付机位）。冒烟的三条 grep 只证明「烘焙跑了 / 拒绝次数对」，
# 证明不了「画出来的像素是那一版」——门开路径此前没有任何逐位落点。锚的换代口径与三枚门关锚相同：
# 有意改画质就连它一起重立并同步还债总账的红线块。
# 🔴 2026-11-06 实时 RTGI + RTAO 转正，本步换形（三处，逐条都是实测逼出来的，不是口径偏好）：
# ① 冒烟不再 `--set rtgi.enabled=true`：出厂已是门开态，裸跑 `just smoke` 测的就是交付配置本身，
#    而**任何 `--set` 都会让曝光带从「自动判定」降级成「只报不判」**（带按出厂交付档标定，
#    tools/smoke.py 的 BAND 段）——带着 --set 跑，「图曝掉了」这一条就没在判。门是否真开着，
#    由下面那条 `Device rtgi gate: … -> enabled=true` 的 grep 守着，不靠 --set 表决心。
# ② 逐位锚改走 `--start-frame 64`（精确帧号）。实时链带时域历史，样本随绝对帧号变，而 `--frames`
#    的口径是「轮询到 frame ≥ N 的下一次收单」= 墙钟决定帧号 ⟹ 出厂图**连跑 6 次出 4 种哈希**。
#    钉住帧号后逐位可复现（当代锚 `649ede97e5f6d2f7…`，2026-11-20 阴影近级 `shadow_lod_near=6` 翻默认（假自遮挡梳齿，369 px）；上一代 `d4e53613…`（F10 相对深度门）；上一代 `4ec90dc1…`；
#    上一代 `a7f66306a94ffb6e…` 是 legacy 尾 + 实时链噪声修复那一版，两次独立进程逐位相同；
#    4 ray 中间档另有读数。转正那一代 `40fc6a8d96c18496…` 曾五次独立进程相同，含 just shot 通路两次）
#    ⟹ 时域档不需要放弃逐位红线，放弃的是「用 /shot 采时域档」这件事。
#    口径缺口已就地补掉：`tools/smoke.py` 的模块 docstring 与 `--frames` help 早就写着「时域档走
#    /shotburst start_frame」，但没有任何调用点传这个字段（regress.py 的 burst 也不传）= 指向
#    不存在的口径。现由 `smoke.py --start-frame` 实现。
# ③ 新增两条 grep 把「实时链在图里」与「AO 走的是 rtao 那条通道」变成机器判据：转正后这两件事
#    从可选门变成了交付路径，此前没有任何东西守它们（缺了只会让画面变样，不会让任何门变红）。
# 🔴 ④ 2026-11-17（用户裁决）：第 373 行那枚**逐位哈希**从 FAIL 降级为 **WARN + 落盘实际哈希**。
#    被推翻的是「逐位不同就红」这半句，不是这枚锚的存在意义。两条事实按实测分开记，别混：
#      · 降级理由落在 `regress ab` 那条路上——出厂档（`--frames` 轮询采集）的同构建地板实测
#        SSIM 0.9957～0.9974（落帧随墙钟漂），逐位判据在那里**每次都可能红**，与改动无关。
#      · 本 recipe 这枚锚走的是 `--start-frame 64`（精确帧号），2026-11-17 当天连采 5 次（floor
#        3 次 + ab 两侧各 2 次）**全部命中 a7f66306a94ffb6e…** ⟹ 钉住帧号的门开档仍逐位可复现。
#        今天它不是红的；WARN 是给"以后不必每次都为末位漂解释一遍"留的余量。
#    因此：① 上面那组 grep（门开 / 烘焙 / restir init+temporal / nrd pack+temporal / rtao / MASK 两条）
#    **仍然硬判**，一条没松；② 逐位面仍打印并进 `build/rgl/.regress/rtgi_gate_on_anchor.tsv`，
#    漂移要留痕而不是消失；③ 「画面到底变没变」交给 `just regress ab --start-frame N`（同会话
#    双构建、SSIM ≥ 档判定、不存 golden）——那才是这批改出来的判定通路。
rtgi-gate-on:
    @if pgrep -cx rgl >/dev/null; then echo "🔴 有残留 rgl 进程（先 pkill）"; exit 1; fi
    @just smoke
    @grep -q "Device rtgi gate: .* -> enabled=true" build/rgl/smoke_run.log || { echo "🔴 门开冒烟没启用 RTGI（出厂 rtgi.enabled 被翻了？）"; exit 1; }
    @grep -q "rtgi: grid bake" build/rgl/smoke_run.log || { echo "🔴 门开冒烟没跑烘焙（errors=0 是假绿）"; exit 1; }
    @grep -q "rtgi restir: init" build/rgl/smoke_run.log || { echo "🔴 出厂 ReSTIR 生产段没进图（rtgi.restir 被翻回 false？）"; exit 1; }
    @grep -q "rtgi restir: temporal" build/rgl/smoke_run.log || { echo "🔴 ReSTIR temporal 没跑（M 窗复用没接）"; exit 1; }
    @grep -q "rtgi: nrd_shape pack" build/rgl/smoke_run.log || { echo "🔴 NRD 形状尾没进图（rtgi.nrd_shape 被翻回 false？）"; exit 1; }
    @grep -q "rtgi: nrd_shape temporal" build/rgl/smoke_run.log || { echo "🔴 NRD temporal 没跑（尾的时域累积没接）"; exit 1; }
    @grep -q "pipeline entry: rtao" build/rgl/smoke_run.log || { echo "🔴 出厂 AO 通道不是 rtao（ao.mode 被翻回 ssao？那档在出厂 GI 下按设计无贡献 = AO 静默消失）"; exit 1; }
    @grep -q "MASK 拒绝 [1-9]" build/rgl/smoke_run.log || { echo "🔴 M1b 阳性锚：bistro 有 10 个 MASK 材质却一次没拒绝（alpha-test 没生效）"; exit 1; }
    @grep -q "MASK alpha 自检 0 违例" build/rgl/smoke_run.log || { echo "🔴 M1b 阳性锚：自检没跑（或没通过）——它判「被接受的表面必须不透明」，实测抓到过 NonUniform 索引缺失（9% 射线读错纹理）"; exit 1; }
    @just shot --name rtgi_gate_on --start-frame 64 >/dev/null
    @h=$(sha256sum build/rgl/screenshots/rtgi_gate_on.png | cut -c1-16); \
    if [ "$h" = "649ede97e5f6d2f7" ]; then echo "[rtgi-gate-on] 门开逐位锚命中 $h…（出厂实时 RTGI + RTAO 在第 64 帧的落点）"; \
    else mkdir -p build/rgl/.regress; \
      printf "%s\t%s\texpect=649ede97e5f6d2f7\tWARN\n" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$h" >> build/rgl/.regress/rtgi_gate_on_anchor.tsv; \
      echo "[rtgi-gate-on] ⚠ 门开逐位锚**不命中**：实际 $h…，期望 649ede97e5f6d2f7… ⟹ **只 WARN 不 FAIL**（2026-11-17 用户裁决：逐位哈希降级为旁证，判定改「SSIM ≥ 标定档」；边界原文见 \`imgqa refuse ssim\`，账 → 债-196）"; \
      echo "[rtgi-gate-on]   实际哈希已记入 build/rgl/.regress/rtgi_gate_on_anchor.tsv（旁证要落盘，别只在终端滚过去）"; \
      echo "[rtgi-gate-on]   🔴 WARN 不等于「锚不用管」：这枚锚守的是「门开路径画出来的是这一版」，上面那组 grep 只证明链跑了。要判「画面变了还是末位漂」→ 同会话双构建加 SSIM：\`just regress ab --start-frame 64\`；确认是有意的画质改动就连同三枚门关锚一起换代，并同步 还债总账 的红线块"; \
    fi
    @rm -f build/rgl/rt_gt_cells.bin
    # proc 场景是 RT pipeline/GT 的最小 harness，**不是**交付臂：2026-11-19 出厂把 ReSTIR 尾
    # （restir/nrd_shape/nrd_split_tail）转默认后，这里必须显式关回 legacy 尾
    # ——proc 配置的 rtgi.realtime=false，而 restir 蕴含 realtime，不关会被蕴含判据拒启动。
    # （`rtgi.denoise.wet_spec_filter` 那枚键已随债-204 摘链删除，不再需要显式关。）
    @just smoke --config-base qa/configs/proc_scene --set rtgi.enabled=true --set rtgi.reference=true \
        --set rtgi.restir=false --set rtgi.nrd_shape=false --set rtgi.nrd_split_tail=false
    @grep -q "Device rt_pipeline gate: .* -> enabled=true" build/rgl/smoke_run.log || { echo "🔴 proc 冒烟没启用 RT pipeline"; exit 1; }
    @grep -q "rtgi: grid bake" build/rgl/smoke_run.log || { echo "🔴 proc 冒烟没跑烘焙"; exit 1; }
    @grep -q "MASK 拒绝 0）" build/rgl/smoke_run.log || { echo "🔴 M1b 反向锚：proc 无 MASK 材质，拒绝次数必须是 0（判 isMask 写错/纹理索引越界）"; exit 1; }
    @test -s build/rgl/rt_gt_cells.bin || { echo "🔴 GT 总传输产物不在场（rtgi.reference 没真跑）"; exit 1; }
    @echo "[rtgi-gate-on] 门开两场景全绿（实时烘焙 + GT 全链路）"

# D 批收尾（债-35 ② / 债-212）：物体速度闭式包络门。它不是「启动冒烟」，是
# 「velocity_rigid_up 第 64 帧的掩膜中位 vy 落在 MOVED_ORACLE 的闭式包络内」（|Δvy| ≤ 0.98 px）；
# 量具 = imgqa attachment-stats，PASS=0 / FAIL=非 0。headless、专用端口 8981+，只收自己 Popen 的 PID。
# 前置 = `just build` 的 BUILD_RC=0（check-run-ready 只查产物在场，不代替编译退出码）。
velocity-check:
    @just check-run-ready
    @python tools/velocity_check.py

gates:
    @echo "[gates] build → test → tools-check → checks --strict → rtgi-gate-on → velocity-check（逐条取退出码，任一红则本条红）"
    @rc=0; for r in build test tools-check "checks --strict" rtgi-gate-on velocity-check; do \
      if just $r >/tmp/rgl_gate.log 2>&1; then echo "  ok   just $r"; \
      else echo "  FAIL just $r —— 日志 /tmp/rgl_gate.log 末 25 行："; tail -25 /tmp/rgl_gate.log; rc=1; fi; \
    done; \
    if [ $rc -eq 0 ]; then echo "[gates] 全绿"; else echo "[gates] 🔴 有门禁红，别 commit"; fi; exit $rc

# 全量编译基准: clean-all + config + 计时编译
profile:
    just clean-all
    just config
    time just build

# 纯编译全量基准
profile-fast:
    just clean
    time just build

# 一键配置并编译 Release
build-release COMPILER="default":
    just config {{ COMPILER }} Release
    just build

# 一键配置并编译 Debug
build-debug COMPILER="default":
    just config {{ COMPILER }} Debug
    just build

# ------------------------------------------------------------------------------
# 2. 运行
# ------------------------------------------------------------------------------

check-run-ready:
    @python -c "import os,sys; \
        b='{{ BUILD }}/rgl'; \
        exe='rgl.exe' if os.name=='nt' else 'rgl'; \
        path=os.path.join(b, exe); \
        cfg=os.path.join(b,'configs','log_level.json'); \
        shaders=os.path.join(b,'generated_shaders'); \
        sys.exit(0) if os.path.isfile(path) else (print('Error: %s not found. Run just build first.' % exe), sys.exit(1)); \
        sys.exit(0) if os.path.isfile(cfg) and os.path.isdir(shaders) else (print('Error: Runtime resources missing. Run just build first.'), sys.exit(1))"

# 运行入口统一 cd 到 build/rgl：程序按相对路径读 configs/*.lua 和
# generated_shaders/*.spv，CWD 必须是该目录。
# 用**绝对路径**给 CreateProcess（Windows 不认 './' 前缀，裸名才会走 PATH 搜索），
# 并把引擎退出码透传——否则引擎崩了 just run 还报 0（与 build 配方同一个坑）。
# Mesa ≥26.2.3 起 RADV 无条件 advertise VK_EXT_descriptor_heap，无需 RADV_EXPERIMENTAL。
run:
    just check-run-ready
    @python -c "import os,sys,subprocess; \
        b='{{ BUILD }}/rgl'; \
        exe=os.path.join(b, 'rgl.exe' if os.name=='nt' else 'rgl'); \
        sys.exit(subprocess.call([exe], cwd=b))"

# 开**程序化场景**的窗口（RTGI 批 2：地面 + 三个盒子 + 同一枚球摆三个位置）。
# 配置目录 = qa/configs/proc_scene，经 RGL_CONFIG_DIR 注入（引擎契约：只覆盖配置目录，
# 资产仍按 CWD 相对解析 → rgl/main.cppm 的 configDir 注释）。
# 🔴 **不进默认场景**：仓库 configs/ 一个字都不改 ⟹ 出厂截图锚与 just smoke 的默认路径
#    逐位不变（这条是硬要求，不是保守：改了默认场景就要重立三枚截图锚）。
# 前提 = qa/configs/proc_scene/runtime.lua 的 `headless = false`（那份 analytic 是 headless 的，
#    直接复制过来开不出窗口）。
# 同一条配方不影响 just smoke / just shot：它们自己把配置铺到 build/rgl/.smoke/ 并**覆写**
#    RGL_CONFIG_DIR，与本配方各自注入各自的（要给这份场景出图：
#    `just shot --config-base qa/configs/proc_scene --name proc_scene`）。
run-procedural:
    just check-run-ready
    @python -c "import os,sys,subprocess; \
        b='{{ BUILD }}/rgl'; \
        cfg=os.path.join('{{ WORKSPACE }}', 'qa', 'configs', 'proc_scene'); \
        exe=os.path.join(b, 'rgl.exe' if os.name=='nt' else 'rgl'); \
        os.path.isdir(cfg) or (print('Error: config dir not found: %s' % cfg), sys.exit(1)); \
        sys.exit(subprocess.call([exe], cwd=b, env=dict(os.environ, RGL_CONFIG_DIR=cfg)))"

# CellMap 编辑器（wx + Vulkan）：wxFrame + CellMap 面板 + 引擎线程渲染到视口。
# 配置目录 = qa/configs/mesh_cell（有 data/cell_map.lua ⟹ 唯一的编辑器接线）；
# doc 由 data/cell_map.lua 装载。面板 = 选择/放置建筑 + 旋转/缩放/适配/层/删除/撤销/重做/跟随。
# 视口左键 = 当前工具，右键拖 = 轨道，滚轮 = 缩放。
# 前提：本机构建时找到了 wxWidgets + GTK3（`just config` 日志里的 "RGL wx editor: enabled"）。
wx-editor:
    just check-run-ready
    @python -c "import os,sys,subprocess; \
        b='{{ BUILD }}/rgl'; \
        cfg=os.path.join('{{ WORKSPACE }}', 'qa', 'configs', 'mesh_cell'); \
        exe='rgl.exe' if os.name=='nt' else 'rgl'; \
        os.path.isdir(cfg) or (print('Error: config dir not found: %s' % cfg), sys.exit(1)); \
        os.chdir(b); \
        sys.exit(subprocess.call([os.path.join('.', exe), '--wx'], env=dict(os.environ, RGL_CONFIG_DIR=cfg)))"

# 开**物理演示**窗口（qa/configs/proc_physics）：塔/球/地面 + 脚本 system。
# 🔴 本目录的 diagnostics.lua 开了 config_reload ⟹ 改 `rgl/data/physics_demo.lua` 下一帧生效
#    （脚本热重载：先拆上次脚本 spawn 的塔/球，再跑新 on_start；实例见 physics_script::reload）。
#    改脚本不需要 `just build`（热载读源树），但下次冷启动仍读 build/rgl/data 的副本——
#    所以长时间改完记得 build 一次。F=投球 / G=推塔 / R=重置（脚本里另有帧号驱动的自动演示）。
run-physics:
    just check-run-ready
    @python -c "import os,sys,subprocess; \
        b='{{ BUILD }}/rgl'; \
        cfg=os.path.join('{{ WORKSPACE }}', 'qa', 'configs', 'proc_physics'); \
        exe=os.path.join(b, 'rgl.exe' if os.name=='nt' else 'rgl'); \
        os.path.isdir(cfg) or (print('Error: config dir not found: %s' % cfg), sys.exit(1)); \
        sys.exit(subprocess.call([exe], cwd=b, env=dict(os.environ, RGL_CONFIG_DIR=cfg)))"

# agent 冒烟 / 截图（一次性配置，**不碰 build/rgl/configs 副本**）：配置铺到
# build/rgl/.smoke/ 经 RGL_CONFIG_DIR 注入，跑完没有"需要复原"的状态；开头回显
# 主机 / GPU / DGC 选路 / 二进制与 SPV 新鲜度 / 副本是否脏（三机轮换先认设备）。
# 判据 = 真出一帧（RPC POST /shot 出图），errors 抓 [error] 级日志行（含 VVL VUID）。
# 🔴 陈旧产物**默认拦下不出图**（SPV 旧于源 / 二进制旧于 .cppm 源 ⟹ rc=1，先 just build）：
#   旧行为只打一行"注意"就照常报 PASS，"改动没编进去"会被读成"改动没效果"（2026-10-19 实测
#   的假阴性）。故意跑现有产物复现问题 → 加 --allow-stale（降级回提示，图仍出但日志留痕）。
#   just smoke                                  冒烟（PASS/FAIL + errors/warnings 计数）
#   just smoke --aa taa                         换抗锯齿档（off|taa|fsr）
#                                               ⚠ 渲染路线**没有开关**（`variant` 键与
#                                               RgGraphVariant 枚举已删，写它 = 启动报错）
#   just shot --name foo --size 1600x900        截图 → build/rgl/screenshots/foo.png
#   just smoke --from-build                     以 build 副本现场为配置基准（默认基准 = 仓库 configs/；
#                                               ⚠ 不豁免陈旧检查——它换的是配置，不是产物）
#   just smoke --sync                           **VVL 同步验证档**（syncval，改 barrier 后跑）
#     开关名 = `VK_LAYER_VALIDATE_SYNC=1`（工具内置，`--syncval` 是同义写法）。hazard 以
#     [error] 落日志 ⟹ 直接计入 errors，判据仍是 errors=0。默认不开：syncval 有实打实 CPU
#     成本，且逐位红线档不需要它（它查"依赖漏没漏"，不查"画面对不对"）。
#     🔴 两个坑（照抄 SDK 文档会踩，2026-10-09 实测）：
#       · 本机 VVL 层清单自述 `validate_sync` **default = false**，而引擎只
#         setPEnabledLayerNames、项目无 vk_layer_settings ⟹ 不开这个 env，同步验证
#         **从来没开过**（"VVL 常开"里同步那一维一直是空的）。
#       · SDK 文档的 `VK_LAYER_ENABLES=VK_ENABLE_SYNCHRONIZATION_VALIDATION` 与
#         `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT` 在本机层清单里
#         **不存在 = no-op**，照抄只会得到"开了也抓不到"的假结论。
#     闸门自身的阳性锚点（怀疑它静默失效时照此重验）→ `tools/smoke.py` docstring 第 3 条。
smoke *ARGS="":
    @python tools/smoke.py smoke {{ ARGS }}

shot *ARGS="":
    @python tools/smoke.py shot {{ ARGS }}

# 构建 NVIDIA headless surface 用的 Vulkan WSI Layer（vendored，MIT；仅 Linux）。
# NVIDIA Linux 驱动不 advertise VK_EXT_headless_surface；NVIDIA 官方说明该扩展只经 layer
# 实现。本层伪造 headless surface + swapchain，使 headless 的 WSI/acquire/present 路径与
# AMD/Intel 一致（性能/时序测量用），产物在 build/wsi-layer/ 下，**不装系统 implicit 层**。
wsi-layer:
    cmake -S "{{ WSI_LAYER_SRC }}" -B "{{ WSI_LAYER_BUILD }}" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_WSI_HEADLESS=ON \
        -DBUILD_WSI_WAYLAND=OFF -DBUILD_WSI_DISPLAY=OFF
    cmake --build "{{ WSI_LAYER_BUILD }}" -j "{{ NPROC }}"

# 在 NVIDIA 上走 WSI Layer 的 headless surface 路径（先 `just wsi-layer`）。
# 与 `just smoke` 的区别只在环境：单 NVIDIA ICD + 显式启用 WSI 层；其余参数原样透传。
smoke-dgpu-wsi *ARGS="":
    @NV_ICD=$(ls /usr/share/vulkan/icd.d/nvidia_icd*.json /etc/vulkan/icd.d/nvidia_icd*.json 2>/dev/null | head -1); \
    if [ -z "$NV_ICD" ]; then echo "Error: nvidia ICD json not found"; exit 1; fi; \
    if [ ! -f "{{ WSI_LAYER_BUILD }}/libVkLayer_window_system_integration.so" ]; then \
        echo "Error: WSI layer not built; run 'just wsi-layer' first"; exit 1; fi; \
    VK_DRIVER_FILES="$NV_ICD" \
    VK_ADD_LAYER_PATH="{{ WSI_LAYER_BUILD }}" \
    VK_INSTANCE_LAYERS=VK_LAYER_window_system_integration \
    python tools/smoke.py smoke {{ ARGS }}

shot-dgpu-wsi *ARGS="":
    @NV_ICD=$(ls /usr/share/vulkan/icd.d/nvidia_icd*.json /etc/vulkan/icd.d/nvidia_icd*.json 2>/dev/null | head -1); \
    if [ -z "$NV_ICD" ]; then echo "Error: nvidia ICD json not found"; exit 1; fi; \
    if [ ! -f "{{ WSI_LAYER_BUILD }}/libVkLayer_window_system_integration.so" ]; then \
        echo "Error: WSI layer not built; run 'just wsi-layer' first"; exit 1; fi; \
    VK_DRIVER_FILES="$NV_ICD" \
    VK_ADD_LAYER_PATH="{{ WSI_LAYER_BUILD }}" \
    VK_INSTANCE_LAYERS=VK_LAYER_window_system_integration \
    python tools/smoke.py shot {{ ARGS }}

# 回归工具（债-09 + 债-46）。🔴 比对算子 2026-11-17 换过一次：判定 = **SSIM ≥ 标定档**，逐位哈希
# 照旧打印但只作旁证（门关档同构建同落帧能出 3–5 种 `.bin` 哈希而 PNG 的 SSIM 恰 1.0 ⟹ 逐位在
# 那条臂上是随机红）。裁决原文与边界 → `imgqa refuse ssim` / 债-196。判据口径与归因四态 →
# `tools/regress.py` docstring：
#   just regress selftest                量具自检（任何判定前也会自动先跑）
#   just regress floor                   同一构建连跑 N 次 = 本机 run-to-run 噪声地板
#   just regress ab                      同会话双构建（工作树 vs --ref，默认 HEAD）+ 归因
#   just regress burst --lag 16          连拍量最小同相位周期（时域位级出口）
#   just regress raw --ref <sha> --start-frame N --attachments a,b    raw 附件面双构建门（债-199 第二半）
#     `--start-frame` / `--attachments` 都必填；四份落帧由 manifest.frame 逐个自证，
#     判定 = `imgqa rawdiff` 的逐附件自校准地板 + 跨臂对拍（实测配方见 regress.py docstring）。
# 三条不可谈：标定档不许现调（要改只能重做「本机地板 + 灵敏度锚点」两个实测）· 不存 golden ·
# 不存基线哈希（--expect 只接受你从文档抄来的前缀）。配置旗标与 just smoke 同源
# （--aa/--size/--clip/--render-scale/…）。需要**分辨得出改动**的档加 `--start-frame N`：
# 不带它 = 落帧随墙钟漂（实测出厂档地板低到 SSIM 0.9974，那种臂本来就量不出小改动）。
regress *ARGS="":
    @python tools/regress.py {{ ARGS }}

# 债-199 第二半的显式入口（等价 `just regress raw ...`，只是不用记子命令名）。
# 实测过的 split 门关档 12 枚附件配方 = tools/regress.py docstring「债-199 第二半」。
regress-raw *ARGS="":
    @python tools/regress.py raw {{ ARGS }}

# 债-175 验收线量具（辐照度域）：三带增益 → (k, 像素变化, 最大 LSB, 均值亮度) 对照表。
# 口径与"为什么只报数不判可见性"写死在 tools/rtgi_band_threshold.py 的 docstring，要点：
#   just band-threshold --selftest          量具自检（无引擎、无设备，毫秒级）
#   just band-threshold                     全表（3 带 × 9 档 × 正负两侧 + 参考 + 回恒等复核）
#   just band-threshold --bands l1 --gains 0.05   只跑一条带的一档
# 实测（本机 2026-10-29）：全表 ≈2.5 分钟、四档 ≈30 秒。**单进程**跑法（一次启动 + 改配置
# 热重载 + RPC /shot，驱动 = tools/cfgscan.py）；早期版本每档重开一次进程，同一张表要 8.1 分钟
# ——引擎启动占 12.1s 而每拍只占 0.29s。旋钮因此**必须**可热重载（护栏 = checks §17）。
# 🔴 退出码只钉结构性事实（逐位可复现 / k 非递减 / 恒等档为 0 且不出声 / 每档接线出声 /
# 回显 == 请求值 / 切回恒等逐位复原），**不钉可见性阈值**——带阈值的相似度会被谈到通过为止
# （imgqa refuse），那条线由 owner 拍（读数表 → docs/rtgi_gt_参考路径追踪.md §5j）。
band-threshold *ARGS="":
    @python tools/rtgi_band_threshold.py {{ ARGS }}

# CPU 分布账重测（债-02 / 债-20 / 债-30 的读数来源）。口径写死在 tools/cpu_baseline.py：
#   just cpu                                       全部臂（default/no-vvl/shadow-off/izb-off/scale-half）
#   just cpu --arms default,no-vvl                 只跑两臂（改渲染后的最小验收）
#   just cpu --arms default --repeat 4             同配置连跑 4 次 → 逐指标噪声带（债-112）
#   just cpu --json f.json                         落读数     --compare f.json  逐项对差
#   just cpu --list-arms                           臂表现读口（**别在文档里抄臂表**）
# 三条不可谈：单实例串行（争用 = 读数作废）· 退出走 RPC /quit 不走截图（截图帧的回读落在
# drawFrame 区间内）· 主口径 p50。读数必须绑机器 + 绑 VVL 档（no-vvl 臂就是为这条设的）。
cpu *ARGS="":
    @python tools/cpu_baseline.py {{ ARGS }}

# 核显运行（Linux AMD 集显，原生渲染，无 offload）
# 必须用 VK_DRIVER_FILES 隐藏 NVIDIA ICD —— 设备评分器默认选 dGPU（分数更高）
run-igpu:
    just check-run-ready
    @RADV_ICD=$(ls /usr/share/vulkan/icd.d/radeon_icd.*.json /etc/vulkan/icd.d/radeon_icd.*.json 2>/dev/null | head -1); \
    if [ -z "$RADV_ICD" ]; then \
        echo "Error: radeon ICD json not found (Linux-only recipe)"; \
        exit 1; \
    fi; \
    (cd {{ BUILD }}/rgl && VK_DRIVER_FILES="$RADV_ICD" ./rgl)

# 独显运行（Linux NVIDIA prime offload；provider 编号绑机器——默认 3 = 本机 dGPU 的
# offload provider 编号，换机用 RGL_DGPU_PROVIDER 覆盖，债-29 三机轮换）
# 必须用 VK_DRIVER_FILES 隐藏 radeon ICD —— prime offload 环境变量对 Vulkan 设备枚举无过滤作用
# （实测：NV_optimus 层激活后设备列表仍是 iGPU+dGPU 两个，选择完全取决于应用内打分器）
run-dgpu:
    just check-run-ready
    @NV_ICD=$(ls /usr/share/vulkan/icd.d/nvidia_icd*.json /etc/vulkan/icd.d/nvidia_icd*.json 2>/dev/null | head -1); \
    if [ -z "$NV_ICD" ]; then \
        echo "Error: nvidia ICD json not found"; \
        exit 1; \
    fi; \
    (cd {{ BUILD }}/rgl && VK_DRIVER_FILES="$NV_ICD" \
        __NV_PRIME_RENDER_OFFLOAD=1 \
        __NV_PRIME_RENDER_OFFLOAD_PROVIDER="${RGL_DGPU_PROVIDER:-3}" \
        __GLX_VENDOR_LIBRARY_NAME=zink \
        __VK_LAYER_NV_optimus=NVIDIA_only \
        ./rgl)

# 独显运行（Linux Intel dGPU，anv 驱动）
# 必须用 VK_DRIVER_FILES 只留 intel ICD —— 设备评分器默认选分数更高的 dGPU（RTX 5090）
# 要求 mesa >= 26.2：anv 自 26.2 起默认启用 VK_EXT_descriptor_heap（本项目核心扩展）；
# 26.1 及以下会在设备创建期抛 VK_ERROR_EXTENSION_NOT_PRESENT 后报错退出
run-intel:
    just check-run-ready
    @INTEL_ICD=$(ls /usr/share/vulkan/icd.d/intel_icd.*.json /etc/vulkan/icd.d/intel_icd.*.json 2>/dev/null | head -1); \
    if [ -z "$INTEL_ICD" ]; then \
        echo "Error: intel ICD json not found (Linux-only recipe)"; \
        exit 1; \
    fi; \
    (cd {{ BUILD }}/rgl && VK_DRIVER_FILES="$INTEL_ICD" ./rgl)

# ─── FSR 3.1.4 vendor（third_party/fsr，见 docs/phase14_plan.md）─────────────────
# 排列产物 = 生成一次、签进仓库、构建开头比对（与 just reflect + reflection_check 同构）。
# 判据分工：fsr-check 只比哈希（秒级）；真编译 2560 次 glslang 要 ~27 s，人触发。
#   just fsr-blobs              重生成 blobs/*.h（改 vendor 的 shader 契约后）
#   just fsr-check              SHA1 护栏 + 反射名对账（CI/提交前）
#   just fsr-smoke              构建并执行「最小设备 + 单 pass」冒烟（要真设备 + VVL）
fsr-blobs *ARGS="":
    @python "{{ WORKSPACE }}/third_party/fsr/tools/gen_ffx_shader_blobs.py" {{ ARGS }}

fsr-check:
    @python "{{ WORKSPACE }}/third_party/fsr/tools/gen_ffx_shader_blobs.py" --check

# EXCLUDE_FROM_ALL 的 target，故不进 just build 的运行路径；复用 build/ 的现成配置
# （没配置过就先 just config）。判据 = 两帧 ContextDispatch 全部 dispatched + executed
# 且 VVL 无白名单外报错（白名单逐条根因 → third_party/fsr/PATCHES.md）。
fsr-smoke:
    @cmake --build {{ BUILD }} --target fsr_smoke -j {{ NPROC }}
    {{ BUILD }}/third_party/fsr/fsr_smoke

# 合成靶实验台（批 14.5 时域档发糊根因量化）。判据与诊断补丁说明 → smoke/fsr_lab.cpp 头注释。
# 例：just fsr-lab "--size" "1280x720" "--target" "delta"   ← **参数要各自加引号**；
#     `just fsr-lab -- --size ...` 的常见写法在这里**不生效**（`--` 会当成参数传进去）。
fsr-lab *ARGS="":
    @cmake --build {{ BUILD }} --target fsr_lab -j {{ NPROC }}
    {{ BUILD }}/third_party/fsr/fsr_lab {{ ARGS }}

# ------------------------------------------------------------------------------
# 3. 清理
# ------------------------------------------------------------------------------

clean:
    @python -c "import os,subprocess; \
        b='{{ BUILD }}'; \
        subprocess.call(['cmake','--build',b,'--target','clean']) if os.path.isdir(b) else None"

clean-all:
    @python -c "import os,shutil; shutil.rmtree('{{ BUILD }}', ignore_errors=True)"

all:
    just clean-all
    just build-release
