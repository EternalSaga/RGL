# ─── Slang 编译基础设施（SLANG_FLAGS 契约 + compile_slang/kdx_shader）──────────
# 由 kdx/CMakeLists.txt include；根 CMakeLists 须已 kdx_fetch_slang()。
#
# ─── Scalar Block Layout 项目策略（Phase 4 定案）────────────────────────────
# 所有 slangc 编译（反射 + SPV）统一加 -fvk-use-scalar-layout：push constant 用
# scalar（C 自然）布局而非 GLSL 标准布局。收益：C++ struct（glm 自然对齐 4）与
# shader 逐字段偏移天然一致、零 padding、DrawArgs（Phase 4 时 100B——标准布局下需 112B + 2 段
# padding；Phase 7b+ bindless 化后 4B 仅 objectIndex，策略不变）。前提：scalarBlockLayout feature 已启用（features_config.json，
# VkPhysicalDeviceVulkan12Features，validateFeatures 校验）——feature 未启用时
# scalar 布局的 push constant 行为未定义。
# 唯一声明点 = SLANG_FLAGS：反射与 SPV 任何一处 flag 不一致 = 运行时布局错配的隐蔽
# bug（如仅 SPV 侧丢 flag → 反射按 scalar 而 SPV 标准布局错配（当年 100B vs 112B），零报错）。
# 新增 slangc 调用点必须引用本变量，禁止内联重复（generator 的 standardLayoutInfo
# 同步为 scalar 对齐，tools/generator.cppm，并用反射 binding.offset 交叉校验）。
include_guard()

if(NOT SLANGC_EXECUTABLE OR NOT EXISTS "${SLANGC_EXECUTABLE}")
    message(FATAL_ERROR "SLANGC_EXECUTABLE 不可用：根 CMakeLists.txt 须在 add_subdirectory(kdx) 前 include(cmake/SlangFetch.cmake) 并调用 kdx_fetch_slang()")
endif()
if(NOT DEFINED KDX_SLANG_VERSION OR "${KDX_SLANG_VERSION}" STREQUAL "")
    set(KDX_SLANG_VERSION "unknown")
endif()
if(NOT DEFINED KDX_SLANG_SOURCE)
    set(KDX_SLANG_SOURCE "unknown")
endif()
message(STATUS "找到 Slang 编译器: ${SLANGC_EXECUTABLE}（版本 ${KDX_SLANG_VERSION}；来源 ${KDX_SLANG_SOURCE}）")

set(SLANG_FLAGS
    -target spirv
    -capability spvDescriptorHeapEXT
    -profile sm_6_6+spirv_1_6
    -fvk-use-scalar-layout
)
# 空格串版：reflection_tool slang 的 --flags 单串参数（boost 不吞 dash 参数，工具端 split）。
# 与 SLANG_FLAGS 同源（string(REPLACE) 派生，非第二声明点）。
string(REPLACE ";" " " SLANG_FLAGS_STR "${SLANG_FLAGS}")
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
file(MAKE_DIRECTORY ${GEN_DIR})

# ─── Shader 编译配方登记（批 7：单一来源，热重载清单的输入）──────────────────
# 四个对外函数（kdx_shader / _specialize / _defined / _defined2）在生成编译规则的
# 同时把 (src, out_stem, extra_flags) 追加到全局属性 KDX_SHADER_RECIPES。同一次
# configure 里 kdx_write_shader_recipes() 把它写成基础配方 TSV；构建期
# tools/gen_shader_manifest.py 再并入 SLANG_FLAGS（#COMMON 行）与 import 闭包，
# 生成 machine-readable 的 shader_manifest.tsv。任何 kdx_shader* 新调用自动进清单，
# 不需要在别处再登记一份（单一来源）。
#
# 记录形态 = `${src}|${out_stem}|${extra_flags}`：
#   · src / out_stem 是标识符短名，flags 只含 `-`/字母/数字/空格/下划线/点，三者都不会
#     出现 `|`；登记时校验字段不含分隔符、tab 与换行。
#   · extra_flags 先把 CMake 列表分号 string(REPLACE) 成空格串，避免被全局属性列表
#     （本身以 `;` 分隔）再拆散。
set(KDX_SHADER_RECIPE_SEP "|")

