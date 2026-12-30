# ─── third_party/fsr —— AMD FidelityFX SDK 1.1.4 的 FSR3 Upscaler Vulkan 后端 ─────────
#
# 来源与裁决见 docs/phase14_plan.md §1；vendor/ 是 c6efa6b（= tag v1.1.4）的**include
# 闭包裁剪版**，只留 FSR3-upscaler + VK 后端真正拉到的 95 个文件（原 sdk/ 是 13 MiB
# 全量）。改动全部以 `RGL-PATCH(Pn)` 注释标出，逐条清单见 PATCHES.md。
#
# 为什么不是上游 CMake：sdk/tools/ffx_shader_compiler（排列编译器 ffx_sc）是
# MSVC-only + Windows 预编译 dxc/glslang 库。本目录用自己的 stdlib-only 生成器
# （tools/gen_ffx_shader_blobs.py）产出同符号契约的 blobs/*.h，见该文件头注释。
#
# 本 target **故意不链进 rgl**：批 14.1 的验收是「独立 target 能编出静态库 + 交付路径
# 逐位不变」。接线是批 14.5。

cmake_minimum_required(VERSION 3.29)

find_package(Vulkan REQUIRED)

set(FFX_VENDOR ${CMAKE_CURRENT_SOURCE_DIR}/vendor)
set(FFX_BLOBS  ${CMAKE_CURRENT_SOURCE_DIR}/blobs)

# 排列产物：缺了就明确点名生成器，别让链接期才报缺符号
if(NOT EXISTS ${FFX_BLOBS}/ffx_fsr3upscaler_blob_pool.h)
    message(FATAL_ERROR
        "third_party/fsr/blobs/ 缺失。先跑：python3 third_party/fsr/tools/gen_ffx_shader_blobs.py")
endif()

set(FFX_FSR3UPSCALER_VK_SOURCES
    ${FFX_VENDOR}/src/backends/vk/ffx_vk.cpp
    ${FFX_VENDOR}/src/backends/shared/ffx_shader_blobs.cpp
    ${FFX_VENDOR}/src/backends/shared/blob_accessors/ffx_fsr3upscaler_shaderblobs.cpp
    ${FFX_VENDOR}/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp
    ${FFX_VENDOR}/src/shared/ffx_assert.cpp
    ${FFX_VENDOR}/src/shared/ffx_message.cpp
    ${FFX_VENDOR}/src/shared/ffx_breadcrumbs_list.cpp
    ${FFX_VENDOR}/src/shared/ffx_object_management.cpp
    # RGL-PATCH(P7)：FrameInterpolationSwapchain 未 vendor（§4 明确不做），补显式失败桩
    ${CMAKE_CURRENT_SOURCE_DIR}/port/ffx_swapchain_framegen_stub.cpp
    # P9 的编译期护栏（static_assert-only TU）：P9 丢了要变成编译失败，不能等 -O2 崩
    ${CMAKE_CURRENT_SOURCE_DIR}/port/ffx_abi_static_checks.cpp
    )

add_library(ffx_fsr3upscaler_vk STATIC ${FFX_FSR3UPSCALER_VK_SOURCES})

target_compile_definitions(ffx_fsr3upscaler_vk PRIVATE FFX_FSR3UPSCALER)

# SYSTEM：vendor 头进 include 面但不产警告（与根 CMakeLists「第三方以 SYSTEM 头进入」
# 的口径一致）。blobs/ 也走 SYSTEM——9 MB 的 hex 数组表，警告面全是它的。
target_include_directories(ffx_fsr3upscaler_vk SYSTEM PUBLIC
    ${FFX_VENDOR}/include
    ${FFX_VENDOR}/src/shared
    ${FFX_VENDOR}/src/backends/shared
    # src/components（不是 .../fsr3upscaler）：blob accessor 用
    # `#include "fsr3upscaler/ffx_fsr3upscaler_private.h"` 的相对形态。
    ${FFX_VENDOR}/src/components
    ${FFX_VENDOR}/src/components/fsr3upscaler
    ${FFX_BLOBS})

target_link_libraries(ffx_fsr3upscaler_vk PUBLIC Vulkan::Vulkan)
if(NOT WIN32)
    # vendor 用了 log2/exp2/sinf/... ；Linux 上 libm 要显式链
    target_link_libraries(ffx_fsr3upscaler_vk PUBLIC m)
