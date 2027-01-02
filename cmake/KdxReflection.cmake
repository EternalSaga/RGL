# ─── 反射管线（显式触发，产物入版本控制）─────────────────────────────────────
# 由 kdx/CMakeLists.txt include；须先 include(KdxSlang.cmake)（依赖 SLANG_FLAGS_STR）。
# 2026-09-02 编译提速：原 4 条 add_custom_command（OUTPUT 在源码树、DEPENDS 含
# reflection_tool）把 ~14s 工具链变成每次 clean 构建的串行前缀（clean 后 tool 缺失
# → 命令判过期 → 重生成 → 下游全部重编）。改为：
#   - `just reflect`（= cmake --build --target reflect）显式重跑全部管线；
#   - 产物（*_reflection.json + generated/*.cppm）纳入版本控制（.gitignore 已放行）；
#   - reflection_check（ALL，毫秒级）守卫：输入比产物新 → FATAL，防忘跑 reflect
#     的静默布局错配（见 cmake/ReflectionManifest.cmake）。
# 改 types/model/material/features 契约后必须 just reflect && git add generated/。
include_guard()

if(NOT DEFINED SLANG_FLAGS_STR)
    message(FATAL_ERROR "KdxReflection: 须先 include(cmake/KdxSlang.cmake)（SLANG_FLAGS_STR）")
endif()