# 内部：登记一条 shader 编译配方（字段校验 + 追加全局属性）。
function(_kdx_record_shader_recipe src out_stem extra_flags)
    string(REPLACE ";" " " _flags "${extra_flags}")
    if("${src}" STREQUAL "" OR "${out_stem}" STREQUAL "")
        message(FATAL_ERROR "kdx shader 配方登记失败：src/out_stem 不能为空")
    endif()
    foreach(_field "${src}" "${out_stem}" "${_flags}")
        string(FIND "${_field}" "${KDX_SHADER_RECIPE_SEP}" _sep_pos)
        string(FIND "${_field}" "\t" _tab_pos)
        string(FIND "${_field}" "\n" _nl_pos)
        if(NOT _sep_pos EQUAL -1 OR NOT _tab_pos EQUAL -1 OR NOT _nl_pos EQUAL -1)
            message(FATAL_ERROR
                "kdx shader 配方登记失败：字段含保留分隔符（'${KDX_SHADER_RECIPE_SEP}'/TAB/换行）: ${_field}")
        endif()
    endforeach()
    set_property(GLOBAL APPEND PROPERTY KDX_SHADER_RECIPES
        "${src}${KDX_SHADER_RECIPE_SEP}${out_stem}${KDX_SHADER_RECIPE_SEP}${_flags}")
endfunction()

# 调用：kdx_write_shader_recipes(<out_file>)
# 在全部 kdx_shader* 声明完成后调用一次：写基础配方 TSV。格式（每行）：
#   #COMMON<TAB><SLANG_FLAGS_STR>          ← 与 CMake SLANG_FLAGS 同源，绝不抄进脚本
#   <src><TAB><out_stem><TAB><extra_flags>
# 注释行与空行被 tools/gen_shader_manifest.py 跳过。空清单直接 FATAL（生成链失效
# 不应静默产出一个空 manifest）。
function(kdx_write_shader_recipes out_file)
    get_property(_recipes GLOBAL PROPERTY KDX_SHADER_RECIPES)
    if(NOT _recipes)
        message(FATAL_ERROR "kdx_write_shader_recipes：KDX_SHADER_RECIPES 为空（尚未声明任何 kdx_shader*？）")
    endif()
    set(_content "# shader 编译基础配方 —— cmake/KdxSlang.cmake 的 kdx_write_shader_recipes() 在 configure 期生成，勿手改。\n")
    string(APPEND _content "# 首行 #COMMON 携带 SLANG_FLAGS_STR 空格串（与 SLANG_FLAGS 同源）；每行 src<TAB>out_stem<TAB>extra_flags。\n")
    string(APPEND _content "#SLANGC\t${SLANGC_EXECUTABLE}\n")
    string(APPEND _content "#SLANG_VERSION\t${KDX_SLANG_VERSION}\n")
    string(APPEND _content "#SLANG_SOURCE\t${KDX_SLANG_SOURCE}\n")
    string(APPEND _content "#COMMON\t${SLANG_FLAGS_STR}\n")
    foreach(_record IN LISTS _recipes)
        string(REPLACE "${KDX_SHADER_RECIPE_SEP}" "\t" _line "${_record}")
        string(APPEND _content "${_line}\n")
    endforeach()
    get_filename_component(_out_dir "${out_file}" DIRECTORY)
    file(MAKE_DIRECTORY "${_out_dir}")
    file(WRITE "${out_file}" "${_content}")
    list(LENGTH _recipes _count)
    message(STATUS "shader 编译配方：已登记 ${_count} 条 → ${out_file}")
endfunction()

