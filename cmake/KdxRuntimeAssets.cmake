# ─── Runtime 资源拷贝（configs / models / skybox / env → build dir）──────────
# 由 kdx/CMakeLists.txt include。程序按 CWD 相对路径读取，构建期 copy_if_different
# 增量拷贝：改源后下次 just build 即生效，无需重链接。
include_guard()

# 调用：kdx_copy_files(<OUT_VAR> <DEST_SUB> <SRC>...)
# 每源文件 → ${CMAKE_CURRENT_BINARY_DIR}/DEST_SUB/<name>；OUT_VAR 收集输出列表
# （供 add_custom_target DEPENDS）。DEST_SUB 目录自动创建。
function(kdx_copy_files out_var dest_sub)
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

# village 资产是**本地创作产物**（.gitignore 不入 LFS，源工程在仓库外）：干净 checkout 必缺。
# 缺 = WARNING + 从拷贝清单剔除（构建保持绿）；跑 qa/configs/village 时引擎启动期点名缺模型
# （loadGltfModel 抛），不静默回落。再生成路径 = goldensun_assets 工作区 README。
function(kdx_keep_existing_village out_var)
    set(kept "")
    foreach(src IN LISTS ARGN)
        if(src MATCHES "/village_" AND NOT EXISTS "${src}")
            message(WARNING
                "village 资产缺失（本地创作产物，不在仓库）：${src}；跳过拷贝。"
                "跑 qa/configs/village 前按 goldensun_assets 工作区 README 再生成")
        else()
            list(APPEND kept "${src}")
        endif()
    endforeach()
    set(${out_var} ${kept} PARENT_SCOPE)
endfunction()

# ─── configs/ → build configs/ ────────────────────────────────────────────────
# 新增 config 文件需要 just config（file GLOB 在 configure 时求值）。
# configs/input.lua（动作映射）由本条 GLOB 自动纳入运行时拷贝——P1 不另列一行，避免同一份
# 配置出现两个真相源；qa 配置目录缺它时引擎回落内置默认表并 warn 一次（input_map 契约）。
file(GLOB CONFIG_FILES "${PROJECT_SOURCE_DIR}/configs/*")
kdx_copy_files(COPIED_CONFIGS configs ${CONFIG_FILES})
add_custom_target(copy_configs ALL DEPENDS ${COPIED_CONFIGS})

# ─── configs/scenes/* → build configs/scenes/（场景档，docs/场景档_plan.md）───────
# 场景档是「这一张图实际用了什么」的配置层，跟着配置目录走（KDX_CONFIG_DIR 契约）。
# 引擎按 configDir() + "/scenes/<name>.lua" 读，所以 DEST_SUB 必须是 configs/scenes。
# 新增场景档需在此 GLOB 到（just config 重跑）。
file(GLOB CONFIG_SCENE_FILES "${PROJECT_SOURCE_DIR}/configs/scenes/*")
kdx_copy_files(COPIED_CONFIG_SCENES configs/scenes ${CONFIG_SCENE_FILES})
add_custom_target(copy_config_scenes ALL DEPENDS ${COPIED_CONFIG_SCENES})