set(GEN_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated")
file(MAKE_DIRECTORY ${GEN_SRC_DIR})

set(TYPES_TEMPLATE "${CMAKE_SOURCE_DIR}/tools/templates/types_cppm.inja")
set(FEATURES_TEMPLATE "${CMAKE_SOURCE_DIR}/tools/templates/features_cppm.inja")
set(FEATURES_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/features_config.json")

set(REFLECTION_PAIRS "")
set(KDX_GENERATED_CPPM "")

# 调用：kdx_reflect_slang(<slang 相对 kdx/> <schema 相对 kdx/> <module_name>)
# 产物 = generated/<module_name>.cppm；模板固定 types_cppm.inja。
# 6 条 slang 管线统一走 reflection_tool slang 子命令（链接 libslang.so 直接查 C API，
# 不消费 JSON 中间层——见 git:docs/archive/slang_api_reflection_research.md）。struct 布局 = 编译器
# 实查真值（逐字段 offsetof static_assert），schema 降为提取清单 + 交叉校验期望值。
# 每条 = 单一 COMMAND（原 slangc + validate + generate 三步合一）。
function(kdx_reflect_slang slang_rel schema_rel module_name)
    set(slang "${CMAKE_CURRENT_SOURCE_DIR}/${slang_rel}")
    set(schema "${CMAKE_CURRENT_SOURCE_DIR}/${schema_rel}")
    set(cppm "${GEN_SRC_DIR}/${module_name}.cppm")
    add_custom_command(TARGET reflect PRE_BUILD
        COMMAND reflection_tool slang
                --shader ${slang}
                --schema ${schema}
                --output ${cppm} --module-name ${module_name} --template ${TYPES_TEMPLATE}
                --flags "${SLANG_FLAGS_STR} -no-codegen"
                --include "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        VERBATIM)
    # 函数体 set PARENT_SCOPE 写入调用方（kdx/ 目录作用域）；RHS 读继承的旧值做追加
    set(_cppm_list ${KDX_GENERATED_CPPM} ${cppm})
    set(_pair_list ${REFLECTION_PAIRS} "${cppm}|${slang},${schema},${TYPES_TEMPLATE}")
    set(KDX_GENERATED_CPPM "${_cppm_list}" PARENT_SCOPE)
    set(REFLECTION_PAIRS "${_pair_list}" PARENT_SCOPE)
endfunction()

# 调用：kdx_reflect_compute_access(<JSON 产物名 相对 generated/> <cppm 模块名>
#                                 [<STAGE=<slang stage>>] <相对 kdx/ 的 shader>...)
#
# `STAGE=` 是**可选**参数（缺省 = `compute`，故全部既有调用点一字不改）。存在的理由只有一条：
# 本函数硬编码过 `-stage compute`，而 RT pipeline 的入口要 `-stage raygeneration`——把 RT 入口
# 塞进那条名单会得到一份**按 compute 反射出来的错表**（slang 直接报"unknown stage"还是好的，
# 真正怕的是它默默按 compute 反射出一份"看起来正常"的表）。用 `STAGE=` 前缀 token 而不是
# `cmake_parse_arguments`：本仓 cmake 侧的既有纪律是"不声明命名参数、从 ARGN 手动取参"
# （`cmake/KdxSlang.cmake` 的 `compile_slang` 头注释写了原因：CMake 4 对固定参数个数与
# UNPARSED 的行为在版本间变过）。
#
# compute entry point 的 binding 表。与 kdx_reflect_slang 的差别不是"另一条同类管线"，而是
# **另一个问题**：那条反射 `*.slang` 契约文件的 struct 布局（C++ 要按它发字段），本条反射
# `*.comp.slang` 入口的 binding 表（号 + 变量名 + 读写方向）。
#
# 🔴 **一次调用出两份产物**（同一次编译遍历，工具端同一个 byShader）：
#   · `<JSON 产物名>`  = binding × 读写方向，消费者 = B2-2 的图外依赖图；
#   · `<cppm 模块名>`  = binding **变量名 → 号** 的接口表，消费者 = `kdx/shader.cppm` 的
#     `makeMappedCompute`（调用点按名声明堆槽，号查表得到 ⟹ 不再手抄 shader 里的号）。
# 一份 binding 表查两次 = 给将来留一对可能互不一致的口径，所以**同一次生成**是这条管线的
# 承重形状，不是顺手。cppm 是 C++ 消费者 ⟹ **进 KDX_GENERATED_CPPM**（JSON 那份不进）。
#
# 两份都**必须进 REFLECTION_PAIRS**——不进护栏的产物就是没人守的漂移产物：接口表过期时
# "零警告"会被读成「名字与号对过账」，那正是它存在的理由的反面。立论 → git:docs/compute_调研.md §7.10。
# 🔴 护栏输入 = 显式列的 comp shader **+ 整个 kdx/shaders/*.slang 的 glob**：方向与 binding 声明
# 都会从被 import 的文件来（cull.comp.slang 的 objectMatrixTable 来自 `import scene_tables`），
# 只列直接输入 = 改了被 import 的文件不触发护栏 = 静默使用过期表。代价是**任何** shader
# 改动都会触发一次护栏——这是**故意的保守**：宁可多跑一次 just reflect（秒级），不要静默
# 拿一份过期表去对账（对错的表看不出来）。glob 展开见 ReflectionManifest.cmake 的 expand_inputs
# （write/check 共用同一个函数）。
function(kdx_reflect_compute_access product cppm_module)
    set(json "${GEN_SRC_DIR}/${product}")
    set(cppm "${GEN_SRC_DIR}/${cppm_module}.cppm")
    set(shader_args "")
    set(pair_ins "")
    # 手动扫 ARGN：`STAGE=<x>` 取为 stage，`SYMBOL_PREFIX=<x>` 取为生成符号命名族前缀
    # （空 = 内建基础名；training 等唯一前缀避免同一 TU 同时 import 两批表时二义），
    # 其余按 shader 名单处理（缺省 compute）。
    set(stage compute)
    set(symbol_prefix "")
    foreach(arg ${ARGN})
        if(arg MATCHES "^STAGE=(.+)$")
            set(stage "${CMAKE_MATCH_1}")
        elseif(arg MATCHES "^SYMBOL_PREFIX=(.+)$")
            set(symbol_prefix "${CMAKE_MATCH_1}")
        else()
            list(APPEND shader_args --shader "${CMAKE_CURRENT_SOURCE_DIR}/${arg}")
            list(APPEND pair_ins "${CMAKE_CURRENT_SOURCE_DIR}/${arg}")
        endif()
    endforeach()
    set(prefix_args "")
    if(NOT symbol_prefix STREQUAL "")
        set(prefix_args --symbol-prefix ${symbol_prefix})
    endif()
    add_custom_command(TARGET reflect PRE_BUILD
        COMMAND reflection_tool compute-access
                ${shader_args}
                --output ${json}
                --output-cppm ${cppm} --module-name ${cppm_module}
                ${prefix_args}
                --flags "${SLANG_FLAGS_STR} -no-codegen -entry main -stage ${stage}"
                --include "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        VERBATIM)
    # glob 串不能含 `,`（PAIRS 的输入分隔符）或 `|`（产物/输入分隔符）——本仓路径不含。
    # configure 期就拼成绝对路径：清单脚本跑在 `cmake -P` 里，那里没有 CMAKE_SOURCE_DIR。
    list(APPEND pair_ins "glob:${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.slang")
    string(REPLACE ";" "," pair_ins "${pair_ins}")
    # 两份产物同一组输入 ⟹ 两条 pair 的输入串逐字相同（改任一 shader 两份都判过期）
    set(_cppm_list ${KDX_GENERATED_CPPM} ${cppm})
    set(_pair_list ${REFLECTION_PAIRS} "${json}|${pair_ins}" "${cppm}|${pair_ins}")
    set(KDX_GENERATED_CPPM "${_cppm_list}" PARENT_SCOPE)
    set(REFLECTION_PAIRS "${_pair_list}" PARENT_SCOPE)
endfunction()

# 调用：kdx_reflect_compute_push(<module_name> <相对 kdx/ 的 shader>...)
# compute shader 的 push constant → C++ struct（产物 = generated/<module_name>.cppm）。
#
# 🔴 与 kdx_reflect_slang 的差别**不是"另一条同类管线"，而是没有 schema**，且这个"没有"是
# 定案不是省事（git:docs/compute_调研.md §7.12：双相对账成立的前提 = 两个来源各自携带对方推不出
# 的信息）。那条的 *_schema.lua 带 heapSlotOffset（运行期堆槽 = reservedSlots() + offset，
# C++ 侧分配策略，shader 里根本没有）⟹ 配得上当第二来源；而 compute push 契约只能携带
# stride/offset/字段名——**全部是从 shader 手抄的派生信息**，按同一条判据它不是真第二来源。
# 所以本条的提取清单是**隐式**的（= 调用处那份 shader 名单），参数里没有 schema 位。
#
# 与 kdx_reflect_compute_access 的差别 = 消费面：那条产 JSON、消费者是 checks 规则；本条产
# .cppm、消费者是产品代码（evssm/izb 原先手写的镜像 push struct）。手写镜像的那几条
# `static_assert(offsetof(...))` 量的是**手抄的 C++ struct 而不是 shader** ⟹ shader 换序而
# C++ 没动时 assert 全过（关于 C++ 侧的同义反复）。本条让那份布局第一次有出处。
function(kdx_reflect_compute_push module_name)
    set(cppm "${GEN_SRC_DIR}/${module_name}.cppm")
    # P4-B1 起同一次 compute-push 遍历再产「执行元数据」两份：cppm（C++ 编译器/运行期吃）
    # + JSON（Python checker 吃）。与 compute_push_types_generated 同源同次 ⇒ 三份不可能互不一致。
    # 默认名 = 基础产物（既有调用零改动）；`META_MODULE=` / `META_JSON=` / `SYMBOL_PREFIX=`
    # token 供训练自持第二批 disjoint 名单生成独立模块与符号族。
    set(meta_module "compute_exec_metadata_generated")
    set(meta_json_name "compute_exec_metadata.json")
    set(symbol_prefix "")
    set(shader_args "")
    set(pair_ins "")
    foreach(shard ${ARGN})
        if(shard MATCHES "^META_MODULE=(.+)$")
            set(meta_module "${CMAKE_MATCH_1}")
        elseif(shard MATCHES "^META_JSON=(.+)$")
            set(meta_json_name "${CMAKE_MATCH_1}")
        elseif(shard MATCHES "^SYMBOL_PREFIX=(.+)$")
            set(symbol_prefix "${CMAKE_MATCH_1}")
        else()
            list(APPEND shader_args --shader "${CMAKE_CURRENT_SOURCE_DIR}/${shard}")
            list(APPEND pair_ins "${CMAKE_CURRENT_SOURCE_DIR}/${shard}")
        endif()
    endforeach()
    set(meta_cppm "${GEN_SRC_DIR}/${meta_module}.cppm")
    set(meta_json "${GEN_SRC_DIR}/${meta_json_name}")
    set(meta_template "${CMAKE_SOURCE_DIR}/tools/templates/compute_exec_metadata_cppm.inja")
    set(prefix_args "")
    if(NOT symbol_prefix STREQUAL "")
        set(prefix_args --symbol-prefix ${symbol_prefix})
    endif()
    # 工具端一枚 shader 一个 SlangContext（八枚都有全局 `push`/`main`，同批编译必炸），
    # 所以这里只是把名单传下去，不在 CMake 侧循环起进程。
    add_custom_command(TARGET reflect PRE_BUILD
        COMMAND reflection_tool compute-push
                ${shader_args}
                --output ${cppm} --module-name ${module_name} --template ${TYPES_TEMPLATE}
                --output-metadata ${meta_cppm} --metadata-module-name ${meta_module}
                --metadata-template ${meta_template}
                --output-metadata-json ${meta_json}
                ${prefix_args}
                --flags "${SLANG_FLAGS_STR} -no-codegen"
                --include "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        VERBATIM)
    # glob 闭包同 kdx_reflect_compute_access（理由见那里的注释）：push struct 的字段声明可能
    # 住在被 import 的文件里，只列直接输入 = 改了被 import 的文件不触发护栏 = 静默使用过期
    # 布局。glob 串不能含 `,` 或 `|`（PAIRS 的分隔符）——本仓路径不含。
    list(APPEND pair_ins "glob:${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.slang")
    string(REPLACE ";" "," pair_ins "${pair_ins}")
    set(_cppm_list ${KDX_GENERATED_CPPM} ${cppm} ${meta_cppm})
    set(_pair_list ${REFLECTION_PAIRS} "${cppm}|${pair_ins}"
        "${meta_cppm}|${pair_ins},${meta_template}"
        "${meta_json}|${pair_ins},${meta_template}")
    set(KDX_GENERATED_CPPM "${_cppm_list}" PARENT_SCOPE)
    set(REFLECTION_PAIRS "${_pair_list}" PARENT_SCOPE)
endfunction()

# 调用：kdx_reflect_mathops(<schema 相对 kdx/> <JSON 产物名 相对 generated/>)
# mathOps 自由函数签名校验产物（阶段 1 第 4 小步，docs/数学视图_规范.md）。产物是 **JSON**
# （不是 C++ 生成物 ⟹ 不进 KDX_GENERATED_CPPM），消费者 = 后续 Python 检查器 / MathOp 表。
# 编译 shader 名单 = 覆盖 mathOps 表涉及的每一条 import 闭包（工具端逐 shader 一台
# SlangContext，按 op 跨上下文查名）：
#   · `shaders/upscale_accumulate_sharpen.comp.slang` → upscale_common + upscale_math_accumulate（pass 7）；
#   · `shaders/upscale_rcas.comp.slang` → upscale_common + upscale_math_rcas（pass 8）；
#   · `shaders/upscale_prepare_reactivity.comp.slang` → upscale_math_reactivity（pass 5）；
#   · `shaders/upscale_luma_instability.comp.slang` → upscale_math_instability（pass 6）；
#   · `shaders/gtao_trace.comp.slang` → GTAO trace 的纯数学自由函数（阶段 5 P5-1，nonDiff
#     双源镜像锚；函数本体内联在入口单元，无独立 import 数学模块）；
#   · `shaders/ssgi_trace.comp.slang` / `ssgi_temporal.comp.slang` / `ssgi_spatial.comp.slang`
#     → SSGI 三枚 pass 的纯数学自由函数（阶段 5 P5-2，nonDiff 双源镜像锚，CPU 镜像
#     `kdx/base/render_math/ssgi_math.cppm`；函数本体内联在入口单元，无独立 import 数学模块）。
# 护栏输入 = schema + 全部 shader + glob（import 闭包变化也要更新 SHA1，理由同 compute-access）。
function(kdx_reflect_mathops schema_rel output_rel)
    set(schema "${CMAKE_CURRENT_SOURCE_DIR}/${schema_rel}")
    set(json "${GEN_SRC_DIR}/${output_rel}")
    set(shader_args "")
    set(pair_ins "")
    foreach(shader_rel
            shaders/upscale_accumulate_sharpen.comp.slang
            shaders/upscale_rcas.comp.slang
            shaders/upscale_prepare_reactivity.comp.slang
            shaders/upscale_luma_instability.comp.slang
            shaders/gtao_trace.comp.slang
            shaders/ssgi_trace.comp.slang
            shaders/ssgi_temporal.comp.slang
            shaders/ssgi_spatial.comp.slang)
        set(shader "${CMAKE_CURRENT_SOURCE_DIR}/${shader_rel}")
        list(APPEND shader_args --shader "${shader}")
        list(APPEND pair_ins "${shader}")
    endforeach()
    add_custom_command(TARGET reflect PRE_BUILD
        COMMAND reflection_tool mathops
                ${shader_args}
                --schema ${schema}
                --output ${json}
                --flags "${SLANG_FLAGS_STR} -no-codegen"
                --include "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        VERBATIM)
    # glob 串不能含 `,`（PAIRS 的输入分隔符）或 `|`（产物/输入分隔符）——本仓路径不含。
    list(APPEND pair_ins "${schema}" "glob:${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.slang")
    string(REPLACE ";" "," pair_ins "${pair_ins}")
    set(_pair_list ${REFLECTION_PAIRS} "${json}|${pair_ins}")
    set(REFLECTION_PAIRS "${_pair_list}" PARENT_SCOPE)
endfunction()

# reflect：显式重建全部反射产物（工具由 add_dependencies 先建；管线无条件重跑）。
add_custom_target(reflect
    COMMENT "重跑反射管线（条数与构成不在这里抄：本文件下方的 kdx_reflect_slang / _compute_access / _compute_push 调用就是清单，加一条不必回来改这句话）")
add_dependencies(reflect reflection_tool)

# model 管线（模板复用 types_cppm.inja，同既有行为）
kdx_reflect_slang(shaders/model.slang shaders/model_schema.lua model_types_generated)
# material 管线
kdx_reflect_slang(shaders/material.slang shaders/material_schema.lua material_types_generated)
# lights 管线（Phase 7 D3：多灯 GpuLight struct + kMaxLights/布局常量）
kdx_reflect_slang(shaders/lights.slang shaders/lights_schema.lua lights_types_generated)
# 静态点光八面体阴影图集契约（docs/raster_di_plan.md 阶段 2 批 2A）：StaticPointShadowEntry（16B scalar layout）。
kdx_reflect_slang(shaders/static_point_shadow.slang shaders/static_point_shadow_schema.lua static_point_shadow_types_generated)
# 前向头管线（Phase 7 债消）：scene.slang 的 SceneLight（forward 单灯头 @0-48）经 C API
# 反射生成 C++ struct，替换 vkresources.cppm 原手写 LightDataGpu（双源消除）。
kdx_reflect_slang(shaders/scene.slang shaders/scene_forward_schema.lua scene_forward_types_generated)
# 逐簇剔除契约（★1-a2-i）：MeshletCullItem / cullPush 经 C API 反射生成 C++ struct
kdx_reflect_slang(shaders/meshlet_cull.slang shaders/meshlet_cull_schema.lua meshlet_cull_types_generated)
# GPU culling 三张 buffer 的元素契约（CullEntry / CullSequence / CullCount）：替换 gpu_cull.cppm
# 里手抄的 CullEntry struct + kCullSeq* 四常量。契约类型**必须**住在可 import 的 .slang 里
# （住在入口单元 = R4 探针结构性不可达），形态先例 = scene.slang / meshlet_cull.slang。
kdx_reflect_slang(shaders/cull_tables.slang shaders/cull_tables_schema.lua cull_tables_types_generated)
# RTGI 批 2 刀 4：ray query 探针的两张 buffer 元素契约（RtgiProbeRay / RtgiProbeHit）。
# 契约类型**必须**住在可 import 的 .slang 里（R3 对入口单元类型的排除是刻意的），形态先例 = 上一行。
kdx_reflect_slang(shaders/rtgi_probe.slang shaders/rtgi_probe_schema.lua rtgi_probe_types_generated)
# RTGI 批 2 刀 5：SH9 探针网格的两张 buffer 元素契约（RtgiProbeGridCell / RtgiProbeGridColor）。
# 同上一条的形态：契约类型住可 import 的 .slang（R3 对入口单元类型的排除是刻意的）。
kdx_reflect_slang(shaders/rtgi_probe_grid.slang shaders/rtgi_probe_grid_schema.lua rtgi_probe_grid_types_generated)
# 统一场景辐亮度场（W-C1，docs/渲染共享底座_plan.md §5.2）：头部元数据 + 镜面探针记录。
# 纯契约模块（零 binding、零 import），C++ 侧只吃生成物。漫反射元素复用 RtgiProbeGridCell，
# 不重定义；网格几何仍住 RtgiParamsBlock/RtgiGridParams（不在此头里抄第二份）。
kdx_reflect_slang(shaders/scene_radiance_field.slang shaders/scene_radiance_field_schema.lua scene_radiance_field_types_generated)
# RTGI 表面探针（阶段 1）：播种 pass 命中记录契约（RtgiSurfaceProbeHit）。同上两条的形态：
# 契约类型住可 import 的 .slang（R3 对入口单元类型的排除是刻意的）。
kdx_reflect_slang(shaders/rtgi_surface_probe.slang shaders/rtgi_surface_probe_schema.lua rtgi_surface_probe_types_generated)
# RTGI GT 刀 6-B：探针天空项的两张 buffer 元素契约（RtGtSkySample / RtGtSkyProbe）。
# 同上：采样表与探针坐标的布局必须两侧同源（CPU 打包 / GPU raygen 读取），不许手抄 24B/12B。
kdx_reflect_slang(shaders/rt_gt_sky.slang shaders/rt_gt_sky_schema.lua rt_gt_sky_types_generated)
# ReSTIR GI spatial 的邻居偏移表元素契约（RestirNeighborOffset，8B = 2×float）。同上一条的形态：
# R4 闸门要求 StructuredBuffer 的元素类型在反射契约集合内，而 `StructuredBuffer<float2>` 没有
# C++ 侧 sizeof 可对账 ⟹ 必须进 schema。这张表是 spatial 那一段**唯一**的跨侧布局事实
# （CPU 生成 8192 项 → GPU 逐元素读），生成物自带 sizeof/offsetof assert，两侧不再各抄 8 这个数。
kdx_reflect_slang(shaders/restir_gi_offsets.slang shaders/restir_gi_offsets_schema.lua restir_gi_offsets_types_generated)
# VFX 粒子契约（docs/粒子特效_plan.md §4.2/§5）：粒子池元素 / 生成指令 / 逐 emitter 参数表 /
# 曲线 LUT / draw push 类型。C++ 侧 import vfx_particles_types_generated。入口 shader 五个，
# 其中 spawn/simulate 的 binding 表与 push 布局在下面对应的 compute 管线名单里。
kdx_reflect_slang(shaders/vfx_particles.slang shaders/vfx_particles_schema.lua vfx_particles_types_generated)

# 训练（`upscale.train`）自持的 14 枚 compute shader 名单（Stage 6，债-242）：基础与训练两批
# disjoint 名单（每枚 shader 只反射一次），训练产物走独立模块 + 唯一符号前缀（training*），
# 编译进 kdxsub_training 归属；生成/护栏不按 KDX_TRAINING gating（ON/OFF configure 同一套
# 产物/清单，避免 reflection_manifest write/check 集合漂移，OFF 只是不编译该模块）。
set(KDX_TRAINING_COMPUTE_SHADERS
    shaders/training_gt_upload.comp.slang
    shaders/training_loss.comp.slang
    shaders/training_loss_temporal.comp.slang
    shaders/training_temporal_dloss.comp.slang
    shaders/training_temporal_prev_out_clear.comp.slang
    shaders/training_temporal_prev_out_adjoint.comp.slang
    shaders/training_temporal_prev_out_finalize.comp.slang
    shaders/training_loss_reduce.comp.slang
    shaders/training_rcas_adjoint.comp.slang
    shaders/training_accum_adjoint.comp.slang
    shaders/training_accum_lr_adjoint.comp.slang
    shaders/training_instability_adjoint.comp.slang
    shaders/training_reactivity_adjoint.comp.slang
    shaders/training_dparams_reduce.comp.slang)

# compute binding 表（B2，git:docs/compute_调研.md §7.10/§7.11）——**一条管线两份产物**：
# compute_access.json（binding × 方向）+ compute_bindings_generated.cppm（binding 名 → 号）。
# 基础名单（不含训练 14 枚：它们由下面第二条调用产 training_compute_* 自持表）。
kdx_reflect_compute_access(compute_access.json compute_bindings_generated
    shaders/cull.comp.slang
    shaders/env_prefilter.comp.slang
    shaders/evssm_downsample.comp.slang
    shaders/evssm_moments.comp.slang
    # 共享 Hi-Z 深度金字塔（docs/ssgi_gtao_plan.md §4.2；批 1B shader 先行，图/catalog 后接）：
    # init 读主深度写 mip 0、downsample 级间 NPOT 保守归约，两枚的 binding 表都进 access 与 push。
    shaders/hi_z_downsample.comp.slang
    shaders/hi_z_init.comp.slang
    # GTAO 半分辨率 trace（docs/ssgi_gtao_plan.md 阶段 2）：binding 名→号进 access 表。
    shaders/gtao_trace.comp.slang
    # SSGI 半分辨率 trace（docs/ssgi_gtao_plan.md 阶段 3 批 3A）：binding 名→号进 access 表。
    shaders/ssgi_trace.comp.slang
    # SSGI 阶段 4 批 4B：时域重投影/累积 + 空间 à-trous 联合双边（binding 名→号进 access 表）。
    shaders/ssgi_temporal.comp.slang
    shaders/ssgi_spatial.comp.slang
    # 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1）：binding 名→号进 access 表。
    shaders/di_tile_cull.comp.slang
    # 静态点光八面体阴影图集烘焙（docs/raster_di_plan.md 阶段 2 批 2A）：binding 名→号进 access 表。
    shaders/static_point_shadow_bake.comp.slang
    shaders/izb_create.comp.slang
    shaders/izb_prime.comp.slang
    shaders/meshlet_cull.comp.slang
    shaders/mip_gen.comp.slang
    shaders/point_evssm_moments.comp.slang
    shaders/rtgi_probe.comp.slang
    shaders/rtgi_probe_grid.comp.slang
    shaders/rtgi_emissive_probe.comp.slang
    shaders/rtgi_surface_probe.comp.slang
    # C2c-2/3 镜面探针烘焙（raw radiance / 盒式 mip / GGX 预滤波）
    shaders/rtgi_specular_probe.comp.slang
    shaders/rtgi_specular_box.comp.slang
    shaders/rtgi_specular_prefilter.comp.slang
    shaders/rtgi_atrous.comp.slang
    shaders/rtgi_upsample.comp.slang
    # denoise 形状去噪尾（门 `rtgi.denoise_shape`，**shader 先行、图后接**）：pack 把 `rtgi_fixed` +
    # 全分辨率 G-buffer 打成**四张半分辨率图**（radiance / guides0 / guides1 / motion），
    # temporal 做最小 RELAX-like 时域累积（吃 pack 四张 + 一份历史，写累积 L + 本帧 viewZ），
    # unpack 把 `rtgi_diffuse` 逐字节抄成 `rtgi_denoise_diffuse`（仍是恒等锚）。三条将来都要进渲染图
    # ⟹ 与同组其余 pass 一样，access 表与 push 布局两份产物都少不了（节点体烘 mapping 查名字、
    # 填 push 查偏移）。
    shaders/rtgi_denoise_pack.comp.slang
    shaders/rtgi_denoise_temporal.comp.slang
    shaders/rtgi_denoise_unpack.comp.slang
    # ReSTIR GI 第 1 段（门 `rtgi.restir`）：init 建 reservoir、resolve 做 final shading。
    # 两条都在渲染图里 ⟹ 都要 push 布局 assert（"CPU 常量真的进了 GPU"的唯一编译期守卫）
    # 与 access 表（binding 名→号 + 读写方向，节点体烘 mapping 查的就是它）。
    # ReSTIR DI Stage 3a：initial sampling 直出（门 `rtgi.di`）。它进渲染图 ⟹ 需要 push
    # 布局（RtgiDiInitialPush）与 access 表（binding 名→号），节点体烘 mapping 查名字。
    shaders/rtgi_di_initial.comp.slang
    shaders/rtgi_di_temporal.comp.slang
    shaders/rtgi_di_spatial.comp.slang
    shaders/rtgi_di_final.comp.slang
    shaders/restir_init.comp.slang
    shaders/restir_resolve.comp.slang
    shaders/restir_temporal.comp.slang
    shaders/restir_spatial.comp.slang
    # 水面 v0（compute；用户 2026-12-09 拍板）：全屏屏幕空间水，输出 water_out storage image。
    shaders/water.comp.slang
    # HDR bloom 后处理链（G1）：prefilter（读成片 + 曝光 → 1/4 软阈值）/ blur（可分离
    # Gaussian，横纵共用一份 SPV）/ apply（上采样加回 → bloom_out）。
    shaders/bloom_prefilter.comp.slang
    shaders/bloom_blur.comp.slang
    shaders/bloom_apply.comp.slang
    # 标准透射（P2b）：透明段之前的 scene_hdr → transmission_color 背景副本。
    shaders/transmission_copy.comp.slang
    # A3d-1 材质标定 debug 视图：独立受门 compute pass（读 G-buffer + material_surface）。
    shaders/material_debug.comp.slang
    shaders/stream_fanout.comp.slang
    # VFX 粒子（docs/粒子特效_plan.md §4.2）：spawn 与 simulate 两个 compute 入口。
    # 节点体要按名烘 mapping（access 表）与填 push（push 布局），两份产物都少不了。
    shaders/vfx_spawn.comp.slang
    shaders/vfx_simulate.comp.slang
    # 阶段 3 自家上采样（`upscale.fsr_own`）8 个 pass 的占位骨架：binding 名→号进 access 表
    # （槽位 = upscale_tables 的 fp32 非 LUT 表；下一小步节点体按名烘 mapping）。
    shaders/upscale_prepare_inputs.comp.slang
    shaders/upscale_luma_pyramid.comp.slang
    shaders/upscale_shading_change_pyramid.comp.slang
    shaders/upscale_shading_change.comp.slang
    shaders/upscale_prepare_reactivity.comp.slang
    shaders/upscale_luma_instability.comp.slang
    shaders/upscale_accumulate_sharpen.comp.slang
    shaders/upscale_rcas.comp.slang)

# 训练自持 compute binding 表（Stage 6）：与基础同一条 compute-access 管线、disjoint 名单，
# 独立模块 + `TrainingCompute` 符号前缀（`kTrainingComputeBindings_*` / `trainingComputeBindings()`
# / `trainingComputeBindingTableRows()`）；JSON/cppm 仍全量进 REFLECTION_PAIRS/KDX_GENERATED_CPPM，
# 生成不按 KDX_TRAINING gating，cppm 只登记到训练清单（OFF 不编译）。
kdx_reflect_compute_access(training_compute_access.json training_compute_bindings_generated
    SYMBOL_PREFIX=training
    ${KDX_TRAINING_COMPUTE_SHADERS})

# GT 参考路径追踪刀 6-A：RT pipeline 的 raygen 入口 binding 表（`STAGE=raygeneration`）。
#
# 🔴 **为什么单开一条、而不是把 rt_gt.trace.slang 加进上面那份名单**：上面那条的 stage 是
# compute，而 raygen 入口按 compute 反射会得到一份**看着正常但错**的表（本仓 slang 2026.16
# 实测：`-stage compute` 编 `[shader("raygeneration")]` 不报错，只是按 compute 的反射口径出表）。
# 产物另名（`rt_gt_access.json` / `rt_gt_bindings_generated`）同时解决了另一件事：两份 cppm 的
# 模块附着名不同（`@compute_bindings_generated` / `@rt_gt_bindings_generated`），互不 ODR
# ——已实测两个同名 `inline constexpr` 表在不同模块下符号分开、链接后各读各的。
# ⚠ 产物 JSON 的 `note` 字面量仍写"compute entry point"（那句住在 reflection_tool 里，
# 本刀不改工具）；本文件的**权威 stage 出处是上面这行 `STAGE=raygeneration`**，不是那句 note。
kdx_reflect_compute_access(rt_gt_access.json rt_gt_bindings_generated
    STAGE=raygeneration
    shaders/rt_gt.trace.slang
    shaders/rt_gt_sky.trace.slang
    shaders/rt_gt_bounce.trace.slang
    shaders/rt_gt_pixel.trace.slang
    shaders/rt_gt_probe_direct.trace.slang)

# fragment binding 表（债-185）：fragment 入口的 binding 名 → 号。与上面两条**同一条**
# compute-access 管线，只是 `STAGE=fragment`。消费者 = `shader_registry_fullscreen.cppm` 的
# addRtaoEntry（RTAO 的 4/5/6/7 原先是手抄号，与 `rtao.frag.slang` 的 `[[vk::binding(N)]]`
# 无机器对账：改成错号 `just build` 照过，启动期才 `VUID-VkShaderCreateInfoEXT-flags-11292`）。
# 产物的 C++ 名字带 Fragment 前缀（`RgFragmentBinding` / `fragmentBindings()`），与 compute 那份
# 可以在同一个 TU 里共存而不二义（理由 → tools/reflection_tool.cpp 的 BindingsFamily 注释）。
# 名单加一枚 fragment shader = 加一行；JSON 方向表与 cppm 同源同次生成。
kdx_reflect_compute_access(fragment_access.json fragment_bindings_generated
    STAGE=fragment
    shaders/gtao_upsample.frag.slang
    shaders/ssgi_apply.frag.slang
    shaders/rtao.frag.slang)

# 🔴 上面列出的全部 kdx_reflect_slang 管线的护栏输入**至今只列直接文件、不含 import 闭包**——同一个
# 洞（改了被 import 的 `*.slang` 不触发 SHA1 守卫 = 静默使用过期生成码），只是它落在布局
# 契约上、比方向表更贵。本条管线用 glob 把这个洞堵上了，那些管线**本批不修**：改它们的输入
# 集要重跑并复核全部已提交的 .cppm，是独立的一刀。账 → git:docs/compute_调研.md §7.11 末。

# compute push constant 的 C++ struct（无 schema，理由见函数头注释）。按名字典序列出
# （条数不在这里抄：名单本身是真相源，抄一次漂一次——这行此前写"八枚"而实际已是十枚）。
# 🔴 **不含 meshlet_cull.comp.slang**：它的 push（`cullPush` → MeshletCullPush）已由上面
# meshlet_cull_schema.lua 那条 slang 管线产出，这里再产一份 = 给同一个契约造第二个真相源
# （反向锚点 = tests/test_compute_push_layout.cppm）。
# ⚠ `shaders/rt_gt.trace.slang` 是名单里**唯一非 compute** 的一枚（RT pipeline 的 raygen 入口）。
# 它能进这条管线只因为本函数的 `--flags` 里**没有** `-entry`/`-stage`（push 反射走的是全局变量
# 的 descriptor 布局，与入口 stage 无关，实测 size=12 / 三字段逐字段偏移正确）；上面
# kdx_reflect_compute_access 那条**有** `-stage`，所以 rt_gt 在那儿必须单开一条。
kdx_reflect_compute_push(compute_push_types_generated
    shaders/cull.comp.slang
    shaders/env_prefilter.comp.slang
    shaders/evssm_downsample.comp.slang
    shaders/evssm_moments.comp.slang
    # 共享 Hi-Z 深度金字塔（docs/ssgi_gtao_plan.md §4.2；批 1B shader 先行，图/catalog 后接）：
    # HiZInitPush / HiZDownPush 是 shader 侧 push 布局的唯一出处（C++ 侧不进本批）。
    shaders/hi_z_downsample.comp.slang
    shaders/hi_z_init.comp.slang
    # GTAO 半分辨率 trace（docs/ssgi_gtao_plan.md 阶段 2）：GtaoTracePush 是 shader 侧 push 布局
    # 唯一出处（C++ 侧节点体在批 2B 接）。
    shaders/gtao_trace.comp.slang
    # SSGI 半分辨率 trace（docs/ssgi_gtao_plan.md 阶段 3 批 3A）：SsgiTracePush 是 shader 侧
    # push 布局唯一出处（C++ 侧节点体在批 3B 接）。
    shaders/ssgi_trace.comp.slang
    # SSGI 阶段 4 批 4B：SsgiTemporalPush / SsgiSpatialPush 的 push 布局唯一出处。
    shaders/ssgi_temporal.comp.slang
    shaders/ssgi_spatial.comp.slang
    # 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1）：DiTileCullPush 是
    # shader 侧 push 布局唯一出处（C++ 侧节点体在批 1B-2 接）。
    shaders/di_tile_cull.comp.slang
    # 静态点光八面体阴影图集烘焙（docs/raster_di_plan.md 阶段 2 批 2A）：
    # StaticPointShadowBakePush 是 shader 侧 push 布局唯一出处（C++ 侧执行器在批 2B 接）。
    shaders/static_point_shadow_bake.comp.slang
    shaders/izb_create.comp.slang
    shaders/izb_prime.comp.slang
    shaders/mip_gen.comp.slang
    shaders/point_evssm_moments.comp.slang
    shaders/rt_gt.trace.slang
    shaders/rt_gt_sky.trace.slang
    shaders/rt_gt_bounce.trace.slang
    shaders/rt_gt_pixel.trace.slang
    shaders/rt_gt_probe_direct.trace.slang
    shaders/rtgi_probe.comp.slang
    shaders/rtgi_probe_grid.comp.slang
    shaders/rtgi_emissive_probe.comp.slang
    shaders/rtgi_surface_probe.comp.slang
    # C2c-2/3 镜面探针烘焙（raw radiance / 盒式 mip / GGX 预滤波）
    shaders/rtgi_specular_probe.comp.slang
    shaders/rtgi_specular_box.comp.slang
    shaders/rtgi_specular_prefilter.comp.slang
    shaders/rtgi_atrous.comp.slang
    shaders/rtgi_upsample.comp.slang
    # denoise 形状去噪尾（门 `rtgi.denoise_shape`，**shader 先行、图后接**）：pack 把 `rtgi_fixed` +
    # 全分辨率 G-buffer 打成**四张半分辨率图**（radiance / guides0 / guides1 / motion），
    # temporal 做最小 RELAX-like 时域累积（吃 pack 四张 + 一份历史，写累积 L + 本帧 viewZ），
    # unpack 把 `rtgi_diffuse` 逐字节抄成 `rtgi_denoise_diffuse`（仍是恒等锚）。三条将来都要进渲染图
    # ⟹ 与同组其余 pass 一样，access 表与 push 布局两份产物都少不了（节点体烘 mapping 查名字、
    # 填 push 查偏移）。
    shaders/rtgi_denoise_pack.comp.slang
    shaders/rtgi_denoise_temporal.comp.slang
    shaders/rtgi_denoise_unpack.comp.slang
    # ReSTIR GI 第 1 段（门 `rtgi.restir`）：init 建 reservoir、resolve 做 final shading。
    # 两条都在渲染图里 ⟹ 都要 push 布局 assert（"CPU 常量真的进了 GPU"的唯一编译期守卫）
    # 与 access 表（binding 名→号 + 读写方向，节点体烘 mapping 查的就是它）。
    # ReSTIR DI Stage 3a：initial sampling 直出（门 `rtgi.di`）。它进渲染图 ⟹ 需要 push
    # 布局（RtgiDiInitialPush）与 access 表（binding 名→号），节点体烘 mapping 查名字。
    shaders/rtgi_di_initial.comp.slang
    shaders/rtgi_di_temporal.comp.slang
    shaders/rtgi_di_spatial.comp.slang
    shaders/rtgi_di_final.comp.slang
    shaders/restir_init.comp.slang
    shaders/restir_resolve.comp.slang
    shaders/restir_temporal.comp.slang
    shaders/restir_spatial.comp.slang
    # 水面 v0（compute；用户 2026-12-09 拍板）：全屏屏幕空间水，输出 water_out storage image。
    shaders/water.comp.slang
    # HDR bloom 后处理链（G1）：prefilter（读成片 + 曝光 → 1/4 软阈值）/ blur（可分离
    # Gaussian，横纵共用一份 SPV）/ apply（上采样加回 → bloom_out）。
    shaders/bloom_prefilter.comp.slang
    shaders/bloom_blur.comp.slang
    shaders/bloom_apply.comp.slang
    # 标准透射（P2b）：透明段之前的 scene_hdr → transmission_color 背景副本。
    shaders/transmission_copy.comp.slang
    # A3d-1 材质标定 debug 视图：独立受门 compute pass（MaterialDebugPush 16B）。
    shaders/material_debug.comp.slang
    shaders/stream_fanout.comp.slang
    # VFX 粒子（docs/粒子特效_plan.md §4.2）：两枚 compute 入口的 push（VfxSpawnPush /
    # VfxSimPush）。vfx_draw.task 的 VfxDrawPush **不**在这里：它已由 vfx_particles_schema.lua
    # 的 vertexLayouts 提取（同一类型造两份生成物 = 第二个真相源）。
    shaders/vfx_spawn.comp.slang
    shaders/vfx_simulate.comp.slang
    # 阶段 3 自家上采样（`upscale.fsr_own`）8 个 pass 的 push 契约（每 pass 一个 ≤128B 结构，
    # 字段是 vendor Fsr3UpscalerConstants/Spd/Rcas 的子集；见 shaders/upscale_params.slang）。
    # 阶段 3B-1：`upscale_rcas.comp.slang` 的唯一参数 `rcasConfig` 已迁参数缓冲
    # （`UpscaleTrainableParams`），该 pass 无 push constant，故**不在本条名单**（compute-push
    # 要求每枚 shader 恰好 1 个 push）。
    shaders/upscale_prepare_inputs.comp.slang
    shaders/upscale_luma_pyramid.comp.slang
    shaders/upscale_shading_change_pyramid.comp.slang
    shaders/upscale_shading_change.comp.slang
    shaders/upscale_prepare_reactivity.comp.slang
    shaders/upscale_luma_instability.comp.slang
    shaders/upscale_accumulate_sharpen.comp.slang)

# 训练自持 compute push 契约 + 执行元数据（Stage 6）：同一份 disjoint 14 枚名单，
# 独立模块 `training_compute_{push_types,exec_metadata}_generated` + `TrainingCompute` 符号前缀
# （`kTrainingComputePushFields_*` / `trainingComputeShaderExecMetadata()` /
# `findTrainingComputeShaderExecMeta()`）+ `training_compute_exec_metadata.json`。
kdx_reflect_compute_push(training_compute_push_types_generated
    META_MODULE=training_compute_exec_metadata_generated
    META_JSON=training_compute_exec_metadata.json
    SYMBOL_PREFIX=training
    ${KDX_TRAINING_COMPUTE_SHADERS})

# 阶段 3B-1：可训练参数缓冲契约（`UpscaleTrainableParams`，scalar layout 36B；5 旋钮 +
# rcasConfig）。字段偏移/C++ struct 由 C API 实查生成，shader 侧与主机打包共用同一 struct；
# 不手抄 offset。位置在 compute-push 名单之后，不改变既有生成物内容。
kdx_reflect_slang(shaders/upscale_params.slang shaders/upscale_trainable_params_schema.lua upscale_trainable_params_types_generated)
# 阶段 3B-2a dev-only 训练 loss 段：buffer 元素契约（TrainingPixel / TrainingScalar，16B）。
# R3/R4 要求 StructuredBuffer/RWStructuredBuffer 的元素类型住可 import 契约单元 + 两侧吃生成物。
kdx_reflect_slang(shaders/training_contract.slang shaders/training_contract_schema.lua training_contract_types_generated)

# 阶段 1 第 4 小步（docs/数学视图_规范.md）：mathOps 自由函数签名校验产物（JSON，进 SHA1
# 护栏；不是 C++ 生成物故不进 KDX_GENERATED_CPPM）。schema = math_ops_schema.lua，首期 4 个
# 函数来自 upscale_accumulate_sharpen.comp.slang 的 import 闭包。
kdx_reflect_mathops(shaders/math_ops_schema.lua math_ops.json)

# features 管线（config JSON → 模板渲染，无 slangc 步骤）
set(FEATURES_CPPM "${GEN_SRC_DIR}/features_generated.cppm")
add_custom_command(TARGET reflect PRE_BUILD
    COMMAND reflection_tool render --json ${FEATURES_CONFIG}
            --output ${FEATURES_CPPM} --template ${FEATURES_TEMPLATE}
    VERBATIM)
# 目录作用域直接 set（PARENT_SCOPE 会写到父目录作用域——kdx 的 FILE_SET 读不到）
list(APPEND KDX_GENERATED_CPPM ${FEATURES_CPPM})
list(APPEND REFLECTION_PAIRS "${FEATURES_CPPM}|${FEATURES_CONFIG},${FEATURES_TEMPLATE}")

# param_semantics 管线（Phase 10 批 10.6：面板控件语义 JSON → 模板渲染，无 slangc 步骤，
# 同 features 管线形态）——label/range/speed 单一真相源 = kdx/param_semantics.json
set(PARAM_SEMANTICS_TEMPLATE "${CMAKE_SOURCE_DIR}/tools/templates/param_semantics_cppm.inja")
set(PARAM_SEMANTICS_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/param_semantics.json")
set(PARAM_SEMANTICS_CPPM "${GEN_SRC_DIR}/param_semantics_generated.cppm")
add_custom_command(TARGET reflect PRE_BUILD
    COMMAND reflection_tool render --json ${PARAM_SEMANTICS_CONFIG}
            --output ${PARAM_SEMANTICS_CPPM} --template ${PARAM_SEMANTICS_TEMPLATE}
    VERBATIM)
list(APPEND KDX_GENERATED_CPPM ${PARAM_SEMANTICS_CPPM})
list(APPEND REFLECTION_PAIRS "${PARAM_SEMANTICS_CPPM}|${PARAM_SEMANTICS_CONFIG},${PARAM_SEMANTICS_TEMPLATE}")

# rpc_schema 管线（docs/rpc_单源_plan.md 批 1：路由与超时单源）——**同一份输入三份产物**：
#   · rpc_schema_generated.cppm = C++ 路由表（注册 / 分发 / 超时 / 路由回包的唯一消费面）；
#   · rpc_schema.json           = 同一份数据的 JSON 形态（批 4 的客户端是 Python，而 Python
#     没有标准库 Lua 解析器；让客户端去 shell 调 lua = 给工具加运行期外部依赖）；
#   · rpc_schema.md             = 人工可读协议参考（批 3；字段级文档的唯一载体）。
# 输入是 **Lua**（用户拍板：项目的 schema 一律 Lua，全局风格统一）⟹ 走 render 的 --lua 入口
# （tools/schema_loader.cppm::loadLuaToJson，与 loadSchema 同一套沙箱纪律）。
# 🔴 两份产物**同一组输入、同一次生成**（同 compute-access 的承重形状）：结构上不可能互不一致，
# 剩下的唯一失效形态是"有人只重生成/只手改了一份"——那由 rules_rpc 面 1 三方对账兜
# （SHA1 守卫只哈希输入，产物被手改它看不见）。
# 批 3 起追加**第二条 render**（同一输入、同一次 reflect 的第三份产物）：人工可读协议参考
# rpc_schema.md（模板 rpc_schema_md.inja）。不另起管线 = 复用同一条 --lua 入口与同一组守卫；
# md 与 schema 的一致性由 rules_rpc 面 5/6 对账（SHA1 守卫依旧只哈希输入）。
set(RPC_SCHEMA_TEMPLATE "${CMAKE_SOURCE_DIR}/tools/templates/rpc_schema_cppm.inja")
set(RPC_SCHEMA_MD_TEMPLATE "${CMAKE_SOURCE_DIR}/tools/templates/rpc_schema_md.inja")
set(RPC_SCHEMA_LUA "${CMAKE_CURRENT_SOURCE_DIR}/rpc_schema.lua")
set(RPC_SCHEMA_CPPM "${GEN_SRC_DIR}/rpc_schema_generated.cppm")
set(RPC_SCHEMA_JSON "${GEN_SRC_DIR}/rpc_schema.json")
set(RPC_SCHEMA_MD "${GEN_SRC_DIR}/rpc_schema.md")
add_custom_command(TARGET reflect PRE_BUILD
    COMMAND reflection_tool render --lua ${RPC_SCHEMA_LUA}
            --output ${RPC_SCHEMA_CPPM} --template ${RPC_SCHEMA_TEMPLATE}
            --output-json ${RPC_SCHEMA_JSON}
    VERBATIM)
add_custom_command(TARGET reflect PRE_BUILD
    COMMAND reflection_tool render --lua ${RPC_SCHEMA_LUA}
            --output ${RPC_SCHEMA_MD} --template ${RPC_SCHEMA_MD_TEMPLATE}
    VERBATIM)
list(APPEND KDX_GENERATED_CPPM ${RPC_SCHEMA_CPPM})
list(APPEND REFLECTION_PAIRS
    "${RPC_SCHEMA_CPPM}|${RPC_SCHEMA_LUA},${RPC_SCHEMA_TEMPLATE}"
    "${RPC_SCHEMA_JSON}|${RPC_SCHEMA_LUA},${RPC_SCHEMA_TEMPLATE}"
    "${RPC_SCHEMA_MD}|${RPC_SCHEMA_LUA},${RPC_SCHEMA_MD_TEMPLATE}")

# 固定梯度 manifest 管线（docs/FSR纳入自身_规范.md §3.4）：Lua 单一真相源
# kdx/upscale_grad_manifest.lua（role = schema shader）→ Markdown 生成视图
# kdx/generated/upscale_grad_manifest.md（模板 upscale_grad_manifest_md.inja）。
# md 不是 C++ 生成物 ⟹ 不进 KDX_GENERATED_CPPM；shader 是每行 sourceAnchors 的输入 ⟹
# 进 SHA1 护栏（glob 闭包，改任一 shader 未重跑 reflect 即被守卫拦）。
# manifest ↔ 视图 ↔ §3.4 文档三处的一致性由 rules_math_view.upscale_grad_manifest_checks 兜。
set(UPSCALE_GRAD_MANIFEST_LUA "${CMAKE_CURRENT_SOURCE_DIR}/upscale_grad_manifest.lua")
set(UPSCALE_GRAD_MANIFEST_MD_TEMPLATE
    "${CMAKE_SOURCE_DIR}/tools/templates/upscale_grad_manifest_md.inja")
set(UPSCALE_GRAD_MANIFEST_MD "${GEN_SRC_DIR}/upscale_grad_manifest.md")
add_custom_command(TARGET reflect PRE_BUILD
    COMMAND reflection_tool render --lua ${UPSCALE_GRAD_MANIFEST_LUA}
            --output ${UPSCALE_GRAD_MANIFEST_MD} --template ${UPSCALE_GRAD_MANIFEST_MD_TEMPLATE}
    VERBATIM)
list(APPEND REFLECTION_PAIRS
    "${UPSCALE_GRAD_MANIFEST_MD}|${UPSCALE_GRAD_MANIFEST_LUA},${UPSCALE_GRAD_MANIFEST_MD_TEMPLATE},glob:${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.slang")

# 收尾：写输入哈希清单（check 守卫的比对基准；与产物一起提交）
add_custom_command(TARGET reflect PRE_BUILD
    COMMAND ${CMAKE_COMMAND} -DMODE=write
            -DPAIRS_FILE=${CMAKE_CURRENT_BINARY_DIR}/reflection_pairs.cmake
            -DROOT=${CMAKE_SOURCE_DIR}
            -DMANIFEST=${GEN_SRC_DIR}/reflection_manifest.txt
            -P ${CMAKE_SOURCE_DIR}/cmake/ReflectionManifest.cmake
    VERBATIM)

# 新鲜度守卫：每次构建开头跑（~30ms），输入新于产物即拦。
# PAIRS 经文件传入（命令行 -D 参数会被 CMake 按 |/, 拆分转义，踩过）。
# 新鲜度 = 输入 SHA1 清单（file(TIMESTAMP) 在本机 CMake 4.3.4 恒空，不可用）。
string(REPLACE ";" "\n" _pairs_src "${REFLECTION_PAIRS}")
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/reflection_pairs.cmake CONTENT "
set(PAIRS
${_pairs_src}
)
")
add_custom_target(reflection_check ALL
    COMMAND ${CMAKE_COMMAND} -DMODE=check
        -DPAIRS_FILE=${CMAKE_CURRENT_BINARY_DIR}/reflection_pairs.cmake
        -DROOT=${CMAKE_SOURCE_DIR}
        -DMANIFEST=${GEN_SRC_DIR}/reflection_manifest.txt
        -P ${CMAKE_SOURCE_DIR}/cmake/ReflectionManifest.cmake
    COMMENT "检查反射输入哈希（变更时请 just reflect）")
