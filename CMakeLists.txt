cmake_minimum_required (VERSION 3.29)
project("Knodax" LANGUAGES CXX)
# 严格 C++23（-std=c++23，而非 CMake 默认的 gnu++23）。
# 理由不只是洁癖：luacpp（third_party/lua_cpp）显式用 CXX_EXTENSIONS OFF，而 C++20
# modules 的 PCM 会记录方言配置；两侧一个 gnu++23、一个 c++23 时 clang 直接拒绝加载
# （module-file-config-mismatch）。对齐到更严格的一侧，比反过来把 luacpp 拉进 GNU
# 方言正确——本项目没有需要 GNU 扩展的代码。
set(CMAKE_CXX_EXTENSIONS OFF)
option(FMT_UNICODE "Enable Unicode support." ON)
add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
add_compile_options("$<$<C_COMPILER_ID:MSVC>:/utf-8>")
# 项目代码警告面（仅本仓库 TU——第三方以预编译库 + SYSTEM 头进入，不产警告）。
# 2026-09-24：第一方存量警告已清零，-Wall -Wextra + -Werror 默认打开。
option(KDX_WERROR "Treat project warnings as errors (-Werror / MSVC /WX)" ON)
# 阶段 4b：dev-only 训练子系统开关（默认 ON = 开发构建含 kdxsub_training / 训练 SPV / 训练
# plan / 训练单测；OFF = 不建目标/不链/不编训练产物；模块清单登记保留，声明 training 的
# subsystems.lua 解析期响亮失败）。选项住顶层 cache ⟹ kdx/ 与 tests/ 兄弟目录共同可见。
option(KDX_TRAINING "Build dev-only training subsystem (kdxsub_training SHARED + training shaders/plan/tests)" ON)
add_compile_options(
    "$<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Wall;-Wextra>"
    "$<$<CXX_COMPILER_ID:MSVC>:/W4>"
)
# PROBE-FLAG（隔离实验，稍后删）
add_compile_options("$<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wcovered-switch-default>")
# 有意保留的第一方警告抑制：
# - main-attached-to-named-module：main() 放 module main:impl 是 AGENTS 约定（标准合法）
# - missing-designated-field-initializers：部分 designated init（缺字段走默认值）是有意风格
add_compile_options(
    "$<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-main-attached-to-named-module;-Wno-missing-designated-field-initializers>"
)
if(KDX_WERROR)
    add_compile_options(
        "$<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Werror>"
        "$<$<CXX_COMPILER_ID:MSVC>:/WX>"
    )
endif()
# Clang C++ modules reduced BMI：PCM 只序列化接口实际用到的声明（实测 GMF 里 entt/fmt 的
# 模块 PCM 20MB → 0.02MB）。显式加而不依赖 Clang 23 的默认值，防止版本/配置变化悄悄退回
# Full BMI。🔴 必须保持 CMake 单阶段 -fmodule-output 路径；绝不改成 --precompile -o 两阶段
# ——实测 --precompile -o 即使传 -fmodules-reduced-bmi 也产出 Full BMI（PCM 放大 ~10 倍）。
# 护栏 = tools/checks/rules_build.py（核对 CMake 源与 compile_commands 模块命令）。
add_compile_options("$<$<CXX_COMPILER_ID:Clang,AppleClang>:-fmodules-reduced-bmi>")
# MSVC CRT 把 fopen/tmpnam/... 标成 deprecated（建议 *_s 版本）。本仓有意用 C 标准
# 名字（跨平台同一份代码），Windows 侧统一关掉这族警告，否则 -Wdeprecated-declarations
# 在 -Werror 下把 `std::fopen` 变成编译错误。
if(WIN32)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()
# ─── ASan/UBSan 诊断构建（债-140 取证批首次引入；默认 OFF）─────────────────────
# 为什么走 cache 选项、而不是每次手传三串 flags：sanitizer 必须**同时**进编译与链接，
# 且对 C++20 modules 的 BMI 生成一致。手传最容易漏的两处 = 链接器（报缺 asan 符号，还算
# 好发现）与 kdxstd/logger 两个独立库（**编得过、链得过，但那两个 TU 根本没插桩**）——
# 后者产出的是一份"看起来干净"的报告，而它什么都没测。半吊子 ASan 是假绿的标准形态，
# 所以这里把开关做成全有或全无。
# 用法：`just config` 之后 `just asan-on` / `just asan-off`（薄封装 cmake -DKDX_ASAN=…）。
# 🔴 两条使用纪律（写在这里，因为它们的失效形态都是静默的）：
#  ① **不要拿本构建做任何性能读数**——ASan 拖慢 2–5×，且它改变了时序（债-140 这种竞态
#     问题的"没复现"因此不能读成"不存在"）；
#  ② 运行期要 `ASAN_OPTIONS=detect_leaks=0`：vcpkg 依赖是非插桩预编译库，泄漏检测器
#     看不见它们的分配器，会假红。
option(KDX_ASAN "Instrument the WHOLE build with AddressSanitizer + UBSan (diagnostic only; never for timing)" OFF)
if(KDX_ASAN)
    if(MSVC)
        # 显式拒绝而不是静默不生效：/fsanitize=address 的参数面与运行期配置完全不同，
        # 没实测过的路线上跑出来的"干净"是最贵的一种假绿。
        message(FATAL_ERROR "KDX_ASAN 只接 clang/GCC 路线（MSVC 的 /fsanitize=address 未验证过，勿开）")
    endif()
    # -fno-omit-frame-pointer + -g：ASan 报告的栈要能读到函数名与行号，否则等于没栈。
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
    message(STATUS "KDX_ASAN=ON：全构建插桩（address,undefined）——本构建的性能读数一律作废")