endif()

# 根 CMakeLists 全局加了 -Wall -Wextra -Werror。vendor 代码的**风格类**警告不该由我们背账，
# 所以先整块 -Wno-error；但**"这是 bug、不是风格"那一类必须重新提升回 error**——
# 顺序敏感：后出现的 `-Werror=<名>` 覆盖前面的 `-Wno-error`。
#
# 为什么必须有这一段（P14 的直接教训）：host 侧非限定 `abs(float)` 落到 `::abs(int)`
# （Lanczos LUT 退化成阶跃 ⟹ 时域档发糊），clang **默认就发** `-Wabsolute-value`，
# 被整块 `-Wno-error` 降级成"打印了没人读"。一条能让构建失败的信号，胜过任何事后判据。
#
# 入选判据（两条都要满足，加旗前逐条**实测**）：① 诊断的是**错误**而非风格/可移植性偏好；
# ② **当前 vendor 树零命中**（否则本改动自己就把构建点着）；③ 该旗名在本编译器**存在**——
# 不存在的旗会每次编译刷一条 `-Wunknown-warning-option`，而"每次刷、没人读"正是 P14 的失败模式，
# 宁可不要这条旗。（实测：`maybe-uninitialized` / `nonnull-compare` 是 GCC 专有，已单独 gate。
# 探针坑：clang 对未知 `-Werror=X` 只**警告**不失败，靠退出码探测会漏判，必须读 stderr。）
set(FFX_BUG_CLASS_WARNINGS
    -Werror=absolute-value              # 浮点实参传给整数 abs()（= P14 本体）
    -Werror=uninitialized
    -Werror=init-self
    -Werror=array-bounds
    -Werror=sizeof-array-div
    -Werror=sizeof-pointer-memaccess
    -Werror=int-in-bool-context
    -Werror=varargs
    -Werror=return-type)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    list(APPEND FFX_BUG_CLASS_WARNINGS -Werror=maybe-uninitialized -Werror=nonnull-compare)
endif()

target_compile_options(ffx_fsr3upscaler_vk PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Wno-error;-g>
    # vendor 是上游代码，**风格类**警告不由我们背账（上面 `-Wno-error` 就是这个意思）。
    # `-Wcovered-switch-default` 在 vendor 树实测命中 14 处（上游 switch 已穷尽仍写 default，
    # 纯风格），而 `-Wno-error` 只降级不消音 ⟹ 每次构建刷 14 条没人读的警告，正是本文件头注释
    # 点名的失败模式，所以直接消掉。第一方那 10 处穷尽 switch 由根 CMakeLists 的该旗守着。
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-covered-switch-default>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:${FFX_BUG_CLASS_WARNINGS}>
    $<$<CXX_COMPILER_ID:MSVC>:/WX->)

if(NOT WIN32)
    # RGL-PATCH(P3) 的载体：MSVC 安全 CRT（*_s）替身，只 force-include 进本 target。
    target_compile_options(ffx_fsr3upscaler_vk PRIVATE
        -include ${CMAKE_CURRENT_SOURCE_DIR}/compat/ffx_posix_compat.h)
endif()

# ── RGL-PATCH(P15)：dev-only oracle 变体（同一 vendor 源码面 + FFX_RGL_FSR_DUMP）──────
# 交付库 `ffx_fsr3upscaler_vk` 不带这个宏 ⟹ 钩子代码/符号根本不编译（不是运行期判空）。
# EXCLUDE_FROM_ALL：只有 `fsr_oracle` 夹具链接；不进 `just build`。vendor 树保留
# （2026-12-30 用户裁决：frame generation 后续复用）⟹ 本 target 与 P15 观测缝保留作
# 对照/oracle；将来退役 vendor 时再一起删。配置项与交付 target **逐项同款**（同一源码面
# 的唯一差别就是这一枚宏），照抄是为了不让两个构建的警告面漂。
add_library(ffx_fsr3upscaler_vk_oracle STATIC EXCLUDE_FROM_ALL ${FFX_FSR3UPSCALER_VK_SOURCES})
target_compile_definitions(ffx_fsr3upscaler_vk_oracle PRIVATE FFX_FSR3UPSCALER FFX_RGL_FSR_DUMP)
target_include_directories(ffx_fsr3upscaler_vk_oracle SYSTEM PUBLIC
    ${FFX_VENDOR}/include
    ${FFX_VENDOR}/src/shared
    ${FFX_VENDOR}/src/backends/shared
    ${FFX_VENDOR}/src/components
    ${FFX_VENDOR}/src/components/fsr3upscaler
    ${FFX_BLOBS})