# ─── 内部：compile_slang / compile_slang_imports 共用的 add_custom_command 形状 ───
# 参数：SHADER_SOURCE OUT_SPV_PATH OUT_VAR
# 额外输入从**调用方作用域变量**读：
#   _slang_include_dirs（分号列表）、_slang_extra_deps（分号列表）
#   _slang_extra_flags（分号列表，可为空）——`-specialize <类型>` 这类逐产物 flag
#   _slang_out_stem（产物基名，不含 .spv；空 = 用源文件名）
# 🔴 为什么不把它们做成函数参数：CMake 的 ARGN 本身是分号分隔的列表，带分号的列表参数
#    在函数里会被再拆一次，`list(GET ARGN 4 OUT_VAR)` 会取到某个依赖文件而不是变量名
#    （2026-11-10 实测踩过，症状是 SPV 输出变量为空、custom command 根本没生成）。
function(_compile_slang_command SHADER_SOURCE OUT_SPV_PATH OUT_VAR)
    get_filename_component(SHADER_ABS ${SHADER_SOURCE} ABSOLUTE)
    get_filename_component(SHADER_FULL_NAME ${SHADER_SOURCE} NAME)
    if(NOT EXISTS ${SHADER_SOURCE})
        message(FATAL_ERROR "【Slang 编译错误】找不到该 Shader 文件: ${SHADER_SOURCE}")
    endif()
    if(DEFINED _slang_out_stem AND NOT "${_slang_out_stem}" STREQUAL "")
        set(SPV_NAME "${_slang_out_stem}.spv")
    else()
        string(REPLACE ".slang" ".spv" SPV_NAME "${SHADER_FULL_NAME}")
    endif()

    set(OUTPUT_SPV "${GEN_DIR}/${SPV_NAME}")

    # `-I` 逐目录展开（不能拼成一个带空格的字符串：VERBATIM 下那会变成一个参数）。
    set(INCLUDE_ARGS "")
    foreach(_dir IN LISTS _slang_include_dirs)
        list(APPEND INCLUDE_ARGS -I "${_dir}")
    endforeach()

    # EXTRA_DEPS：本 shader import 的模块文件——只依赖自身时，改共享模块不会触发重编译
    #（model.*.slang import model；2026-08-27 model.slang 改 float4 后 spv 未重编译踩坑）
    add_custom_command(
        OUTPUT ${OUTPUT_SPV}
        COMMAND ${SLANGC_EXECUTABLE} ${SHADER_ABS} ${SLANG_FLAGS}
                ${_slang_extra_flags}
                ${INCLUDE_ARGS}
                -o ${OUTPUT_SPV}
        DEPENDS ${SHADER_ABS} ${_slang_extra_deps}
        COMMENT "Slangc automatically compiling: ${SHADER_FULL_NAME} -> ${SPV_NAME}"
        VERBATIM
    )

    set(${OUT_VAR} ${OUTPUT_SPV} PARENT_SCOPE)
endfunction()

# 调用：compile_slang(SHADER_SOURCE OUT_SPV_PATH [EXTRA_DEPS...])
# 不声明命名参数（CMake 4 对固定参数个数校验严格，可选参数/UNPARSED 行为均变化），
# 从 ARGN 手动取参。
function(compile_slang)
    list(GET ARGN 0 SHADER_SOURCE)
    list(GET ARGN 1 OUT_SPV_PATH)
    list(REMOVE_AT ARGN 0 1)
    set(_slang_extra_deps ${ARGN})
    set(_slang_extra_flags "")
    set(_slang_out_stem "")
    get_filename_component(SHADER_ABS ${SHADER_SOURCE} ABSOLUTE)
    get_filename_component(SHADER_DIR ${SHADER_ABS} DIRECTORY)
    set(_slang_include_dirs "${SHADER_DIR}")
    _compile_slang_command("${SHADER_SOURCE}" "${OUT_SPV_PATH}" _spv)
    set(${OUT_SPV_PATH} ${_spv} PARENT_SCOPE)
endfunction()