endif()

include(${PROJECT_SOURCE_DIR}/cmake/FindClangFormat.cmake)
# Slang 编译器（slangc）：FetchContent 官方预构建，替代 vcpkg shader-slang port（见 cmake/SlangFetch.cmake）
include(${PROJECT_SOURCE_DIR}/cmake/SlangFetch.cmake)
kdx_fetch_slang()

# 🔴 **GLM 宏清单的唯一来源**（住顶层：`kdx/` 与 `tests/` 是兄弟目录，子目录里 set 的变量
# 互相看不见，清单就只能各抄一份——而 glm 是 header-only 模板，宏不一致**不会链接失败**，
# 只会让某些 TU 静默不受管，正是最坏的那种失效）。引用方：`kdx/CMakeLists.txt`（kdxbase
# PUBLIC 逐层传递）、`tests/CMakeLists.txt`（kdx_test_support）。
#   · DEPTH_ZERO_TO_ONE + RADIANS：深度/角度约定必须全项目一致。`frustumBoundingSphere`
#     的近远反推、`projWithDepthRange` 全依赖它们；不一致 = 测试在测另一个函数。
#   · EXPLICIT_CTOR（债-147）：禁 glm 隐式跨类型构造 ⟹ `dvec3 → vec3` 静默收窄、
#     `vec4 → vec3` 静默降维、`make_mat4(double*)` 推出 `mat4x4<double>` 再静默收窄，
#     全部变编译错误。**只拦隐式、不拦显式**（`glm::vec3(dv)` 这类显式 direct-init 不动）。
#     引入理由不是审美：债-147 那类静默掉精度**对相对坐标批 3/4 的主判据「门关逐位不变」
#     结构上失明**（门关态原点恒为 0，收窄不改变任何值 ⟹ 照样逐位绿），编译器是当时唯一
#     还活着的防线。实测成本：生产 8 处 / 测试 0 处（2026-10-25 全量编译读数）。
set(KDX_GLM_DEFINES
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_RADIANS
    GLM_FORCE_EXPLICIT_CTOR)

