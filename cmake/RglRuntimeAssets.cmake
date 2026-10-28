# ─── Runtime 资源拷贝（configs / models / skybox / env → build dir）──────────
# 由 rgl/CMakeLists.txt include。程序按 CWD 相对路径读取，构建期 copy_if_different
# 增量拷贝：改源后下次 just build 即生效，无需重链接。
include_guard()

# 调用：rgl_copy_files(<OUT_VAR> <DEST_SUB> <SRC>...)
# 每源文件 → ${CMAKE_CURRENT_BINARY_DIR}/DEST_SUB/<name>；OUT_VAR 收集输出列表
# （供 add_custom_target DEPENDS）。DEST_SUB 目录自动创建。
function(rgl_copy_files out_var dest_sub)
    set(dest_dir "${CMAKE_CURRENT_BINARY_DIR}/${dest_sub}")
    file(MAKE_DIRECTORY ${dest_dir})
    set(outputs "")
    foreach(src IN LISTS ARGN)
        get_filename_component(name ${src} NAME)
        set(out "${dest_dir}/${name}")
        add_custom_command(
            OUTPUT ${out}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${src} ${dest_dir}/
            DEPENDS ${src}
            COMMENT "Copying ${name} to ${dest_sub}/ ..."
            VERBATIM
        )
        list(APPEND outputs ${out})
    endforeach()
    set(${out_var} ${outputs} PARENT_SCOPE)
endfunction()

# ─── configs/ → build configs/ ────────────────────────────────────────────────
# 新增 config 文件需要 just config（file GLOB 在 configure 时求值）。
file(GLOB CONFIG_FILES "${PROJECT_SOURCE_DIR}/configs/*")
rgl_copy_files(COPIED_CONFIGS configs ${CONFIG_FILES})
add_custom_target(copy_configs ALL DEPENDS ${COPIED_CONFIGS})

# ─── assets/*.glb → build models/ ─────────────────────────────────────────────
# glb 在 assets/（git-lfs 管理）。新增模型需在此加一行 + just config。
set(MODEL_GLB_SOURCES
    "${PROJECT_SOURCE_DIR}/assets/transparent.glb"
    "${PROJECT_SOURCE_DIR}/assets/grass_variations.glb"
    "${PROJECT_SOURCE_DIR}/assets/realistic_wooden_cottage_garden_house_3d_model.glb"
    "${PROJECT_SOURCE_DIR}/assets/castle_of_loarre.glb"
    "${PROJECT_SOURCE_DIR}/assets/kyoto_fushimi_inari_taisha_temple.glb"
    "${PROJECT_SOURCE_DIR}/assets/bistro_exterior.glb")
rgl_copy_files(MODEL_GLB_OUTPUTS models ${MODEL_GLB_SOURCES})
add_custom_target(copy_models ALL DEPENDS ${MODEL_GLB_OUTPUTS})

# ─── assets/*.rgl.lua → build models/（债-161：每模型资产 sidecar，与 glb 同名一对一）────
# sidecar 是纯文本（**不走 LFS**，.gitignore 无匹配规则）；装载器 = rgl/asset_profile.cppm
# 装载点 = main_assets::loadAndMergeProfile（按 models/<name>.rgl.lua 就近装载 + 对账，
# 债-161 Phase 1 已落地）⟹ **这一行没拷到 = 出厂画面直接变**（引擎按门关态跑：无 unitScale、
# 风格全落 pbr），启动日志会有一条 warn 但不会拒启动。
# 新增 sidecar 需在此加一行 + just config（照 MODEL_GLB 形态）。
set(ASSET_RGL_LUA_SOURCES
    "${PROJECT_SOURCE_DIR}/assets/bistro_exterior.rgl.lua")
rgl_copy_files(ASSET_RGL_LUA_OUTPUTS models ${ASSET_RGL_LUA_SOURCES})
add_custom_target(copy_asset_profiles ALL DEPENDS ${ASSET_RGL_LUA_OUTPUTS})