# ─── assets/*.glb → build models/ ─────────────────────────────────────────────
# glb 在 assets/（git-lfs 管理）。新增模型需在此加一行 + just config。
set(MODEL_GLB_SOURCES
    "${PROJECT_SOURCE_DIR}/assets/transparent.glb"
    "${PROJECT_SOURCE_DIR}/assets/grass_variations.glb"
    "${PROJECT_SOURCE_DIR}/assets/realistic_wooden_cottage_garden_house_3d_model.glb"
    "${PROJECT_SOURCE_DIR}/assets/castle_of_loarre.glb"
    "${PROJECT_SOURCE_DIR}/assets/kyoto_fushimi_inari_taisha_temple.glb"
    "${PROJECT_SOURCE_DIR}/assets/bistro_exterior.glb"
    "${PROJECT_SOURCE_DIR}/assets/bistro_interior_wine.glb"
    "${PROJECT_SOURCE_DIR}/assets/Fox.glb"  # 骨骼动画 A 批：Khronos Fox（LFS 已入库，24 joints / 3 clips，见 assets/Fox.attribution.txt）
    # P3-village（Blender 村庄端到端）：1 张地形 + 9 种可摆放资产，来自
    # /home/robin/program/goldensun_assets/export/（导出契约见该目录 README.md：单 primitive、
    # 节点变换单位阵、AABB 中心=原点、米制）。首项是地形（**不**登记 asset.size = 不可摆放）。
    "${PROJECT_SOURCE_DIR}/assets/village_terrain.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_house_small.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_inn.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_windmill.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_well.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_tree.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_crate.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_barrel.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_fence.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_lamp.glb"
    # 试玩资产（骨骼动画）：主角（19 joints / idle+walk）+ 宝箱（3 joints / close+open）。
    # 同为本地创作产物，走 kdx_keep_existing_village 护栏。
    "${PROJECT_SOURCE_DIR}/assets/village_hero.glb"
    "${PROJECT_SOURCE_DIR}/assets/village_chest.glb")
kdx_keep_existing_village(MODEL_GLB_SOURCES ${MODEL_GLB_SOURCES})
kdx_copy_files(MODEL_GLB_OUTPUTS models ${MODEL_GLB_SOURCES})
add_custom_target(copy_models ALL DEPENDS ${MODEL_GLB_OUTPUTS})

# ─── assets/*.kdx.lua → build models/（债-161：每模型资产 sidecar，与 glb 同名一对一）────
# sidecar 本体是纯文本，但 `.gitattributes` 的 `assets/**/* filter=lfs` 把它一起收进 LFS
# （实测 `git check-attr filter assets/bistro_exterior.kdx.lua` = lfs；原注释写"不走 LFS"是
# 错的，2026-11-12 改正。代价：这类小文本的 `git diff`/`blame` 需要先拉 LFS 对象——要收窄
# pattern 得连 `assets/bag/source_attribution.txt` 等既有对象一起处置，另案）。
# 装载器 = kdx/base/assets/asset_profile.cppm
# 装载点 = main_assets::loadAndMergeProfile（按 models/<name>.kdx.lua 就近装载 + 对账，
# 债-161 Phase 1 已落地）⟹ **这一行没拷到 = 出厂画面直接变**（引擎按门关态跑：无 unitScale、
# 风格全落 pbr），启动日志会有一条 warn 但不会拒启动。
# 新增 sidecar 需在此加一行 + just config（照 MODEL_GLB 形态）。
set(ASSET_KDX_LUA_SOURCES
    "${PROJECT_SOURCE_DIR}/assets/bistro_exterior.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/bistro_interior_wine.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/Fox.kdx.lua"  # 骨骼动画 B1b：anim_fox 场景档的天光/主光默认
    # P3-village：与上面 10 个 village glb 一对一（village_terrain.kdx.lua **不登记 asset.size**
    # ⟹ 不进摆放目录 = 地形不可摆放；其余 9 个登记 asset.size ⟹ 目录 9 条，asset id 见
    # qa/configs/village/scene.lua 的首现序）。缺任何一行 = 该模型落门关态（无盒子尺寸）。
    "${PROJECT_SOURCE_DIR}/assets/village_terrain.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_house_small.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_inn.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_windmill.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_well.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_tree.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_crate.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_barrel.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_fence.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_lamp.kdx.lua"
    # 试玩资产 sidecar：登记 asset.size（hero=0.7571×2.04×0.6，chest=0.82×0.557×0.572）
    # ⟹ 进摆放目录；动画 clip 名由 loader 从 glb 直接解，不在这两个文件里。
    "${PROJECT_SOURCE_DIR}/assets/village_hero.kdx.lua"
    "${PROJECT_SOURCE_DIR}/assets/village_chest.kdx.lua")