# ─── 位置无关代码（阶段 4a：内部子系统 shared library）──────────────────────────
# kdxsub_playground (SHARED) 会拉入 kdxbase/kdxgfx/kdxscene/kdxeditor/kdxstd/kdxlogger/
# lua_core 及桥接库的静态对象；静态库默认不带 -fPIC ⟹ 非 PIC 对象进 .so 会链接失败
# （R_X86_64_PC32 relocation）。在此统一开启，所有会被 .so 拉入的目标同一口径，不逐库漏。
# 在全部 add_subdirectory 之前设置；会触发一次全量重编（一次性成本）。
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_subdirectory(kdxstd)
add_subdirectory("./logger")
# 姊妹项目 lua_cpp（git submodule）——配置层 Lua 的唯一 VM。
# EXCLUDE_FROM_ALL = 只构建被 kdxbase 依赖的 lua_core，不构建它的 CLI / spike / 测试。
# -w：第三方实验项目的警告面不进本项目 -Werror（同 basisu 桥的处理惯例）。
# luacpp 默认开 ThinLTO（它自己的构建假设）。本仓 Release 不做 LTO，静态库里留 LLVM
# bitcode 会让链接器报 "file format not recognized" ⟹ 在它配置前把开关关掉。
set(LUACPP_LTO OFF CACHE BOOL "luacpp ThinLTO（Knodax 侧关闭：避免 bitcode 与宿主链接面混用）" FORCE)
# luacpp 的 `lua.vecmath` 单元直接 `#include <glm/glm.hpp>`（它假定宿主提供 glm；
# 单机 Linux 常能从系统路径拿到，vcpkg/Windows 侧拿不到 ⟹ 显式接上 glm::glm）。
find_package(glm CONFIG REQUIRED)
add_subdirectory(third_party/lua_cpp EXCLUDE_FROM_ALL)
target_link_libraries(lua_core PRIVATE glm::glm)

target_compile_options(lua_core PRIVATE -w)
# lua_core 的模块 PCM 也要与 importer 的线程支持开关一致（wx/GTK 带 -pthread）：
# 否则 lua_config.cppm 导入 lua.embed 时 module-file-config-mismatch（实测 2026-11-27）。
if(UNIX)
    target_compile_options(lua_core PUBLIC -pthread)
    target_link_options(lua_core PUBLIC -pthread)
endif()
# 合成 BMI 目标（`lua_core@synth_N`）只继承非警告类编译选项，target 上的 -w 会被丢掉
# ⟹ 用强制包含头在 TU 开头关掉告警（详见该头注释）。
if(MSVC)
    target_compile_options(lua_core PRIVATE
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/cmake/lua_cpp_silence_warnings.h")
else()
    target_compile_options(lua_core PRIVATE
        "-include" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/lua_cpp_silence_warnings.h")
endif()
# 关掉 luacpp 的 glibc fortify：发行版 clang 在 -O2 默认 `_FORTIFY_SOURCE=2`，
# `<bits/stdio2.h>` 的 fread 是带 pass_object_size 的 inline 包装。它的调用点被
# 序列化进 `lua.load` 的 BMI 后，在**另一个**（开启 fortify 的）TU 里实例化时
# 会留下 `_Z5freadPvU17pass_object_size1mmP8_IO_FILE` 这种无定义符号 ⟹ 链接失败。
# 让 BMI 里出现的是 libc 的普通 C 符号，跨模块内联就不再依赖 fortify 包装的定义。
target_compile_options(lua_core PRIVATE -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)
# EXCLUDE_FROM_ALL（2026-09-02 编译提速）：反射产物（*_reflection.json +
# generated/*.cppm）已纳入版本控制，日常/全新构建无需重跑反射管线；只有
# slang/schema/模板真变更时，ninja 才按需构建 reflection_tool。默认 ALL
# 构建不再付工具链 ~14s 串行前缀。
add_subdirectory(tools EXCLUDE_FROM_ALL)
# Phase 14 批 14.1：vendor 的 FSR3-upscaler VK 后端（独立静态库，**尚未链进 kdx**，
# 接线是批 14.5）。留在 ALL 里是为了让「编不过」当场暴露，而不是等接线那天。
add_subdirectory(third_party/fsr)
add_subdirectory(kdx)
# 按需挂载的音频插件（独立动态库 + 宿主支持库；放在 kdx/ 之外，不受七层模块清单闸门管辖）
add_subdirectory(plugins/audio)
# RPC 调试/自动化子系统：宿主支持库总建（kdx 运行时降级路径要用），HTTP 插件按选项构建。
# 打包版可 -DKDX_RPC_PLUGIN=OFF 排除插件（少一份攻击面；运行时缺插件只打一条错误日志）。
option(KDX_RPC_PLUGIN "Build the dynamically-loaded RPC debug plugin (disable/exclude for packaged builds)" ON)
add_subdirectory(plugins/rpc)
# 单元测试层（Phase 12 批 12.1）：纯函数/契约测试，无 GPU 无窗口。EXCLUDE_FROM_ALL
# ——不进默认构建序列（测试不是引擎产物，AGENTS.md「kdx 不认识测试」），`just test` 显式构建。
add_subdirectory(tests EXCLUDE_FROM_ALL)