target_link_libraries(ffx_fsr3upscaler_vk_oracle PUBLIC Vulkan::Vulkan)
if(NOT WIN32)
    target_link_libraries(ffx_fsr3upscaler_vk_oracle PUBLIC m)
endif()
target_compile_options(ffx_fsr3upscaler_vk_oracle PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Wno-error;-g>
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-covered-switch-default>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:${FFX_BUG_CLASS_WARNINGS}>
    $<$<CXX_COMPILER_ID:MSVC>:/WX->)
if(NOT WIN32)
    target_compile_options(ffx_fsr3upscaler_vk_oracle PRIVATE
        -include ${CMAKE_CURRENT_SOURCE_DIR}/compat/ffx_posix_compat.h)
endif()

# ── 产物护栏（与 generated/*.cppm + reflection_check 同构）──────────────────────
# 判据 = 「生成物的输入变了、产物没重生成」→ 出声。跑生成器要 27 s，构建开头只做
# 哈希比对；真正的重生成是 `just fsr-blobs`（人触发，产物随改动一起提交）。
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_custom_target(fsr_blobs_check
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_ffx_shader_blobs.py --check
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "FSR shader 排列产物 SHA1 护栏"
    VERBATIM)

# ── 最小设备 + 单 pass 冒烟（批 14.1 第一个里程碑，见 smoke/fsr_smoke.cpp 头注释）────
# EXCLUDE_FROM_ALL：要真设备，不该在 `just build` 里跑；`just fsr-smoke-vendor` 显式构建并执行
# （vendor 对照；自家 shader 契约探针 = `just fsr-smoke`）。
add_executable(fsr_smoke EXCLUDE_FROM_ALL ${CMAKE_CURRENT_SOURCE_DIR}/smoke/fsr_smoke.cpp)
target_link_libraries(fsr_smoke PRIVATE ffx_fsr3upscaler_vk Vulkan::Vulkan)
target_compile_options(fsr_smoke PRIVATE $<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Wno-error;-g>)

# ── 合成靶实验台（批 14.5 诊断：时域档发糊根因量化，见 smoke/fsr_lab.cpp 头注释）────
# 同为 EXCLUDE_FROM_ALL（要真设备）；`just fsr-lab` 显式构建并执行。
add_executable(fsr_lab EXCLUDE_FROM_ALL ${CMAKE_CURRENT_SOURCE_DIR}/smoke/fsr_lab.cpp)
target_link_libraries(fsr_lab PRIVATE ffx_fsr3upscaler_vk Vulkan::Vulkan)
target_compile_options(fsr_lab PRIVATE $<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Wno-error;-g>)

# ── 逐 pass oracle 夹具（阶段 2，RGL-PATCH(P15)）──────────────────────────────────────
# EXCLUDE_FROM_ALL：只链 oracle 变体（带 FFX_RGL_FSR_DUMP），交付库 ffx_fsr3upscaler_vk
# 不参与本目标 ⟹ 交付构建零钩子。`just fsr-oracle` 显式构建并执行；vendor 树保留
# （frame generation 复用）⟹ 本 target 与 oracle_* 夹具保留供对照/后续 frame generation。
add_executable(fsr_oracle EXCLUDE_FROM_ALL ${CMAKE_CURRENT_SOURCE_DIR}/smoke/fsr_oracle.cpp)
target_link_libraries(fsr_oracle PRIVATE ffx_fsr3upscaler_vk_oracle Vulkan::Vulkan)
target_compile_features(fsr_oracle PRIVATE cxx_std_20)
target_compile_definitions(fsr_oracle PRIVATE FFX_RGL_FSR_DUMP)
target_include_directories(fsr_oracle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/smoke)
target_compile_options(fsr_oracle PRIVATE $<$<CXX_COMPILER_ID:Clang,GNU,AppleClang>:-Wno-error;-g>)
