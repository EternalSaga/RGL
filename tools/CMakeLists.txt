find_package(nlohmann_json CONFIG REQUIRED)
find_package(Boost REQUIRED COMPONENTS program_options)
find_package(glm CONFIG REQUIRED)
find_package(inja CONFIG REQUIRED)

# Slang C API（slang 子命令）：链接 Slang C API 共享库 + include/slang.h。
# 路径由根 CMake 的 kdx_fetch_slang()（cmake/SlangFetch.cmake）解析并设置：
#   · 系统 slang：SLANG_CAPI_INCLUDE_DIR（常为 /usr/include/shader-slang）+
#     SLANG_CAPI_LIBRARY（libslang-compiler.so，避免误链 S-Lang 的 libslang.so）；
#   · FetchContent 预构建：include/slang.h + lib/libslang-compiler.so（或 libslang.so）。
# 另保留对旧变量 SLANG_PREBUILT_DIR 的回退识别，兼容外部只设该变量的调用。
# 债-25（2026-10-14）：找不到 C API 时不再静默成功，也不直接 configure FATAL：给出可归因
# WARNING + 把 slang 子命令从编译面剔除（slang_reflect.cppm 不登记，KDX_TOOLS_WITH_SLANG
# 未定义时 reflection_tool.cpp 对该子命令报可归因错误）。系统 slang 缺 C API dev 包时
# SlangFetch.cmake 已先尝试明确告警并回退 FetchContent，不会静默打残 reflection_tool。
set(KDX_TOOLS_SLANG_INCLUDE_DIR "${SLANG_CAPI_INCLUDE_DIR}")
set(KDX_TOOLS_SLANG_LIBRARY "${SLANG_CAPI_LIBRARY}")
if((NOT KDX_TOOLS_SLANG_INCLUDE_DIR OR NOT KDX_TOOLS_SLANG_LIBRARY)
        AND SLANG_PREBUILT_DIR AND EXISTS "${SLANG_PREBUILT_DIR}/include/slang.h")
    if(EXISTS "${SLANG_PREBUILT_DIR}/lib/libslang-compiler.so")
        set(KDX_TOOLS_SLANG_INCLUDE_DIR "${SLANG_PREBUILT_DIR}/include")
        set(KDX_TOOLS_SLANG_LIBRARY "${SLANG_PREBUILT_DIR}/lib/libslang-compiler.so")
    elseif(EXISTS "${SLANG_PREBUILT_DIR}/lib/libslang.so")
        set(KDX_TOOLS_SLANG_INCLUDE_DIR "${SLANG_PREBUILT_DIR}/include")
        set(KDX_TOOLS_SLANG_LIBRARY "${SLANG_PREBUILT_DIR}/lib/libslang.so")
    endif()
endif()
if(KDX_TOOLS_SLANG_INCLUDE_DIR AND KDX_TOOLS_SLANG_LIBRARY
        AND EXISTS "${KDX_TOOLS_SLANG_INCLUDE_DIR}/slang.h"
        AND EXISTS "${KDX_TOOLS_SLANG_LIBRARY}")
    message(STATUS "reflection_tool: Slang C API 链接 ${KDX_TOOLS_SLANG_INCLUDE_DIR} + ${KDX_TOOLS_SLANG_LIBRARY}")
else()
    set(KDX_TOOLS_SLANG_INCLUDE_DIR "")
    set(KDX_TOOLS_SLANG_LIBRARY "")
    message(WARNING "Slang C API 库/头缺失（include='${SLANG_CAPI_INCLUDE_DIR}' "
        "library='${SLANG_CAPI_LIBRARY}'，旧变量 SLANG_PREBUILT_DIR='${SLANG_PREBUILT_DIR}'；"
        "需 slang.h + libslang-compiler.so 或 libslang.so）：reflection_tool 的 'slang' 子命令"
        "与反射管线（just reflect）在此配置下不可用。Linux 装发行版 slang-compiler dev 包或"
        "删去 SLANGC_DIR 覆盖让 SlangFetch 回退 FetchContent（KDX_SLANG_SYSTEM=OFF）；"
        "Windows（Vulkan SDK slangc）形态未验证（债-25）。")
endif()

add_executable(reflection_tool reflection_tool.cpp)

# slang_reflect.cppm 需 slang.h——仅在找到库时登记（generator.cppm / reflection_tool.cpp
# 的 import 与 slang 子命令同在 KDX_TOOLS_WITH_SLANG 条件编译面内）
set(KDX_TOOLS_MODULE_FILES schema_loader.cppm validator.cppm generator.cppm)
if(KDX_TOOLS_SLANG_LIBRARY)
    list(APPEND KDX_TOOLS_MODULE_FILES slang_reflect.cppm)
endif()

target_sources(reflection_tool PRIVATE
    FILE_SET CXX_MODULES
    BASE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/kdx/generated"
    FILES
        ${KDX_TOOLS_MODULE_FILES}
        "${CMAKE_SOURCE_DIR}/kdx/generated/lua_roles_generated.cppm"
)