# 调用：compile_slang_imports(SHADER_SOURCE OUT_SPV_PATH IMPORT_DIR [EXTRA_DEPS...])
#
# 与 compile_slang 相同，额外把 IMPORT_DIR 加进 `-I`。存在的理由只有一条：tests/shaders
# 下的用例要 import **引擎** shader 模块（例如 `import restir_gi;`），而 compile_slang 只
# `-I` 测试 shader 自己目录。不要让测试侧复制一份被测模块——那等于测自己（先例 →
# `test_izb_engine_contract` / `test_mip_gen_chain` 文件头）。
#
# @param IMPORT_DIR 被 import 模块所在目录（通常是 `${CMAKE_SOURCE_DIR}/kdx/shaders`）
function(compile_slang_imports)
    list(GET ARGN 0 SHADER_SOURCE)
    list(GET ARGN 1 OUT_SPV_PATH)
    list(GET ARGN 2 IMPORT_DIR)
    list(REMOVE_AT ARGN 0 1 2)
    set(_slang_extra_deps ${ARGN})
    set(_slang_extra_flags "")
    set(_slang_out_stem "")
    get_filename_component(SHADER_ABS ${SHADER_SOURCE} ABSOLUTE)
    get_filename_component(SHADER_DIR ${SHADER_ABS} DIRECTORY)
    set(_slang_include_dirs "${SHADER_DIR};${IMPORT_DIR}")
    _compile_slang_command("${SHADER_SOURCE}" "${OUT_SPV_PATH}" _spv)
    set(${OUT_SPV_PATH} ${_spv} PARENT_SCOPE)
endfunction()

# 调用：kdx_shader(<name> <OUT_VAR> [<DEP>...])
# name/DEP 均为 shaders/ 下短名（可含 .frag 等点段，不带 .slang 扩展）。
# DEP = 本 shader import 的契约文件（改契约须触发重编译，见 compile_slang 内注释的踩坑记录）。
# 同时把产物追加到全局属性 KDX_SPV_OUTPUTS，供 add_executable 汇总。
function(kdx_shader src out_var)
    set(deps "")
    foreach(d IN LISTS ARGN)
        list(APPEND deps "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${d}.slang")
    endforeach()
    compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/${src}.slang" _spv ${deps})
    set(${out_var} "${_spv}" PARENT_SCOPE)
    set_property(GLOBAL APPEND PROPERTY KDX_SPV_OUTPUTS "${_spv}")
    _kdx_record_shader_recipe("${src}" "${src}" "")
endfunction()

