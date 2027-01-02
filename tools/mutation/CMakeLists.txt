# tools/mutation/ —— Boost.DLL 变异工装（host 探针 + 单 TU 插件）
#
# ## 为什么这是一条缝（拆目录的判据 = 依赖方向，不是"哪个目录有空位"）
# 本目录的两个 target 与 tools/ 里既有的工具链**零共享依赖面**：
#  · `kdx_mutation`（host）只吃 Boost 头 + libdl，不碰 slang / inja / nlohmann / lua_core；
#  · `kdx_mutation_taa`（插件）只吃 **kdxbase 一个库**（被测模块 taa_jitter 所在层）+ glm 头。
# 混进 tools 主清单会让"变异工装"继承 reflection_tool 的依赖面（slang 预构建包缺失时
# 那套 WARNING / 条件编译），而它跟着色器反射没有任何关系。
#
# ## 为什么不进 ALL / 不进 just gates
# 本目录随 tools/ 继承 EXCLUDE_FROM_ALL；`just gates` 不动它（用户划的边界）。
# 理由不是"跑得慢"，是**红的对象不同**：这套件红的是"探针进程里的这两列实现"，
# **不是** `kdx_tests`、**不是**引擎。把它当回归网挂进门禁，会把一条快速 oracle 伪装成
# 判据（详 README.md「边界」）。触发方式 = `just mutation`。
#
# ## 三道机制（写在这里，不在注释里）
#  1. 构建签名：`mut_sig_generated.h` 由 mut_sig.py 在**构建期**按三份源码内容算出
#     （DEPENDS 里那三份就是签名输入）→ 宿主比对不符即硬失败，"改了源码没重编"不出绿。
#  2. 插件 target 只链 kdxbase ⟹ `cmake --build --target kdx_mutation_taa` 永远不会
#     把 `kdx_tests` / `kdx` 拉进构建图（这条是"快"的全部来源，别改成链 kdx_tests）。
#  3. 被测模块源在 `add_custom_command(DEPENDS)` 里显式登记 ⟹ 改模块体必然触发签名头
#     重算 + 插件重编，不依赖"记得敲 clean"。
find_package(Boost REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

if(NOT TARGET Boost::headers)
    message(FATAL_ERROR
        "找不到 Boost::headers（boost-dll 是头文件库，靠它取 include）。"
        "先确认 vcpkg.json 里有 boost-dll 且依赖已装好（just config）。")
endif()

# 被测模块 = kdxbase 的叶子纯模块（import 面只有 kdxstd；tests/test_taa_jitter.cppm 在守它）。
# 挑靶子的判据写死在这里而不是散在文档里：换被测模块 = 改这一行 + 插件的转调函数。
set(KDX_MUTATION_TARGET_MODULE "${CMAKE_SOURCE_DIR}/kdx/base/render_math/taa_jitter.cppm")
if(NOT EXISTS "${KDX_MUTATION_TARGET_MODULE}")
    message(FATAL_ERROR "变异靶子模块不存在：${KDX_MUTATION_TARGET_MODULE}")
endif()

set(KDX_MUTATION_SIG_HEADER "${CMAKE_CURRENT_BINARY_DIR}/mut_sig_generated.h")

# 签名头的输入清单 == mutate.py 里 sig_paths() 的清单（两边必须一致，否则宿主永远报签名不符；
# 唯一实现是 mut_sig.py，本处只列文件，不重述算法）。
add_custom_command(
    OUTPUT "${KDX_MUTATION_SIG_HEADER}"
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/mut_sig.py"
        --out "${KDX_MUTATION_SIG_HEADER}"
        --sources
        "${CMAKE_CURRENT_SOURCE_DIR}/plugin_taa_jitter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/mut_iface.hpp"
        "${KDX_MUTATION_TARGET_MODULE}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/mut_sig.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/plugin_taa_jitter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/mut_iface.hpp"
        "${KDX_MUTATION_TARGET_MODULE}"
    COMMENT "mut_sig: 按源码内容计算插件构建签名"
    VERBATIM
)

# ─── 宿主：Boost.DLL 加载插件、跑断言（一次编好，之后每轮变异都不碰它）────────────
add_executable(kdx_mutation host.cpp)
target_compile_features(kdx_mutation PRIVATE cxx_std_23)
# BOOST_DLL_USE_STD_FS：boost 1.91 起 boost::dll 默认不再纯头文件，不加就要链 boost_filesystem。
target_compile_definitions(kdx_mutation PRIVATE BOOST_DLL_USE_STD_FS)
target_link_libraries(kdx_mutation PRIVATE Boost::headers ${CMAKE_DL_LIBS})

# ─── 插件：一个 TU（direct = 转调 kdxbase 里那份 / mirror = 自带抄本）───────────────
add_library(kdx_mutation_taa SHARED
    plugin_taa_jitter.cpp
    "${KDX_MUTATION_SIG_HEADER}"  # 只为把它挂进依赖图（签名变 → 本 TU 重编）
)
target_compile_features(kdx_mutation_taa PRIVATE cxx_std_23)
target_include_directories(kdx_mutation_taa PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
# 只链 kdxbase：被测模块的 BMI 由 CMake 的模块扫描按 import 闭包给出，glm / KDX_GLM_DEFINES
# 经 kdxbase 的 PUBLIC 传下来（顶层清单是唯一来源，这里不重列宏）。
target_link_libraries(kdx_mutation_taa PRIVATE kdxbase)