target_compile_features(reflection_tool PRIVATE cxx_std_23)

target_link_libraries(reflection_tool
    PRIVATE
        nlohmann_json::nlohmann_json
        Boost::program_options
        glm::glm
        lua_core
        pantor::inja
        kdxlogger
        kdxstd
)

# Slang C API：include + 链接 + 运行期 rpath（预构建包 lib/ 含 libslang-llvm.so 等依赖）
# + 条件编译宏（slang 子命令的编译面开关，见文件头债-25 注释）
if(KDX_TOOLS_SLANG_LIBRARY)
    get_filename_component(KDX_TOOLS_SLANG_LIBDIR "${KDX_TOOLS_SLANG_LIBRARY}" DIRECTORY)
    target_include_directories(reflection_tool PRIVATE "${KDX_TOOLS_SLANG_INCLUDE_DIR}")
    target_link_libraries(reflection_tool PRIVATE "${KDX_TOOLS_SLANG_LIBRARY}")
    set_target_properties(reflection_tool PROPERTIES BUILD_RPATH "${KDX_TOOLS_SLANG_LIBDIR}")
    target_compile_definitions(reflection_tool PRIVATE KDX_TOOLS_WITH_SLANG=1)
endif()

target_compile_definitions(reflection_tool PRIVATE
    LOG_CONFIG_PATH="${CMAKE_SOURCE_DIR}/configs/log_level.json"
)

add_custom_command(
    TARGET reflection_tool POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/templates"
        "${CMAKE_CURRENT_BINARY_DIR}/templates"
    COMMENT "Copying inja templates to build directory..."
)

# ffi_contract_dump：脚本 FFI 契约清单导出器（lua_cpp apigen 的 producer）。
# 只被 `just lua-stub` 调用（EXCLUDE_FROM_ALL 继承本目录）；需要 kdxscene 的
# `physics_script` 模块。顺序说明：本目录在 kdx/ 之前 add_subdirectory，CMake 在
# generate 期解析普通名字的目标引用，所以这里写 `kdxscene` 能连上后定义的目标。
add_executable(ffi_contract_dump ffi_contract_dump.cpp)
target_link_libraries(ffi_contract_dump PRIVATE kdxscene kdxstd)

# play_ffi_contract_dump：P3-play 试玩控制器的 FFI 契约清单导出器（第二个 producer）。
# 只被 `just lua-stub` / `just lua-stub-check` 调用；需要 kdxgame 的 `play_script` 模块。
# 为什么不复用上面那个 target（加个 --play 旗标就行）：apigen 调 producer 的命令行写死成
# `<producer> --dump-contract`，不给额外参数留位置，而两份契约要分别生成两份 stub —— 要单
# 二进制就得改 third_party/lua_cpp 的工具，那不该为本地门禁动。
add_executable(play_ffi_contract_dump play_ffi_contract_dump.cpp)
target_link_libraries(play_ffi_contract_dump PRIVATE kdxgame kdxstd)

# entity_ffi_contract_dump：P3 每实体脚本宿主的 FFI 契约清单导出器（第三个 producer）。
# 只被 `just lua-stub` / `just lua-stub-check` 调用；需要 kdxgame 的 `entity_script` 模块。
# 为什么又一个 target：同上的 apigen 命令行约束，三份契约要三份 stub。
add_executable(entity_ffi_contract_dump entity_ffi_contract_dump.cpp)
target_link_libraries(entity_ffi_contract_dump PRIVATE kdxgame kdxstd)

# cell_map_bench：CellMap doc 序列化/解析/校验/apply 的离线读数工具（P3 测量）。
# EXCLUDE_FROM_ALL 继承本目录（不进 just build/gates）；`just cell-map-bench` 显式构建。
# 链路 = kdxgame（doc 模型/io/terrain/apply）+ kdxstd；不碰编辑器层与设备。
add_executable(cell_map_bench cell_map_bench/main.cpp)
target_compile_features(cell_map_bench PRIVATE cxx_std_23)
target_link_libraries(cell_map_bench PRIVATE kdxgame kdxstd)

# fsr_own_dump：阶段 3 切片 1 的 **dev-only A0 结构面对拍夹具**（零设备、EXCLUDE_FROM_ALL）。
# 只 import kdxbase 的 upscale_types/upscale_params/upscale_tables + raw_image/file_io，
# 输出与阶段 2 vendor 同 schema 的 manifest + 占位 raw（内容标 UNVERIFIED）；不链 vendor
# 库、不进交付构建、交付四库零 oracle 符号。
add_executable(fsr_own_dump)
target_sources(fsr_own_dump PRIVATE
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_dump"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_dump/main.cppm")
target_compile_features(fsr_own_dump PRIVATE cxx_std_23)
target_link_libraries(fsr_own_dump PRIVATE kdxbase kdxstd)

find_package(Vulkan REQUIRED)