# 泛型特化变体编译（2026-11-22）：同一 .slang 编多份，变体由 **slangc `-specialize <类型>`**
# 选（入口写 `void main<V : I某Variant>(...)`），产物基名由调用方给。
#
# 与 kdx_shader_defined 的分工（判据 = 变体改变了什么）：
#   · 只改**代码**（差异能住进实现体）→ 本函数。产物名照旧 `<src>_<变体>.spv`，C++ 侧
#     registry / 测试 / 配置一字不改；交付态特化的指令流与原版逐条相同（判据 =
#     `tests/test_shader_variants.cppm` 的产物面）。
#   · 改**接口**（binding 声明 / varying 集合 / 入口签名 / push 块大小）→ 只能留 `#if` +
#     `kdx_shader_defined`：Slang 的全局声明不是泛型，接口没法定到类型参数上。清单与理由
#     → `docs/shader_style_check_plan.md` 的豁免表。
#
# 调用：kdx_shader_specialize(<name> <OUT_VAR> <SPECIALIZE_TYPE> <OUT_STEM> [<DEP>...])
# OUT_STEM = 产物基名（不含 .spv；例如 `meshlet.mesh_MESHLET_DEBUG_OFFSET`）。
# 🔴 `-entry main` 必须显式给：**只有 `-specialize` 不够**（2026-11-22 实测 —— 不带 `-entry`
#    时 slangc 仍报 E38014「generic entry point used without specialization arguments」）。
function(kdx_shader_specialize src out_var specialize_type out_stem)
    set(deps "")
    foreach(d IN LISTS ARGN)
        list(APPEND deps "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${d}.slang")
    endforeach()
    get_filename_component(SHADER_ABS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${src}.slang" ABSOLUTE)
    get_filename_component(SHADER_DIR ${SHADER_ABS} DIRECTORY)
    set(_slang_include_dirs "${SHADER_DIR}")
    set(_slang_extra_deps ${deps})
    set(_slang_extra_flags -entry main -specialize ${specialize_type})
    set(_slang_out_stem "${out_stem}")
    _compile_slang_command("${CMAKE_CURRENT_SOURCE_DIR}/shaders/${src}.slang" "" _spv)
    set(${out_var} "${_spv}" PARENT_SCOPE)
    set_property(GLOBAL APPEND PROPERTY KDX_SPV_OUTPUTS "${_spv}")
    _kdx_record_shader_recipe("${src}" "${out_stem}" "-entry main -specialize ${specialize_type}")
endfunction()

# 门控变体编译（批 11.3-1e 红线终态）：同一 .slang 编两份——**无 -D 的原版逐位不变** +
# `-D<DEFINE>` 的变体版（产物 <name>_<DEFINE>.spv）。门关闭时引擎选原版 = 新代码连
# 「源码出现在编译单元里」的编译扰动都不存在（slang 对函数边界/SSA 的重排会改变 fp
# 融合形态，运行时 flag 分支挡不住逐位漂移——2026-10-02 实测 105401 像素教训）。
# 调用：kdx_shader_defined(<name> <OUT_VAR> <DEFINE> [<DEP>...])
function(kdx_shader_defined src out_var define_name)
    set(deps "")
    foreach(d IN LISTS ARGN)
        list(APPEND deps "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${d}.slang")
    endforeach()
    get_filename_component(SHADER_ABS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${src}.slang" ABSOLUTE)
    get_filename_component(SHADER_DIR ${SHADER_ABS} DIRECTORY)
    string(REPLACE ".slang" "_${define_name}.spv" SPV_NAME "${src}.slang")
    set(OUTPUT_SPV "${GEN_DIR}/${SPV_NAME}")
    add_custom_command(
        OUTPUT ${OUTPUT_SPV}
        COMMAND ${SLANGC_EXECUTABLE} ${SHADER_ABS} ${SLANG_FLAGS} -D${define_name}
                -I "${SHADER_DIR}"
                -o ${OUTPUT_SPV}
        DEPENDS ${SHADER_ABS} ${deps}
        COMMENT "Slangc variant ${define_name}: ${SHADER_FULL_NAME} -> ${SPV_NAME}"
        VERBATIM
    )
    set(${out_var} "${OUTPUT_SPV}" PARENT_SCOPE)
    set_property(GLOBAL APPEND PROPERTY KDX_SPV_OUTPUTS "${OUTPUT_SPV}")
    _kdx_record_shader_recipe("${src}" "${src}_${define_name}" "-D${define_name}")
endfunction()

# 双 define 变体（批 11.5：IZB×PCSS 组合，如 light.frag_IZB_CONSUME_PCSS_SOFT.spv）。
# define 拼接顺序 = 参数顺序，与 registry 侧路径拼接约定一致（先 IZB 后 PCSS）。
# 调用：kdx_shader_defined2(<name> <OUT_VAR> <DEFINE_A> <DEFINE_B> [<DEP>...])
function(kdx_shader_defined2 src out_var define_a define_b)
    set(deps "")
    foreach(d IN LISTS ARGN)
        list(APPEND deps "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${d}.slang")
    endforeach()
    get_filename_component(SHADER_ABS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${src}.slang" ABSOLUTE)
    get_filename_component(SHADER_DIR ${SHADER_ABS} DIRECTORY)
    string(REPLACE ".slang" "_${define_a}_${define_b}.spv" SPV_NAME "${src}.slang")
    set(OUTPUT_SPV "${GEN_DIR}/${SPV_NAME}")
    add_custom_command(
        OUTPUT ${OUTPUT_SPV}
        COMMAND ${SLANGC_EXECUTABLE} ${SHADER_ABS} ${SLANG_FLAGS} -D${define_a} -D${define_b}
                -I "${SHADER_DIR}"
                -o ${OUTPUT_SPV}
        DEPENDS ${SHADER_ABS} ${deps}
        COMMENT "Slangc variant ${define_a}+${define_b}: ${src} -> ${SPV_NAME}"
        VERBATIM
    )
    set(${out_var} "${OUTPUT_SPV}" PARENT_SCOPE)
    set_property(GLOBAL APPEND PROPERTY KDX_SPV_OUTPUTS "${OUTPUT_SPV}")
    _kdx_record_shader_recipe("${src}" "${src}_${define_a}_${define_b}" "-D${define_a} -D${define_b}")
endfunction()