kdx_keep_existing_village(ASSET_KDX_LUA_SOURCES ${ASSET_KDX_LUA_SOURCES})
kdx_copy_files(ASSET_KDX_LUA_OUTPUTS models ${ASSET_KDX_LUA_SOURCES})
add_custom_target(copy_asset_profiles ALL DEPENDS ${ASSET_KDX_LUA_OUTPUTS})

# ─── kdx/data/presets/*.lua → build data/presets/（RTGI 批 2 刀 4b-0：程序化预设的**参数本体**）──
# 🔴 **不是配置**：它进不了 configs/，否则会被 `--config-base` 按目录复制走 ⟹ "每份验证配置
# 各带一份内置资产几何" = 按目录复制的第二个真相源（裁决全文 → git:docs/rtgi批2_场景TLAS.md §1.9.2）。
# 但它与 configs/ 那族**同一条运行期资源惯例**：引擎按 **CWD 相对路径** `data/presets/procedural_presets.lua`
# 读（引擎 CWD = build/kdx/），相对路径常量的唯一出处 = `kdx/procedural_preset_data.cppm` 的
# `kProcPresetDataRelativePath`——**本条的 DEST_SUB 必须与它一致**，常驻判据 =
# `tests/test_procedural_preset_data.cppm` 的「相对路径常量与构建期拷贝同一条路径」那条
# （它断言源树绝对路径以该相对路径结尾，漂了即红）。
# `DEPENDS ${src}` ⟹ 改源档后下次 just build **重拷**（引擎加载行跟着变；实测读数 → §1.9.6）。
# 与 sidecar 那条的**关键差别**：装载是**惰性的**（`proceduralPresetOf` 先做 `proc_` 前缀判断），
# 所以只有场景里真有 proc_* 实体时才需要这份文件——出厂 bistro 少这份文件**照跑**，
# 而 proc 场景少了它**必须炸**（两半判据的实测读数都在 §1.9.6）。
# 新增数据档需在此加一行 + just config（照 MODEL_GLB 形态）。
set(PROC_PRESET_DATA_SOURCES
    "${PROJECT_SOURCE_DIR}/kdx/data/presets/procedural_presets.lua")
kdx_copy_files(PROC_PRESET_DATA_OUTPUTS data/presets ${PROC_PRESET_DATA_SOURCES})
add_custom_target(copy_proc_preset_data ALL DEPENDS ${PROC_PRESET_DATA_OUTPUTS})

# ─── kdx/data/scripts/physics_demo.lua → build/data/scripts/（物理脚本 system 示例）────────
# 与上面同一条运行期资源惯例（CWD 相对 `data/`）。脚本由 `physics_script` 用
# lua_cpp 装载；缺文件 = 配置点名要跑脚本却打不开 ⟹ 启动期抛，不静默降级。
# 新增脚本照此加一行（或把此块扩成目录 copy；第一版只有一份示例）。
set(PHYSICS_SCRIPT_SOURCES
    "${PROJECT_SOURCE_DIR}/kdx/data/scripts/physics_demo.lua")
kdx_copy_files(PHYSICS_SCRIPT_OUTPUTS data/scripts ${PHYSICS_SCRIPT_SOURCES})
add_custom_target(copy_physics_script ALL DEPENDS ${PHYSICS_SCRIPT_OUTPUTS})