# 阶段 4b：fsr_own_oracle 依赖训练数据集/拆分模块（已迁 kdxsub_training）与训练 SPV；
# KDX_TRAINING=OFF 不建（dev-only 训练夹具，无训练 shader/库产物）。
if(KDX_TRAINING)
# fsr_own_oracle：阶段 3 小步 E 的 **dev-only GPU oracle 夹具**（EXCLUDE_FROM_ALL，要真设备）。
# 在同一 GPU 上用自家 shader SPV（build/kdx/generated_shaders/upscale_*.comp.spv）+ 自家
# upscale_types/params/tables/actions 跑 8 pass 序列，产出同 schema `fsr-oracle-v1` 的
# manifest + KDXRAW01 raw，供 `imgqa fsr-oracle` 与 `build/fsr_oracle_fp32` 对拍。不链
# vendor 库、不调用 vendor 代码、不进交付构建、交付四库零 oracle 符号。
# 依赖 8 枚自家 SPV（kdx 构建产物；显式挂文件依赖，改 shader 只重编这 8 枚）。
set(FSR_OWN_ORACLE_SPVS
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_prepare_inputs.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_luma_pyramid.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_shading_change_pyramid.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_shading_change.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_prepare_reactivity.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_luma_instability.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_accumulate_sharpen.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_rcas.comp.spv"
    # 阶段 4 切片 3b：离线 TBPTT 执行器复用训练图 shader SPV（同一批生成物，不另编）。
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_gt_upload.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_loss_temporal.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_loss_reduce.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_temporal_dloss.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_rcas_adjoint.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_accum_adjoint.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_accum_lr_adjoint.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_instability_adjoint.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_reactivity_adjoint.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_dparams_reduce.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_temporal_prev_out_clear.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_temporal_prev_out_adjoint.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/training_temporal_prev_out_finalize.comp.spv")
add_custom_target(fsr_own_oracle_spv DEPENDS ${FSR_OWN_ORACLE_SPVS})
add_executable(fsr_own_oracle)
target_sources(fsr_own_oracle PRIVATE
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/common.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/gpu.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/forward.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/tbptt_gpu.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/tbptt.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/train.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_oracle/main.cppm")
target_compile_features(fsr_own_oracle PRIVATE cxx_std_23)
target_link_libraries(fsr_own_oracle PRIVATE kdxbase kdxsub_training kdxstd Vulkan::Vulkan)
add_dependencies(fsr_own_oracle fsr_own_oracle_spv)

endif()

# fsr_own_contract：阶段 3 小步 K 的 **dev-only 自家输入契约探针**（EXCLUDE_FROM_ALL，要真设备）。
# 用自家 SPIR-V（prepare_inputs + luma_instability）+ 自家 upscale_params/tables/types 单源，
# 覆盖 4 条输入契约（速度场 scale/分母/符号、jitter 内容位移符号/分母/previous、深度最近方向、
# 真实 D32_SFLOAT 深度格式）+ VVL 干净判据；不链 vendor 库、不调用 vendor API、不进交付构建。
# 拆 5 个模块按职责边界：vk（设备/命令/VVL）/ res（图像/管线/回读）/ num（位编解码）/
# probes（prepare_inputs 三条）/ jitter（jitter 一条）。`just fsr-smoke` 构建并跑它；
# vendor 探针保留 `fsr_smoke` target + `just fsr-smoke-vendor` 作对照。
set(FSR_OWN_CONTRACT_SPVS
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_prepare_inputs.comp.spv"
    "${CMAKE_BINARY_DIR}/kdx/generated_shaders/upscale_luma_instability.comp.spv")
add_custom_target(fsr_own_contract_spv DEPENDS ${FSR_OWN_CONTRACT_SPVS})
add_executable(fsr_own_contract)
target_sources(fsr_own_contract PRIVATE
    FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract/vk.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract/res.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract/num.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract/probes.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract/jitter.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/fsr_own_contract/main.cppm")
target_compile_features(fsr_own_contract PRIVATE cxx_std_23)
target_link_libraries(fsr_own_contract PRIVATE kdxbase kdxstd Vulkan::Vulkan)
add_dependencies(fsr_own_contract fsr_own_contract_spv)

# imgqa：区域归因图像判据工具箱（EXCLUDE_FROM_ALL 继承本目录；just imgqa 显式构建）
add_subdirectory(imgqa)
# meshlet_pack：离线簇化打包器（簇化轴 ★0-a；EXCLUDE_FROM_ALL 继承本目录，
# just build-tools 显式构建；依赖红线 = 不链引擎，见其 CMakeLists 头注释）
add_subdirectory(meshlet_pack)
# mutation：Boost.DLL 变异工装（host 探针 + 只链 kdxbase 的单 TU 插件；EXCLUDE_FROM_ALL 继承
# 本目录，`just mutation` 显式构建）。独立子目录的判据 = 依赖方向：它不吃 slang/inja/lua_core，
# 插件也不许链 kdx_tests（链了就等于把"快"的来源删掉）——见其 CMakeLists.txt 头注释与 README。
add_subdirectory(mutation)