# ─── rgl/data/*.lua → build data/（RTGI 批 2 刀 4b-0：程序化预设的**参数本体**）──────
# 🔴 **不是配置**：它进不了 configs/，否则会被 `--config-base` 按目录复制走 ⟹ "每份验证配置
# 各带一份内置资产几何" = 按目录复制的第二个真相源（裁决全文 → docs/rtgi批2_场景TLAS.md §1.9.2）。
# 但它与 configs/ 那族**同一条运行期资源惯例**：引擎按 **CWD 相对路径** `data/procedural_presets.lua`
# 读（引擎 CWD = build/rgl/），相对路径常量的唯一出处 = `rgl/procedural_preset_data.cppm` 的
# `kProcPresetDataRelativePath`——**本条的 DEST_SUB 必须与它一致**，常驻判据 =
# `tests/test_procedural_preset_data.cppm` 的「相对路径常量与构建期拷贝同一条路径」那条
# （它断言源树绝对路径以该相对路径结尾，漂了即红）。
# `DEPENDS ${src}` ⟹ 改源档后下次 just build **重拷**（引擎加载行跟着变；实测读数 → §1.9.6）。
# 与 sidecar 那条的**关键差别**：装载是**惰性的**（`proceduralPresetOf` 先做 `proc_` 前缀判断），
# 所以只有场景里真有 proc_* 实体时才需要这份文件——出厂 bistro 少这份文件**照跑**，
# 而 proc 场景少了它**必须炸**（两半判据的实测读数都在 §1.9.6）。
# 新增数据档需在此加一行 + just config（照 MODEL_GLB 形态）。
set(PROC_PRESET_DATA_SOURCES
    "${PROJECT_SOURCE_DIR}/rgl/data/procedural_presets.lua")
rgl_copy_files(PROC_PRESET_DATA_OUTPUTS data ${PROC_PRESET_DATA_SOURCES})
add_custom_target(copy_proc_preset_data ALL DEPENDS ${PROC_PRESET_DATA_OUTPUTS})

# ─── assets/<dir>/*.png → build skybox/<dir>/（Phase 5.5）────────────────────
# 6 面 cubemap 素材（nightSky/rainbow，面顺序定案见 git:phase5_5_plan.md）。
# 新增素材目录需在此加 dir 名 + just config（GLOB 于 configure 时求值）。
set(SKYBOX_DIRS nightSky rainbow)
set(SKYBOX_OUTPUTS)
foreach(dir ${SKYBOX_DIRS})
    file(GLOB SKYBOX_DIR_FILES "${PROJECT_SOURCE_DIR}/assets/${dir}/*")
    rgl_copy_files(_skybox_outs skybox/${dir} ${SKYBOX_DIR_FILES})
    list(APPEND SKYBOX_OUTPUTS ${_skybox_outs})
endforeach()
add_custom_target(copy_skybox ALL DEPENDS ${SKYBOX_OUTPUTS})

# ─── Bistro_v5_2/*.hdr → build env/（Phase 8 批次 ②b）────────────────────────
# .hdr 属 gitignore 本地素材（Bistro_v5_2/ 1.7G 不入 git）：存在才拷，缺失时引擎按
# scene.lua environment.hdr 探测告警并回落 faces PNG 路径（干净 checkout 仍可运行）。
# 新增 .hdr 素材需在此加文件名 + just config。
set(ENV_HDR_FILES san_giuseppe_bridge_4k.hdr)
set(ENV_HDR_EXISTING)
foreach(hdr ${ENV_HDR_FILES})
    set(hdr_src "${PROJECT_SOURCE_DIR}/Bistro_v5_2/${hdr}")
    if(EXISTS ${hdr_src})
        list(APPEND ENV_HDR_EXISTING ${hdr_src})
    endif()
endforeach()
if(ENV_HDR_EXISTING)
    rgl_copy_files(ENV_HDR_OUTPUTS env ${ENV_HDR_EXISTING})
    add_custom_target(copy_env_hdr ALL DEPENDS ${ENV_HDR_OUTPUTS})
endif()