# ─── kdx/data/scripts/play_demo.lua → build/data/scripts/（P3-play 村庄试玩控制器）──────
# 同一条运行期资源惯例（CWD 相对 `data/`，引擎 CWD = build/kdx/）。这份脚本是玩法本体
# （走格/朝向/E 开箱），由 `play_script` 宿主装载、由 `scene.lua` 的 `play.script` 点名。
# 🔴 缺文件 = 配置点名要跑控制器却打不开 ⟹ `main:play` warn + 不接线（画面退回静态 doc 态），
# 与 physics 那条同一口径：不做"静默画成没有试玩"的降级。
set(PLAY_SCRIPT_SOURCES
    "${PROJECT_SOURCE_DIR}/kdx/data/scripts/play_demo.lua"
    "${PROJECT_SOURCE_DIR}/kdx/data/scripts/play_interior_ground.lua"
    "${PROJECT_SOURCE_DIR}/kdx/data/scripts/play_interior_upper.lua"
    "${PROJECT_SOURCE_DIR}/kdx/data/scripts/play_village_exterior.lua")
kdx_copy_files(PLAY_SCRIPT_OUTPUTS data/scripts ${PLAY_SCRIPT_SOURCES})
add_custom_target(copy_play_script ALL DEPENDS ${PLAY_SCRIPT_OUTPUTS})

# ─── assets/audio/** → build audio/（村庄试玩三路声音）────────────────────────────
# 同一条运行期资源惯例（CWD 相对，引擎 CWD = build/kdx/）；audio.lua 里写
# audio/village_play/<file>。assets/** 走 Git LFS；新增资产需在此加一行 + just config。
set(AUDIO_ASSET_SOURCES
    "${PROJECT_SOURCE_DIR}/assets/audio/village_play/footstep.wav"
    "${PROJECT_SOURCE_DIR}/assets/audio/village_play/chest_ding.wav"
    "${PROJECT_SOURCE_DIR}/assets/audio/village_play/voyage.mp3")
kdx_copy_files(AUDIO_ASSET_OUTPUTS audio/village_play ${AUDIO_ASSET_SOURCES})
add_custom_target(copy_audio_assets ALL DEPENDS ${AUDIO_ASSET_OUTPUTS})

# ─── kdx/data/plans/*.lua → build/data/plans/（生产 Lua plan：water W2b、vfx P2、aa.fsr 3A）──
# 同一条运行期资源惯例（CWD 相对 `data/`，引擎 CWD = build/kdx/）；门关不读，门开缺档 =
# LuaPlanProvider 装载失败 = 启动期拒图（不回落 C++ plan）。
set(LUA_PLAN_SOURCES
    "${PROJECT_SOURCE_DIR}/kdx/data/plans/water_plan.lua"
    "${PROJECT_SOURCE_DIR}/kdx/data/plans/vfx_plan.lua"
    "${PROJECT_SOURCE_DIR}/kdx/data/plans/upscale_own_plan.lua")
# 阶段 4b：训练 plan 属 dev-only 训练子系统；KDX_TRAINING=OFF 不拷（训练子系统不进构建）。
if(KDX_TRAINING)
    list(APPEND LUA_PLAN_SOURCES
        "${PROJECT_SOURCE_DIR}/kdx/data/plans/upscale_train_plan.lua")
endif()
kdx_copy_files(LUA_PLAN_OUTPUTS data/plans ${LUA_PLAN_SOURCES})
# 基图 / 风格化图 plan（`plan base` / `plan stylized`）：显式选路后基图由 Lua plan 产出。
# 目录可能暂时为空（stylized 尚未有生产档），GLOB 在 configure 时求值；新增档需 just config。
file(GLOB LUA_BASE_PLAN_FILES "${PROJECT_SOURCE_DIR}/kdx/data/plans/base/*.lua")
kdx_copy_files(LUA_BASE_PLAN_OUTPUTS data/plans/base ${LUA_BASE_PLAN_FILES})
file(GLOB LUA_STYLIZED_PLAN_FILES "${PROJECT_SOURCE_DIR}/kdx/data/plans/stylized/*.lua")
kdx_copy_files(LUA_STYLIZED_PLAN_OUTPUTS data/plans/stylized ${LUA_STYLIZED_PLAN_FILES})
add_custom_target(copy_lua_plans ALL DEPENDS ${LUA_PLAN_OUTPUTS} ${LUA_BASE_PLAN_OUTPUTS}
    ${LUA_STYLIZED_PLAN_OUTPUTS})

# ─── assets/<dir>/*.png → build skybox/<dir>/（Phase 5.5）────────────────────
# 6 面 cubemap 素材（nightSky/rainbow，面顺序定案见 git:phase5_5_plan.md）。
# 新增素材目录需在此加 dir 名 + just config（GLOB 于 configure 时求值）。
set(SKYBOX_DIRS nightSky rainbow)
set(SKYBOX_OUTPUTS)
foreach(dir ${SKYBOX_DIRS})
    file(GLOB SKYBOX_DIR_FILES "${PROJECT_SOURCE_DIR}/assets/${dir}/*")
    kdx_copy_files(_skybox_outs skybox/${dir} ${SKYBOX_DIR_FILES})
    list(APPEND SKYBOX_OUTPUTS ${_skybox_outs})
endforeach()
add_custom_target(copy_skybox ALL DEPENDS ${SKYBOX_OUTPUTS})

# ─── assets/env/*.hdr → build env/（出厂与 QA 用图，入 LFS）──────────────────
# 2026-11-12 起随仓库跟踪。原先这些图只存在于 **gitignore 的 `Bistro_v5_2/`**（本机 drop，
# 干净 checkout 拿不到），而原注释写的"缺失时告警回落 faces PNG，干净 checkout 仍可运行"
# 对 rtgi 这条路径**不成立**：实测缺失 → 天空表烘焙 `TextureDecodeFailed` → 引擎退出 255
# → `just gates` 第五道冒烟才红。
# 🔴 所以这里改成**响亮失败**：缺文件、或 LFS 对象没拉下来（拷进去一份 130 B 指针文本 = 引擎
# 报一个和真因无关的解码错误），都在 configure 期 FATAL 点名并给取回命令。
# 「哪张图必须存在」的判据本体不在这里，而是「配置引用 ↔ 供给通道」的对账 =
# `tests/test_env_asset_contract.cppm`（`just test`，毫秒级）；本表只声明供给方式。
# 来路分两种：`san_giuseppe`（出厂交付图）与 `band_e25_w0.6_i4000`（nm_rig 窄带图——其生成
# 脚本 `git:tools/env_band_hdr.py` 已随图变体收敛刀②.2 `d117845` 删除，现**不可再生产**，故入库）。
# `transparent_gi_dim.hdr` 不在本表：它由 `tools/qa_scenes.py` 现生成（可再生 ⟹ 不入库）。
set(ENV_HDR_FILES san_giuseppe_bridge_4k.hdr band_e25_w0.6_i4000.hdr night_sky_2k.hdr)
set(ENV_HDR_SOURCES)
foreach(hdr ${ENV_HDR_FILES})
    set(hdr_src "${PROJECT_SOURCE_DIR}/assets/env/${hdr}")
    if(NOT EXISTS ${hdr_src})
        message(FATAL_ERROR
            "环境贴图缺失：assets/env/${hdr}（configs/scene.lua 或 qa/configs/ 在引用它，走 LFS）\n"
            "  取回：git lfs pull --include assets/env")
    endif()
    file(READ "${hdr_src}" _hdr_head LIMIT 40)
    if(_hdr_head MATCHES "^version https://git-lfs")
        message(FATAL_ERROR
            "assets/env/${hdr} 还是 LFS 指针文本（对象没拉下来）：git lfs pull --include assets/env")
    endif()
    list(APPEND ENV_HDR_SOURCES ${hdr_src})
endforeach()
kdx_copy_files(ENV_HDR_OUTPUTS env ${ENV_HDR_SOURCES})
add_custom_target(copy_env_hdr ALL DEPENDS ${ENV_HDR_OUTPUTS})
