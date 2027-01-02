# slangc 由 Slang 官方预构建提供：FetchContent 下载（cmake/SlangFetch.cmake，
# 根 CMakeLists 顶部已调用 kdx_fetch_slang() 设置 SLANGC_EXECUTABLE）。
# 模块分解（2026-09-23 瘦身）：
#   cmake/KdxSlang.cmake         SLANG_FLAGS 契约 + compile_slang/kdx_shader
#   cmake/KdxReflection.cmake    反射管线 + reflect/reflection_check
#   cmake/KdxChecks.cmake        source_checks（样式 + Doxygen）+ shader_dep_check（DEP 表）
#   cmake/KdxRuntimeAssets.cmake configs/models/skybox/env 拷贝
#   cmake/KdxMeshlets.cmake    簇产物构建期生成（★0-b2，meshlet_pack 清单内模型）
include(${CMAKE_SOURCE_DIR}/cmake/KdxSlang.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KdxReflection.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KdxChecks.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KdxRuntimeAssets.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KdxMeshlets.cmake)

# ─── Shader Compilation ───────────────────────────────────────────────────────
# kdx_shader(<name> <OUT_VAR> [<DEP>...])：短名相对 shaders/，DEP = import 契约文件。
# （OUT_VAR 供调试；add_executable 经全局属性 KDX_SPV_OUTPUTS 汇总，勿依赖散落变量。）
kdx_shader(model.mesh MODEL_MESH_SPV model material scene scene_tables material_class skinning)
# 簇化轴 ★1-a1ii-α：读簇产物的 mesh shader（影子叠加）。调试档 = 泛型特化
# （`IMeshletVariant` 的 MeshletDebugOffset / MeshletTint）：门 = 选 SPV 变体不是运行时 flag
# （2026-10-02 slang fp 重排教训）。产物名保持 `<src>_<档>.spv` ⟹ registry / 配置不动。
kdx_shader_specialize(meshlet.mesh MESHLET_MESH_SPV MeshletDelivery meshlet.mesh model material scene scene_tables material_class)
kdx_shader_specialize(meshlet.mesh MESHLET_MESH_DEBUG_SPV MeshletDebugOffset meshlet.mesh_MESHLET_DEBUG_OFFSET model material scene scene_tables material_class)
# ★0.5-b2 共面双臂阳性对照档（债-129 S2 起门 = `meshlet.instrument = "tint"`，原
# `meshlet.tint` 布尔）：只把着色输入写常数、clip 不动（与 DebugOffset 正交，见
# meshlet.mesh.slang 的 IMeshletVariant 注释）。三值键下「同真让位」形态写不出来（判据 3 只用
# tint、判据 4 只用 offset，从不同时用 = 合并的存在理由）。
kdx_shader_specialize(meshlet.mesh MESHLET_MESH_TINT_SPV MeshletTint meshlet.mesh_MESHLET_TINT model material scene scene_tables material_class)
# forward-only frag（model/model_pbr/model_phong/model_pbr_ibl/model_vegetation/model_light）
# 与天空盒（skybox.mesh/skybox.frag）已删（2026-10-18 图变体收敛刀②.2，
# git:docs/archive/图变体收敛_plan.md §5：forward 图本体删除，绘制机制随刀②消失）。
# Phase 7 D1：deferred G-buffer 几何 frag（mesh 复用 model.mesh.spv，写 4 MRT，import scene 对象矩阵）
# Phase 8 ③a：normal 贴图导数 TBN + ORM（normalmap.slang 契约，与已删除的 forward 路
# 严格同源——历史对偶，见 git history @ < 2026-10-18）
kdx_shader(deferred_geometry.frag DEFERRED_GEOM_FRAG_SPV model material scene normalmap scene_tables material_class material_lobes wet_surface)
# 零贴图程序化材质：同一份泛型入口按图案类型特化（-specialize <Pattern>），图案数学在
# procedural_patterns.slang（噪声基元 procedural_noise.slang）。spec 名 → SPV 的接线 =
# configs/material_wiring.lua；资产 sidecar 只登记风格键，不写 SPV 路径。
kdx_shader_specialize(procedural_geometry.frag PROC_BRICK_FRAG_SPV BrickPattern proc_brick.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_WOOD_FRAG_SPV WoodPattern proc_wood.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_STONE_FRAG_SPV StonePattern proc_stone.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_ROCK_FRAG_SPV RockPattern proc_rock.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_GRASS_FRAG_SPV GrassPattern proc_grass.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_THATCH_FRAG_SPV ThatchPattern proc_thatch.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_LEATHER_FRAG_SPV LeatherPattern proc_leather.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_METAL_FRAG_SPV MetalPattern proc_metal.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_LEAF_FRAG_SPV LeafPattern proc_leaf.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_PAINT_FRAG_SPV PaintPattern proc_paint.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_TILE_FRAG_SPV TilePattern proc_tile.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_WATER_FRAG_SPV WaterPattern proc_water.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
kdx_shader_specialize(procedural_geometry.frag PROC_WATERWEED_FRAG_SPV WaterweedPattern proc_waterweed.frag model material scene normalmap scene_tables material_class procedural_patterns procedural_noise)
# 材质类别收敛刀 B：deferred 类别 wrapper 已删——类别走逐物体 od.materialClass（运行时），
# 本文件一份覆盖四类别（旧 Phase 8 批次 F 的 #define wrapper 形态作废）。
# 透明混合管线刀1（git:docs/透明混合管线_plan.md §1-3）：BLEND 图元的前向着色 frag + 类别 wrapper
#（刀 C 将把 veg/lamp 两份也收掉，unlit 因偏导早退保守单列）。
# 🔴 与 deferred_geometry 那一族的根本差别 = 本族**只写一张色附件**（透明 pass 挂 scene_hdr），
# 而 blend 图元只可能落在透明段 ⟹ 规格路由里 blend 分支必须排在 material_rules 之前
#（scene_config::resolvePipelineSpecName，顺序即护栏：5-MRT 条目画进单附件 pass 是 VVL 才炸的形态）。
# 算式在 pbr.slang（与 light.frag 同一份），GI 取样面在 rtgi.slang（同 light.frag 共用，
# 透明段 2026-11-02 起消费 binding 36..45），本族只加"材质从 heap 读 + alpha 出像素 + 类别运行时化"。
# 刀 C：veg/lamp wrapper 删除，类别走逐物体 od.materialClass；仅 unlit 留单独 SPV（偏导早退）。
# 透明段（BLEND）前向着色：交付态 `TransparentLit`（Pbr/Vegetation/Light 三类一份 SPV，类别走
# 逐物体 od.materialClass）+ unlit 特化 `TransparentUnlit`（早退折成死码，见 shader 里的接口注释）。
# 2026-11-22 起 unlit 不再是 `#define` + `#include` 的 wrapper 文件，产物名沿用 `transparent_unlit.frag.spv`
# ⟹ registry / configs / 测试一字不改。
kdx_shader_specialize(transparent.frag TRANSPARENT_FRAG_SPV TransparentLit transparent.frag model material scene scene_tables normalmap env lights shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_class transmission material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
kdx_shader_specialize(transparent.frag TRANSPARENT_UNLIT_FRAG_SPV TransparentUnlit transparent_unlit.frag model material scene scene_tables normalmap env lights shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_class transmission material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# Phase 7 D1：light pass（全屏大三角 mesh + 采样 G-buffer 的 deferred 光照 frag）。
# DEP 里的 pbr = 共享着色核（2026-10-18 透明混合管线刀0 抽出，git:docs/透明混合管线_plan.md §1-2）：
# 改 pbr.slang 必须触发 light.frag **全部六个变体**重编译（漏一个 = 该变体吃陈旧 SPV，
# 而门关/门开各档分别红，是最难归因的一类静默错图）；lights 仍留在 DEP 是 R1 的**传递闭包**
# 要求（light.frag → pbr → lights），不是本文件直接 import。rtgi = GI 取样面（2026-11-02 自
# 本文件抽出，透明段同吃）：改它必须触发 light.frag 六个变体 + 四个 transparent 变体重编译。
# scene_tables（P2a）：light.frag 经 readObjectMaterialExt 读 per-object 材质扩展表（binding 54）
# ⟹ 改它必须重编 light 六个变体（六个变体逐一登记，漏一个 = 该变体吃陈旧 SPV）。
kdx_shader(light.mesh LIGHT_MESH_SPV)
kdx_shader(light.frag LIGHT_FRAG_SPV scene scene_tables lights sky shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_class material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# 批 11.3-1e：IZB 消费变体（-DIZB_CONSUME；门关选原版 = 逐位红线构造性保证，见 KdxSlang.cmake）
kdx_shader_defined(light.frag LIGHT_IZB_FRAG_SPV IZB_CONSUME scene scene_tables lights sky shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# 批 11.5：PCSS 接触硬化软阴影变体（-DPCSS_SOFT；阴影采样 frag = light.frag 一族——
# forward 三个 import shadow 的 frag 已随刀②删除）。
# 门关选原版 = 逐位红线构造性保证；IZB×PCSS 组合 = 双 define（registry 拼接顺序 = 此处顺序））
kdx_shader_defined(light.frag LIGHT_PCSS_FRAG_SPV PCSS_SOFT scene scene_tables lights sky shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
kdx_shader_defined2(light.frag LIGHT_IZB_PCSS_FRAG_SPV IZB_CONSUME PCSS_SOFT scene scene_tables lights sky shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# 批 11.6d-2：EVSSM 远场软阴影变体（-DEVSSM_SOFT；同 light.frag 一族 + IZB 组合，
# 门控模式同 11.5。两门同开 = shadow.slang 内 EVSSM 优先分支）
kdx_shader_defined(light.frag LIGHT_EVSSM_FRAG_SPV EVSSM_SOFT scene scene_tables lights sky shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
kdx_shader_defined2(light.frag LIGHT_IZB_EVSSM_FRAG_SPV IZB_CONSUME EVSSM_SOFT scene scene_tables lights sky shadow pbr rtgi rtgi_units rtgi_volume_field rtgi_surface_probe material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# Phase 11 批 11.2：级联阴影 depth-only 管线。mesh 自带 8B push（objectIndex +
# cascadeIndex）——**不 import material.slang**：共享的 4B DrawArgs 契约不能为阴影多加一个
# 字段（改了 = 1591 条模型条目全重建），故阴影管线自带 push 块。frag 空壳（无输出）。
# shadow.slang（采样契约，被 deferred light 路 import；forward 侧同修已随刀②删除）无新结构体 → 不需单独反射管线。
# 骨骼动画 B2：shadow.mesh 接上 skinning.slang（binding 58/59，影子跟蒙皮走）；DEP 登记
# 保证改蒙皮核会重编本 SPV（shader-dep-check 的 import 闭包 ⊆ DEP 判据）。
kdx_shader(shadow.mesh SHADOW_MESH_SPV model scene scene_tables material_class skinning)
kdx_shader(shadow.frag SHADOW_FRAG_SPV)
# 🔴 MASK 材质的阴影镂空（2026-11-01）：**门控变体**——原版两行一字不动 = 不透明图元仍走
# 原版 SPV（交付图逐位），只有 MASK 图元的管线条目选这一对变体（frag 采 baseColor 的 alpha
# 后 discard）。双开定义理由 = mesh 侧要输出 uv/cutoff 两枚 varying、frag 侧要吃它们，
# 只改一侧会撞"mesh 输出与 frag 入口签名不匹配"的管线创建失败。
kdx_shader_defined(shadow.mesh SHADOW_MESH_ALPHA_SPV SHADOW_ALPHA_TEST model scene scene_tables skinning)
kdx_shader_defined(shadow.frag SHADOW_FRAG_ALPHA_SPV SHADOW_ALPHA_TEST)
# I2 Phase 3a：点光 EVSSM 的 face 深度变体（SHADOW_POINT_FACE → 读 binding 74 的面 view-proj）。
# 与上面两行同一条「门控变体」纪律：原版一字不动，只有 evssm/hybrid 档的克隆条目选它。
# MASK 面 = 双定义（面矩阵 + alpha test），frag 复用 SHADOW_ALPHA_TEST 那份。
kdx_shader_defined(shadow.mesh SHADOW_MESH_POINT_FACE_SPV SHADOW_POINT_FACE model scene scene_tables material_class skinning)
kdx_shader_defined2(shadow.mesh SHADOW_MESH_POINT_FACE_ALPHA_SPV SHADOW_POINT_FACE SHADOW_ALPHA_TEST model scene scene_tables material_class skinning)
# 簇化轴 ★18-B1：阴影段**簇路径** depth-only mesh（§18.5 前置清单 / §18.6 第一刀）。
# 🔴 DEP 只有 scene：本文件不 import model（簇路径不读 modelVertexBuffer，读簇顶点池 @17）、
# 不 import material（自带 12B push 块，理由照 shadow.mesh.slang 头注释）。frag **复用**
# shadow.frag.spv（输出接口同为 ShadowVertexOutput）→ 本行不新增 frag target。
kdx_shader(shadow_meshlet.mesh SHADOW_MESHLET_MESH_SPV scene scene_tables material_class)
# ★M-1b（docs/mdi_plan.md §19.2 D2）真 MDI 变体：门 = 选 SPV 变体（同 MESHLET_DEBUG_OFFSET 先例），
# 门关用的还是上面那份原版 SPV、那条原管线条目，一字节不动 = 逐位不变构造性保证。
kdx_shader_defined(shadow_meshlet.mesh SHADOW_MESHLET_MDI_MESH_SPV MDI_SHADOW scene scene_tables)
# 债-140 **mesh 取址链自证**变体（门 `diagnostics.shader_selfcheck`，与 task 侧同一枚门）：
# 双定义 MDI_SHADOW + SHADOW_SELFCHECK → shadow_meshlet.mesh_MDI_SHADOW_SHADOW_SELFCHECK.spv。
# 🔴 必须双定义而不是只加 SHADOW_SELFCHECK：自证读的是 MDI 才有的 payload，且 latch 支挂在
#    `#if defined(MDI_SHADOW) && defined(SHADOW_SELFCHECK)` 下；只带 SHADOW_SELFCHECK 编出来的
#    是非 MDI 形态，与自证条目对不上。门关选上面那份 MDI 原版（实测逐字节不变）。
kdx_shader_defined2(shadow_meshlet.mesh SHADOW_MESHLET_MDI_SELFCHECK_MESH_SPV MDI_SHADOW
                    SHADOW_SELFCHECK scene scene_tables)
# ★M-3T-a（docs/mdi_plan.md §19.16）：DrawIndex 的声明处从 mesh 入口搬进 **task** 入口
# ——§19.9 实测它在 mesh 入口毒化 gfx1151 的后续 mesh draw，§19.15 实测声明在 task 入口不触发。
# 🔴 必须独立编译：slang#10123（task 与 mesh 同模块时 payload 变量被复制成两份，NV 实测越界读）。
# 🔴 DEP 为空是对的：本文件是纯中继、不 import 任何模块，而 R1 查的是"import 闭包 ⊆ DEP"
#    ——挂个用不上的 DEP 只会给 task 加一条假编译前置（`kdx_shader_defined` 的第三参是 DEFINE 不是 DEP）。
kdx_shader(shadow_meshlet.task SHADOW_MESHLET_TASK_SPV)
# 债-140 **A2 着色器自证**变体（门 `diagnostics.shader_selfcheck`）：同一 .slang 的
# -DSHADOW_SELFCHECK 产物 → shadow_meshlet.task_SHADOW_SELFCHECK.spv。门关选上面那份原版
# = 自证指令连存在都不存在（逐位不变的构造性保证；先例 = light.frag 的 IZB_CONSUME，
# 教训 = 运行时 flag 挡不住 slang 重排 fp 融合，2026-10-02 实测 105401 像素漂移）。
kdx_shader_defined(shadow_meshlet.task SHADOW_MESHLET_TASK_SELFCHECK_SPV SHADOW_SELFCHECK)
# 债-140 §26/§27 直派模拟变体（门 `meshlet.mdi_shadow_direct`，gfx1151 workaround）：同一 .slang
# 的 -DMDI_DIRECT 产物。行号走 SV_GroupID.x + gcX 早退，执行器发直派（不经 MDI 间接命令）。
kdx_shader_defined(shadow_meshlet.task SHADOW_MESHLET_TASK_DIRECT_SPV MDI_DIRECT)
# Phase 8 批次 ①：HDR tonemap frag（mesh 复用 light.mesh.spv；import scene 读 @56 曝光）
# 输出刻度是**泛型特化**（2026-11-22 起的变体机制；不是 -D 宏）：
#   · TonemapSdr   → tonemap.frag.spv（交付态，恒等，指令流与原版一致）
#   · TonemapScRgb → tonemap.frag_HDR_SCRGB.spv（ACES 后乘 203/80；KWin scRGB 债-201）
kdx_shader_specialize(tonemap.frag TONEMAP_FRAG_SPV TonemapSdr tonemap.frag scene material_class)
kdx_shader_specialize(tonemap.frag TONEMAP_HDR_SCRGB_FRAG_SPV TonemapScRgb tonemap.frag_HDR_SCRGB
    scene material_class)
# P1-F1 可选曲线档（runtime.lua `tonemap.curve = "filmic"`，默认 "aces"）：同一份源的自有
# filmic 特化，SDR 与 scRGB 各一份（刻度乘数在 encode 里，曲线在两档间逐字相同）。
# 🔴 与上面两条是**并列的完整变体**而不是 -D 宏：选哪份由启动期配置决定（门 = 选 SPV 变体），
#    默认档选的仍是上面那两份 ⟹ 出厂逐位不变的构造性保证。
kdx_shader_specialize(tonemap.frag TONEMAP_FILMIC_FRAG_SPV TonemapFilmicSdr tonemap.frag_FILMIC
    scene material_class)
kdx_shader_specialize(tonemap.frag TONEMAP_FILMIC_HDR_SCRGB_FRAG_SPV TonemapFilmicScRgb
    tonemap.frag_FILMIC_HDR_SCRGB scene material_class)
# RTAO = AO 的唯一通道（pass state / 管线条目 / SPV / 施加点四者同生同死；旧的 SSAO
# `ao.frag` 已随「砍旧退化链」删除，理由全文 → kdx/pass_vocabulary.cppm::kRtaoState）。
# 它写 R8 可见度附件（附件名恒 `ao`），施加点 = GI 间接漫反射（light 与透明段同口径）。
# DEP 只列 scene（worldFromDepth / octDecode / readAoStrength
# 三处都住 scene.slang，binding 22 头区随 import 带出）。
kdx_shader(rtao.frag RTAO_FRAG_SPV scene material_class)
# 债-178 接触阴影（门 configs/shadow.lua 顶层 `contact_shadow`，**三档枚举** off/ss/rt，默认 off）：
# 又一条**独立**的全屏 fragment pass，写自己的 R8 可见度附件，施加点 = `light.frag` 的**直接光**
# 阴影因子（与两条 AO 通道互不重叠：AO 乘 IBL 漫反射 / GI 间接漫反射，直接光那一项不过 AO，
#  裁决 → docs/rtgi_plan.md §4.3「按光照项分工」）。
# 🔴 不是 `light.frag` 的又一个变体：那边已有 六 枚 SPV（原 / IZB / PCSS / EVSSM 及组合），
# 每加一版就要重立全部锚；本形态门关 = 图里根本没有这条 pass = 出厂形态**结构性**不变。
# 🔴 **两份 frag = 同一个门的两个档**（`_ss` 屏幕空间深度步进 / `_rt` TLAS 短射线），共用同一条
# pass、同一张附件、同一个施加点，只在装配期选一份 SPV（`addContactShadowEntry` 按档查 spec）。
# 为什么留两档而不是选一个：ss 档不依赖 TLAS、rt 档能遮屏幕外的遮挡体，取舍是**帧预算**
# 问题，用户拍板「两条都保留，做成同一个门的三档，以后看帧数预算再裁」→ docs/contact_shadow_plan.md。
# DEP 只列 scene（readSceneLight / readSsrParams / readSsrViewProj / readRtgiParams / octDecode /
# worldFromDepth / uvFromClip 的读取面都住 scene.slang，binding 22/31/35 随 import 带出）。
kdx_shader(contact_shadow_ss.frag CONTACT_SHADOW_SS_FRAG_SPV scene material_class)
kdx_shader(contact_shadow_rt.frag CONTACT_SHADOW_RT_FRAG_SPV scene material_class)
# 前向点光硬阴影（configs/shadow.lua 顶层 `point_shadows = "off" | "rt"`，出厂 "rt"）：又一条独立
# 全屏 fragment pass，写按灯数伸缩的可见度 storage buffer（binding 63，PointShadowWord 打包
# 8-bit/灯；旧 RGBA8 颜色附件仅保留作图形态/调试观察），施加点 = light.transparent 的
# `shadeLights` 点光分支（与 contact shadow 那条定向光轴互不覆盖）。门关 = 图里
# 没有这条 pass = 出厂形态**结构性**不变（同 contact shadow 的纪律）。DEP = scene（octDecode /
# readRtgiParams）+ lights（readLightCount / readGpuLight，binding 24 灯位）。
kdx_shader(point_shadow.frag POINT_SHADOW_FRAG_SPV scene lights material_class scene_tables transmission material_lobes point_shadow_policy point_shadow_rt point_shadow_evssm)
# I2 Phase 2：点光策略变体（`point_shadows = "rt_ssp"/"evssm"/"hybrid"` 三档选它；旧 "off"/"rt"
# 仍选上面那条原版 SPV ⟹ 旧档 token 流与编译产物逐位不变）。接口差 = 变体读 binding 73 的
# PointShadowPolicyBlock（scene data 尾区），泛型特化表达不了全局 binding 的**使用**，故留 -D。
kdx_shader_defined(point_shadow.frag POINT_SHADOW_POLICY_FRAG_SPV POINT_SHADOW_POLICY scene lights material_class scene_tables transmission material_lobes point_shadow_policy point_shadow_rt point_shadow_evssm)
kdx_shader(velocity.frag VELOCITY_FRAG_SPV scene material_class temporal_reprojection)   # 批 14.4：逐像素速度场（全屏 pass，消费 scene data 既有槽位）
# D 批（债-35 ②）：蒙皮对象速度 prepass（独立入口，不动 skinning.slang）。mesh 用上一帧调色板/
# 对象矩阵算 prevClip（binding 60/61 来自独立历史 buffer）；frag 按 velocity.frag 同式算基空间速度
# 并把 .w 置 1 作蒙皮覆盖标记。DEP 与 model.mesh 同集（多读两张历史表，不新开契约类型）。
kdx_shader(velocity_skinned.mesh VELOCITY_SKINNED_MESH_SPV model material scene scene_tables material_class skinning)
kdx_shader(velocity_skinned.frag VELOCITY_SKINNED_FRAG_SPV scene material_class)
# 批 12.6 TAA：时域滤波 frag（mesh 复用 light.mesh.spv；import scene 读 @64 invViewProj
# + TAA 尾区 @723456；binding 4 本帧色 / 5 历史 / 6 深度 / 7 线性 sampler / 8 point sampler）
# 批 14.5 第三批：AO 施加专用全屏 pass（把「AO 乘在时域滤波之前」从 taa.frag 里抽出来，
# 与「谁做时域」解耦；mesh 复用 light.mesh.spv，binding 4 色 / 5 共享 sampler / 6 ao 可见度）
kdx_shader(ao_apply.frag AO_APPLY_FRAG_SPV scene material_class)
# 批 15.3 子步 B：SSR 拆两 pass（march 本体半分辨率写 premultiplied ssr_trace + 全分辨率
# apply 做粗糙度感知螺旋模糊后加法；15.1 的单 pass ssr.frag 自此退役，见两文件头注释）。
# P1-D1：trace 的 IBL 相减改走 pbr.slang 的共享算式（shadeAmbient，只算环境镜面），
# 并按 MaterialClass/材质扩展分类 ⟹ DEP 补 pbr（自身又 import lights）、
# scene_tables（readObjectMaterialExt，binding 54）。
kdx_shader(ssr_trace.frag SSR_TRACE_FRAG_SPV scene ssr_trace material_class pbr scene_tables lights material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
kdx_shader(ssr_apply.frag SSR_APPLY_FRAG_SPV scene material_class)
kdx_shader(taa.frag TAA_FRAG_SPV scene material_class temporal_reprojection)
# Phase 7b（批次 5）：GPU culling compute。契约 = cull_tables.slang（三张表的元素类型，
# 经 cull_tables_schema.lua 反射成 C++ 侧同一份布局；本文件自此零字节字面量）。🔴 契约**必须列
# DEP**：漏登 = 改契约不触发本 SPV 重编译（stale SPV 静默残留，check_shader_deps R1 点名）。
kdx_shader(cull.comp CULL_SPV scene scene_tables cull_tables material_class)
# 簇化轴 ★1-a2-i：逐簇视锥剔除 compute（一线程一剔除项）。契约 = meshlet_cull.slang
#（C API 反射单一真相源，非 cull.comp 那套手写字节偏移）。🔴 契约**必须列 DEP**：漏登 =
# 改契约不触发本 SPV 重编译（stale SPV 静默残留，check_shader_deps R1 点名）。
kdx_shader(meshlet_cull.comp MESHLET_CULL_SPV meshlet_cull scene scene_tables material_class)
# 批 11.3-1d：FTIZB IZB 创建 + priming（独立契约，头注释即布局真相；heap + shader object，
# 消费侧 = vk_renderer 门控 sandwich，git:docs/archive/hfts_izb_plan.md）
kdx_shader(izb_create.comp IZB_CREATE_SPV)
kdx_shader(izb_prime.comp IZB_PRIME_SPV)
# 批 11.3-1d 后半：光空间保守光栅 mask pass（mesh 形态 = shadow.mesh 镜像 + 平摊三 uv）
# 骨骼动画 B2：同 shadow.mesh 接 skinning.slang（binding 58/59，IZB 覆盖区跟蒙皮走）。
kdx_shader(izb_mask.mesh IZB_MASK_MESH_SPV model scene scene_tables material_class skinning)
kdx_shader(izb_mask.frag IZB_MASK_FRAG_SPV)
# 批 11.6d-1：EVSSM 矩派生链（图外 compute，C 方案；docs/evssm_plan.md §4.1）
kdx_shader(evssm_moments.comp EVSSM_MOMENTS_SPV)
kdx_shader(evssm_downsample.comp EVSSM_DOWN_SPV)
# I2 Phase 3b：点光 EVSSM 矩派生（透视深度 → 线性距离 → 指数矩；downsample 复用上面那枚）
kdx_shader(point_evssm_moments.comp POINT_EVSSM_MOMENTS_SPV scene material_class)
# 共享 Hi-Z 深度金字塔（docs/ssgi_gtao_plan.md §4.2；批 1B shader 先行，图/catalog 后接）：
# init = 主深度 → (minDepth,maxDepth) mip 0；downsample = 级间 NPOT 保守归约
# （与 kdx/base/render_math/hi_z_math.cppm 同一数学定义，判据 = tests/test_hi_z.cppm）
kdx_shader(hi_z_init.comp HI_Z_INIT_SPV)
kdx_shader(hi_z_downsample.comp HI_Z_DOWNSAMPLE_SPV)
# 阶段 3 自家上采样（`upscale.fsr_own`）：8 个 pass 全部真实数学（小步 H 完成 accumulate_sharpen
# 与 rcas；小步 I 连续数学标 `[Differentiable]`，pass 专属纯数学拆成可 import 叶子模块
# `upscale_math_*` 供 dev-only 反向入口共用——缝 = 职责边界 + 入口 `.comp.slang` 不可 import）。
# DEP = upscale_params（8 个 push 结构契约叶模块）+ upscale_common
# （共享纯数学/算法常量叶模块）+ 各 pass 专属 `upscale_math_*` 纯数学模块。
# 绑定槽位 = upscale_tables 的 fp32 非 LUT 表（SRV 槽序在前、UAV 槽序在后，平铺 binding 号；
# 需要线性采样的 4 个 pass 在末尾追加一枚静态线性 clamp sampler 绑定）。
kdx_shader(upscale_prepare_inputs.comp UPSCALE_PREPARE_INPUTS_SPV upscale_params upscale_common)
kdx_shader(upscale_luma_pyramid.comp UPSCALE_LUMA_PYRAMID_SPV upscale_params upscale_common)
kdx_shader(upscale_shading_change_pyramid.comp UPSCALE_SHADING_CHANGE_PYRAMID_SPV upscale_params upscale_common upscale_math_shading_change)
kdx_shader(upscale_shading_change.comp UPSCALE_SHADING_CHANGE_SPV upscale_params upscale_common upscale_math_shading_change)
kdx_shader(upscale_prepare_reactivity.comp UPSCALE_PREPARE_REACTIVITY_SPV upscale_params upscale_common upscale_math_reactivity)
kdx_shader(upscale_luma_instability.comp UPSCALE_LUMA_INSTABILITY_SPV upscale_params upscale_common upscale_math_instability)
kdx_shader(upscale_accumulate_sharpen.comp UPSCALE_ACCUMULATE_SHARPEN_SPV upscale_params upscale_common upscale_math_accumulate)
kdx_shader(upscale_rcas.comp UPSCALE_RCAS_SPV upscale_params upscale_common upscale_math_rcas)
# 阶段 3B-2a dev-only 训练 loss 段（`upscale.train`，只在训练子系统声明且训练模式激活时落图）：
# GT 上传（buffer→GT 图）/ 占位线性 HDR RGB L2 loss（写 dL 与固定槽位块部分和）/ 固定顺序
# 二段归约（→ 标量 buffer + 1×1 readout 镜像）。全部图内 compute、无外部依赖模块。
# 阶段 4b：`KDX_TRAINING=OFF` 不编训练 SPV（训练子系统也不建/不链/不落图）。
if(KDX_TRAINING)
kdx_shader(training_gt_upload.comp TRAINING_GT_UPLOAD_SPV training_contract)
kdx_shader(training_loss.comp TRAINING_LOSS_SPV)
# 阶段 4 切片 2（loss="l2_temporal"）：空间 L2 + 时域 L1 warp 块和 + 时域 dloss。
kdx_shader(training_loss_temporal.comp TRAINING_LOSS_TEMPORAL_SPV training_math_temporal)
kdx_shader(training_temporal_dloss.comp TRAINING_TEMPORAL_DLOSS_SPV)
# 阶段 4 切片 3a（loss="l2_temporal"）：时间维 warp 转置 adjoint（K>1 TBPTT prev-out 历史
# seed；确定性整数定点原子 three-pass：clear → scatter adjoint → finalize）。前向/权重口径
# 复用 `training_math_temporal`（tap/velocity/定点拆分单源）。
kdx_shader(training_temporal_prev_out_clear.comp TRAINING_TEMPORAL_PREV_OUT_CLEAR_SPV training_contract)
kdx_shader(training_temporal_prev_out_adjoint.comp TRAINING_TEMPORAL_PREV_OUT_ADJOINT_SPV training_contract training_math_temporal)
kdx_shader(training_temporal_prev_out_finalize.comp TRAINING_TEMPORAL_PREV_OUT_FINALIZE_SPV training_contract training_math_temporal)
kdx_shader(training_loss_reduce.comp TRAINING_LOSS_REDUCE_SPV training_contract)
# 阶段 3B-2b-1/3B-2b-2b：rcas adjoint（读前向 rcas 数学 + 参数缓冲契约）+ pass7 adjoint
# （读前向 accumulate 纯数学叶子，前向 shell 手写复用）+ dParams 固定顺序归约。
kdx_shader(training_rcas_adjoint.comp TRAINING_RCAS_ADJOINT_SPV upscale_params upscale_common upscale_math_rcas)
kdx_shader(training_accum_adjoint.comp TRAINING_ACCUM_ADJOINT_SPV upscale_params upscale_common upscale_math_accumulate)
# 阶段 3B-2b-2c：pass7 低分辨率输入转置（HR 局部梯度 → LR 纹素）+ pass5 4 旋钮参数梯度。
kdx_shader(training_accum_lr_adjoint.comp TRAINING_ACCUM_LR_ADJOINT_SPV upscale_common upscale_math_accumulate training_math_transpose)
kdx_shader(training_instability_adjoint.comp TRAINING_INSTABILITY_ADJOINT_SPV upscale_params upscale_common upscale_math_instability training_math_transpose)
kdx_shader(training_reactivity_adjoint.comp TRAINING_REACTIVITY_ADJOINT_SPV upscale_params upscale_common upscale_math_reactivity)
kdx_shader(training_dparams_reduce.comp TRAINING_DPARAMS_REDUCE_SPV upscale_params)
endif()
# GTAO（docs/ssgi_gtao_plan.md 阶段 2）：半分辨率 trace（读 depth + 共享 hi_z + G-buffer 法线，
# 写 gtao_raw）+ 全分辨率联合双边上采样（写 R8 ao 附件；数学层与 kdx/base/render_math/gtao_math.cppm 同式）
kdx_shader(gtao_trace.comp GTAO_TRACE_SPV scene material_class)
kdx_shader(gtao_upsample.frag GTAO_UPSAMPLE_FRAG_SPV scene material_class)
# SSGI（docs/ssgi_gtao_plan.md 阶段 3，批 3A）：半分辨率 Hi-Z trace（读 scene_hdr + depth + hi_z +
# G-buffer 法线，写 ssgi_raw；miss 回落统一场景辐亮度场）+ 全分辨率联合双边上采样/预乘加色 apply
# （只乘 MaterialLobes.diffuseBase，不碰 specBase；数学层与 kdx/base/render_math/ssgi_math.cppm 同式）。
kdx_shader(ssgi_trace.comp SSGI_TRACE_SPV scene material_class rtgi_units rtgi_volume_field)
# SSGI 阶段 4 批 4B：时域重投影/累积（消费共享 temporal_reprojection 数学）与轻量 5×5 step=2
# à-trous 联合双边空间滤波（权重与 ssgi_math 同式）。
kdx_shader(ssgi_temporal.comp SSGI_TEMPORAL_SPV scene material_class temporal_reprojection)
kdx_shader(ssgi_spatial.comp SSGI_SPATIAL_SPV)
kdx_shader(ssgi_apply.frag SSGI_APPLY_FRAG_SPV scene scene_tables pbr material_class lights material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1）：每 workgroup = 1 个
# 16×16 tile，读共享 hi_z mip4 `.y=maxDepth` 构造视锥，写 `di_tile_lights` storage buffer。
# DEP = scene（skyInvVP 反投影）+ lights（灯数组读取面）。
kdx_shader(di_tile_cull.comp DI_TILE_CULL_SPV scene lights material_class)
# 静态点光八面体阴影图集载入期烘焙（docs/raster_di_plan.md 阶段 2 批 2A）：每线程处理
# 一对横向相邻像素，打包 2×uint16 写入 RWStructuredBuffer<uint>（免原子）。DEP =
# static_point_shadow（import 带出八面体映射/契约，且 82/83/84 为其声明面）。
kdx_shader(static_point_shadow_bake.comp STATIC_POINT_SHADOW_BAKE_SPV static_point_shadow)
# Phase 10 批次 10.5：GPU id 点选 frag（mesh 复用 model.mesh.spv；写 objectIndex+1 进 r32ui）
kdx_shader(picking.frag PICKING_FRAG_SPV model material)
# Phase 10 批次 10.7：点选高亮 frag（mesh 复用 model.mesh.spv；菲涅尔边缘发光 alpha 混合
# 叠加 scene_hdr；选中范围按 objectSlot 集合在 CPU 侧过滤 draw list，本 frag 不读选中标志）
kdx_shader(highlight.frag HIGHLIGHT_FRAG_SPV model material scene scene_tables material_class)
# Phase 8 批次 ③b：2D 纹理 compute mip 链（独立契约 mip_gen.comp.slang 头注释，无 import 契约文件；
# 传统 descriptor set + 经典 compute 管线，与 bindless 渲染路径隔离，见 mip_gen.cppm）
kdx_shader(mip_gen.comp MIP_GEN_SPV)
# Phase 8 批次 ④b：GGX 预滤波 env cubemap compute（契约/推导见 env_prefilter.comp.slang 头注释；
# descriptor heap + shader object，mip_gen 变体，见 env_prefilter.cppm）。
# DEP = ggx_prefilter（C2c-1 抽出的零 binding GGX 预滤波共享数学：Hammersley/importanceSampleGGX/
# 逐样本 LOD 唯一实现点，env 预滤波与 C2c-3 镜面 atlas 预滤波共用；改它必须重编本 SPV）。
kdx_shader(env_prefilter.comp ENV_PREFILTER_SPV ggx_prefilter)
# 静态 shader DGC spike：per-entry 序列流扇出（git:docs/archive/radv_static_dgc_spike.md）。
# 契约 = cull_tables.slang（与 cull.comp **同一份**元素类型，故本文件也零字节字面量）。
kdx_shader(stream_fanout.comp STREAM_FANOUT_SPV cull_tables)
# RTGI 批 2 刀 4：启动期一次性 ray query 命中探针（引擎第一个追射线的 pass）。契约 =
# rtgi_probe.slang（射线输入 / 命中输出两张 buffer 的元素类型，经反射成 C++ 同一份布局）。
# 🔴 契约**必须列 DEP**（R1）；descriptor heap + shader object，绑定通路 = 夹具 TC4 实测那条。
kdx_shader(rtgi_probe.comp RTGI_PROBE_SPV rtgi_probe)
# RTGI 批 2 刀 5：启动期一次性 SH9 探针网格烘焙（形式 1 的缓存本体，零消费者）。契约 =
# rtgi_probe_grid.slang（cell/color 两张 buffer 的元素类型）；DEP 另列 rtgi_probe（射线元素契约
# **复用**刀 4 那份，不造第二个 RtgiProbeRay）与 sh9（SH 基函数唯一声明点，决定 A）。
# 命中面着色（2026-12-19 P2-H1）：rtgi_hit（命中法向）+ rtgi_hit_lighting（出射辐亮度，
# 与 ReSTIR init 同一份）+ lights（灯数组契约）+ scene（sh9Irradiance 卷积唯一求值式）。
# W-C2b 多弹射修正段：scene_radiance_field（场坐标/三线性抽头/格点下标唯一数学，零 binding）。
# C2c-1：命中路径（MASK 重打/UV+tint/静态材质表/wet/出射分支）抽进 rtgi_hit_path.slang
# （与 C2c-2 镜面烘焙共用）；其内部 import rtgi_units（lambertOutgoing，π 唯一出处）⟹ 一并登记。
kdx_shader(rtgi_probe_grid.comp RTGI_PROBE_GRID_SPV rtgi_probe rtgi_probe_grid rtgi_hit rtgi_hit_lighting rtgi_units lights scene sh9 material_class scene_radiance_field wet_surface rtgi_hit_path rtgi_hit_material material_lobes material_transport point_light_model)
# C2c-2/3 镜面探针烘焙：raw radiance（复用 rtgi_hit_path 命中着色 + 同一 RtgiBakeInput 快照）→
# 盒式 mip 链 → GGX 预滤波（复用 ggx_prefilter 逐样本数学）。三枚 SPV。
kdx_shader(rtgi_specular_probe.comp RTGI_SPECULAR_PROBE_SPV rtgi_probe_grid rtgi_hit_path rtgi_hit_material material_lobes material_transport rtgi_hit rtgi_hit_lighting rtgi_units lights scene sh9 material_class scene_radiance_field wet_surface ggx_prefilter point_light_model)
kdx_shader(rtgi_specular_box.comp RTGI_SPECULAR_BOX_SPV)
kdx_shader(rtgi_specular_prefilter.comp RTGI_SPECULAR_PREFILTER_SPV ggx_prefilter scene_radiance_field)
# P2 自发光烘焙：材质 emissive 非零的发射面样本 → 独立 SH9 探针场（默认门关，不与主网格共享输出）。
kdx_shader(rtgi_emissive_probe.comp RTGI_EMISSIVE_PROBE_SPV rtgi_probe_grid sh9)
# ── ReSTIR GI 第 1 段（门 `rtgi.restir`）两条 pass ──────────────────────────────────────────
# 两份新叶子模块不在这里立 target（`.slang` 契约只作为 DEP 名出现在入口单元上，同
# `rtgi_units` / `rtgi_probe_grid` 的待遇）：
#  · `restir_gi.slang` = reservoir 数学与存储契约的**唯一真相源**（自实现，按规格 §2/§3 的
#    数学与数据契约书写）。它被下面两条 pass import，通道号在两处各出现一次 ⟹ 必须只有一份。
#  · `rtgi_hit.slang`  = 命中几何法向（2026-11-08 自探针 trace 抽出的共享实现，收的是那份
#    文件头自己登记的债）。判据 = 搬移前后命中法向逐位同值。
# restir_init：K=4 余弦候选 → MakeGIReservoir/Combine/Finalize → 三张 reservoir 图。
# DEP 六份：rtgi_probe_grid（颜色表/两张天空表/实例几何表类型 + skyCellOf 唯一实现）、
# rtgi_hemi（与 rtgi_trace **同一条**低差异序列，两家必须同一份实现，否则读数差里混着
# "换了方向集"这一项）、rtgi_hit（命中法向，共享实现）、restir_gi（reservoir 数学）、
# rtgi_units（π 的唯一出处：本 pass 的采样密度 `p = cosθ/π` 必须经 `cosToSolidAnglePdf`，
# 与 `restirGiTargetPdf` / resolve 的 p̂ 同一个测度）、scene（worldFromDepth 的 binding 22 头区
# + octDecode 法向解码单一来源）。
# P2-H1 起再 + rtgi_hit_lighting（命中面出射辐亮度）+ lights（灯数组）+ sh9（它经 leaf 传递
# import 的 π）：命中面的 L 不再是被命中实例的常数 baseColor，而是 albedo × 命中处入射光。
kdx_shader_specialize(restir_init.comp RTGI_RESTIR_INIT_SPV RestirInitLightsFull restir_init.comp rtgi_probe_grid rtgi_hemi rtgi_hit rtgi_hit_lighting lights sh9 restir_gi rtgi_units rtgi_volume_field scene rtgi_signal_grid material_class material_lobes material_transport material_surface wet_surface rtgi_hit_material point_light_model)
kdx_shader_specialize(restir_init.comp RTGI_RESTIR_INIT_NO_LIGHTS_SPV RestirInitLightsNone restir_init.comp_NO_DIRECT_LIGHTS rtgi_probe_grid rtgi_hemi rtgi_hit rtgi_hit_lighting lights sh9 restir_gi rtgi_units rtgi_volume_field scene rtgi_signal_grid material_class material_lobes material_transport material_surface wet_surface rtgi_hit_material point_light_model)
# 无直接光 + 体场就绪且已含自发光（启动期 `RtgiTraceSlots` 两条事实同真）：同上再删 9 次独立
# 自发光 3D 采样与未就绪 SH/灯回落支（行为闭式等价；选哪枚见 `selectRestirInitVariant`）。
kdx_shader_specialize(restir_init.comp RTGI_RESTIR_INIT_NO_LIGHTS_FIELD_SPV RestirInitLightsNoneField restir_init.comp_NO_DIRECT_LIGHTS_FIELD rtgi_probe_grid rtgi_hemi rtgi_hit rtgi_hit_lighting lights sh9 restir_gi rtgi_units rtgi_volume_field scene rtgi_signal_grid material_class material_lobes material_transport material_surface wet_surface rtgi_hit_material point_light_model)
# restir_resolve：final shading（radiance·weightSum）→ 既有的 rtgi_fixed / rtgi_fixed2。
# 第 5 刀起 DEP 从一份变三份：scene（`worldFromDepth` 的 binding 22 头区 + octDecode 法向解码
# 单一来源）与 rtgi_units（E→L 的唯一换算点 = π 的唯一出处）。理由 = 本 pass 现在还要做天空
# 亮格的确定性 NEE（门 `rtgi.sky_nee`），那一项要重建世界点发一根阴影射线、要把辐照度过 π 进链。
# 🔴 之前"连 scene 都不 import"是刻意的（少一份 import = 少一份绑定面），现在是**有意的扩大**，
# 不是漂移：判据换成"NEE 必须自己重建 P 且 uv 口径逐字同 trace/skynee"（tests/test_restir_gi.cppm）。
# A3c：final visibility / NEE 的 MASK alpha-test 重打要共享掩码判定/UV 取纹素与命中 UV 唤醒
# ⟹ DEP 再列 rtgi_probe_grid（RtgiProbeGridMask/Instance + rtgiMaskTexel/Accept/kRtgiMask* 常量）
# 与 rtgi_hit（rtgiHitUv，与 init/烘焙同一份）。漏登 = 改共享实现不重编本 SPV（R1）。
kdx_shader(restir_resolve.comp RTGI_RESTIR_RESOLVE_SPV restir_gi scene rtgi_units rtgi_denoise_shape rtgi_signal_grid material_class material_lobes material_transport material_surface rtgi_probe_grid rtgi_hit)
# restir_temporal：标准 temporal resampling（重投影 → 5 邻域表面匹配 → Jacobian → target PDF
# 重加权 → 可见性 → Combine → basic bias correction）。DEP 比 init 少 rtgi_probe_grid/rtgi_hit
# （它不查天空表、不重建命中法向——历史样本的法向直接吃 reservoir 里存的那一份），
# 但同样要 rtgi_hemi（确定性随机数）与 scene（重投影要吃 prevViewProj）。
kdx_shader(restir_temporal.comp RTGI_RESTIR_TEMPORAL_SPV rtgi_hemi restir_gi rtgi_units scene rtgi_signal_grid material_class temporal_reprojection material_lobes material_transport material_surface)
# restir_spatial：同帧空间重采样（低差异圆盘邻居 → 表面匹配 → Jacobian → 材质相似
# → Combine → basic bias correction）。DEP 与 temporal 同三份：rtgi_hemi（确定性随机数）、
# restir_gi（含本段新提共享的 restirGiSampleRay）、scene（重建当前/邻居 primary 的 worldFromDepth）。
# 🔴 **不 import scene 的重投影那半**（readTaaPrevViewProj / sceneTaa binding 30）：本段没有跨帧
#   状态，SPV 里因此只有 sceneHeader(22) 一条 ConstantBuffer，没有 sceneTaa(30) —— 节点体的
#   mapping 表少一条，而"多映射一条没声明的描述符"是 VVL 会响的那类错（先例 = resolve 那段）。
# 第四份 restir_gi_offsets = 邻居偏移表的**元素契约**（binding 13 的 StructuredBuffer 元素类型）。
# 它必须是可 import 的契约单元而不是入口单元里的 `float2`：R4 闸门逐处要求元素类型在反射契约
# 集合内（理由全文 → shaders/restir_gi_offsets.slang 文件头）。
kdx_shader(restir_spatial.comp RTGI_RESTIR_SPATIAL_SPV rtgi_hemi restir_gi rtgi_units scene restir_gi_offsets rtgi_signal_grid material_class material_lobes material_transport material_surface)
# 实时链去噪第一刀（§6 刀 5 后半）：方差引导的 à-trous 空间滤波（一份 SPV、图里三条 pass，
# step 1/2/4 走 push）。DEP 只列 scene（octDecode 法线解码单一来源）。🔴 契约**必须列 DEP**
# （R1：漏登 = 改契约不触发本 SPV 重编译，而 oct 口径一漂，边缘停止的法向项就在读另一种编码，
# 画面"能动"但边缘全糊）。
# 🔴 2026-11-22：两臂改成**泛型特化**（`IEdgeStop` 的两个实现）：交付臂 = `EdgeStopRelative`
# （世界距离相对差 + σ_eff = σ_n + r⁴），门关 / legacy 两档 = `EdgeStopBaseline`（基线原文）。
# 为什么必须按臂出两份产物（push 位实测挡不住浮点重排，两枚锚各漂 38 / 43 个 1-LSB 像素）→
# `kdx/shaders/rtgi_atrous_kernel.slang` 文件头「两臂差什么」。
# ⚠ 产物名**故意沿用** `<主源>.<stage>_<旧宏名>.spv`：`computeShaderKey` 按那条命名约定切掉
#   `_<后缀>` 回到主源键（两臂共用同一份接口表，规则与判点 → `kdx/gfx/pipeline/shader.cppm::computeShaderKey`），
#   C++ 侧 `atrousSpvPath` 与全部既有测试因此一字不改。
kdx_shader_specialize(rtgi_atrous.comp RTGI_ATROUS_SPV EdgeStopRelative rtgi_atrous.comp scene rtgi_signal_grid rtgi_atrous_kernel material_class)
kdx_shader_specialize(rtgi_atrous.comp RTGI_ATROUS_OFF_SPV EdgeStopBaseline rtgi_atrous.comp_KDX_NORMAL_ROUGH_OFF scene rtgi_signal_grid rtgi_atrous_kernel material_class)
# 实时链全分辨率联合双边上采样（§6 刀 7）：半分辨率 `rtgi_diffuse` + 全分辨率 depth/normal →
# 全分辨率 `rtgi_diffuse_full`（消费者 binding 52）。DEP = scene（octDecode）+
# rtgi_atrous_kernel（`rtgiNormalEdgeSigma` + `rtgiViewDistanceProxy` / `kSigmaRelDepth`，
# 债-207 收口后世界距离项也只有那一份）。
# 🔴 契约**必须列 DEP**（R1：漏登 = 改契约不触发本 SPV 重编译，而 oct 口径一漂，法向引导项就在
# 读另一种编码，画面"能动"但几何边缘又开始糊）。
# 2026-11-19 噪点批多一条 DEP `rtgi_atrous_kernel`：本 SPV 现在 import 它，取的是
# `rtgiNormalEdgeSigma`（法向门的 σ 吃中心格粗糙度，与 à-trous **同一个式子**）。漏登这条 DEP =
# 改那份核不触发本 SPV 重编译 ⟹ 两路的核停在「一边重编、一边旧 SPV」上（R1 点名的同一族病）。
# 🔴 2026-11-22：两臂改成泛型特化（`IUpsampleEdgeStop` 的两个实现）：交付臂 =
#   `UpsampleRoughAware`（σ_eff = 0.1 + r⁴），门关 / legacy 两档 = `UpsampleBaseline`
#   （基线原文、编译期常数 0.1）。本 pass 是那两枚逐位锚的**唯一**泄漏源（实测：只把本 pass
#   换回基线，legacy 锚就命中）——理由与判点 → `rtgi_atrous_kernel.slang` 文件头。
# ⚠ 产物名沿用旧宏名后缀，理由同上面 à-trous 那条。
kdx_shader_specialize(rtgi_upsample.comp RTGI_UPSAMPLE_SPV UpsampleRoughAware rtgi_upsample.comp scene rtgi_signal_grid rtgi_atrous_kernel material_class)
kdx_shader_specialize(rtgi_upsample.comp RTGI_UPSAMPLE_OFF_SPV UpsampleBaseline rtgi_upsample.comp_KDX_NORMAL_ROUGH_OFF scene rtgi_signal_grid rtgi_atrous_kernel material_class)
# denoise 形状去噪尾（门 `rtgi.denoise_shape`，**shader 先行、图后接**）：pack 把 `rtgi_fixed` + 全分辨率
# G-buffer 打成**四张半分辨率图**（radiance / guides0 / guides1 / motion），unpack 把 `rtgi_diffuse`
# 逐字节抄成 `rtgi_denoise_diffuse`（仍是恒等锚，未动）。第二刀新增 `rtgi_denoise_temporal`：最小 RELAX-like
# 时域累积（固定 alpha + 两条简化 disocclusion），吃 pack 的四张图 + 一份历史。
# pack 的 DEP 两份各有理由：`rtgi_denoise_shape`（radiance/hitDist/motion/confidence 的通道与公式
# **单一来源**）、`scene`（第二刀起要 `worldFromDepth` 重建 viewZ、`octDecode` 解法向、
# `readSceneEyePos` 取眼位）。🔴 契约必须列 DEP = R1：漏登 = 改契约不触发本 SPV 重编译，而通道/
# oct 口径一漂只表现为"画面有点糊"，没有可归因判据。
# temporal 的 DEP 见下面那行自己的注释（B 刀起有一条 `rtgi_denoise_shape`；它**仍不** import scene）。
# unpack **不 import 任何东西**（恒等拷贝不需要语义层，列了反而让 R1 去核对一条不存在的边）。
# ReSTIR DI Stage 4a：三条 pass 共用 `rtgi_di_reservoir.slang`（reservoir 代数 / 通道契约的唯一
# 来源）与 `rtgi_di_light.slang`（灯采样）。DEP 必须列全（R1：漏登 = 改契约不触发 SPV 重编译，
# 而 reservoir 的 weightSum 语义一漂 = final 少乘/多除一遍，画面只是整体亮度变，没有判据会响）。
# 🔴 `rtgi_hemi`（`hashU`/`u01`）漏登过一次：initial 用它出确定性随机数，而 DEP 里没有它 ——
# 改 `rtgi_hemi` 不重编译 initial，SPV 里会留着旧哈希常量（2026-11-13 换编码时由
# `check_shader_deps.py` 的 R1 抓出，补登）。
kdx_shader(rtgi_di_initial.comp RTGI_DI_INITIAL_SPV scene lights rtgi_di_light rtgi_di_reservoir restir_gi rtgi_units rtgi_hemi material_class material_lobes material_transport material_surface point_light_model rtgi_di_visibility)
kdx_shader(rtgi_di_temporal.comp RTGI_DI_TEMPORAL_SPV scene lights rtgi_di_light rtgi_di_reservoir restir_gi rtgi_units rtgi_hemi material_class temporal_reprojection material_lobes material_transport material_surface point_light_model)
# spatial 的 DEP：`restir_gi_offsets`（偏移表元素契约）、`restir_gi`（表面/材质判据的唯一实现）、
# `rtgi_di_reservoir`（combine/finalize 的唯一实现）、`rtgi_di_light`（灯采样）、`rtgi_hemi`
# （确定性哈希）。漏登 = 改判据不触发本 SPV 重编译（shader-dep-check 会拒）。
# C2b：spatial 的两档走**编译期泛型特化**（`kdx/shaders/rtgi_di_spatial.comp.slang` 的
# `IDiSpatialNeighborGuard` 两实现体），默认臂 SPV 名沿用 `rtgi_di_spatial.comp.spv`
# 使 `computeShaderKey` 和既有 binding 表一字不改。为什么不是 push 运行时分支：实测把
# mode 2 的射线代码留在默认 SPV 编译单元里（即使分支永不执行）会让 Basic 档 `rtgi_di_out`
# 漂 1 个 1-LSB 像素（Slang 的函数边界/SSA 重排改 fp 形态）——默认臂因此不含该实现体，
# 逐位锚是结构性的（RPC 抓图 2a29c594… 与 HEAD 逐字节相同）。
# DEP 两臂逐条相同（R1：漏登 = 改契约不触发重编译）。
kdx_shader_specialize(rtgi_di_spatial.comp RTGI_DI_SPATIAL_SPV DiNeighborGuardBasic rtgi_di_spatial.comp scene lights rtgi_di_light rtgi_di_reservoir restir_gi restir_gi_offsets rtgi_units rtgi_hemi material_class material_lobes material_transport material_surface point_light_model)
kdx_shader_specialize(rtgi_di_spatial.comp RTGI_DI_SPATIAL_RAYTRACED_SPV DiNeighborGuardRaytraced rtgi_di_spatial.comp_KDX_DI_RAYTRACED scene lights rtgi_di_light rtgi_di_reservoir restir_gi restir_gi_offsets rtgi_units rtgi_hemi material_class material_lobes material_transport material_surface point_light_model)
kdx_shader(rtgi_di_final.comp RTGI_DI_FINAL_SPV scene lights rtgi_di_light rtgi_di_reservoir restir_gi rtgi_units material_class point_shadow_policy point_shadow_rt point_shadow_evssm temporal_reprojection material_lobes material_transport material_surface point_light_model rtgi_di_visibility)
# I2 Phase 2：DI final 的点光策略变体（rt_ssp/evssm/hybrid 三档选它；旧 "off"/"rt" 仍选上面
# 原版）。与 point_shadow 同一组共享模块（point_shadow_policy / point_shadow_rt）。
kdx_shader_defined(rtgi_di_final.comp RTGI_DI_FINAL_POLICY_SPV POINT_SHADOW_POLICY scene lights rtgi_di_light rtgi_di_reservoir restir_gi rtgi_units material_class point_shadow_policy point_shadow_rt point_shadow_evssm temporal_reprojection material_lobes material_transport material_surface point_light_model rtgi_di_visibility)
kdx_shader(rtgi_denoise_pack.comp RTGI_DENOISE_PACK_SPV scene rtgi_denoise_shape rtgi_signal_grid material_class temporal_reprojection)
# 水面 v0（2026-12-09 拍板）：屏幕空间 compute 水，只 import scene（worldFromDepth / 参数区）。
# DEP = scene：改 scene.slang 的契约/头区必须触发本 SPV 重编译（R1 闭包对账）。
kdx_shader(water.comp WATER_SPV scene ssr_trace water_params pbr lights material_class material_lobes material_transport specular_field scene_radiance_field point_light_model static_point_shadow)
# HDR bloom 后处理链（G1）：prefilter 读曝光（import scene）；blur / apply 不读场景参数、
# 零共享模块（apply/blur 的核与插值算式都在各自文件里，没有可漏登的契约文件）。
kdx_shader(bloom_prefilter.comp BLOOM_PREFILTER_SPV scene material_class)
kdx_shader(bloom_blur.comp BLOOM_BLUR_SPV)
kdx_shader(bloom_apply.comp BLOOM_APPLY_SPV)
# 标准透射（P2b）：透明段之前的 scene_hdr → transmission_color 背景副本（8×8 全屏 compute）。
kdx_shader(transmission_copy.comp TRANSMISSION_COPY_COMP_SPV)
# A3d-1 材质标定 debug 视图：独立受门 compute pass（读 G-buffer + material_surface，写
# material_debug；门关时图里没有这条 pass）。DEP = 它 import 的共享模块闭包（R1）。
kdx_shader(material_debug.comp MATERIAL_DEBUG_COMP_SPV material_lobes material_transport material_surface scene material_class)
# VFX 粒子（docs/粒子特效_plan.md §4.2）：契约 `vfx_particles` + 五个入口。
# DEP 必须列全所 import 的共享 .slang（check_shader_deps R1：漏登 = 改契约不触发本 SPV
# 重编译 = stale SPV 静默残留）。task/mesh/frag 与 shadow_meshlet.* 同形态：入口由
# [shader("…")] 属性选 stage，kdx_shader 不加 -stage/-entry。
#   · vfx_spawn.comp    import vfx_particles + rtgi_hemi（hashU/u01，不造第二套 hash）
#   · vfx_simulate.comp import vfx_particles
#   · vfx_draw.task     import vfx_particles（VfxDrawPush 是唯一 push 声明处）
#   · vfx_draw.mesh     import vfx_particles（payload 契约的第二份拼写）
#   · vfx_draw.frag     import vfx_particles + procedural_noise（零贴图噪声唯一真相源）
kdx_shader(vfx_spawn.comp VFX_SPAWN_SPV vfx_particles rtgi_hemi)
kdx_shader(vfx_simulate.comp VFX_SIMULATE_SPV vfx_particles)
kdx_shader(vfx_draw.task VFX_DRAW_TASK_SPV vfx_particles)
kdx_shader(vfx_draw.mesh VFX_DRAW_MESH_SPV vfx_particles)
kdx_shader(vfx_draw.frag VFX_DRAW_FRAG_SPV vfx_particles procedural_noise)
# temporal 的 DEP（B 刀 2026-11-14 起有一条）：`rtgi_denoise_shape` = 邻域包围盒算式与 YCoCg 正反
# 变换的**单一来源**（`denoiseYccBox*` / `denoiseLinearToYCoCg` / `denoiseYCoCgToLinear`），与探针 op22 吃同一份
# —— 漏登 = 改盒的算式不触发本 SPV 重编译（R1 会拒），而"钳位钳在哪个色空间"这种漂只表现为画面
# 边缘略糊，没有可归因判据。⚠ 它**仍不 import scene**：viewZ 由 pack 算好交过来，重投影吃的是 pack
# 已换算成 UV 的位移，所以 SPV 里连 sceneHeader(22) 都没有，节点体的 mapping 表因此少一条。
# shape 是零绑定纯函数层 ⟹ 加这条 DEP **不**给 temporal 添描述符（绑定面那 11 条不变，
# `test_compute_bindings` 盯着）。
kdx_shader(rtgi_denoise_temporal.comp RTGI_DENOISE_TEMPORAL_SPV rtgi_denoise_shape rtgi_signal_grid temporal_reprojection)
# P2a 第 2 步：unpack 的重建式要**块左上**材质 ⟹ 需要 `rtgiSignalFullPix`（倍数唯一主人 =
# rtgi_signal_grid.slang（同一个 import）；漏登 DEP 的后果是改那个文件不触发
# 本 SPV 重编译 = 反射/SPV 与源码不同代，判据 = check_shader_deps.py 的 DEP 闭包对账）。
kdx_shader(rtgi_denoise_unpack.comp RTGI_DENOISE_UNPACK_SPV rtgi_signal_grid)
# RTGI 表面探针（阶段 1）：启动期一次性播种 pass（密格点射线 → 命中点 + 顶点几何法向）。
# DEP：射线/实例表**复用**刀 4 / 刀 5 M1 的契约（不造第二个同形 struct），命中记录住本文件自己的
# rtgi_surface_probe.slang。🔴 契约**必须列 DEP**（R1）。
kdx_shader(rtgi_surface_probe.comp RTGI_SURFACE_PROBE_SPV rtgi_probe rtgi_probe_grid rtgi_surface_probe)
# RTGI GT 刀 6-A：RT pipeline 的三入口（raygen `main` / closesthit `gtClosestHit` / miss `gtMiss`，
# **一个模块**）。契约 = rtgi_probe（射线/命中两张 buffer 的元素类型与 ray query 路径**同一份**，
# 这正是"两条派发路径对拍"成立的前提）。DEP 必须列（R1）。
# 🔴 本行是本仓第一枚走 `vkCreateRayTracingPipelinesKHR` 的 shader（不是 shader object）——
# 绑定模型因此也是第一处经典 descriptor set，理由 → kdx/rt_gt.cppm 头注释"决策 1"。
kdx_shader(rt_gt.trace RT_GT_TRACE_SPV rtgi_probe)
# RTGI GT 刀 6-B：探针天空项（raygen `main` / closesthit `gtSkyClosestHit` / miss `gtSkyMiss`，
# 同一模块三入口）。DEP：采样表/探针坐标契约 + 复用的 cell 契约 + SH 基。
kdx_shader(rt_gt_sky.trace RT_GT_SKY_TRACE_SPV rt_gt_sky rtgi_probe_grid sh9)
# RTGI GT 刀 6-C：命中面项（单次弹射；均匀 golden 方向 + baseColor 常数发射面）。与烘焙同
# 方向/同颜色/同归一化，差别只有派发路径（TraceRay vs TraceRayInline）。
kdx_shader(rt_gt_bounce.trace RT_GT_BOUNCE_SPV rt_gt_sky rtgi_probe_grid sh9)
# RTGI GT 逐像素直接辐照度（RPC /gt-direct 触发）：一线程一像素，天空表 + golden 表两组
# 方向分别累加，输出 3×float（不经 SH9）。契约复用 rt_gt_sky（含新增 RtGtPixelDirect）。
kdx_shader(rt_gt_pixel.trace RT_GT_PIXEL_TRACE_SPV rt_gt_sky rtgi_probe_grid sh9)
# RTGI GT 同探针直接辐照度（启动期一次性，`runRtGt` 触发）：一线程一 (probe, normal) 对，
# 与逐像素版同公式同表同 TLAS，只差位置在探针、法向来自共享模块 `rtgi_l1_normals` 上传的
# g_normals；输出 6 float（E_sky/E_bounce 分量都落）。契约复用 rt_gt_sky（含新增 RtGtProbeDirect）。
kdx_shader(rt_gt_probe_direct.trace RT_GT_PROBE_DIRECT_TRACE_SPV rt_gt_sky rtgi_probe_grid sh9)

# 批 7：以上全部 kdx_shader* 声明完毕 → 写出基础编译配方（单一来源；构建期
# shader_manifest 目标再读它生成 shader_manifest.tsv，供热重载器按清单编译）。
kdx_write_shader_recipes("${GEN_DIR}/shader_recipes.tsv")

# tinygltf_impl.cpp：tinygltf C++ API 实现 TU（v3 非 header-only，见该文件头注释）。
# 曾用 -O0（-O2 下编译吃内存，24 并发时打爆 swap）；2026-09-02 用户调整内存/显存
# 分配至 32GB 后回归目标级 -O2（启动路径代码质量优先，编译峰值内存已非瓶颈）。
#
# main.cppm（主接口：启动流 helper 声明 + 轻量 struct）+ main_scene.cppm（module
# main:scene; 渲染后端装配）+ main_scene_entities.cppm（module main:scene_entities; 场景实体注册）
# + main_assets.cppm（module main:assets; 资产上传与管线条目烘焙）+ main_gi.cppm（module
# main:gi; GI 两条臂的节点体登记与装配）
# + main_physics.cppm（module main:physics; 刚体世界 + 脚本 system 的启动期装配）
# + main_wiring.cppm（module main:wiring; 诊断/热重载挂点装配）
# + main_impl.cppm（module main:impl; 轻函数 + main()）
# ——2026-09-14 由 main.cpp 转来：CMake FILE_SET 不收**无 module 声明的裸实现文件**
#（旧 main.cpp），故"接口声明 + 分区实现"形状（同 ecs/ecs_impl 惯例；分区实现单元
# main_impl/main_scene 本身与接口同登记 FILE_SET）；经 FILE_SET 编译为模块 TU 并纳入
# source_checks（tools/checks/）全规则管理。
get_property(KDX_SPV GLOBAL PROPERTY KDX_SPV_OUTPUTS)

# ═══════════════════════════════════════════════════════════════════════════
# 引擎四库分层（2026-09-30 批 12.2c）—— kdxbase / kdxgfx / kdxscene / kdxframe
# ═══════════════════════════════════════════════════════════════════════════
#
# ## 为什么抽库
#
# 起因是自动化测试（tests/ + qa/）：测试要 import 引擎模块，而 `kdx` 是**可执行
# 文件**——它的 CXX_MODULES FILE_SET 只有它自己能 import，测试无法复用。模块必须
# 住进库。
#
# ## 为什么按功能分四层，而不是一个内核库
#
# 批 12.1 先做的是「kdxcore = import 闭包不含 Vulkan 的模块」，靠一张 73 项排除清单
# + 逐项理由维护。实测那条判据**把两件事混成了一条**：
#   · 它禁掉的是「import Vulkan」这个**动作**
#   · 它想守的是「能不能不建设备就测」这个**能力**
# 两者不等价，于是产生大量连坐：`frame_draw_list` / `render_list` / `render_graph` /
# `scene_data` 各自只因为借了一个资源句柄就把整个 Vulkan 栈拖进来（源码注释自称
# 「架构债务续账」）。逐条算过「切断这条边后闭包还含不含 Vulkan 根」：**13 条里 12 条
# 是徒劳的**（vk_resources 是枢纽、VmaRaii 在它后面），只有 param_pages→asset_table
# 一条切了会变干净 —— 而那也不必切断，把 param_pages 挪到它逻辑所属的层即可。
#
# 所以顺序反过来：**库边界照现有的真实结构（资源枢纽）划，不追求「更纯」**。该不该
# 上设备测试由它实际需不需要设备决定，不由边界好不好看决定。
#
# ## 划分依据（机器验证，非手拍）
#
# 从源码正则直抽完整 import 图（110 模块 / 790 条边），跑「归属完整性 + 库间
# 逆向边 + GPU 需求」三查。⚠️ **不要**用 modern_vulkan_tutorial/tools/explore 的
# model.json 做这件事：实测它漏 326 条 import 边（294 条来自 `module X:impl;`
# 分区实现单元，占 90%），用它验证出来的「零逆向边」是假的——本文件第一次尝试就
# 被它坑了，漏掉 param_pages:impl → ecs，编译期才炸。
#
# 为消掉逆向边做的调整（都是**移动归属，零代码改动**）：
#   · `param_pages` base→scene→**frame**：它读 ECS 组件（SelectedObject ctx）写材质
#     资产，逻辑上就属 ECS/app 层；先试 scene 才发现 impl 还 import ecs，而 ecs 因
#     **接口**就 import vk_renderer 只能留 frame，故最终在 frame。这是完整图上
#     唯一一条需要跟着上移的边。
#   · `mip_gen` scene→gfx：GPU compute 原语，sampler_library 与 texture_upload 都要。
#   · `ecs` scene→frame：同上的接口依赖。
#
# ## 分层与收益
#
#   kdxbase 值类型·数学·配置 loader·glTF·图像编解码·反射产物
#                      ·profiler·RPC 传输·param_registry
#        │  **整层 import 闭包不含 kdxvk/VmaRaii/QueueFamilyManager —— 无 GPU 无窗口即可测**
#   kdxgfx  Vulkan 抽象 + 实例/设备/交换链/资源/采样器/状态表
#   kdxscene 场景数据·渲染图·环境·纹理·模型·draw list
#   kdxframe 帧生命周期·捕获·拾取·剔除·帧循环 ECS·调试面·面板页
#        │
#   kdx     main / main:impl / main:scene —— **含 main()，必须留可执行文件**
#   （条数刻意不写：归属闸门以清单本体为准，注释里的数字没有机器消费、必漂——
#    本行原带的计数已实测漂过一轮，2026-10-27 删）
#
# 收益：
# ① 单元测试直接 import 真实引擎模块（同一次编译产物，不重编一份）；
# ② **「kdxbase 无设备依赖」由库边界直接保证**，不再需要闭包判据 + 排除清单去维护；
# ③ 库边界即依赖方向的机器可查表达：出现逆向 import 立刻链接失败；
# ④ 静态库按需链接——消费者只 import scene_context 时，其余库的 Vulkan 模块不进
#    测试二进制（实测 nm 干净）。
#
# 命名沿用 kdxstd / kdxlogger 的 kdx 前缀族（kdx = Knodax library）。
#
# ⚠️ include 面 / 编译宏的归属判据 = **哪个库拥有用它的那个 TU**，不是"谁在用它"。
#   批 12.2c 在这两处各踩一次：imgui 头挂在 kdxgfx 而唯一 include 它的是 kdxframe 的
#   imgui_layer_impl；2026-12-16 起 imgui 头只进 kdxeditor 的 game/editor/editor_imgui_impl（编辑器 UI 归 game/editor）。
#   shader 热重载宏（KDX_SLANGC_PATH / KDX_SOURCE_SHADER_DIR / KDX_SHADER_MANIFEST_PATH）
#   归 kdxframe（拥有 shader_hot_reload* 的库）；kdx 仅保留历史上同名两份 SLANGC/SOURCE
#   定义。宏可见性踩坑：`#ifdef` 落进 #else 分支后仍会继续解析 → 报
#   "undeclared identifier 'ec'"。
# ═══════════════════════════════════════════════════════════════════════════

# ═══════════════════════════════════════════════════════════════════════════
# 层内 zone 有序表（docs/引擎分层细化_规范.md §1 / §4 阶段 0）
#   · 顺序 = tier（低→高）：import 目标 zone 的 tier 必须 <= 源 zone 的 tier。
#   · 阶段 1 已将全部非 generated 模块搬进 <zone>/ 子目录；目录↔zone 闸门现已启用
#     （下方 configure 期 FATAL：文件必须落在本层合法 zone 下，允许 <zone>/<feature>/ 子目录）。
#   · game/editor 的层根仍是 game/mesh_editor / game/editor；generated 文件仍留
#     kdx/generated/（受控叶区例外，不迁入 zone 目录）。
#   · 存量 SCC/越级边棘轮 → tools/checks/zone_baseline.json，阶段 2 清零。
# ═══════════════════════════════════════════════════════════════════════════
set(KDX_BASE_ZONES
    core               # 纯值/错误/IO/时间/坐标与布局契约、帧时间/测量基元
    physics            # 物理契约、预设与刚体世界
    generated          # 受控生成物叶区（现有 kdx/generated/ 例外，不迁入 zone 目录）
    model              # 场景模型与运行期状态：scene_context、可见性、相机、参数镜像、坐标重基、叠加原语
    config             # 配置解析与装载（*_config/lua 读取/清单）、管线接线词表、场景/阴影/运行时配置
    sim                # 确定性模拟策略：sim.lua 解析、模拟时钟/步进调度与状态摘要
    assets             # 资产读取/转换/缓存：glTF、程序化、meshlet 簇与阴影代理类型、贴图编解码、UV 手性
    render_math        # 渲染纯数学与契约：阴影/光追/直接光/AO/SSGI/Hi-Z/时域/ReSTIR/数学视图
    vfx                # VFX 描述符、运行时时间轴与粒子池契约
    upscale_training   # 上采样契约/运行时参数、训练数据集与拆分
    audio              # 音频宿主↔插件窄 ABI 契约与 audio.lua 严格解析
    debug              # base 调试/诊断：debug_rpc 值类型、rpc_api、参数注册、diagnostics/黑匣子/性能剖析/对账
    input              # 基础输入/控制：输入值/映射/探针、控制裁决、控制器/模式栈、帧槽、中性事件
)

set(KDX_GFX_ZONES
    vk_api             # Vulkan C++ 绑定包装（kdxvk 等最底层类型导出），供 generated/vk 及各层编译期依赖
    generated          # 受控生成物叶区（现有 kdx/generated/ 例外，不迁入 zone 目录）
    vk                 # Vulkan 核心封装：VmaRaii/实例/设备/交换链/窗口/扩展与特性/设备故障诊断
    resources          # GPU 资源持有：vk_resources、RT 缓存、资产表、meshlet GPU 几何
    sync               # 图外同步申报与发射（offgraph_sync）
    pipeline           # 管线与着色器：shader 装载/状态、state_kit、sampler 库、mip 生成
    backends           # GPU 后端实现：阴影/Hi-Z、光追与 RTGI 烘焙/GT、VFX 粒子池（feature 子目录）
    debug              # GPU 诊断：gpu_profiler
)

set(KDX_SCENE_ZONES
    render_graph       # 渲染图核心/特性/装配：图契约与编译、features/catalog、assembly、编辑服务、图侧 VFX/离图契约
    math               # 数学视图/recipe 声明目录与纯值图编译器
    lua_plan           # Lua 图 plan 宿主、绑定、builder 与 provider
    assets             # 场景侧资产 GPU 管线：environment/env_prefilter/env_cube_reload、model_importer、texture_pool/upload
    scene_runtime      # 场景运行期数据：scene_data*/render_list*/draw list/簇剔除/阴影参数/速度对照/TLAS 实例
    physics            # 物理场景胶水与 Lua 物理脚本 system
)

set(KDX_FRAME_ZONES
    services           # 帧服务：picking、gpu_cull、gpu_canary、frame_capture、present_timing
    renderer           # 渲染执行器与注册表：vk_renderer*、compute/graphics registry、frame_session、shader_registry、图 RT 规格、DGC + 帧级工具/阴影服务（capture_sink/cull_driver/shader_hot_reload/izb_service/shadow_blackbox/point_evssm_shadow）
    gi                 # GI 后端服务：RTGI 去噪/DI/实时/ReSTIR、rtgi_restir_offsets
    passes             # 通用与特性 pass 节点体（bloom/water/SSGI/DI/AO/Hi-Z/阴影/VFX/透射）
    upscale            # 上采样与训练图节点体：upscale_own*、training_pass*、fsr_body
    input              # SDL 设备翻译层（input_sdl）
    ecs                # ECS 帧循环与帧数据系统：ecs*、动画实例、刚体/速度运动、ReSTIR 位移 tick
    debug              # 帧侧调试：debug_rpc_* 执行/读回/图编解码、param_pages
)

set(KDX_GAME_ZONES
    cellmap            # CellMap 数据/IO/doc/应用/地形导入
    play               # 玩法脚本宿主与格子规则：play_script/entity_script/mesh_play_rules + 编辑器 VFX 预览
    project            # 项目模型、健康检查与从地形创建项目
)

set(KDX_EDITOR_ZONES
    protocol           # 编辑器跨线程/跨所有权协议：protocol/channel/ticket/ui_link/机位回执
    imgui              # 编辑器 ImGui 包装命名空间（唯一 ImGui 依赖面）
    cellmap            # CellMap 编辑操作：撤销命令、会话、叠加层、支撑算术与摆放工具
    param              # 渲染参数面板引擎线程驱动与线程安全值通道
    wx_ui              # wx 面板控件：CellMap/风格/参数页与自定义按钮
)

set(KDX_APP_ZONES
    contracts          # app 中性契约分片：main_contract_* / main_subsystem_contract + 独立契约模块（subsystem_camera_contract / subsystem_hooks）
    render_features    # 渲染特性 app 装配：rtgi/gi/ao/ssgi/hi_z/di/shadow/meshlets/vfx/fsr/material_debug/animation/cull
    runtime            # 场景世界装配与帧循环：main_impl/startup/scene_host/scene_world/scene/wiring/assets/entities/mode/tuning/graph/imgui_wiring + Runtime Host（main_rpc）
    subsystems         # 子系统 app 接线（<id>/ 子目录）：cellmap/play/physics/audio/playground/training（生命周期挂点实现）
    registry           # 静态注册/通用分发表：main:subsystems 生命周期挂点分发
    shell              # wx 外壳与入口桥：main_wx、wx_input/project_create/ui_shot/wayland
    entry              # 进程入口与主接口聚合：main.cppm、main_entry
)

# zone 表自检（只管表本身：非空 / 无重复 / 无兜底名；不因当前文件扁平而失败）
foreach(_zvar IN ITEMS ${KDX_BASE_ZONES} ${KDX_GFX_ZONES} ${KDX_SCENE_ZONES}
                          ${KDX_FRAME_ZONES} ${KDX_GAME_ZONES} ${KDX_EDITOR_ZONES}
                          ${KDX_APP_ZONES})
    if(_zvar STREQUAL "misc" OR _zvar STREQUAL "other" OR _zvar STREQUAL "common")
        message(FATAL_ERROR "zone 表含禁用兜底名 '${_zvar}'（docs/引擎分层细化_规范.md §1 禁止 misc/other/common）")
    endif()
endforeach()
foreach(_zlst IN ITEMS KDX_BASE_ZONES KDX_GFX_ZONES KDX_SCENE_ZONES KDX_FRAME_ZONES
                          KDX_GAME_ZONES KDX_EDITOR_ZONES KDX_APP_ZONES)
    list(LENGTH ${_zlst} _zn)
    if(_zn EQUAL 0)
        message(FATAL_ERROR "zone 表 ${_zlst} 为空（docs/引擎分层细化_规范.md §1）")
    endif()
    set(_zcopy ${${_zlst}})
    list(REMOVE_DUPLICATES _zcopy)
    list(LENGTH _zcopy _zn_q)
    if(NOT _zn EQUAL _zn_q)
        message(FATAL_ERROR "zone 表 ${_zlst} 有重复 zone 名（docs/引擎分层细化_规范.md §1）")
    endif()
endforeach()

set(KDX_BASE_MODULE_SOURCES
    # ── 纯值 / 数学 / 配置解析 / 资产解析 —— **整层无设备依赖** ──
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/camera.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/camera_rpc.cppm"  # RPC 相机姿态编码（rpcCameraPoseJson，/state 与 /camera 共用唯一一份）+ 中性 CameraRpcService 服务契约（registry ctx；相机命令语义归 shader_playground）。拆的判据 = 输入输出类型（只吃 Camera 吐 JSON / 只吃命令体吐 RpcOutcome），不碰 Renderer/子系统名，归 kdxbase 零设备
    "${CMAKE_CURRENT_SOURCE_DIR}/base/audio/audio_api.cppm"  # 音频宿主 ↔ 插件窄 ABI 契约（纯 POD + 函数表 + 版本；零设备、零 miniaudio 头，宿主和插件共同 import 同一份 BMI）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/audio/audio_mount.cppm"  # 阶段 3a：runtime → audio 子系统的生命周期输入契约（AudioMountRequest：可选 AudioConfig + nullOutput；kdxbase 纯值零设备）。缝 = 职责边界（runtime 不能 import 子系统实现，只能经中性请求值让 audio 的 FrameBoundary 回调挂载）；对外面 = AudioMountRequest，消费方 = main:scene_world / main:audio
    "${CMAKE_CURRENT_SOURCE_DIR}/base/audio/audio_config.cppm"  # audio.lua 纯值类型 + 严格解析器接口（kdxbase，零设备零文件 IO）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/audio/audio_config_impl.cppm"  # audio_config 实现分区（未知键/类型/引用校验与根表编排；GMF 只在这里含 fmt）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/subsystem_manifest.cppm"  # 受支持子系统完整清单 + subsystems.lua 子集校验（kdxbase，纯 CPU、零设备、零文件 IO；拆的判据 = 输入是内存 Lua 表而非磁盘，与 audio_config 同族但管“加载谁”而不是“某子系统怎么配”；新增子系统必须同时登记实现与清单，判据 = tests/test_subsystem_manifest.cppm）+ 阶段 3a 的 validateSubsystemHookIds（manifest ↔ 静态 SubsystemHooks 表集合对账）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/config_path.cppm"  # 阶段 3a：配置目录与配置文件路径的唯一拼写点（configDir/configPath；KDX_CONFIG_DIR env 覆盖逻辑原样自 main:startup 搬出）。缝 = 职责边界（纯路径拼接 vs 启动流编排）+ 契约下沉（main:* 分区不能被独立/外部模块 import，而子系统与阶段 4 shared library 都要读配置目录）；对外面 = configDir/configPath，消费方 = main:startup / main:subsystems / main:cell_map / main:play / contract_common shim
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/subsystem_identity.cppm"  # 阶段 3a：子系统身份值类型（StartupProfileSelection / StartupProfileState / ActiveSubsystems）独立模块（kdxbase 纯值零设备）。缝 = 契约下沉（main:* 分区不能被独立模块 import，subsystem_hooks 与阶段 4 shared library 要认识这些类型）；对外面 = 三个值类型，消费方 = main:subsystem_contract shim / main:subsystems / main:scene_world / subsystem_playground / subsystem_hooks。⚠ 两个函数声明因 C++20 模块归属规则留在 main:subsystem_contract（同模块 main 才能定义在 main:subsystems）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/shader_manifest.cppm"  # shader 编译配方清单 shader_manifest.tsv 的纯解析器（kdxbase，纯 CPU、零设备、零文件 IO）：输入文本 → ShaderRecipe 列表，文件 IO 留给后续热重载器；拆的判据 = 输入是构建期生成的 TSV 文本而非 CMake 状态，与 subsystem_manifest 同族（清单解析）；判据 = tests/test_shader_manifest.cppm，生成源 = cmake/KdxSlang.cmake + tools/gen_shader_manifest.py
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/playground_config.cppm"  # shader_playground 配置 playground.lua 的纯值类型 + 严格解析/装载（kdxbase，零设备；吃已执行好的 Lua 表，文件 IO 收在 loadPlaygroundConfig；默认运行 profile 的选择归子系统，核心只承接它投影的场景档名；判据 = tests/test_playground_config.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_descriptor.cppm"  # VFX 运行时描述（导出产物 vfx/export/<id>.kdx.lua）的纯值类型 + 严格解析/校验 + 曲线/轨迹采样纯数学（kdxbase，零设备零文件 IO 副作用；判据 = tests/test_vfx_descriptor.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_descriptor_values.cppm"  # 值解析分区 :values（未知键 lint / 严格数组 / 有限数 / vecN / 枚举白名单；兄弟分区 import 复用，主接口不 re-export）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_descriptor_curves.cppm"  # 曲线/轨迹 key 序列分区 :curves（标量/vec4 曲线、transform/between 轨迹；拆分触发点 = :values 实测 551/500 代码行）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_descriptor_emitters.cppm"  # 发射器 schema 分区 :emitters（交叉字段 + 缺省落地 + burst marker 展开与时间序）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_descriptor_document.cppm"  # 文档层实现分区 :document（顶层自洽性 + budget/emitters 汇总 + 三个对外入口定义）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_descriptor_sample.cppm"  # 采样实现分区 :sample（时间 clamp/loop、标量/vec4 线性、四元数最短弧、yaw 最短路径、轨迹逐分量）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_pool_contract.cppm"  # VFX 粒子池容量/字节数（单一来源）：kdxgfx 的 GPU 池与 kdxscene 的图侧注册同吃一份公式（kdxbase 不 import kdxvk ⟹ 返回 uint64_t）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_runtime.cppm"  # VFX 实例时间轴运行时（P1/P2 实现层，零设备；P3-b 从 kdxscene 移到 kdxbase 供 kdxgame 的 play_script 经 ctx 取 shared_ptr<VfxRuntime> 而不链接渲染库）：锚点/每帧输出值 + play/setAnchors/stop/skip/clear/update/pause/scale/drainEvents/instanceDescriptor（描述符懒加载缓存、槽位/世代、rate 积分余数、burst 跨越、LUT 烘焙、marker/light_flash 事件；判据 = tests/test_vfx_runtime.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_runtime_timeline.cppm"  # vfx_runtime 的纯数学分区 :timeline（区间积分、burst 跨越、发射器仿射合成、LUT 烘焙、枚举映射、种子哈希；复用 vfx_descriptor 的采样器）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_runtime_events.cppm"  # vfx_runtime 的事件发射分区 :events（marker 跨越与 light_flash 世界位置纯函数；拆出守 :impl 500 代码行护栏）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/vfx/vfx_runtime_impl.cppm"  # vfx_runtime 的实现分区 :impl（实例/槽位/表、描述符缓存、每帧推进、事件发射与上传视图；pimpl 状态住这里）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/game_events.cppm"  # 中性语义事件队列（游戏逻辑只发 play.* 事件，不认识音频；仅音频挂载时由组合根放进 ctx）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/overlay_primitives.cppm"  # 屏幕空间中性绘制原语（kdxbase，纯值、零 ImGui）：Line/Triangle/Circle/Text/OverlayFrame，kdxeditor 产原语、kdxframe 的通用 ImGui 叠加层消费（债-226：app 零 ImGui 依赖）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/input_types.cppm"   # 规范化输入值层（零 SDL / 零设备）：Key/MouseButton/GamepadButton/GamepadAxis/InputSnapshot/ActionValue。拆的判据 = 输入输出类型：它是设备后端与动作层共用的**值**，既不属于 SDL 后端（kdxbase 不 link SDL）也不属于规则解析（input_map）。判据 = tests/test_input_map.cppm / test_camera_follow.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/input_map.cppm"     # configs/input.lua 的解析 + 每帧 resolve（kdxbase，纯 CPU）。拆的判据 = 输入形态：input_types 吃设备值，本模块吃「源文件 + 快照」吐动作，失效形态不同轴（规则错 vs 设备翻译错）。判据 = tests/test_input_map.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/control_dispatch.cppm"  # 控制请求的纯裁决内核（kdxbase：零 SDL / 零 wx / 零 ECS / 零 GPU 类型，只 import kdxstd）：三层裁决（模式门 → 来源权威 → 目标域内重要度）+ 四态处置 + Routed<T> 准入凭据。拆的判据 = 输入输出类型与职责边界：它不认识设备事件、不搬 payload、不持业务状态，只吃请求元数据吐裁决；与 input_types/input_map（设备值与动作映射）失效形态不同轴（越权/冲突/遮挡 vs 翻译错）。判据 = tests/test_control_dispatch.cppm；设计稿 = docs/控制入口与编辑器协议_设计.md §1.1 / §4.2
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/control_dispatch_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身——接口只留类型/策略形状/声明，裁决机制（策略表 + 三层算法 + 原因拼装）住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/controller_registry.cppm"  # 控制器清单与元数据（kdxbase：零 SDL/wx/ECS/Vulkan，只 import kdxstd + control_dispatch 的 ControlMode）：ControllerDesc（域/后端/脚本/相位/显式序/模式集合/输入集合/消费者）+ 三个域（Native/Field/Legacy 统一兜底桶）+ 查询与校验。为什么单独一个模块（拆的判据 = 职责边界）：它是声明清单，不是调度器也不是裁决器；dispatcher 回答“这条请求能不能进”，注册表回答“有哪些控制器、元数据对不对”，失效形态不同轴（越权/冲突 vs 分类错/悬空引用）。不 import frame_hooks（带 entt）而自持相位词表，保持纯逻辑可单测。判据 = tests/test_control_registry.cppm；设计稿 = docs/控制入口与编辑器协议_设计.md §3.1/§3.2
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/controller_registry_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身——接口只留类型/查询声明，清单数据表 + 校验机制住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/mode_stack.cppm"  # 模式栈骨架（kdxbase，纯逻辑）：Editor 唯一底层的栈 + 背景策略声明（Continue 仅接口、未实现，push 拒绝）+ 外壳 Start/Stop/Return 命令与 dispatcher 请求构造。零 SDL/wx/ECS/Vulkan（只 import kdxstd + control_dispatch）。拆的判据 = 职责：dispatcher 裁决单条请求，本模块持“当前激活模式集合”这份表（设计稿 §3.3）；与 controller_registry 的清单也不同轴（有哪些控制器 vs 哪个模式激活）。判据 = tests/test_mode_stack.cppm；序列化/后台更新/wx 接线不在本批
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/external_viewport.cppm"  # 宿主窗口自建 present surface 的线程安全描述（平台/display/surface/像素尺寸/缩放）：wx 原生 Wayland 的 wl_subsurface 走外部 VkSurfaceKHR 时用。零 Vulkan/SDL/wx ⟹ kdxbase；GUI 线程写尺寸、引擎线程读
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_geometry.cppm"  # RTGI 批 1：程序化几何生成器（盒 / UV 球）。三条光追依赖性质（绕序朝外 / 全局索引 / UV 手性一致）全部闭式可判，零设备 ⟹ kdxbase。判据 = tests/test_procedural_geometry.cppm；为什么需要它 → docs/rtgi_plan.md §9.5
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_geometry_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_model.cppm"  # RTGI 批 1：ProceduralMesh → GltfModel 的转换器（单 primitive / 去索引展开 / 48B 交错）。判据 = 零 VkDevice（纯算术搬运 + Frisvad 切线 + 包围球）⟹ kdxbase；它 import gltf_loader 是因为**产物形态就是 loader 的类型**（GltfModel），而 gltf_loader 自己就在本清单（依赖只向下，不同层不越界）。为什么必须走模型路 → 模块头（旧内建几何路写死 12 三角形，第 13 个起静默截断，该路已删）。判据 = tests/test_procedural_model.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_model_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = GMF 归属——接口侧零顶点算术，实现侧要 GMF 进 glm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_presets.cppm"  # RTGI 批 2：程序化场景的**预设清单**（类型名 / 去重键 / 几何 / 外观四样一处）。零设备（取常量参数 → makeProceduralModel → 上外观）⟹ kdxbase。**为什么不并进 procedural_model**：那份文件头自述"本模块不管外观""键归调用方"，它的判据是"搬运无损"，加外观就变成"转换 + 创作"两份判据；**为什么不进 main:assets**：接线住可执行文件分区，tests/ 打不到（不能 import main），而"预设是不是 12/2976 三角形""外观是不是钝金属"必须闭式可判。先例 = 下一行的 aa_target.cppm（同样内存合成 + kModelKey + 外观放 kdxbase）。判据 = tests/test_procedural_presets.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_preset_types.cppm"  # RTGI 批 2 刀 4b-0：预设的**内存形态 + 判据本体**（类型 / 阈值 / 值域判据 / 可用性判据）。拆的判据 = 输入形态：本模块吃**内存里的表**（失效形态"判据是空壳"），procedural_preset_data 吃**磁盘上的文件**（失效形态"该炸没炸"），procedural_presets 吃**加载值**（失效形态"网格少一个三角形"）。三种失效各要一套判据，混在一处会互相掩护。零解析依赖（不 import lua_config / fmt / 文件系统）⟹ 谓词恒真/恒假这类"判据自身失效"能在毫秒级、不碰磁盘的情况下被抓到。判据 = tests/test_procedural_preset_data.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_preset_types_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = GMF 归属——接口侧零第三方头，实现侧要 fmt 拼可归因消息）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_preset_data.cppm"  # RTGI 批 2 刀 4b-0：预设**数据档**（kdx/data/presets/procedural_presets.lua）的**装载生命周期**（按哪条路径装载 / 惰性 / 进程内一份 / 失败即抛）。🔴 失败口径 = 炸，不回落（先例 = main_assets 的 sidecar 对账 throw）；未知键 = 错误而不是 warn（内置档没有前向兼容活口，静默忽略只会把笔误藏起来）。**为什么不并进 procedural_presets**：参数一旦从 constexpr 变成装载值，"访问路径必须消费那个来源"就只剩两种实现——判据跟着搬到加载值上，或判据留在原地变成一份**看起来还在**的空壳。判据 = tests/test_procedural_preset_data.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_preset_data_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = GMF 归属——接口侧只吃 Error，实现侧要 fmt 拼可归因消息）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_preset_parse.cppm"  # RTGI 批 2 刀 4b-0（终态二次拆）：**路径 → 校验过的表**这一整条解析链（沙箱执行 / 段读取 / 逐条解析 / 几何继承 / 结构判据 / 值域判据）。拆的判据 = **输入形态与失效形态**：本模块吃"磁盘上的一个路径"（失效形态"该炸没炸"），procedural_preset_data 吃"一次查表请求"（失效形态"该装载没装载 / 该出声没出声"），procedural_preset_types 吃"内存里的表"（失效形态"判据是空壳"）。触发点 = data_impl 实测 475 代码行 / 上限 500，而 4b-1 要加的校验**只属于解析那一侧** ⟹ 贴着上限主动拆到有余量（护栏纪律）。判据 = tests/test_procedural_preset_data.cppm（装载与解析两侧各一套，同文件）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/procedural_preset_parse_impl.cppm"  # 同上（实现分区单元；拆的判据 = GMF 归属——解析侧要 lua_config + glm，装载侧两样都不吃）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/aa_target.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/vkerror.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/gbuffer_contract.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/raw_image.cppm"  # 原始回读容器契约（纯 stdlib，引擎写 / tools/imgqa 读的同一份头格式）：头布局 + encode/parse + 唯一附件名单。拆的判据 = 消费方跨进程（工具侧也要 import 同一份），不能住 kdxframe 的 frame_capture 里
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/slot_ledger.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/pending_evictions.cppm"  # B2-4③′ 债-124：frames-in-flight 逐出台账（纯逻辑，kdxgfx/kdxscene 两侧共用）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/compute_access_log.cppm"  # B2-2：compute 访问日志 + hazard 派生（纯值 + 一次查表，零设备 ⟹ kdxbase；裁决在 kdxgfx 的 offgraph_sync）；Stage 6 起同时承载 compute binding 反射表值类型（RgComputeBinding / RgComputeShaderBindings；生成物 export import，不给 shader 消费方新增闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/shutdown_ledger.cppm"  # 债-140③：诊断账注册表（纯逻辑零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/pass_vocabulary.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/compute_exec_contract.cppm"  # Stage 6（债-242）：compute 执行元数据值类型契约（ComputePushField / ComputeShaderExecMeta；ComputePushFieldKind 仍在 math_view）；基础/训练两批 disjoint 生成物共用类型身份，拆的判据 = 类型契约 vs 表数据归属（binding 表类型住 compute_access_log，避免 shader 消费方闭包级联）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/training_pass_states.cppm"  # Stage 3（债-242）：训练图 compute pass state 词表（自持名字 + 纯数据；经扩展词表注册，不进 pass_vocabulary 内置表）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/render_feature_body_map.cppm"  # 阶段 3b：渲染特性/pass 节点体登记点的**覆盖分类表**（kdxbase core，纯数据）：已迁入静态钩子表的 implementation id / 仍 legacy 的 id / 显式 plan-only 豁免 state；供 tests/test_render_feature_hooks.cppm 做「pass_vocabulary ↔ builtinFeatureCatalog provides ↔ 登记分类」覆盖对账。拆的判据 = 纯数据叶子（只 import kdxstd，零设备），真相源仍是 pass_vocabulary 与 render_graph_features，本模块不是第二份 pass 名单
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/history_events.cppm"  # 渲染共享底座 B2：时域历史的**事件词表 + 失效策略 + generation 世代快照**（纯值零设备 ⟹ kdxbase）。拆的判据 = 职责边界：这里是「哪些事件算历史失效」的唯一策略点与世代精确比较，事件的**探测**（相机连续性阈值）仍住 taa_jitter 的 cameraJumps 唯一实现；scene_context（TaaState）与 rtgi 消费者都 import 本模块而不是各自手抄一份判据
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/taa_jitter.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_types.cppm"  # 阶段 3 自家上采样（upscale.fsr_own）纯值类型层（kdxbase，零设备）：资源角色/pass/动作枚举 + 常量/SPD/RCAS/表条目契约；可训练参数组 = UpscaleTunables（与离散常量分组，接缝留切片 4 反向 pass）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/upscale_optimizer_contract.cppm"  # 阶段 4b：上采样 host 优化器策略中性纯值契约（TrainingOptimizerKind / trainingOptimizerKindName；kdxbase core，零设备）。缝 = 职责边界：训练配置迁出核心后它仍被 neutral upscale_optimizer / upscale_types / frame 上采样路径消费，不许反向 import 训练模块；放 core zone（tier0）使 training_config(config zone) 与 upscale_types(upscale_training zone) 同向 import 不越级
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_trainable_params.cppm"  # 阶段 3B-1 自家上采样可训练参数缓冲主机面（kdxbase，零设备）：吃反射生成契约 UpscaleTrainableParams，吐 GPU 实际消费值的打包/字节数/逐位比较（与运行期唯一写者、oracle 夹具共用；拆的判据 = 输入输出类型 = 主机映射 vs 常量生产/纯值类型）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_optimizer.cppm"  # 阶段 3B-2b-4 dev-only host 优化器纯逻辑层（kdxbase，零设备）：语义梯度+语义参数→SGD/Adam 一步（Adam m/v/β^t 递推、域 clamp 现取 upscale_param_registry 单源、非有限守卫）+ 确定性候选参数文本；不碰 GPU/帧边界/文件（编排住 kdxframe 的 upscale_own:optimizer）；拆的判据 = 输入输出类型（纯值→纯值）+ 可测性（just test 零设备对拍）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_params.cppm"  # 阶段 3 自家上采样常量生产单源（kdxbase，零设备）：vendor 标量/SPD/RCAS/LUT/dispatch/相位槽公式移植 + 状态机；黄金值 = 阶段 2 vendor manifest（判据 = tests/test_upscale_params.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_params_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身 + 函数复杂度/行数红线：常量公式/状态机/SPD/RCAS 住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_tables.cppm"  # 阶段 3 自家上采样静态数据表（kdxbase，零设备）：23 资源描述 + 8 pass 绑定表 + 15 条 clear/discard/reset 动作表 + 相位/别名解析（A0 结构面对拍口径）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_actions.cppm"  # 阶段 3 小步 D 自家上采样每帧清值决策纯逻辑（kdxbase，零设备）：吃 15 条动作表 + 首帧/reset/相位/深度反转换，吐 owning pass 的清命令（含整数格式 uint32 清值路径）；判据 = tests/test_upscale_actions.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_param_registry.cppm"  # 阶段 2 自家上采样参数注册表（kdxbase，零设备）：可训练 5 旋钮 + sharpness/enableSharpening 与 shader 编译期常量/内联数值的单一清单（名称/pass/默认/合法域/存储/可导分类/首期训练/源码锚）；阶段 3B-2b-3 反向完备性声明表（首期 6 项前向/反向/seed 链/readout 槽/结构性零）；不新增配置键、不改前向；判据 = tests/test_upscale_param_registry.cppm + tests/test_training_graph.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_param_registry_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身：纯值类型/声明在接口，登记表数据本体 + 查表/域判定在本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_param_registry_backward.cppm"  # 同上（Stage 3，债-242：反向完备性声明表实现分区——训练 adjoint state 依赖独立成单元，:impl 闭包不吸收）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/sensitivity_report.cppm"  # 数学视图阶段 2 第 1 步：训练梯度附件的纯值敏感度分类（kdxbase，零设备/零文件 IO）：结构性零梯度声明 × 图 pass 可达性 × 实测 dParams readout → 状态分类 + 词表单一来源；拆的判据 = 职责边界（口径层纯值可注入改坏声明表做正反锚，读盘/JSON 归 tools/imgqa 的 sensitivity-report 仪器层）；判据 = tests/test_sensitivity_report.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/math_view.cppm"  # 阶段 1 数学视图声明层（kdxbase，零设备零 Vulkan/Slang）：Image/Buffer 物理分立的纯值类型（ExtentSpec 16B 平凡可复制 / StorageEncoding / ChannelSemantic / AdjointPolicy / ChannelSlice / ImageViewSpec / BufferViewSpec / FixedPointMode / MathEdgeRef / BoundaryOpSpec / MathOpSpec）+ 校验器与格式名推导声明；拆的判据 = 职责边界（声明层单一来源，不是第二个图 owner）；判据 = tests/test_math_view.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/math_view_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身：纯值类型/声明在接口，校验器机制 + 格式名映射表住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/math_recipe.cppm"  # 阶段 3 P3 + 阶段 4 P4-B1：pass 级 MathRecipe 声明层（kdxbase，零设备零 Vulkan/Slang）：端口声明（shaderBinding/role/phaseRole/phaseGroup）+ 有序 op 归属 + adjoint 内核身份 + 校验器与 materialize 幂等/拒绝决策声明；拆的判据 = 职责边界（recipe 是装配单，math_view 是零件声明；不复制签名/默认值/源码锚）；判据 = tests/test_math_recipe.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/math_recipe_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身：校验器本体与 decideRecipeMaterialize 住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/upscale_push_context.cppm"  # 阶段 4 P4-B1：push 字段的规范帧常量上下文表（kdxbase，零设备）：UpscaleConstants 字段名/offset/size/typeKind（offsetof/sizeof static_assert 绑死） + 查找器；编译器/checker 按此解析 push 字段来源（不建每 pass 别名表）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/velocity_field.cppm"   # 批 14.4：逐像素速度场纯函数层（kdxbase，FSR 硬前置）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/hi_z_math.cppm"  # 共享 Hi-Z 深度金字塔纯数学层（docs/ssgi_gtao_plan.md 阶段 1）：mip 尺寸 + NPOT 保守 (minDepth,maxDepth) 降采样 CPU 参考（与后续 hi_z_* compute shader 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_hi_z.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/gtao_math.cppm"  # GTAO（docs/ssgi_gtao_plan.md 阶段 2）：切片可见度闭式积分 + 距离衰减 + 切片方向（与 gtao_trace.comp.slang 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_gtao.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/ssgi_math.cppm"  # SSGI（docs/ssgi_gtao_plan.md 阶段 3 批 3A）：余弦加权半球 / 线性视深厚度命中 / 场景半径比例最大距离（与 ssgi_trace.comp.slang 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_ssgi.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/sphere_light_math.cppm"  # 球形区域光纯数学层（docs/raster_di_plan.md 阶段 1 批 1A）：漫反射地平线柔化 + Karis Most-Representative-Point 镜面代表点与能量归一化（与 point_light_model.slang 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_sphere_light.cppm 的 D5）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/di_tile_math.cppm"  # 光栅直接光 Tiled 光源剔除纯数学层（docs/raster_di_plan.md 阶段 1 批 1B-1）：tile 网格/buffer 字数 + 过相机原点的 4 侧面视锥 + 球-视锥 6 不等式（与 di_tile_cull.comp.slang 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_di_tile.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/di_contact_shadow_math.cppm"  # 光栅直接光阶段 3 批 3B：不透明专用 Top-2 点光 Hi-Z 屏幕空间近场接触阴影纯数学层 —— 短距上限/厚度容差（场景半径比例 + 退化守卫）+ Top-2 点光选择（score>0、同分取小下标确定性）。与 light.frag.slang 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_di_contact_shadow.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/static_point_shadow_math.cppm"  # 静态点光八面体阴影图集纯数学与持久化缓存层（docs/raster_di_plan.md 阶段 2 批 2A）：Cigolle 八面体编解码 + 静态点光筛选/meta + FNV 缓存键 + 48B 头/tmp+rename 原子落盘 + 损坏/键不符删除（与 static_point_shadow.slang 同一数学定义，零设备 ⟹ kdxbase；判据 = tests/test_static_point_shadow.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/coordinate_rebase.cppm"  # 债-85 批 1 护栏：原点 rebase 距离余量 / snap 粒度纯函数（零运行期消费者是故意的，判据 → docs/相对坐标地基_plan.md §3）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/coordinate_space.cppm"  # 债-219 刀B：原点身份的 phantom tag（Origin<Tag> + Space* tag）。纯类型零设备 ⟹ kdxbase；与 coordinate_rebase 同一坐标层（先例紧邻）但刻意分开：tag 是契约类型、rebase 是换算算式，改 tag 不该重编 rebase 的全部消费者
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/restir_window.cppm"  # 债-215：ReSTIR 时域窗的**运动自适应裁决**纯函数层（未抖矩阵 + taaMotion 补偿后的代表点重投影位移 → 8/2 两档阶跃）+ 单一真相源载体 RestirHistoryLive。为什么从 rtgi_restir_impl 拆出（拆的判据 = 数据流方向 + 生命周期阶段，不是文件余量）：① 输入是两帧矩阵 + 一个代表点，输出只有一个 uint32，零设备零 entt ⟹ `just test` 可闭式测；② 写活值的 tick 住 kdxframe、消费的节点体住 rtgi_restir_impl，判据只在这里有一份；③ 阈值 1.0 px 的推导与 0.5/1.0 敏感度都绑本模块文件头，不放进节点体那 800 行注释里。判据 = tests/test_restir_window.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/rt_gt_pixel_math.cppm"   # GT 逐像素 direct：readback 字节 → RT 空间像素输入（oct 法线解码 + double 域减 RT 原点）+ 落盘头/统计。纯算术零设备 ⟹ kdxbase（判据 = tests/test_rt_gt_pixel.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/rt_gt_probe_math.cppm"   # GT 同探针 direct 的落盘头（KDXGTP1，32B）+ payload 编码 + 健康读数。纯算术零设备 ⟹ kdxbase（判据 = tests/test_rt_gt_probe.cppm；工具侧读入守卫 = tools/imgqa/gi_gt_probe_direct.cpp）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/rtgi_l1_normals.cppm"    # RTGI L1 的 10 个固定法向（±轴 + 四面体斜向）——**数值唯一出处**：引擎 `rt_gt:probe` 填 g_normals、工具 `rtgiL1Normals()` 薄包装、同探针 payload 的行序契约三处消费同一份。零设备 constexpr ⟹ kdxbase（判据 = tests/test_rtgi_l1_normals.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/rtgi_tlas_desc.cppm"  # 一枚 TLAS 实例的**输入描述**（objectSlot / assetId / 绝对空间 dmat4，三个字段，零设备零 Vulkan 零 entt ⟹ kdxbase）。为什么从 rt_assembly 搬出来：`frame_draw_list` 要把它装进逐帧绘制契约（RTGI 逐帧 refit，门 rtgi.dynamic_tlas），而那个模块的立身之本写在它自己文件头——「import 它即可表达契约，不必拖入整个 Renderer」；为一个纯值 struct 去 import 装配表 = 把 kdxvk + VmaRaii + vk_device + offgraph_sync + coordinate_rebase 塞进每个 import 绘制契约的 TU（含全部 tests/）。分层判据本身也站这边：它不需要 VkDevice 就能跑。rt_assembly 用 `export import` 重新导出，既有调用点零改动
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/blas_accounting.cppm"  # 启动期 BLAS 工作集对账（纯值零设备 ⟹ kdxbase）：重复几何分组、压缩前后字节汇总与 top-N；判据 = tests/test_blas_accounting.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/light_predicates.cppm"  # 灯数组纯值判据（isDirectHitLight / hitDirectLightsEmptyOf；kdxbase 零设备）：render_list 与 rtgi_bake 共用同一份「命中面直接光是否为空」口径，供 restir_init 无灯特化选 SPV
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/env_sh.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/env_sh_impl.cppm"  # env_sh 的实现分区（均匀多面体天空表的几何/分箱；接口瘦身，先例 rtgi_bake:impl）  # 债-141 工作包 1：env SH 投影纯数学（自 texture_pool 匿名 namespace 逐字搬出 ⟹ 单测可达；判据 = sRGB 口径同源 + faces/HDR 同尺度，tests/test_env_sh.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/scene_context.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/frame_hooks.cppm"  # 帧内两个**通用**扩展槽（preCamera / postCamera）+ 帧相顺序的唯一真相源（`framePhaseOrder`）。零设备、零物理类型、只有 entt 的类型（不需 VkDevice ⟹ kdxbase）。拆的判据 = **谁需要知道顺序**：阶段 2 之前 `ecs_impl` 用名字写死 `physics_input` / `physics` 两个 system ⟹ kdxframe 的 import 闭包直接认识 `physics_scene`（docs/物理模块化_plan.md §1.1 的「帧循环 import 物理胶水」）。顺序同时被两侧需要——插槽方要知道自己插哪个相位、帧循环要按它生成 system 表 ⟹ 必须住第三处：留 `ecs` = 组合根反过来问渲染侧顺序（正是要拆的边），放 `kdxframe` = 物理侧（kdxscene）得 import 渲染侧才能注册（方向反了）。判据 = tests/test_frame_hooks.cppm（逐序列钉四种组合）；机器护栏 = rules_layers.render_closure_checks
    "${CMAKE_CURRENT_SOURCE_DIR}/base/physics/physics_types.cppm"  # 刚体物理纯值层：位姿/形状/描述 + 刚体组件 `RigidBody` + absolute ↔ PhysicsPose 唯一换算点。零 Jolt、零 entt、零设备 ⟹ kdxbase（Jolt 头只进 physics:impl）。`RigidBody` 2026-11-20 从 scene_context 搬入（它一个 entt 类型都不用；原先住渲染契约里 ⟹ 渲染侧 import 场景契约就看见物理）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/physics/physics_scene_types.cppm"  # 物理的**场景契约层**：PhysicsActions / PhysicsBallTemplate / PhysicsMeshTemplate(s) / PhysicsBallPool。缝 = **需不需要 entt 类型才能表达**：需要 ⟹ 不能留在 physics_types（那层一个 entt 名字都没有），又不该留在 scene_context（那是渲染契约）。有 entt、零 Jolt、零设备 ⟹ kdxbase。同批从 scene_context 搬入（docs/物理模块化_plan.md §4 第 1 段）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/physics_presets.cppm"  # 程序化预设 → **碰撞形状**（physicsShapeOfPreset）。同层同档的两个出口按产物分家：procedural_presets 吐 GltfModel（渲染几何+外观），本模块吐 PhysicsShape；两者仍吃同一个 procPresets() 加载值 ⟹ 没有第二个真相源。拆的动机 = 让渲染侧的预设清单不再 import physics_types（物理可选化的前置）。零设备 ⟹ kdxbase
    "${CMAKE_CURRENT_SOURCE_DIR}/base/physics/physics.cppm"        # 刚体物理世界（Jolt pimpl；固定步长 + 句柄表）。零设备，`just test` 可跑
    "${CMAKE_CURRENT_SOURCE_DIR}/base/physics/physics_impl.cppm"   # 同上（实现分区单元；Jolt 头的唯一 include 面）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/camera_config.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/camera_config_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_render_config.cppm"  # 「渲染该用哪份 SPV」那一小撮配置（PipelineSpec：规格名 + mesh/frag/task 路径）。拆的判据 = **消费者与失效形态**：kdxframe 的 shader_registry 只吃这一枚（失效 = 选错 SPV 对），而 scene_config 是「场景里有什么/长什么样」且 import 物理（entities[].physics）。原先 shader_registry 顺带 import 整份 scene_config ⟹ kdxframe 的 import 闭包看得见物理（docs/物理模块化_plan.md §1.2 第一条易漏边）。scene_config 用 `export import` 重新导出 ⟹ 既有消费者零改动。零设备 ⟹ kdxbase
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/render_mode.cppm"  # 唯一数值渲染模式通道 RenderMode（固定数值 anchor + 唯一显示名映射 + RenderMode→MaterialClass/SurfaceModel 派生投影）。原来的 classFromStyle 字符串/pattern 匹配已删除：渲染模式只住数值通道，风格/名字只作显示标签。零设备 ⟹ kdxbase
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/material_lobes.cppm"  # W-A1：材质光瓣分账（MaterialLobes 派生 + 水膜 overlay + 显式 SurfaceModel）的 C++ **镜像**，只作单测/资产诊断。运行期真相源 = shader kdx/shaders/material_lobes.slang（GPU 探针 import 真模块）；纯值与算术零设备 ⟹ kdxbase。判据 = tests/test_material_lobes.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/material_wiring.cppm"  # 材质接线表（configs/material_wiring.lua）装载器 + 强 schema 校验 + 纯查询/dump。零设备（Lua 解析 + 查表）⟹ kdxbase。数据档把"哪几格、指向哪个 SPV"归一到一处，逻辑（blend 永不查 deferred）仍在 scene_config 结构上保证。判据 = tests/test_material_wiring.cppm + imgqa wiring dump
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/material_wiring_impl.cppm"  # 同上（实现分区单元；Lua 表 → MaterialWiring 的严格解析，未知键/重名/两族成对/spec 存在全在装载期拒）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/scene_param_defaults.cppm"  # 节点参数 schema 的五枚出厂默认值（TAA/AO）。拆的判据 = 职责边界：完整 scene_config 带 entities[].physics（物理侧），而 render_graph_features 只要这些标量种子；原先经目录让 kdxframe 的 RPC 接线把 physics_types 带进渲染闭包（docs/物理模块化_plan.md §3）。SceneConfig 成员初值直接引用本模块常量 = 仍是唯一真相源；先例 = scene_render_config
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/param_value.cppm"  # RgParamValue 从 render_graph_features 下沉：hot 镜像表住 kdxbase，而镜像的入参就是这枚值；留在 kdxscene 会逼 kdxbase 反向 import kdxscene，打断「kdxbase 无设备依赖」的库边界。features 以 export import 重导出，既有调用点零改动
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_param_mirror.cppm"  # S5 最后一刀：hot 参数 → SceneEnv/SsrTuning 的唯一映射（写入落点），零设备 ⟹ kdxbase。与 scene_param_defaults 的职责不同：那枚是出厂默认值的唯一源，本枚是运行期写入的唯一源；未知参数抛异常 = 目录新增 hot 参数而映射漏加时启动期/测试红
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config_types.cppm"  # scene_config 的纯值类型层（阶段 2b 拆环：SceneConfig/SceneEntityDesc/PhysicsEntityDesc 等共享值类型下沉，打断 scene_config↔解析器五节点环；scene_config export import 再导出保持既有消费者零改动）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config_entity.cppm"  # entities 段单条目解析（物理子表让 :impl 越过 500 行红线后的职责拆分；键轨迹仍住 :impl）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config_styles.cppm"  # 「风格 ↔ 管线规格名」那几张映射表的**装载期写入入口**（kdxbase）：material_styles / deferred_styles / transparent_styles 三段解析 + 同目录 material_wiring.lua 的覆盖（写 SceneConfig 的 materialRules/deferredStyleMap/transparentStyleMap）。拆的判据 = 生命周期阶段（本模块只写表；`patternStyleForMaterial` / `resolvePipelineSpecName` 这两个**读侧**算法刻意留在 :impl，它的接口声明被 main_assets 与一批测试直接引用）。触发点 = scene_config_impl 实测 485/500 代码行（加 play 块解析后），先例 = 同处登记的 scene_config_entity
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config_profile.cppm"  # 场景档 configs/scenes/<name>.lua 的解析与合并（scene_profile 选择键）——纯函数零设备 ⟹ kdxbase。拆的判据 = 输入输出类型与生命周期阶段：本模块吃「一个场景档路径」吐 SceneProfile（entities/附加点光/spin/机位），并在装配期并进 SceneConfig；:impl 吃「全局 scene.lua」吐整份配置。触发点 = :impl 贴 500 行上限（护栏纪律 = 拆，不压行数）。先例 = 上一行 scene_config_entity。判据 = tests/test_scene_profile.cppm；合并链唯一 = loadSceneConfig → loadAndApplySceneProfile
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_config_profile_parse.cppm"  # 场景档 camera/cell_map/play 三段严格解析（自 scene_config_profile 拆出守 500 代码行；只吃根表吐值）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/runtime_scene.cppm"  # 运行期场景加载/卸载的纯值 + 状态机（kdxbase：零设备零 entt 零 I/O）：SceneLoadRequest（场景档 + 出生机位）/ SceneCommand / SceneHostSnapshot / RuntimeSceneState（submit → 校验 accept|reject → commit 的事务模型：失败保留旧场景、generation 单调、越步调用无效）。拆的判据 = 生命周期阶段与失效形态：它是"命令行与状态记账"，执行（卸旧世界/装新世界）住在 app 的 SceneHost 循环；不放进 editor_protocol 是因为 kdxbase 的这个状态机必须能在 just test 里零设备直测，而协议层只管跨线程 FIFO。判据 = tests/test_runtime_scene.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/scene_sidecar_defaults.cppm"  # sidecar `scene` 段 → SceneConfig 的**合并**（优先级：全局显式键 > sidecar 默认；规则唯一真相源）。为什么不并进 asset_profile：它要 import scene_config，而 `scene_config:impl → asset_profile` 已存在（rootTransformOf 吃 applyUnitScale）⟹ 成环。为什么不放 main:assets：优先级要能单测（任务验收 5），而 main 的分区只有可执行文件能 import（同 resolvePipelineSpecName 当年从 main 抬进 scene_config 的理由）。判据 = tests/test_scene_sidecar_defaults.cppm；规则与三个坑（enabled 误开 / lights[0] 同步 / 多模型冲突）→ docs/场景配置下沉_plan.md
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/lua_config.cppm"  # 配置层 Lua 的唯一入口：luacpp（third_party/lua_cpp）的宿主侧薄壳；求值后经 lua.data_embed::from_embed 落到 lua.data 纯数据值树；sol2 已整体退役
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/lua_read.cppm"   # 批 0（相对坐标计划）：配置层公共 Lua 三元表读取，scene_config_impl 与 camera_config_impl 共用那一份
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_profile.cppm"  # 债-161 Phase 1：每模型资产 sidecar（models/<name>.kdx.lua）装载器 + 对账/风格/单位纯函数——判据零 VkDevice（Lua 解析 + 查表 + 一次乘法）⟹ kdxbase。消费者两面：main:assets 的装载点（解析模型后、上传前）+ scene_config:impl 的 rootTransformOf（applyUnitScale）；它 import gltf_loader 是因为**判据的输入形态就是 loader 产物**（primCount/materialCount/style 三条都吃 GltfModel），写在 main 里就进不了 `just test`（同 resolvePipelineSpecName 当年从 main 抬进 scene_config 的理由）。判据 = tests/test_asset_profile.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_profile_impl.cppm"  # asset_profile 的装载实现单元（`module asset_profile:impl;`，2026-12-06 拆）。拆的判据 = **职责 + 生命周期阶段**（skill kdx-new-module 的既有 `*_impl` 形态，缝是 asset_profile 头注释早就画好的那条：类型+判据在接口 / 装载在实现）：接口答「一份 sidecar 长什么样、拿它怎么判」（六枚零 Lua 的纯判据函数），本单元答「Lua 文本怎么变成那个类型」（键表 + 键轨迹 + 未知键 lint + 四个段解析器）。触发时机 = 加 `asset.size` 键（CellMap 摆放盒的尺寸来源）时接口侧实测 480/500 代码行、新键约 30 行 ⟹ 必撞红线；键表与解析器的读键点必须同单元（覆盖率护栏判的就是两者同源，拆开必漂）。判据不变 = tests/test_asset_profile.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_profile_lua_read.cppm"  # W-A2：asset_profile 的通用 Lua 值读取分区（`module asset_profile:lua_read;`）。拆的判据 = **职责边界**：只答「LuaTable 的一个键怎么变成强类型值 / 可归因错误」（缺失判据 / 类型白话名 / 错误构造器 / number·计数·段表·必填串·可选串五枚读取器），不认识任何 sidecar 段；段解析错了只影响一段，读取层错了所有段的错误口径一起漂（不同轴的失效形态）。触发 = 加 surface_model/wet_film 前 :impl 实测 476/500 代码行（现算）。依赖单向 :impl → :lua_read、:material → :lua_read（非匿名 namespace = 跨分区 module 链接，先例 render_list:object_tables）。判据 = tests/test_asset_profile.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_profile_material.cppm"  # W-A2：materials 条目的字段语法与值域（`module asset_profile:material;`）。拆的判据 = **职责边界**：白名单 + name/style + 外观覆写 + 显式 surface_model（material_lobes 五名唯一映射）+ wet_film（在场即五字段全必填、值域/未知子键严格）+ parseMaterialEntry；不做数组遍历/重名检查/键轨迹（那是 :impl 的 parseMaterials：键表与读键点必须同单元）。与 asset_profile_scene 的区别：scene 段是独立类型与生命周期阶段的另一模块，本分区只是条目语法、属装载实现。判据 = tests/test_asset_profile.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/asset_profile_scene.cppm"  # sidecar 的 `scene` 段（场景默认：环境/主光/曝光/AO 强度）的 plain 类型 + 严格解析。拆的判据 = **职责与生命周期阶段**：asset/materials/pack 三段答「这份资产自己是什么」，装载期当场并进 loader 产物；scene 段答「这份资产在场时场景默认长什么样」，要到装配期合并进 SceneConfig 才被消费（并入 asset_profile 还会把它顶过 500 行：拆前实测 380/500）。本模块**不认识** AssetProfile 也不许 import scene_config（后者经 scene_config:impl → asset_profile 回到本模块即成环）——合并住 scene_sidecar_defaults。判据 = tests/test_asset_profile.cppm 的 scene 组
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/rtgi_grid_bounds.cppm"  # RTGI 探针网格 AABB 自动推导（资产 sidecar aabb × 实体 rootTransformOf 并集 + padding；显式覆盖 > 推导 > runtime 默认）：引擎与 imgqa 共用的唯一公式，kdxbase 纯函数。
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/runtime_config.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/runtime_config_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/runtime_config_keys.cppm"  # 键名真相源 + 未知键 lint 分区（kRuntimeKeys / collectPresentKeys / lintUnknownRuntimeKeys / runtimeConfigKnownKeys），自 runtime_config_impl 拆出（拆前 481/500 代码行；判据 = 输入输出类型 + 消费方：本分区进出全是键名（std::string_view / RuntimeKeyTrace），**没有一处写 RuntimeConfig 字段**，且它同时是 tests 覆盖率断言与 gate_lint 读的对外名单——"改一个字段"与"改一份对外承诺的名单"不该落在同一个 diff 里；留下的装配函数恰好相反，存在理由就是"键 → 字段"）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/runtime_config_failfast.cppm"  # 「配置笔误不静默回落」那一族的键装配分区（aa / present_mode / meshlet 块 + readStrictBoolKey / readStrictIntKey），自 runtime_config_impl 拆出（同款 500 行红线；判据 = 错误处理契约，且这条缝是源码里已经写好的——applyFailFastKeys 头注本来就写着「新增 fail-fast 键 = 在此加一行」，本刀把那条注释指向一个文件；与留在 :impl 的宽容装配是**相反**契约（那边 ssr/wet 明写"原样透传，一条 warn 都不发"），两种刻意相反的契约混在一处最容易发生"顺手给 ssr 也补一句 clamp"）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/diagnostics.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/diagnostics_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/diagnostics_material_debug.cppm"  # A3d-1 材质标定 debug 视图枚举/解析分区（:material_debug）；拆的判据 = 职责边界（视图名字↔枚举↔shader 编码与 fail-fast 解析 vs 通用门解析/回显表），触发点 = diagnostics_impl 加本键后 515/500 代码行
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/shadow_config.cppm"      # 批 N6a：configs/shadow.lua loader（阴影路线枚举）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/shadow_config_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/shadow_config_policy.cppm"  # 同上（实现分区单元 `:policy`）：point_shadow_policy 策略块（后端/度量枚举名、取值域校验、per-light 覆盖表）。拆的判据 = 职责边界而不是行数余量：本分区只吃「Lua 表里的一棵策略子树」吐 PointShadowPolicy（值）+ 可读错误串，不碰 mode/izb/contact_shadow/CSM 调参，也不认识图或设备；失效形态 = 策略数据非法（类型错/预算越界/覆盖项缺 light）。触发 = shadow_config_impl 实测 566/500 代码行（I2 Phase 1a 加策略块之后，现算），先例 = scene_config_entity / procedural_preset_parse。判据 = tests/test_scene_config.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/point_evssm_layout.cppm"  # I2 Phase 3a：点光 EVSSM 面图集的纯布局数学（图集列数/边长/mip 级数、近平面、单面 view-proj）。零设备零 ECS ⟹ kdxbase；CPU 选灯填充与后续 GPU 渲染器/单测共用同一份算术（判据 = tests/test_point_shadow_evssm_data.cppm）。拆的判据 = 职责边界：scene_data* 那族是「字节布局与写端」，本模块是「投影/图集怎么算」
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/gltf_skin.cppm"  # 骨骼动画 A 批：蒙皮/动画的**纯值层**（Skeleton/AnimationClip/GltfNodeGraph + decodeSkinVertex/synthesizeVertexNormals）。缝 = 输入输出类型与生命周期：进出全是 POD/值，零 tinygltf 零设备 ⟹ 纯函数能在 just test 里直测畸形权重/越界关节/glb 无关的补法线；拆的硬触发 = gltf_loader_impl 413/500 代码行，新增解析不能压进去
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/gltf_tangent.cppm"  # 切线数学的纯值层（frisvadTangent 退化回落 + resolveVertexTangents 的 UV 累加生成）。缝 = 输入输出类型：进出全是 vec/索引数组，零 tinygltf 零设备零 GltfPrimitive；gltf_loader `export import` 回主接口。拆的硬触发 = gltf_loader_impl 501/500 代码行（本次实测），纯函数不该随 tinygltf 重编译
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/gltf_animation.cppm"  # 骨骼动画 A 批：tinygltf 的 skin/animation/JOINTS_0/WEIGHTS_0 解码（字节流 → gltf_skin 的值）。缝 = 数据流方向：它吃 accessor 字节、吐 Skeleton/AnimationClip/平行 joints+weights，不产 ModelVertex 不碰渲染；accessor 流定位与 node TRS 也从 gltf_loader_impl 搬到这里与 skin 解码共用，避免两份 TRS 公式漂移
    "${CMAKE_CURRENT_SOURCE_DIR}/base/model/scene_visibility.cppm"  # P3（docs/编辑器通用设计.md §6）：主相机剖视/可见性隐藏策略 + 纯函数（enabled/autoRule/manual groups/inward_normal 近墙规则）。零设备零编辑器类型 ⟹ kdxbase；render_list 与 P5 app 适配层/编辑器预览共用同一份规则
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/gltf_material.cppm"  # P1（docs/编辑器通用设计.md §6）：标准材质/节点元数据的**纯值层**（GltfWrapMode/GltfFilter/GltfSampler/GltfTextureBinding/GltfMaterialExtensions/GltfMaterialMetadata/GltfVisibilityMeta）。缝 = 输入输出类型：进出全是 POD/值，零 tinygltf 零设备零 GltfPrimitive；`gltf_loader` export import 回主接口（GltfPrimitive 内嵌这些类型），解析本体在同名 _parse。拆的硬触发 = gltf_loader_impl 实测 487/500 代码行（P1 开工前现算），三块新解析压不进去
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/gltf_material_parse.cppm"  # P1：tinygltf 侧的元数据解析（textures[]→images[] 间接层 + samplers[] wrap/filter、KHR 材质扩展参数、节点 extras 可见性）。缝 = 数据流方向 + 失效形态：吃 tinygltf 的 extensions/extras/纹理表吐 gltf_material 的值；元数据字段坏 = 回落默认 + warn 一次（不整体失败），与几何坏数据的整体失败口径不同轴
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/animation.cppm"  # 骨骼动画 B 批前置：clip 采样 → 逐节点局部矩阵 → 关节调色板（world·inverseBind，资产局部空间）。缝 = 数据流方向 + 生命周期：A 批三块是「字节 → 值 → 资产」，本模块是「值 → 值」（时间轴采样 + 父链合成），下游 animationSystem 才把 mat4[] 写进 scene data；进出全是 POD/值（mat4[]/vec4/TRS），零 tinygltf 零设备零 ECS ⟹ 纯函数能在 just test 里用合成骨架与闭式解直测。rest TRS 单一来源 = GltfNodeGraph（loader 装载期填，matrix 节点分解一次并 warn），不每帧分解 restLocal。判据 = tests/test_animation_eval.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/gltf_loader.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/gltf_loader_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/image_codec.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/image_codec_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_cache.cppm"      # P2a 纹理解码（RGBA8）+ P2b 环境重投影（SH9+6 面 RGBA16F）的**磁盘缓存**。**缝 = 「一段源文件字节 ↔ 一份衍生产物」在磁盘上的存取与自校验**，失效形态 = 读到不该读的字节（键碰撞 / 文件截断 / 版本不符被静默当命中），与 texture_pool（解码调用序）、texture_upload（GPU 分配/barrier/提交）三者互不重叠，判据也各在一处。零设备（哈希 + 文件 IO）⟹ kdxbase，坏文件拒绝那条能在 `just test` 里毫秒级钉。拆成主接口 + 分区的判据 = BMI 暴露面：接口不吃 `<filesystem>`/`<fmt>` 的 GMF，先例 = rtgi_probe 的 readFileBytes
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_cache_disk.cppm"  # 同上（**磁盘容器原语**接口分区 `:disk`：小端字段 / fnvWords+payloadChecksum / say / 原子 tmp+rename / 写失败抑制 / 整读 / 汇总计数。拆的判据 = 「一只箱子装两种东西」——两类载荷共用箱子（任务书红线：校验和口径别新造第二套），`:impl` 与 `:env` 各 import :disk；箱子导出的名字主接口不 re-export，消费者一个都看不见）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_cache_impl.cppm"  # 同上（**纹理解码缓存**实现分区 `:impl`，与接口同登记 FILE_SET；只管 RGBA8 容器的头部布局与校验判据）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_cache_env.cppm"   # 同上（**环境重投影缓存**实现分区 `:env`：SH9+6 面 RGBA16F 容器，头部多 faceSize/reprojectVersion 两条核对；分块链式校验和与整段扫逐位同值的成立条件写在文件头判断 2）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/asset_cache_bc.cppm"    # 同上（**块压缩缓存**实现分区 `:bc`，P2c：BC7/BC5 全 mip 链容器。第三种载荷，与 :impl/:env 共用 :disk 那只箱子；头是 1328 字节而非 64——levelOffset[16]+levelBlocks[16]+alphaHist[256] 是定长数组，理由与失效表 → asset_cache.cppm 文件头 BC 一节。计数**另开一份** bcCacheCounters：两层缓存在同一条路径上串联，合成一个数就同时读不出"省了几次解码"和"省了几次编码"）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/texture_compress.cppm"  # P2c：RGBA8 → **BC7/BC5 全 mip 链**（TextureRole 语义角色 + bcFormatForRole 唯一映射表 + encodeBc）。缝 = 「一份 RGBA8 该编成哪种 BC、编出来的字节长什么样」，失效形态「编错格式/编错通道/同图两次编出不同字节」既不在 texture_pool（解码调用序）也不在 texture_upload（分配/barrier），且**零设备**可测 ⟹ kdxbase。同时是 basisu 的**唯一模块入口**：接口侧纯 C++（BcImage 里只有 std::vector），basisu 的 C ABI 头只出现在实现分区
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/texture_compress_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = BMI 暴露面——本分区才 #include "basisu_bridge.h"，且两侧常量等式在这里 static_assert 钉死）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_asset.cppm"      # ★0-b1：meshlet_pack 产物读取侧（只读视图+校验，纯 CPU 无设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_asset_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_cull.cppm"       # ★0.5-a：CPU 参考簇剔除器（线性扫描，GPU 版的对账伙伴；纯 CPU 无设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_ranges.cppm"     # ★1-a1i：逐 prim 簇区间扫描（四条产物不变量探测器；纯 CPU 无设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_ranges_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_lod.cppm"        # §18 批 A：逐 prim 选级扫描（远级联 LOD 第一刀的纯函数层 + 五条不变量；纯 CPU 无设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_lod_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/shadow_proxy_types.cppm"  # N10 P2：阴影代理钉段表（读 v2 MustL0 段 → per-objectSlot 条目 + 五条不变量 + texel 门纯函数；纯 CPU 无设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/shadow_proxy_types_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/uv_handedness.cppm"      # 债-163：UV Jacobian 手性公式的唯一 C++ 实现（纯 CPU 零设备 ⟹ kdxbase 叶子）。缝 = 职责边界：只答「三顶点 UV 的 det 符号」这一条式，不认索引数组/簇寻址/ModelVertex 任何载体形态（寻址留在三个调用点）。拆的理由 = 项目哲学第 1 条：公式曾有三份副本各自对拍，漂移发生在改一处漏两处时三条判据各自继续绿；收口后 gltf_loader / meshlet_hand / procedural_model 三条访问路径消费同一来源。判据 = tests/test_uv_handedness.cppm（全仓唯一一份公式对拍）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_hand.cppm"       # ★0.5-c：UV 手性 CPU 参考实现 + 簇→三角寻址遍历（★1-a1ii mesh shader 的对账伙伴；纯 CPU 无设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/assets/meshlet_hand_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/mdi_rows.cppm"           # ★M-0（§19.3）：真 MDI 阴影段行表构建器（24B 行 + 聚合锚；纯 CPU 无设备，零消费者）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/render_math/mdi_rows_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/blackbox.cppm"           # 债-140 A1/A2：黑匣子编码 + A2 自证谓词 CPU 镜像（纯 CPU 无设备，`just test` 可钉）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/blackbox_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/timing_util.cppm"      # 时间戳/时间统计纯函数层（自 profiler / present_timing / gpu_profiler 三处收敛）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/frame_time.cppm"  # 确定性 T0：帧号 + 限幅 dt 的单一入口（advanceFrame 纯函数，零 SDL / 零设备 ⟹ kdxbase）。算式逐字搬自 ecs_impl 原帧循环，保持 float 域以保逐位不变；墙钟采样仍住 kdxframe 的唯一入口。判据 = tests/test_frame_time.cppm（正常 / 上限 / 负增量 / 帧号单调 + 阳性锚点 + 三条变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/frame_perf.cppm"  # 引擎侧高频性能测量源（FramePerfTracker / FramePerfSummary，纯 CPU 无设备零锁、owner-thread-only ⟹ kdxbase）：固定 600 帧窗口 + 单源 1% low（>=100 样本、slowCount=max(1,ceil(n*0.01))、最慢 slowCount 帧均值）；判据 = tests/test_frame_perf.cppm（空/reset、16ms→62.5、环形覆盖、1% low 阳性锚点、99 样本反向、非法输入、时钟倒退 + M1–M6 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/sim/sim_config.cppm"  # 确定性 T1a/T1b-1：configs/sim.lua 的纯值 + 严格解析层（四键必填 / 未知键·类型·越界 fail-fast，无成员初始化器、无 C++ 默认值；T1b-1 增 mode 闭集合）。拆的判据 = 输入输出类型 + 生命周期阶段：吃一张已执行好的 LuaTable、吐一枚策略枚举 + 三枚标量（零设备零 entt ⟹ kdxbase，just test 可直接喂句柄），文件装载与日志归组合根 main:startup；不并进 frame_time/physics 是因为它们是消费者（失效形态 = 用了没生效），本模块失效形态 = 数据本身非法或被静默回落。判据 = tests/test_sim_config.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/sim/sim_clock.cppm"  # 确定性 T1b-1：每帧模拟调度的唯一解析层（advanceSim 纯函数，零设备零 entt ⟹ kdxbase）。拆的判据 = 职责边界：旧物理桥把 float 累积器藏在 C ABI 里，「每帧跑几步」测不到也记不下；本模块只做「策略 + dt → 步号/步数/丢步」，Jolt 的 system.Update 才归桥。realtime 逐字复刻旧桥累积器（float 域、追步上限、超限丢整步清零）保实时档落点；deterministic 每帧恰好 1 步不看墙钟。判据 = tests/test_sim_clock.cppm（1 步/帧、60/120Hz、上限 1 vs 4 丢 5 vs 2、夹 0.01 vs 0.1、负 dt、u64 累加 + M1–M3 变异红线）。T2a 起同模块承载会话控制：SimControl（paused/speed/pendingSteps + 构造收 SimMode 无默认值、住 registry ctx）+ SimControlEdit/applySimControl（纯编辑逻辑，RPC 与测试共用；互斥/范围/deterministic 拒 speed）+ SimStepPlan.dtSeconds（表现层 dt 唯一来源）；判据 = tests/test_sim_control.cppm（M1–M4）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/sim/sim_schedule.cppm"  # 确定性 T1b-2b：每帧调度条目的环形缓冲（SimScheduleEntry + SimSchedule，kCapacity=512 ≈ 8.5s@60fps，超出覆盖最旧）。拆的判据 = 数据流方向与生命周期阶段：只吃 resolveFrameSim 产出的不可变 FrameTime、吐旧→新快照与累计量，零 entt / 零设备 / 零墙钟 / 零 I/O ⟹ kdxbase 可单测；与 sim_clock（决定跑几步）、sim_hash（当前状态指纹）失效形态不同轴。消费方 = renderSystem 每帧 push + GET /sim/schedule 读面（T3 录制数据源）。判据 = tests/test_sim_schedule.cppm（空/3 条逐字段/容量+5 覆盖顺序/dropped 累加/mode+total + M1–M5 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/sim/sim_hash.cppm"  # 确定性 T1b-2a：当前模拟状态的可复现摘要（FNV-1a 64 + 显式小端逐字节，零设备只读 registry ⟹ kdxbase）。拆的判据 = 数据流方向与生命周期：输入是「本帧 systems 产物」的 registry，输出是一枚可跨进程重算的摘要，既不是调度（sim_clock）也不是画面装配（capture_sink），改动原因不同轴。对象按 MeshRef.objectSlot、灯按 Light::index 排序（同键再按 entity id 稳定化）⟹ 与插入序无关；不含相机/TAA/渲染图（那是图像状态，另账）。判据 = tests/test_sim_hash.cppm（阳性锚点 + 逐字段变异 + 乱序同哈希 + M1–M3 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/file_io.cppm"  # 全仓**唯一**的文件流出口（kdxbase，纯 CPU 零设备）：整读/整写/原子写（同目录唯一 tmp + rename）/内容变了才换文件/流式 Reader·Writer；`std::byte` 与 `uint8_t` 两族重载把 reinterpret_cast 收在本文件。收口前四十多处各写各的 ifstream/ofstream/fopen（整读四种写法、原子写四种、probe 探存八遍）。为什么住 base 不住 app = 消费者从 app 到 gfx 全层都有，收在 app 等于让 gfx 反向 import。判据 = source_checks `file_io_home_checks`（本文件之外出现流 IO 即 error）+ tests/test_file_io.cppm（空文件≠缺文件 / 内容没变不换文件 / 原子写不留半份）。预留的格式准入面（"允许读哪些数据种类"）→ 债-232
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/file_sha1.cppm"  # SHA1（FIPS 180-1）的引擎侧出口（kdxbase，纯 CPU）：一段字节 / 一个路径 → 40 字符小写 hex（文件侧 64KiB 分块流式，不常驻整份）。第一个消费者 = `mesh_terrain_io` 的 terrain sidecar `mesh_hash` 对账。🔴 这是全仓**第二份** SHA1 实现（第一份 = `tools/meshlet_pack/sha1.cpp`，构建期工具的 stdlib-only 副本，不链 kdxbase）：两份共存是有意的，代价由已知答案测试付（空串 / "abc" / 64 字节跨界长输入三条公开向量）——去重要么把 fmt 拖进工具、要么让引擎链工具，两条都比"两份钉住"贵。拆的判据 = 它不认识"地形"：输入字节、输出 hex，没有别的。判据 = tests/test_mesh_terrain_io.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/profiler.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/profiler_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/core/hot_reload.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/input/input_probe.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/param_registry.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/debug_rpc.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/rpc_api.cppm"  # RPC 宿主↔动态插件窄 ABI 契约（纯 POD；httplib 只活在 plugins/rpc/plugin）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/debug_rpc_burst.cppm"  # /shotburst 协议判据（形状解析 + 绝对帧号锚点裁决，零设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/debug_rpc_shape.cppm"  # RPC 请求形状校验（消费 rpc_schema.lua 生成表；零设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/debug/debug_rpc_payload.cppm"  # RPC 应答形状闸 + 参数页↔JSON 编解码（零设备）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/material_types_generated.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/lights_types_generated.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/model_types_generated.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/scene_forward_types_generated.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/meshlet_cull_types_generated.cppm"   # ★1-a2-i：MeshletCullItem / cullPush（反射单一真相源）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/vfx_particles_types_generated.cppm"  # VFX 粒子契约：粒子池元素 / 生成指令 / emitter 参数表 / 曲线 LUT / draw push 类型（vfx_particles.slang 经反射生成；纯值零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/cull_tables_types_generated.cppm"   # GPU cull 三张表的元素契约：CullEntry / CullSequence / CullCount（cull.comp 与 stream_fanout.comp 共用；替换 gpu_cull.cppm 手抄镜像）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/rtgi_probe_types_generated.cppm"    # RTGI 刀 4：ray query 探针两张 buffer 的元素契约 RtgiProbeRay / RtgiProbeHit（rtgi_probe 的 CPU 射线生成 + GPU 读回共用；纯值零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/rtgi_probe_grid_types_generated.cppm"  # RTGI 刀 5：SH9 探针网格两张 buffer 的元素契约 RtgiProbeGridCell / RtgiProbeGridColor（rtgi_bake 的落盘布局声明处；纯值零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/scene_radiance_field_types_generated.cppm"  # W-C1：统一场景辐亮度场的头部/镜面探针契约（scene_radiance_field.slang 经反射生成；漫反射元素复用 RtgiProbeGridCell；纯值零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/rtgi_surface_probe_types_generated.cppm"  # RTGI 表面探针（阶段 1）：播种 pass 命中记录契约 RtgiSurfaceProbeHit（rtgi_surface_probe 的 GPU 写侧 + CPU 读回共用；纯值零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/static_point_shadow_types_generated.cppm"  # 静态点光八面体阴影图集契约 StaticPointShadowEntry（16B scalar layout；static_point_shadow.slang 经反射生成，CPU StaticPointShadowMetaCpu 与之逐字段一致；判据 = tests/test_static_point_shadow.cppm）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/compute_push_types_generated.cppm"  # compute push 契约（无 schema；替换 evssm/izb 手写镜像 struct）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/compute_exec_metadata_generated.cppm"  # 阶段 4 P4-B1：compute-push 同源执行元数据（shader 键→entry/stage/numthreads/pushStruct/push 字段表；纯值零设备 ⟹ kdxbase；同次遍历的 JSON 副本供 Python checker）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/upscale_trainable_params_types_generated.cppm"  # 阶段 3B-1 可训练参数缓冲契约 UpscaleTrainableParams（36B scalar layout；upscale_params.slang 经反射生成，CPU 打包与 GPU StructuredBuffer 共用；纯值零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/compute_bindings_generated.cppm"    # compute binding 名 → 号 接口表（makeMappedCompute 的查表对象；纯查表无设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fragment_bindings_generated.cppm"   # 债-185：fragment 入口的 binding 名 → 号 表（STAGE=fragment；addRtaoEntry 经 resolveFragmentBinding 按名查 4/5/6/7，不再手抄）。名字带 Fragment 前缀 ⟹ 与 compute 表同 TU 共存不二义；纯查表无设备 ⟹ kdxbase
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/rt_gt_bindings_generated.cppm"      # GT 刀 6-A：RT raygen 入口的 binding 名 → 号 表（**单独一条 compute-access 管线**，STAGE=raygeneration；与 compute 那份互不 ODR——模块附着名不同）。GT 的**经典**描述符集布局由它填，号不手抄
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/rt_gt_sky_types_generated.cppm"     # GT 刀 6-B：探针天空项的采样表/探针坐标元素契约（两侧同源布局）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/restir_gi_offsets_types_generated.cppm"  # ReSTIR GI spatial 的邻居偏移表元素契约 RestirNeighborOffset（8B = 2×float 归一化圆盘坐标）。同上一条的形态：R4 闸门要求 StructuredBuffer 元素类型在反射契约集合内 ⟹ 进 schema。CPU 侧（`rtgi_restir_offsets.cppm::makeRestirNeighborOffsets` 生成 8192 项 + 按 sizeof 算 buffer 尺寸）与 GPU 侧（`restir_spatial.comp.slang` 的 binding 13）共用一份布局（契约原文 → shaders/restir_gi_offsets.slang）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/param_semantics_generated.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/rpc_schema_generated.cppm"  # RPC 路由表（rpc_schema.lua 的生成物；纯查表零设备 ⟹ kdxbase）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/lua_roles_generated.cppm"  # Lua 角色表（lua_roles.lua 的生成物；运行期宿主消费；纯查表零设备 ⟹ kdxbase）
)

set(KDX_GFX_MODULE_SOURCES
    # ── Vulkan 抽象 + 实例 / 设备 / 交换链 / 资源 / 采样器 / 状态表 ──
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk_api/kdxvk.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/VmaBuffer.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/utils.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/sync/offgraph_sync.cppm"        # 批次 B1b：图外同步申报即发射（usage 词表 + 发射账；零模块知识）；Stage 1b 起同时持有共享 Vulkan 语义原子/事实表声明
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/sync/offgraph_sync_semantics.cppm"  # Stage 1b（债-242 前置）：:semantics 实现分区——访问语义 → {layout?, stage, access} 唯一 Vulkan 事实表（图侧 usageInfo 与图外 syncUsageMasks 都查它）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/sync/offgraph_sync_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/sync/offgraph_sync_edges.cppm"  # 边表唯一真相源（RgSyncEdgeDesc 表 + syncEdgeDesc 访问器），自 :impl 拆出（C1 加三条边后 496/500 贴线；判据 = 数据面"申报本身对不对" vs :impl 的"发射/对账机制对不对"，两者修法与排查位置不同 → 文件头）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/sdl3window.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/QueueFamilyManager.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/features.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/features_generated.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/shader.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/shader_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/shader_compute.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/shader_state.cppm"  # 同上（实现分区 :state）：applyDynamicState 定义（vkcmd.count 计数点要 profiler）；拆的判据 = import 闭包，移出后 import shader 的单元不再被拖进 profiler/timing_util（training_pass 闭包 62→60），函数体逐字搬移
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/state_kit.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/debug/gpu_profiler.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/debug/gpu_profiler_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/vkinstance.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/vkdevice.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/device_fault.cppm"      # GPU fault 诊断通路（要 VkDevice → kdxgfx；纯旁路）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/device_fault_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/vkswapchain.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/vk_offscreen.cppm"  # surface-less 的格式/伪 caps/内存类型（从 vkswapchain 拆出守 500 行护栏）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/vk/vk_hdr_metadata.cppm"  # HDR 输出刻度 + VK_EXT_hdr_metadata（债-201；常量也被 /shot 回读复用；从 vkswapchain 拆出守 500 行护栏）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_point_evssm.cppm"  # vk_resources 的点光 EVSSM 采样槽分区 :point_evssm（I2 Phase 3b：独立于方向光 evssm 槽 + far 最大矩 fallback）。缝 = 职责边界（「点光矩图采样槽的内容」vs「Resources 本体」，与 :di_lights/:lights 同型）；拆的直接触发 = vkresources.cppm 460/500 代码行，按硬规矩拆而不是压行
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_direct_gt.cppm"  # vk_resources 的 direct-GT 屏幕纹理分区 :direct_gt（🔴 debug-only 门 rtgi.direct_gt：RGBA32F 纹理创建/布局/逐像素 out buffer 拷贝三成员函数定义）——缝 = 职责边界（「这张调试纹理的布局与内容」vs「Resources 本体：allocator/heap/深度图/显存账」，失效形态与排查路径不重叠；纹理随 Resources 只因生命周期红线），先例 rtgi_bake:dump；拆的直接触发条件 = 加完本通路后 :impl 499 代码行贴 500 红线
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_rtgi_surface.cppm"  # vk_resources 的 RTGI 表面探针消费端分区 :rtgi_surface（阶段 3：binding 48..51 两段式发号/装表 + 回退计数 buffer + 退出汇总 reporter）——缝 = 职责边界（「这套查找 buffer 的槽号/描述符/计数账」vs「Resources 本体：allocator/heap/深度图/显存账」，失效形态与排查路径不重叠；buffer 随 Resources 只因生命周期红线，light/transparent 条目每帧绑这些描述符），先例 vk_resources:direct_gt 同形同法
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_rtgi_emissive.cppm"  # vk_resources 的自发光烘焙探针场纹理槽分区 :rtgi_emissive（binding 64..72 两段式发号/占位/装图；图像本体随 Resources 保活）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_scene_field.cppm"  # C2c：统一场景辐亮度场槽分区 :scene_field（binding 75..79 两段式占位/装槽 + 专用 CLAMP sampler）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_static_point_shadow.cppm"  # vk_resources 的静态点光八面体阴影图集分区 :static_point_shadow（docs/raster_di_plan.md 阶段 2 批 2B：binding 82/83/84 两段式占位/装槽 + NEAREST/CLAMP sampler + Texture2DArray 上传）。缝 = 职责边界（「图集/sampler/meta 三槽怎么发号、占位与上传」vs「Resources 本体」），与 :scene_field/:di_tile 同型；触发 = 本刀要加三槽与上传路，按职责拆进独立分区而不是压 vkresources.cppm 行数
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/static_point_shadow_bake.cppm"  # 静态点光八面体阴影图集启动期烘焙执行器（docs/raster_di_plan.md 阶段 2 批 2B，kdxgfx）：选灯 → 磁盘缓存 → 一条 CB 同步 compute 烘焙 → staging 回读 → 装槽。缝 = 职责边界（要 VkDevice 的 GPU 烘焙/缓存接线）vs static_point_shadow_math（纯 CPU 数学/键/编解码）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_velocity_history.cppm"  # vk_resources 的上一帧动画历史 buffer 分区 :velocity_history（D 批：prev palette + prev 对象矩阵，容量 393344B；缝 = 职责边界「历史表 buffer 的槽/分配/每帧拷贝」vs「Resources 本体」，失效形态不重叠；先例 :di_lights 同型。门 velocity.object_motion 关 = 本分区零分配零命令）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_lights.cppm"  # vk_resources 的 P2-I I1 运行期灯存储分区 :lights（前向灯 storage buffer + 点光可见度 SSBO；缝 = 职责边界，容量运行期、不含固定槽数）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_di_tile.cppm"  # vk_resources 的 di_tile_lights 分区 :di_tile（docs/raster_di_plan.md 阶段 1 批 1B-2：binding 81 两态 storage buffer — di.raster = 设备本地实表 + 创建期清零，di.restir = 16B 全零占位；字节数纯公式 diTileLightBufferBytesFor 与图附件注册同源）。缝 = 职责边界：buffer 由 compute 每帧写/fragment 读、不经 staging，与前向/可见度更新流不同轴；触发 = :lights 闭包预算与 vkresources.cppm 文件行红线，按职责迁出而非压行
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_di_lights.cppm"  # vk_resources 的 ReSTIR DI 独立灯 buffer 分区 :di_lights（P2-I I1 起容量由 ensureDiLightSlot(capacity) 按场景灯数运行期分配，host-visible StructuredBuffer<GpuLight> + Runtime 槽 + 每帧 update）。缝 = 职责边界（「DI 灯表 buffer 的槽/分配/每帧写」vs「Resources 本体：allocator/heap/显存账」，失效形态不重叠）；buffer 随 Resources 只因 DI 管线条目会烘这枚槽 = AGENTS 生命周期红线。门 rtgi.di 关 = 本分区零分配，先例 vk_resources:rtgi_surface 同形
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/vkresources_vfx.cppm"  # vk_resources 的 VFX 粒子池持久槽分区 :vfx（四枚 Runtime 槽终身固定：buffer owner 是 kdxgfx 的 VfxParticlePool，换 buffer 重写同一槽 descriptor ⟹ 已烘 mapping 不失效）。门 vfx.enabled 关 = 装配层根本不调 = 零槽零写
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/vfx_particle_pool.cppm"  # VFX GPU 粒子池（kdxgfx）：四张持久 buffer（字节数取自 vfx_pool_contract，不手抄）+ staging 环（frames-in-flight，跨帧 WAR 论证见文件头）+ 四枚固定槽与描述符写；提供 writeFrame/recordUpload/bufferHandle/slot
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/izb_shadow.cppm"        # 批 11.3-1d：FTIZB IZB 数据层（图外 compute，门控构造）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/izb_shadow_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/evssm_shadow.cppm"      # 批 11.6d-1：EVSSM 矩图数据层（图外 compute，门控构造）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/evssm_shadow_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/hi_z.cppm"              # 批 1D：共享 Hi-Z 深度金字塔数据层（图内 compute，门控构造）：mip0 init + 逐级 NPOT 保守降采样 + hi_z_chain 级间边
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/hi_z_impl.cppm"         # 同上（实现分区：RT ensure / 描述符槽取号 / 两级 shader object / recordFrame）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/fsr_upscaler.cppm"      # 批 14.5：FSR 3.1.4 upscaler 封装（图外 compute，门控构造）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/fsr_upscaler_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/render_target_cache.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/render_target_cache_impl.cppm"  # 多描述符 ensure 的实现（partition :impl，接口 BMI 不含函数体）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/sampler_library.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/mip_gen.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/pipeline/mip_gen_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/asset_table.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/meshlet_geometry.cppm"   # ★1-a0：簇产物 4 段的 GPU 侧持有者（要 VkDevice → kdxgfx）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/resources/meshlet_geometry_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_assembly.cppm"        # RTGI 刀 5b：启动期 BLAS 装配表（要 VkDevice → kdxgfx；接口 unit 刻意不含 vk 类型）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_assembly_core.cppm"   # 同上：共享内核分区 :core（两条 VMA 分配路 / createAsEntry / emitBuildBarrier / Impl 定义）——刀 4 拆，两侧兄弟分区 import
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_assembly_impl.cppm"   # 同上：BLAS 流分区 :impl（buildBlas 录制 / submitBuilds 批量提交 + 构造/析构/访问器）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_assembly_compact.cppm"  # 同上：BLAS compaction 分区 :compact（启动期一次性后处理：查压缩尺寸 / 建新 AsEntry / 批量 eCompact copy / 替换 entries+地址表 / 汇总出声）。拆的判据 = 生命周期阶段与失效形态（"建出来并提交" vs "建完之后压一次"），不是行数余量：并存会把 :impl 推过 500 代码行红线；:impl 只 import 调一次 compactStaticBlas，公开面零新增
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_assembly_tlas.cppm"   # 同上：TLAS 流分区 :tlas（buildTlas + 实例数组 helper + tlasDeviceAddress 出口）——刀 4 探针经它拿 TLAS 设备地址
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_probe.cppm"         # RTGI 刀 4：启动期一次性 ray query 命中探针（第一个追 TLAS 的消费者，要 VkDevice → kdxgfx；接口 unit 不含 vk 类型）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_probe_impl.cppm"    # 同上：探针的 buffer/描述符/dispatch/读回/落盘全在实现分区（pImpl 的缝）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_grid_math.cppm"  # 方案 A + C2c 拆分：rtgi_bake 的**格点/镜面容量/射线/场平面纯数学**接口分区（RtgiGridParams + 网格派生/容量收敛 + accumulateFieldRound + packGridFieldPlanes + gridGoldenRay + addEmissiveCells）。缝 = 依赖方向与可测性：本分区不 import 主接口（零设备/零 Vulkan），可闭式单测；主接口 re-export ⟹ 消费者零改动。拆的直接触发条件 = 主接口两次贴 500 代码行（方案 A 489/500；C2c 容量纯函数落地后 487/500）——按职责把纯数值整组搬出（不压行数）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_cache.cppm"  # W-C4：RTGI 网格烘焙持久磁盘缓存（键/头/payload 编解码分区）——纯 CPU，单测 tests/test_rtgi_cache.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_cache_spec.cppm"  # C2c-4：rtgi_grid v4 的 specular 缓存段编解码与校验分区（拆自 rtgi_bake:cache，压回 500 行/函数行数红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_cache_disk.cppm"  # W-C4：RTGI 网格缓存磁盘读写/原子 rename/旁路决策/计数分区（键/头编解码在 rtgi_bake:cache）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_gpu.cppm"  # rtgi_bake 的 GPU 装配分区（buffer/描述符/屏障 plumbing）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_mask.cppm"   # rtgi_bake 的 MASK alpha 自检分区（纯 CPU 判据：接受射线按 UV 复采 CPU 副本；单测直接打，先例 :sky）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_input.cppm"    # rtgi_bake 的**烘焙输入分区** :input（接口分区，仅 :impl import；主接口不 re-export ⟹ 公开面零增长，先例 render_graph:usage / rtgi_bake:dump）。缝 = 职责边界：本分区答「这次烘焙**能不能跑**、跑的话**发射色是什么**」（纯函数，失效形态 = 放过坏输入 / 发错颜色，无设备可测），:impl 答「GPU 上怎么装配怎么烘」（失效形态 = 分配/barrier/提交）。直接触发条件 = 实时链第三刀要往 :impl 加 trace 槽存储（≈+8 行）而它实测 **498/500** 代码行贴线——按职责拆，不压行数不找空位。搬移**纯无损**（三个函数体逐字不动，非注释行多重集差 0）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_sky.cppm"  # 债-172：天空表建表分区（解码/分箱；**定义**——`SkyTableData`/`buildSkyTableData` 的声明现在主接口供跨模块复用，先例 readFileBytes）          # RTGI 刀 5：启动期一次性 SH9 探针网格烘焙（形式 1 缓存本体，零消费者；要 VkDevice → kdxgfx）。格点阵/golden 射线/落盘布局全是纯函数（判据在 tests/test_rtgi_bake.cppm），设备侧全在实现分区——与 rtgi_probe 同一条缝，理由见模块头
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_dump.cppm"     # 同上：落盘与可观测性分区 :dump（五件 bin 的 writeIfChanged + 汇总行/坏形态 WARN + 决定 E 的能力读数落日志）——缝 = 职责边界（"产物怎么变成判据载体" vs "GPU 上怎么烘"，失效形态与排查路径不同），先例 rt_assembly:core；拆前 impl 542 代码行撞 500 红线是症状不是病因
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_emissive_bake.cppm"  # P2 自发光发射面烘焙进独立 SH9 探针场（接口纯函数 = 面积分层采样；门 rtgi.emissive_bake）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_emissive_bake_impl.cppm"  # 同上：实现分区（GPU 纹理/缓冲/dispatch/安装槽，待机零构造）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_fixture_light.cppm"  # 自发光图元 → 点光近似（真实灯具位置/色度/半径/通量）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_fixture_light_impl.cppm"  # 同上：实现分区（面积样本统计，纯 CPU）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_impl.cppm"     # 同上：buffer/纹理/描述符/双档 dispatch/读回在实现分区（pImpl 的缝）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_field.cppm"    # rtgi_bake 的**多弹射 Neumann 修正分区** :field（W-C2b）。缝 = 生命周期阶段：本分区答「基准产物之上再叠几轮间接光修正、每轮怎么 ping-pong、怎么落盘」（失效形态 = 级数不收敛 / 场查表错位 / 读到自己），:impl 答「基准两档怎么烘、读回后怎么出声」（失效形态 = 射线/颜色表/格点阵 / barrier / 提交）。为什么不是 Impl 的成员：Impl 的定义在非 interface partition :impl，别的分区按名字 import 不到；上下文收成只带指针的 FieldRoundTargets，不把 Impl 搬上主接口（Vulkan 类型进公开面）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_bake_images.cppm"   # rtgi_bake 的**最终场平面 → 9 枚 3D 纹理 / 外部静态场并入**分区 :images。缝 = 生命周期阶段与职责：本分区答「平面缓冲怎么变成消费者可见的 9 枚 SH9 纹理、外部静态场怎么并入同一批纹理」（失效形态 = barrier/布局/描述符错 → VVL 或旧图），:impl 答「两档射线怎么烘 + 读回/落盘/缓存」。直接触发条件 = rtgi_bake_impl 实测 499/500 代码行贴线，本刀还要加「自发光静态场并入主体体场」；按职责把整条平面→图卸载并把两处重传共用同一布局转移（不压行数）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_surface_probe.cppm"    # RTGI 表面探针（阶段 1）：启动期一次性播种 pass（密格点 LCG 射线 → 命中点 + 顶点几何法向 → CPU 去重落盘）。与 rtgi_probe 同一条缝（接口纯函数 + 实现分区设备侧），要 VkDevice/TLAS → kdxgfx（同 rtgi_probe/rtgi_bake 归层）。判据 = tests/test_rtgi_surface_probe.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_surface_probe_impl.cppm"  # 同上：buffer/描述符/shader object/dispatch/读回/去重/落盘全在实现分区（pImpl 的缝）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_specular_bake.cppm"  # C2c-2/3：启动期镜面探针 atlas raw radiance + 盒式链 + GGX 预滤波（复用 rtgi_hit_path / ggx_prefilter）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_specular_bake_gpu.cppm"  # 同上：GPU 装配 plumbing 分区 :gpu（buffer/描述符/屏障/atlas 创建）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_specular_bake_dispatch.cppm"  # C2c 分批烘焙分区 :dispatch：raw 按 kSpecularBatchProbes 分批独立 CB+submit（避免撞 watchdog）+ box/预滤波按 atlas 独立提交；缝 = 「录制/提交/分批调度」vs :impl 的「资源装配/读回/装槽」，拆的直接触发 = 分批落地后 :impl 逼近 500 行红线
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_specular_bake_impl.cppm"  # 同上：实现分区（shader object/读回/装槽/汇总）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_specular_bake_cache_ops.cppm"  # C2c-4/C3d：缓存段读写/装槽发布/阶段编排/布局规划分区（拆自 :impl 压回 500 行红线；容量不足改 ERROR+FeatureUnavailable 硬失败）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_surface_bake.cppm"    # RTGI 表面探针（阶段 2）：给阶段 1 的**内存**探针表烘 SH9（**复用** rtgi_probe_grid.comp.spv，零 shader 改动——缝在 rays buffer 的内容不在累加数学），落盘 rtgi_surface_probe_cells.bin（32B 头 KDXSPC1 + count×108B）。新模块的缝 = 职责边界：「探针从哪来」（阶段 1，判覆盖度）vs「给定位置集怎么烘 SH9」（本模块，判分位对照/逐位确定性）——失效形态与验收命令都不同；rtgi_bake:impl 499 代码行贴 500 红线是**症状**，"两种探针位置集各背一套输入/落盘契约塞进同一家"才是病因。先例 = 每个图外 compute 消费者各一个模块。要 VkDevice/TLAS → kdxgfx。判据 = tests/test_rtgi_surface_bake.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_surface_bake_gpu.cppm"  # 同上：GPU 装配 plumbing 分区 :gpu（buffer 分配/描述符/屏障/写映射/字节数表）——缝 = 职责边界（"GPU 资源怎么装配"失效在 VMA/方向/VUID vs "烘焙怎么编排执行"失效在 barrier/提交/落盘口径），先例 rtgi_bake:gpu 同名同形；拆的直接触发条件 = 加完本 pass 后 :impl 485 代码行贴 500 红线
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_surface_bake_impl.cppm"  # 同上：描述符表/shader object/分批 dispatch/读回/落盘/汇总在实现分区（pImpl 的缝；分批约束显存——rays/hitInst/uvDebug 随探针数线性增长，单发 4827×1024 ≈ 220MB，一线程一探针 ⟹ 批边界不改确定性）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rtgi_surface_consume.cppm"    # RTGI 表面探针（阶段 3，消费端）：「探针表 + 均匀哈希格」确定性建表 + shader 查找的 CPU 镜像 + 启动期覆盖自检（全纯函数，零设备调用）。层位跟输入走：SurfaceProbe 住 rtgi_surface_probe（kdxgfx）⟹ 本模块同层（kdxbase 逆向 import 不了它）。GPU 上传/描述符安装不住这里（失效形态不同：建表算术/序 vs 分配/VUID/两段式时序）→ vk_resources:rtgi_surface。判据 = tests/test_rtgi_surface_consume.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt.cppm"             # RTGI GT 刀 6-A：RT pipeline 骨架 + 启动期一次性追射线（要 VkDevice → kdxgfx；接口 unit 不含 vk 类型，同 rtgi_probe 那条缝）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_impl.cppm"        # 同上：显存/描述符/traceRays/读回在实现分区（pImpl 的缝）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_pipeline.cppm"    # 同上：RT **管线对象与 SBT 构建**分区 :pipeline（缝 = 失效形态：入口名/stage-group 匹配/SBT 对齐 VUID vs 分配/barrier/读回），仅兄弟分区 :impl import，公开面不变；拆前 impl 516 代码行撞 500 红线是症状不是病因
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_dump.cppm"        # 同上：落盘与可观测性分区 :dump（两份 bin 的 writeIfChanged + 汇总行）——缝 = 职责边界（"产物怎么变成判据载体" vs "GPU 上怎么追"），先例 rtgi_bake:dump
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_shared.cppm"      # GT 6-A/6-B 共用原语分区 :shared（显存分配 / binding 号查表 / barrier）——缝 = 两条通路都会用到的同一份实现
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_sky.cppm"         # RTGI GT 刀 6-B：探针天空项（确定性分层逆 CDF + 遮挡；要 VkDevice → kdxgfx）。四份 bin 与两条自证
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_bounce.cppm"      # RTGI GT 刀 6-C：命中面项（单次弹射，均匀 golden 方向；要 VkDevice → kdxgfx）。与天空项相加 = 一期总传输
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_pixel.cppm"       # RTGI GT 逐像素 direct 实施分区 :pixel（RPC /gt-direct 帧边界触发；要 VkDevice → kdxgfx）。像素/输出 buffer 按像素数惰性分配，可重跑
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_probe.cppm"       # RTGI GT 同探针 direct 实施分区 :probe（启动期一次性，`runRtGt` 触发；要 VkDevice → kdxgfx）。与 :pixel 的缝 = 失效形态（对序/法向上传/6-float payload vs 像素 buffer/描述符重写），10 条法向 import kdxbase 的 rtgi_l1_normals（唯一出处）
    "${CMAKE_CURRENT_SOURCE_DIR}/gfx/backends/rt_gt_sky_math.cppm"    # 同上：不碰设备的打包/收窄/自洽统计（纯算术，判据 = tests/test_rt_gt_sky.cppm）
)


# ── 阶段 4c：图编译器独立共享库的两个编译清单（模块—目标边界拆出；文件仍在 scene zone）──
# 契约清单 = 图的中性契约/类型模型/常量/格式/注册表/事实谓词/附件规格工厂 + offgraph_contract
# （执行层与编译器共用的图外工作契约）。为什么 SHARED：render_graph:buffers 有**进程级可变
# 注册表**（buffer 附件/句柄/AS 名）——若按 STATIC 各链一份，执行层注册写到 exe、编译器读空表
# 静默坏；共享库保证进程里只有一份定义（kdxscene 经 PUBLIC 链到它）。
set(KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_contracts.cppm"  # 2026-11-10 纯结构拆分：把 render_graph 主接口的**契约常量**（TAA/commit/rtgi/restir/denoise/ssr/shadow 各族的 inline constexpr 名字·格式·缩放·pass/state 名 + 自带 static_assert）抽成**接口分区** :contracts。缝 = 职责边界：本分区只装「单一真相源」的纯名字/格式数据（失效形态 = 名字漂一处 = 「图说写 A、描述符指 B」那类静默错），与主接口吃 RgGraphDesc / 吐编译产物的图编译器逻辑（失效形态 = 布局链推错 / barrier 计划错）不同轴；先例 = :usage / :compute / :decorate 那几次按职责拆。触发点 = 主接口实测 485/500 代码行贴线、连续三刀都要往这里加契约常量——按职责拆，不压行数不找空位。与 :usage/:compute 的**唯一形态差别**：这里的名字本就是 render_graph 的公开 API（装饰器 / 节点体 / 执行器 / 测试全经 `import render_graph` 拿它们）⟹ 主接口 `export import :contracts;` 重新导出，消费方零改动（先例 = rtgi_bake:mask，分区**不** import 主接口以断环）。与类型强耦合的常量（RgHistoryCommit / RtgiAtrousStage 及其 kRestirCommits* / kRtgiAtrousStages / restirCommits / restirResolveImageNames）**刻意留主接口**——搬进本分区会逼它反过来 import 主接口而成环。**纯搬移**（非注释行多重集差 0，逐字不动）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_resource_model.cppm"  # Stage 1a（债-242 前置）：正交资源域/访问语义/pass 分体声明（独立模块，不并入 render_graph 主接口以免抬高全仓 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_resource_validate.cppm"  # 同上（实现分区 :validate）：分域字段/访问端口/pass 域校验（旧编译器仍为第二道闸）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_resource_adapter.cppm"  # 同上（实现分区 :adapter）：新声明 → 旧 RgGraphDesc 保序适配器 + 旧→新往返辅助
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_model.cppm"  # 2026-12-08 纯结构拆分（长程计划 §4 P1-b / §7 T2）：把 render_graph 主接口的**类型模型**（附件/pass/compute/整图/编译产物/计划这几组类型 + enum + 只吃这些类型和 :contracts 名字常量的 constexpr 布局与名字函数：scaleRtExtent / resolvedRtExtent / computeDispatchGroups / restirCommits / kRtgiAtrousStages 接线表 / rtgi*Name 一族）抽成**接口分区** :model。缝 = 职责边界：本分区只回答「图的声明形状是什么」（失效形态 = 字段/名字本身写错），主接口留下动词（compileRenderGraph / 图事实查询声明 / buffer 注册表 / 装饰器声明 / rtslot ensure* = 失效形态 = 布局链推错 / barrier 计划错 / 校验放过坏输入 / 堆槽号漂），与 :contracts 那次按职责拆同一条判据；触发点 = 主接口实测贴线（长程计划 §1.2 第 4 条），而注释不计阈值、拆类型才腾位。形态与 :contracts 同款：这里的类型本就是 render_graph 的公开 API（装配层 / 节点体 / 执行器 / 编辑器 / 测试全经 `import render_graph` 拿它们）⟹ 主接口 `export import :model;` 重新导出、消费方零改动，分区**不** import 主接口以断环。编辑/配方词表（RgStoreOpPatch / RgPassDeclaration / RgHighlightPlan / RgExternalRead / RgExternalConsumer）与全部函数声明**刻意留主接口**（P1-b/T3 的 :edit 裁决，不提前搬）。**纯搬移**（非注释非空行多重集差 0，逐字不动）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_facts.cppm"  # 债-129 S1a：图事实查询面（:facts 分区，解 impl 的 500 代码行红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_moments.cppm"  # 批 1C 图属多 mip 附件规格工厂（:moments）：evssm/point_evssm/hi_z 的附件描述（每 mip storage + 全 mip sampled 描述符链）。缝 = 输入输出类型：本分区吃常量/布局吐 RgAttachmentDesc（规格错 = barrier/槽/布局链错），与 :facts 的「编译图查询谓词」（谓词错 = 选错输入/次序判错）不同轴；触发点 = 批 1C 给 hiZAttachmentDesc 加 import hi_z_math 后 :facts import 闭包 51→52 撞预算红线，按职责整体搬出（纯搬移 + 新增 hiZ 工厂，不登记基线）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_upscale_own.cppm"  # 阶段 3 小步 D 自家上采样 23 枚图属附件规格工厂（:upscale_own）：吃 upscale_tables 资源表吐 RgAttachmentDesc（含 spdMips 的 eTransferDst 位与 8-mip 描述符链）。缝 = 职责边界（自家上采样附件规格 vs :moments 的矩图/金字塔与 :facts 的查询面）；从 :moments 拆出的触发 = 加 upscale import 会把 :moments 闭包 51→54 撞基线，按职责搬出不登记新基线
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_formats.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_usage.cppm"  # B2-3：写/读角色 + 四个 kind 谓词（解 impl 的 500 代码行红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_usage_semantics.cppm"  # Stage 1b（债-242 前置）：usageInfo 实现分区（RgUsage→Vulkan 语义原子；查 offgraph_sync 单一事实表，不抬高 :usage 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_buffers.cppm"  # B2-3 本体：buffer 附件的按名注册表（拒绝面 + 写上界对账的数据面）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_pass_states.cppm"  # Stage 3（债-242）：扩展 compute pass state 词表进程级注册表（共享库单份；内置词表仍住 pass_vocabulary；由图扩展注册面转发登记）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/offgraph_contract.cppm"    # 批次 B1：图外工作申报面（挂点/读写面 → 数据；零设备调用 → just test 可测）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/offgraph_contract_impl.cppm"
)

set(KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_compiler.cppm"  # 阶段 4c：图编译器主接口（5 条编译入口声明；原住 render_graph 主接口）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/graph_compiler.cppm"  # 阶段 4c：编译器窄公共入口·核心（render_graph zone：export import render_graph_compiler / render_graph_feature_compiler；zone tier0 不能拖 lua_plan/math）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/graph_compiler_plans.cppm"  # 阶段 4c：编译器窄公共入口·plan 前端（lua_plan zone tier2：转出 graph_compiler + lua_plan_provider）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/math_view_catalog.cppm"  # 阶段 1 第 2/3 小步 + Stage 4（债-242）：数学视图图附件声明目录接口（内建 G-buffer 5 张 Image + upscale 23 物理附件 25 个逻辑视图 + 参数缓冲；外部子系统经 MathViewCatalogExtensionDesc 显式登记自有表，查询/门牌按「内建表 → 注册序」拼接）。拆的判据 = 依赖方向（附件名唯一来源在 kdxscene 的 render_graph 契约；kdxbase 不能向上 import kdxscene，也不许复制名字 ⟹ 目录住 kdxscene，仅向下消费 math_view 纯类型）；判据 = tests/test_math_view_catalog.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/math_view_catalog_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身：纯值类型/声明在接口，G-buffer/upscale 静态表 + 扩展注册表（存 span/注册序）+ 查全表实现住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/math_recipe_catalog.cppm"  # 阶段 3 P3 + Stage 4（债-242）：recipe/BoundaryOpSpec 声明目录接口（kdxscene，零设备；内建为空，子系统经 MathRecipeCatalogExtensionDesc 显式登记）。拆的判据 = 依赖方向（pass state/视图/锚点名字取契约常量与子系统自持 state 单源；kdxbase 不能向上 import kdxscene ⟹ 目录住 kdxscene，仅向下消费 math_recipe/math_view；先例 = math_view_catalog）；判据 = rules_math_view recipe 对账 + 子系统测试
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/math_recipe_catalog_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身：外部扩展注册表 + 按注册序重建的合并缓存 + 按 id/门牌查表住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/graph_compiler_recipe.cppm"  # 阶段 4 P4-B1 + Stage 4（债-242）：MathRecipe 纯值图编译器接口 / kdxsub_graph_compiler 公共入口之一（与 graph_compiler / graph_compiler_plans 并列；kdxscene，零设备）：输入图视图 + recipe + 反射元数据 → RgComputeExecutionDesc（纯值：pass/shader/entry/SPV、反射序 binding 表、push 字段来源表、workgroup、sizeFrom、相位变体、端口 DAG/逆拓扑排序）；拆的判据 = 职责边界（编译器只推导不落图/不碰设备，落图仍归 lua_graph_plan_builder_recipe）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/graph_compiler_recipe_impl.cppm"  # 同上（实现分区单元：单 recipe 执行描述编译 = 图边/sizeFrom + 反射元数据/push 规范上下文 + binding 表校验；接口 BMI 瘦身、builder 导入闭包只 +1）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/graph_compiler_recipe_graph.cppm"  # 同上（兄弟实现分区 :graph：图视图解析共享细节；拆的判据 = 职责边界 + 单文件代码行上限）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/graph_compiler_recipe_plan.cppm"  # 同上（兄弟实现分区 :plan：多 recipe 端口 DAG 逆拓扑排序与活跃 recipe 选择；与单 recipe 编译不同轴）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/graph_compiler_recipe_push.cppm"  # 同上（实现分区 :push：执行描述 push 字节计划校验/打包（纯值零设备，构造期硬拒绝 + 无 GPU 单测可跑）；拆的判据 = 职责边界（字节计划与写入 vs 图视图编译/描述符装配））
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/math/compute_reflection_registry.cppm"  # Stage 6（债-242）：编译器查询面中性反射扩展注册表（内建基础 compute metadata/bindings 表为 fallback + 外部子系统启动期显式登记 spans，按「内建→注册序」查询；训练自持生成物经扩展 onRegister 登记，编译器不 import 训练模块。拆的判据 = 职责边界：查询面 vs 数据归属）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_compute.cppm"  # compute pass 档第一刀：compute 预检 + storage 三方匹配（:compute 接口分区；拆的判据 = 职责边界「compute 申报合法性」vs「布局链推导主循环」，触发点 = 加 storageImage 两档后 :impl 实测 462/500 贴线再 +55 破线；先例 = :usage/:decorate/:rtslot 三次同款）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_attachment_spec.cppm"  # 多 mip/多描述符能力单元（W-D1）：图属 RT 规格声明合法性（:attachment_spec 接口分区；拆的判据 = 职责边界「一张 RT 的规格自不自洽」vs「布局链推导主循环」，输入只有 RgAttachmentDesc、不碰游标；触发点 = :impl 实测 483/500 代码行，本刀再加一条校验链）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_precheck.cppm"  # S2c 边界布局开工前置：drawMesh/drawLight/blit 三档的 pass 申报合法性预检抽成 :precheck 接口分区。缝 = 职责边界：本分区只读 RgPassDesc、只产 Error，不碰游标/不产 barrier/不产 beginRendering 条目（那四件事 = :impl 的布局链推导主循环，失效形态不同轴：漏判 = 坏图放行到执行器 vs 主循环错 = 全图布局错）；与 :compute 同型（那枚是 compute 档预检）。触发点 = 本刀要往 :impl 加「外部消费者锚点解析 + 布局注入」约 +85 代码行，而 :impl 实测 478/500 贴线（tools/checks/main.py --only style 现算）。纯搬移：四个函数体与注释逐字搬，非注释行多重集差 = 唯一新增的 export 前缀
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_external.cppm"  # 图外声明（外部内存屏障 / 外部 buffer 屏障）的**解析层** :external（阶段 1 起因 FSR 纳图删掉图外图像消费者声明 import 传参）。缝 = 数据流方向：输入是图外声明 + 编译图 pass 列表，输出是锚点下标与 plan 落盘；只读、不写布局链。失效形态 = 声明解析错（编译期拒）vs 主循环错（运行期布局错）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_builtin.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features.cppm"  # S0 特性层地基：艺术意图/能力绑定/实现解析 + provenance（纯值 + 纯函数，零设备）；不改渲染行为
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_extensions.cppm"  # Stage 2（债-242）：图扩展注册表实现分区（显式 startup 注册/重复 id 响亮失败/固定注册序；不并入主接口以免抬高闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_catalog.cppm"  # 目录数据面（语义槽 / 实现组 / 实现清单 / base 名字）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_catalog_config.cppm"  # 配置 → 图意图 + 节点参数 schema（从 catalog 按职责拆出：本分区是唯一吃 RuntimeConfig/ShadowConfig 的部分；触发点 = P2 图形侧加 VFX 条目后 :catalog 实测 498/500 代码行，不压行数）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_catalog_names.cppm"  # 目录枚举→可读串名称映射（从 catalog 拆出，纯输出映射）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_impl.cppm"    # resolver / 编辑 / 归属（判定面）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_active.cppm"  # S3a 生效 id 的唯一口径（:active 实现分区，与 resolver/plan 两侧解耦；缝 = 只读两个值吐 id 串，失效形态不同轴）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_features_params.cppm"  # S1b 节点参数（:params 实现分区：schema 查找/默认值/setNodeParam 校验落值；缝 = 只改 RgGraphState.params，失效形态与解析/归属不同轴，触发点 = :impl 459/500 贴线）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_runtime_plan.cppm"  # S4.5：运行期资源预规划（reserved 附件 / 条目变体 / 变体 state 选择 / reserved provenance）；纯数据 + 纯函数，零设备
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_runtime_plan_impl.cppm"  # 同上（实现分区单元）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler.cppm"  # S1 特性契约：RgEditOp / RgFeaturePlan / adoptFeature / adoptIntentSlot
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_helpers.cppm"  # 共享原语（:helpers 接口分区，只被本模块两个实现分区分消费）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans.cppm"    # 简单特性的 plan 函数（:plans）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_rtgi.cppm"  # T1/T2（:plans_rtgi）：trace plan 的编排与拒绝面（形状住 :plans_rtgi_attach/_passes/_denoise）。缝 = 职责边界：本分区只做门读取、拒绝面与 op 编排，与 :plans 的「按契约直接写死某几枚特性形状」失效形态不同轴。T2（2026-12-09）删掉 diffPlans 桥与旧装饰器后只剩显式 plan
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_rtgi_attach.cppm"  # T1（:plans_rtgi_attach）：trace 附件申报的显式 op 版（旧 :decorate_rtgi_attach 已随 T2 删除）。缝 = 职责边界：本分区只发 appendAttachment（规格/顺序/history 档），一条 pass 都不发；失效形态 = checkSpec 项数对账 / VVL usage / 白分配 never-used 警告，与 pass 接线的「读前置拒 / 采错图」不同轴。与旧形状源逐字同表（旧文件已删，T2）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_rtgi_passes.cppm"  # T1（:plans_rtgi_passes）：trace 的 pass 接线显式 op 版（生产段 4 条、à-trous 3 条、upsample、消费者边、restir 7 条 commit、depth 借用 / AS 读边）。缝 = 职责边界：只回答「哪条 pass 插在哪、读谁写谁」，附件规格在 :plans_rtgi_attach；旧代码两处下标算术由「按发射序锚 light」取代
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"  # T1（:plans_rtgi_denoise）：自研去噪尾的显式 op 版（pack/temporal/unpack 描述、附件行表、5 条 commit、splitTailArm 单折点）。缝 = 职责边界（门）：本分区一切只在 rtgi.denoise_shape 开时被消费，门关一个函数都不调用；内部标识符已随 R 系列统一为 denoise（见 git:docs/denoiser_rename_plan.md）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_picking.cppm"  # S1b 诊断 picking（:plans_picking）：显式 ops，与旧 decoratePickingPass 逐字段等价。缝 = 生命周期阶段：S3c 后唯一在 main 原位 adopt 的特性（highlight 的 priorDepthWriter 依赖 picking 成为 depth 写者），失效形态与链上简单特性不同轴；触发点 = :plans 432/500 代码行贴线，按职责拆不压行数
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_highlight.cppm"  # T9a 诊断 highlight（:plans_highlight）：显式 insertPassBefore + 带申报原值的 patchStoreOp（T9c 起是唯一 plan，旧可逆配方已删）。缝 = 职责边界 + 失效形态：与 :plans_picking 同属诊断，但 picking 缺 depth 锚点，highlight 缺成片消费者/前驱 depth 写者、且是通用 ops 里唯一要保留原值（撤回还原）的 plan；塞进同一分区会让「诊断」那一档混住两条数据流
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_meshlet.cppm"  # S4b-3b（:plans_meshlet）：图首 buffer-only bodyOwned compute pass 的两张 buffer 附件 + 前插 op。缝 = 生命周期阶段 + 失效形态：图形 pass 错 = 合成顺序/布局错，本计划错 = 剔除 dispatch 不在一切消费者之前 / buffer 名与注册表分家；且 items 是启动期 off-graph 产物，producer-only 标记与 IZB 同形，理由写在文件头
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_water.cppm"  # 水面 v0（:plans_water）：append water_out + tonemap 前插 compute pass + redirect。缝 = 职责边界：v0 的 scene_hdr/互斥前提只属于水面试点，不混进通用链；失效形态 = 读错图/静默旁路后处理链
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_izb.cppm"  # 下一批收口第 2 刀：IZB 的 plan（:plans_izb）：三枚模块自有 buffer 附件 + light 前 create（compute）与 mask（graphics）+ light 读 mask 边。缝 = 唯一跨两档节点体且资源全归模块的 plan；触发点 = :plans 538/500 代码行 + 静态表认知复杂度 16>15
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_point_shadows.cppm"  # 下一批收口第 3 刀：点光阴影四档的 plan（:plans_point_shadows）：共用 point_shadow 全屏 pass；evssm/hybrid 另加 face 深度图集（graphics）+ 矩链（compute）两枚模块自有图节点与 point_shadow 读矩图边。缝 = 职责边界（四档共用体 + 点光 EVSSM 专属扩展），与通用链或方向光阴影不同轴；触发点 = :plans 473/500 代码行
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_bloom.cppm"  # HDR bloom（:plans_bloom）：append 四张附件 + tonemap 前按序插四段 compute（prefilter→blur_h→blur_v→apply）+ redirect。缝 = 职责边界：四段互相引用的次序正确性只属于 bloom 链，不混进通用 plan；失效形态 = 辉光错位/读未来图
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_transmission.cppm"  # P2b 标准透射（:plans_transmission）：append transmission_color + 透明段前插 transmission_copy compute pass + 透明段追加 sampleRead。缝 = 职责边界：透射的锚点前提（透明段唯一、scene_hdr、deferred light）只属于透射特性；失效形态 = 读没人写过的图（黑玻璃）/读到正在写的图（反馈回路）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_material_debug.cppm"  # A3d-1 材质标定 debug 视图（:plans_material_debug）：append material_debug + deferred light 前插独立 compute pass。缝 = 职责边界：门控 debug 附件/锚点前提只属于该诊断特性，与生产链特性失效形态不同轴
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_upscale.cppm"  # 阶段 1 可替换上采样节点（:plans_upscale）：append upscale_out（extentBase=swapchain）+ tonemap 前插 bodyOwned compute upscale（读链头色/velocity/depth）+ redirect tonemap。缝 = 职责边界：上采样角色独有的「链头色 + depth/velocity 前置 + 上屏 extent 输出」契约不混进通用后处理链；换实现只换节点体与能力位
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_upscale_own.cppm"  # 阶段 3 小步 C 自家上采样（:plans_upscale_own）：按 upscale_tables 表落 22 附件 + upscale_out、8 条 bodyOwned compute pass（vendor 调度序）+ redirect tonemap。缝 = 职责边界：与阶段 1 黑盒 plan 并存但互斥，独立分区让阶段 1 行为逐字不变、下一小步节点体只改这里
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_hi_z.cppm"  # 批 1C 共享 Hi-Z 深度金字塔（:plans_hi_z）：attachment 规格来自共享工厂 hiZAttachmentDesc（多 mip offscreen + per-mip storage / 全 mip sampled 描述符链）。缝 = 职责边界：按主深度写者（写 depth 的第一个 pass）定位 + 补 storeOp + 紧后插 bodyOwned compute pass，锚点判据只属于 Hi-Z；触发点 = 批 1C 往 :plans 加 planHiZ 后 476/500 代码行贴线，按职责拆到有余量
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_gtao.cppm"  # 批 2A GTAO（:plans_gtao）：append gtao_raw 半分辨率 storage 附件 + 在 state=ao 的 pass 前插 gtao_trace compute + 把它换成 gtao_upsample 并追加 gtao_raw/gbuffer_normal 读边。缝 = 职责边界：锚点/前提只属于「AO 单生产者槽的屏幕空间实现」（依赖 hi_z 与 gbuffer_normal），与通用链不同轴；与 :plans_hi_z 同一条先例
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_ssgi.cppm"  # 批 3A SSGI（:plans_ssgi）：append ssgi_raw 半分辨率 storage 附件 + 在 deferred light 紧后插 ssgi_trace compute 与 ssgi_apply 全屏 pass（预乘加色合入 scene_hdr）。缝 = 职责边界：锚点/前提只属于「GI 单生产者槽的屏幕空间 SSGI 实现」（锚在 light、依赖 hi_z 与 G-buffer 契约），与通用链不同轴；与 :plans_gtao 同一条先例
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_plans_di.cppm"  # 阶段 1 批 1B-1 光栅直接光 Tiled 剔除（:plans_di）：append di_tile_lights buffer 附件 + deferred light 之前插 di_tile_cull compute + 给 light/transparent 追加 storageRead 边。缝 = 职责边界：锚点/前提只属于「di.raster 直接光路线的 Tiled 剔除」（锚在 deferred light、依赖共享 hi_z），与 :plans_ssgi 同一条先例
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_feature_compiler_impl.cppm"     # 唯一写者 + 生效判定 + 申报对账（:impl）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_slot_compat.cppm"  # S4b-3b：两段图编译的图像附件名→slot 跨图对账（纯函数，零设备依赖）；缝 = 「编译一张图」vs「核对两张图的 slot 不变」，须被无设备单测直接吃
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan.cppm"      # S1 spike：Lua 显式 typed builder → RgFeaturePlan 的宿主接口（pimpl 把 Lua 类型挡在接口外；判据 = 与手写 C++ plan 落图摘要逐位相同）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_builder.cppm"  # W2b-2：Lua 图 plan 的对象模型（GraphPlan / PassBuilder；Borrowed 句柄 + 链式 setter + 类型化枚举）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_builder_attachment.cppm"  # 阶段 3A：lua_graph_plan_builder 的实现分区 :attachment——AttachmentBuilder 的类型化属性方法体（RgAttachmentDesc setter + 多 mip storage 描述符链）。拆的判据 = 职责边界：附件规格/描述符链漂 vs 图编辑会话 op 排队/查询视角错，不同轴；触发点 = 3A 给附件 builder 补 extent/extent_base/mip_levels/storage_mip_chain 后主接口越过 500 代码行护栏，按职责拆分（不压行数、不登记新基线；类声明留主接口、闭包不涨）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_builder_pass.cppm"  # 阶段 3 P1：lua_graph_plan_builder 的实现分区 :pass——PassBuilder 的类型化 setter 方法体（state/draw/边/clear/viewport/compute 档字段 + P2 句柄版连边/句柄 setter）。拆的判据 = 职责边界：一条 pass 声明怎么填 vs GraphPlan 会话 op 排队/查询视角错；触发点 = P1 补 clear_color/clear_depth 后主接口越过 500 代码行护栏，按职责拆分（不压行数、不登记新基线；类声明留主接口、闭包不涨）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_builder_session.cppm"  # 阶段 3 P2：lua_graph_plan_builder 的实现分区 :session——GraphPlan 的 op 排队/计划视角查询/finish + 会话句柄表（ImageId/BufferId/PassId）。拆的判据 = 职责边界：plan 会话（吃 applyFeaturePlan 的计划视角）vs 目录材料化（吃 math_view_catalog）；同时让主接口去掉 :compiler import 的闭包占用，给 math_view（ExtentSpec/ViewSpecId）留名额仍贴基线 43；类声明留主接口、闭包不涨
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_builder_materialize.cppm"  # 阶段 3 P2：lua_graph_plan_builder 的实现分区 :materialize——materialize_image/adjoint_image/buffer（math_view_catalog 单源落图）+ add_image/add_depth/add_buffer（ExtentSpec + ImageFormat/DepthFormat）。拆的判据 = 职责边界：强类型规格→RgAttachmentDesc 的落图口是本模块唯一 import math_view_catalog 处，主接口/:session 不拖目录闭包
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_builder_recipe.cppm"  # 阶段 3 P3：lua_graph_plan_builder 的实现分区 :recipe——GraphPlan::materialize_recipe_adjoint（math_recipe_catalog 单源 → 既有 builder 原语产伴随 pass op）+ graphPlanRecipeIds。拆的判据 = 职责边界：pass 级 recipe→伴随 pass 的 op 排队 vs 附件规格落图（:materialize）；同时把 math_recipe/math_recipe_catalog 关在实现分区，主接口 import 闭包不涨
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_vocabulary.gen.cppm"  # 生成物（tools/lua_graph_api.py）：rg.name 常量 + 格式词表；单一来源 = render_graph_contracts / pass_vocabulary / render_graph_formats
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_bindings.gen.cppm"  # 生成物（lua_cpp apigen）：Borrowable/Method 注册；来源 = tools/lua_graph_plan_api.hpp（手写 Method 行 = 0）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_graph_plan_impl.cppm" # 同上（实现分区单元：宿主 State + FFI 类型/方法注册 + rg 枚举 prelude）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/lua_plan/lua_plan_provider.cppm"   # W2b：LuaGraphPlanHost → 编译器 RgPlanProvider 的适配层（只这层同时 import 两边；main 用 shared_ptr 放进装配 context，随 seed 保活）
)

set(KDX_SCENE_MODULE_SOURCES
    # ── 场景数据 / 渲染图 / 环境 / 纹理 / 模型 / draw list ──
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/scene_data.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/scene_data_water.cppm"  # 水面 v0 参数区布局常量（基址/字节数/契约 sizeof）。为什么独立：scene_data.cppm 加水面区后顶破 500 代码行护栏；这三条事实自包含、不碰 SceneDataService 私有成员，拆出去后主文件只留「基址 = 关节调色板尾按 256 对齐」的连接断言
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/scene_data_material.cppm"  # P2a：per-object 材质扩展表（ObjectMaterialExt）布局常量（基址 1003264 / 容量 4096+1 哨兵 / stride = sizeof(ObjectMaterialExt)（W-A3a 起 96）/ 区字节数 / 哨兵偏移）。为什么独立：与 water 同一条先例与同一种拆法——scene_data.cppm 实测恰 500 代码行护栏，本区事实自包含；主文件只留「基址 = 水面区尾按 256 对齐」的派生断言与总字节数
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/scene_data_transmission.cppm"  # P2b：透射参数区（TransmissionParamsBlock::viewport，stride 16）布局常量（基址 = 材质扩展表尾按 256 对齐 / 字节数 / 契约 sizeof）。与 water/material 同一种拆法：本区事实自包含，主文件只留派生断言与总字节数
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/scene_data_point_shadow.cppm"  # I2 Phase 1b：点光阴影策略区（PointShadowPolicyBlock，binding 73）布局常量（基址 = 透射参数区尾按 256 对齐 / 字节数 / 契约 sizeof）。与 transmission 同一种拆法：本区事实自包含、不碰 SceneDataService 私有成员；主文件只留派生断言与总字节数（scene_data.cppm 实测 469/500 代码行，加本区常量会贴线）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/scene_data_writes.cppm"  # P2a：scene data staging 的写端接缝（writeSceneSentinels / 簇区间表 / 通用表写端 / 蒙皮表 / 关节调色板 / 材质扩展表）。拆的判据 = 职责边界：主模块答「布局是什么 + 载体怎么建」，本模块答「每帧怎么把字节写进 staging」；失效形态不同轴（写端错 = 越界踩哨兵 / 门关残值 / 静默截断，无 VVL，正是 tests/test_scene_sentinel、test_meshlet_ranges 直接打的那批函数）。触发点 = P2a 要给主文件加材质扩展表而它恰 500 行；纯搬移（函数体与断言逐字未改）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/vfx_graph_contracts.cppm"  # VFX 图侧 buffer 附件的容量/字节数/注册（P2 图形侧）：字节数 = 生成契约 vfx_particles_types_generated 的 sizeof × 容量常量（不手抄字节数），registerVfxGraphResources 是唯一登记口径（main_graph 与测试共用）。缝 = 职责边界：render_graph:contracts 只装纯名字/格式常量（只 import kdxstd），本模块要吃生成类型与图侧 buffer 注册表，失效形态（名字漂 vs 容量/字节漂）不同轴
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/dynamic_render_graph.cppm"  # B2-4③′：脏驱动的图派生件（D5 第一刀，纯逻辑可 just test）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/dynamic_render_graph_impl.cppm"

    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_rt_slots.cppm"  # 阶段 4c：运行期 RT 槽模块主接口（原 render_graph:rtslot 拆成独立模块 render_graph_rt_slots，留 kdxscene——要 Swapchain/RenderTargetCache 运行期对象，编译器目标不该看见；32 条 ensure*Slot(s) 声明）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_rtslot.cppm"  # 阶段 4c：render_graph_rt_slots 实现分区 :sampled（单 sampled 槽 / Swapchain extent 的全屏 RT 族 + 私有 ensureSampleSlot 骨架）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_rtslot_storage.cppm"  # 阶段 4c：render_graph_rt_slots 实现分区 :storage（sampled+storage 双槽族与 history target + 私有 ensureRtgiStorageTarget/ensureRtgiMomentSlot 骨架；与 :sampled 的缝 = 输入输出类型/槽形态，拆出同时解 32 声明并入后 >500 代码行护栏）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_config.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_config_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_assembly.cppm"  # S5a 第一刀：启动期图组装的可复用纯函数入口（base + 意图 + 能力 → 编译图 + 随图报告）。缝 = 生命周期阶段：只吃值快照、不碰 registry/设备/窗口；main:graph 变薄包装，S5 service trial 直接吃 RgRefusal
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_assembly_impl.cppm"  # 同上（实现分区单元；纯搬移 + 失败折成结构化拒绝）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_assembly_base.cppm"  # stage 3 P1：装配层分区 :base——每次 assembleGraph 从空图求值 base plan（选路 = state.preset + backprop；shadow 参数从 C++ 单一来源注入）。缝 = 职责边界 + 生命周期阶段：本分区只做「base 图一次求值」，装配编排/特性编译/变体/编译留 :impl；触发 = base 求值迁入后 :impl 逼近 500 代码行；同 :buffers 先例（声明在主接口、:impl 直接调用，assembly_impl 闭包不涨）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_assembly_buffers.cppm"  # 阶段 3B-1 装配层图外 buffer 屏障派生分区 `:buffers`（DI 灯 copy→read + 上采样参数 hostWrite→computeRead）。缝 = 输入输出类型 + 生命周期阶段：吃 (RgGraphDesc, activeFeatures) 吐 (RgExternalBufferBarrier | RgRefusal)，不改图/不碰设备；触发 = 加参数缓冲屏障后 :impl 去注释 520>500 红线，按职责拆出不压行数（同族两种外部写者共住，掩码唯一来源 = offgraph_sync::syncUsageMasks）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_editor_service.cppm"  # S5a 第二刀：图编辑服务只读面 + 线程安全队列 + trial 的值类型/接口。缝 = 单写者安全点消费：submit/poll 跨线程，drain 只在渲染线程/测试跑，committed 状态与基线不被 trial 改
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_editor_service_diff.cppm"  # S5b-3 从 :impl 按职责拆出（:diff 实现分区）：图摘要 + 按序 diff 的纯值计算。缝 = 输入输出类型：只吃 (desc, hash 字符串)、只吐 diff/hash，没有队列/ticket/committed；失效形态 = 回包自相矛盾，与 :impl 的「换错版本/丢 ticket」不同轴。触发点 = :impl 实测 492/500 代码行，新增读命令与整份状态提交只属于生命周期侧，按缝拆不压行数
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_editor_service_impl.cppm"  # 同上（实现分区单元；队列/单写者事务/快照/停机收口，零设备零 RPC）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_editor_service_params.cppm"  # S5 最后一刀（:params 实现分区）：参数效果门 + 实现门 + hot 全量赋值收集。缝 = 输入输出类型（catalog/state/resolution/edit → refusal 或 assignments），失效形态与 :impl 的事务时序不同轴；触发点 = :impl 377 代码行，参数面三块逻辑塞进去会贴 500 红线
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/render_graph_editor_validation.cppm"  # S5b-4 从 :impl 按职责拆出：整份状态语义闸门 + 常驻缺口裁决的纯值面。缝 = 输入输出类型（state/catalog/report/residency → 一枚 refusal），失效形态 = 归因错而不是换错版本；触发点 = :impl 加完 baseRevision 执行时裁决实测 485/500 代码行，贴线放新逻辑就是把结构问题藏起来
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/gate_lint.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/render_graph/gate_lint_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/environment.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/env_prefilter.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/env_prefilter_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/texture_upload.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/texture_upload_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/texture_upload_cubemap.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/texture_pool.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/env_cube_reload.cppm"  # P6 运行期环境 HDR 实时重载 + 环境 CPU 重投影共享实现（自 texture_pool 按 500 行红线拆出；启动/重载吃同一份 reprojectEnvFacesRgba16F）

    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/model_importer.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/model_importer_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/assets/model_importer_blas.cppm"  # 索引化 BLAS 源上传分区 model_importer:blas（position-only + uint32 索引的共享 BDA 分块、源几何 hash、AssetTable 写回；从 :impl 按职责拆出，:impl 实测 572/500 代码行 + 认知复杂度 26；公开面零增长）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/physics/physics_kernels.cppm"    # 物理 F/G/R 三个批量 kernel（阶段 2b 拆环：从 physics_scene.cppm/:impl 下沉为叶子模块，打断 physics_scene ↔ physics_script 环；C++ 输入与 Lua FFI 共用）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/physics/physics_scene.cppm"       # ECS ↔ 刚体世界胶水（启动注册 + F/G/R 输入 + 每帧步进/位姿回写）。需 entt/registry + camera，但不需 VkDevice ⟹ kdxscene（同 render_list 的「要场景上下文、不要设备」先例）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/physics/physics_scene_impl.cppm"  # 同上（实现分区单元）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/physics/physics_script.cppm"      # 刚体物理的脚本 system：lua_cpp embed::State 装载 Lua，on_start/on_frame 经 FFI 调批量 kernel（脚本只编排，不逐实体跨界）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/physics/physics_script_impl.cppm" # 同上（实现分区单元；Lua 类型只在本分区，接口侧零 lua.embed）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list_point_shadow.cppm"  # I2 Phase 3a：点光 EVSSM 的 CPU 帧数据 + draw 发射（选灯/面矩阵/逐 face draw 段）。拆的判据 = 职责边界：只做纯选择与纯发射（无 ECS 遍历、无设备），与 :impl 的实体遍历/级联几何失效形态不同轴；判据 = tests/test_point_shadow_evssm_data.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/velocity_oracle.cppm"  # D 批：诊断用闭式 oracle 读数采集（从 renderListSystem 拆出；纯值/span，零设备，缝 = "draw list 装配" vs "阳性锚闭式参照"）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list_mdi.cppm"    # ★M-1b（§19.2 D4）：真 MDI 阴影段采集机械室（partition render_list:mdi）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list_scene_tail.cppm"  # 2026-11-07 拆区：scene data 尾区填充七枚（fillFsr*/fillTaa*/fillSsr*/fillWet*/fillRtgi*/fillTuningTail）的实现分区 render_list:scene_tail。拆的判据 = 数据流方向：「每帧 ctx/配置调参 → SceneFrameData 尾区字节」这条边（失效 = 某后处理 pass 拿错参数），与 :impl 的 draw 采集/级联几何（失效 = 画错对象、候选序对账 MISMATCH）不同轴；七枚不依赖 :impl 任何私有助手 ⟹ 无需第三个共享分区，:impl 单向 import :scene_tail 无环。触发点 = :impl 实测 469/500 代码行贴线。纯搬移（搬移块 201 行逐字节相同，唯一新增是三行指针注释 = 0 代码行；出厂截图锚逐位不变）；实现分区不 export ⟹ 公开面零增长。先例 = render_list:mdi
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list_shadow_data.cppm"  # 2026-12-22 债-157：阴影参数区填充四枚（fillShadowData / shadowDepthBiasNdc / shadowTexelSize / logShadowGeometry）的实现分区 render_list:shadow_data。拆的判据 = 数据流方向：「本帧级联几何（ShadowVolume[] + near/far）+ 阴影形态配置 → SceneFrameData 阴影参数区字节」这条边（失效 = 影子偏置错 / 级间偏置错级 / 图集叠错块 / 软影调参串档，draw 数一条不少），与 :impl 的 draw 采集/级联几何（失效 = 画错对象、候选序对账 MISMATCH）不同轴；本分区不遍历 entity、不产 draw、不建体。触发点 = 债-157 给 shadowDepthBiasNdc 加逐级之后 :impl 实测 508/500 越线，按职责拆不压行数。纯搬移（搬移块 165 行逐字节相同、sha256 前缀 20a005274352a518，86 代码行）；:impl 单向 import 本分区，无环，公开面零增长（四枚的 export 声明在主接口）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/render_list_object_tables.cppm"  # P2a：per-object 表条目族（fillObjectDraw / 蒙皮条目 / 材质扩展 fillObjectMaterialExt / 各表镜像 mirrorObjectTables）的实现分区 render_list:object_tables。拆的判据 = 职责边界：本分区只回答「每个 objectSlot 的表条目装什么」（资产/state → 表值与 span），不做实体遍历/剔除/draw 段装配；失效形态不同轴（本分区错 = 某对象读到别的材质/扩展参数，draw 数一条不少 vs :impl 错 = 画错对象/影子丢失/候选序 MISMATCH）。触发点 = P2a 给 :impl 加材质扩展填充时实测 495/500（现算），按职责拆不压行数。纯搬移 + 一枚新函数；:impl 单向 import 本分区，无环，公开面零增长（fillObjectMaterialExt 的 export 声明在主接口）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/frame_draw_list.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/rtgi_tlas_instances.cppm"  # RTGI 逐帧 refit：「场景里有哪些 TLAS 实例」的唯一那份遍历（启动期 buildSceneTlas 与逐帧填 draw list 共用）。单独成模块的判据 = 职责而不是余量：render_list 生产**光栅**那份（view<Transform,MeshRef,MaterialRef,CullSphere> + 两条守卫，画得出来才进表），本模块生产**射线**那份（view<MeshRef,Transform>，射线打得到 ≠ 画得出来）——两条视图刻意不同，放进同一个模块下一个人就会顺手共用其中一条，而那正是"光栅画着而射线打不到"这类静默分叉的入口（两份实现互验一致性 = 对账判据退化成同义反复）。零设备调用 ⟹ kdxscene（层位跟输入走：MeshRef/Transform 住 scene_context）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/meshlet_cull_service.cppm"   # ★1-a2-i：逐簇剔除的 GPU 侧载体（要 VkDevice + scene data → kdxscene）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/meshlet_cull_service_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/meshlet_shadow_args.cppm"    # ★M-1a（§19.5）：真 MDI 阴影段行表的 GPU 载体（ring×2 + 一 heap 槽，要 VkDevice → kdxscene；零消费者）
    "${CMAKE_CURRENT_SOURCE_DIR}/scene/scene_runtime/meshlet_shadow_args_impl.cppm"
)

set(KDX_FRAME_MODULE_SOURCES
    # ── 帧生命周期 / 捕获 / 拾取 / 剔除 / 帧循环 ECS / 调试面 / 面板页 ──
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/frame_session.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/frame_session_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/frame_capture.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/frame_capture_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/picking.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/picking_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/cull_driver.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/cull_driver_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/gpu_cull.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/gpu_cull_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/gpu_canary.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/gpu_canary_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/present_timing.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/services/present_timing_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vk_indirect_commands.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vk_indirect_commands_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_scene_staging.cppm"  # 骨骼动画 B1a：scene data staging 写入分区（:scene_staging，169 行非注释代码纯搬移自 :impl）。拆的判据 = 数据流与失效形态分家——本分区只把每帧 FrameDrawList.sceneData 变成 staging 字节（错位/越界/布局漂移，可用 scene_data/frame_draw_list 的无设备写端接缝单测），:impl 其余部分负责帧/pass 编舞与设备对象生命周期（命令流顺序/早析构）；触发点 = :impl 489/500 贴线 + B1a 又要在 staging 追加两张表。先例 = vkrenderer:draws 从 :passrec 拆出
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_passrec.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_draws.cppm"  # compute pass 档第一刀：图内 draw 执行原语分区（:draws，纯搬移自 :passrec；拆的判据 = 「帧/pass 循环编舞」vs「一条 pass 的 draw 怎么变成 vk 命令」的失效形态分家，触发点 = :passrec 497/500 贴线；先例 = render_list:mdi）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shadow_blackbox.cppm"     # 债-140 A1 黑匣子的引擎侧接线（填帧记录；独立成模块是为了不把宿主顶过 500 行/复杂度红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shadow_blackbox_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/point_evssm_shadow.cppm"  # I2 Phase 3b：点光 EVSSM 的数据层（深度图集 → 透视线性距离矩 mip 链）。住 kdxframe 而不是 kdxgfx（与 EvssmShadow 不同）的判据 = 依赖方向：它要 ShaderRegistry / StateKit / FrameDrawList 才能录制 face draw 与矩 dispatch，而 kdxgfx 不许 import kdxframe；失效形态 = 矩图错（半影偏亮/偏暗、面接缝），与方向光 EVSSM 的资源层不同轴
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/point_evssm_shadow_impl.cppm"  # 同上：规格申报 / 一次性布局转移 / 每帧命令流
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_offgraph.cppm"  # 批 14.3：图外 compute 编舞（IZB/FSR；EVSSM 矩链已纳图）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/graph_rt_spec.cppm"  # W-D1：图属 RT 附件 → RT 缓存规格的唯一转换点（默认档 = 老四参规格；多 mip/usage/描述符；采样预发槽；显式描述符链要求预建条目的判据）。住 kdxframe 的判据 = 两个消费方（执行器 ensureOffscreenAttachments 与启动期 EVSSM ensure）都在 kdxframe，纯函数零设备
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_point_evssm.cppm"  # vk_renderer 的点光阴影分区 :point_evssm（I2 Phase 3b 自 :offgraph 拆出）。缝 = 职责边界：:offgraph 是 IZB/方向光 EVSSM/FSR 的图外编舞，本分区是点光那一类（矩链懒构造 + point_shadow 前录制 + 可见度 SSBO 同步），共享同一条档位门与同一套 PointEvssmShadow 资源；失效形态「点光影子错」与其余三类不同轴。拆的直接触发 = :offgraph 519/500 代码行
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/vkrenderer_offgraph_declare.cppm"  # 同上模块的**接口分区** :offgraph_declare（TLAS 逐帧 refit 那一刀拆出）。拆的判据 = 职责边界而不是文件余量：:offgraph = 各**图外客户**的录制编舞（失效 = 画面错），本分区 = 申报面 + 门位规则 + 帧末两条对账这套**护栏机制**在 Renderer 侧的胶水（失效 = 判据静默不响而画面全对）——两类东西对账方式与修复位置都不同，"加一个图外客户"要同时改两件事时最容易漏掉后者。机制侧本仓早已是独立模块（offgraph_contract / offgraph_sync），本分区是同一条缝在 Renderer 内的延伸；先例 = rt_assembly:core（接口分区供兄弟分区 import 自由函数，匿名 namespace 改挂 module 链接那一步同理）。触发点 = :offgraph 493/500 贴线 + 本刀要往两处表各加一项
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_exec.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_exec_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_claim.cppm"  # 请求认领阶段（查表 + 方法核对 + 形状闸）自 debug_rpc_exec_impl 拆出：它是纯分类前半段（无运行期状态），与分发/跨帧编排不同职责；拆前分发宿主被 /readback 一条路由顶过 500 行红线
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_sim.cppm"  # T1b-2b：GET /sim/schedule 的只读投影（把 registry ctx 里 SimSchedule 的快照翻成 JSON；零设备零 I/O）。拆的判据 = 职责边界与输入输出类型：分发宿主负责协议装配/跨帧会话编排（409/500 代码行，再加端点贴 500 行护栏），本模块只回答「这一枚调度环怎么投影」，与相机/readback 等兄弟端点同先例；不碰 /state /shot /readback 既有字段。消费方 = T3 录制数据源
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_readback.cppm"  # /readback 会话 + 跨帧两步（拆的判据 = 生命周期只在收单→帧边界，且四种职责挤进分发宿主会顶破 500 行红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_gt_direct.cppm"  # /gt-direct 会话 + 帧边界执行（读上一次 /readback 缓存 → 渲染线程跑 RtGtPixel；HTTP 线程不碰 Vulkan）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_capabilities.cppm"  # 能力观测批 1：/state.capabilities 纯函数（编译图 + rtBuilt → JSON，零设备可测）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_decorate.cppm"  # 能力观测批 4：/decorate 探针纯逻辑（refusedAt 词表 + 分类 + 快照差异，零设备可测）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_graph.cppm"  # /graph 三个只读面的输出方向 JSON 投影 + 写操作结果正文（零 registry / 零设备可单测）。S5b-4 起输入 codec 与状态码策略按数据流方向拆到下面两模块；拆的判据 = 只读面投影 / JSON→值 / 结果→状态码 三种失效形态不同轴
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_graph_codec.cppm"  # S5b-4 REST 写请求输入 codec（嵌套 state/intent/orthogonal/param/override 的未知键、类型、必填 → 400）。缝 = 数据流方向：只吃已解析 JSON + 顶层字段名常量，只吐服务值类型或 400；不认 HTTP/service/ticket
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/debug_rpc_graph_rest.cppm"  # S5b-4 REST 写面编排（收单 → 排队 → 跨帧句柄表 → 200/409/422/429/503）+ /graph 七路由分发。缝 = 生命周期阶段与职责：只回答「哪条队列命令」「结果翻成哪个状态」「这条路由怎么接」，解析/投影分别归 codec 与 debug_rpc_graph；HTTP 帧边界接线留 exec_impl。分发搬来触发点 = exec_impl 483/500 贴线
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/capture_sink.cppm"  # RPC 截图落盘出口（/shot、/shotburst、/readback 的写盘那一半）；2026-11-06 改名——旧名把「谁触发截图」写进「谁落盘」，而配置驱动的一次性自截模式已删，触发方不复存在
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/capture_sink_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/capture_sink_pixel.cppm"  # 2026-11-15（P0 debug 读回）：`capture_sink:pixel` = 「回读字节 → RGBA8 的映射档」接口分区（主接口不 re-export ⟹ 公开面零增长，形态逐字照 `rtgi_realtime:detail`）。缝 = 职责边界：本分区只回答「这枚附件的原字节画成 8-bit 该是什么样」（输入输出全在内存里，不认磁盘/路径/manifest），`:capture` 只回答「产物写到哪、写成什么文件」（建目录/文件名/容器编码/PNG 写盘/manifest 拼装）；改动原因也不同轴（图里多一种 RT 格式或多一枚数据语义 → 动这里；产物形态变 → 动那里）。分区内**两档映射故意不合并**：交付外观档 `toRgba8` 是 `imgqa readback` J2 工具侧独立投影的对拍对象，数据观察档 `toRgba8Viz` 按写死的 log2 尺度铺浮点辐亮度并把裁顶底/NaN 计数交回 manifest（同一把尺子才能三臂并排看）。触发点 = `:capture` 实测 446/500 代码行（加数据观察档之前 331）。交付外观档那批函数体**纯搬移**（逐字未动）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shader_registry.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shader_registry_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shader_registry_fullscreen.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shader_registry_shadow.cppm"  # ★18-B1 / ★M-1b：阴影簇条目 + 真 MDI 变体条目（partition :shadow）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/compute_registry.cppm"  # compute pass 档第一刀：compute 条注册表（名字→节点体）。**不并进 shader_registry** 的判据 = 条目类型不同轴（那边是图形 RenderPipeline 全套 dynamic-rendering 语义），文件头有完整裁决记录；本模块零设备调用，判据 = tests/test_compute_pass.cppm 的 fake body
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/graphics_registry.cppm"  # 下一批收口第 2 刀：graphics 条注册表（名字→完整图形录制节点体）。与 compute_registry 分成两表的判据 = 条目类型不同轴（dispatch vs begin/endRendering + 动态状态），合成一张只会让执行器两分支都要先按 kind 过滤；本模块零设备调用，判据 = 无设备单测的 fake body
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/water_pass.cppm"  # 水面 compute 节点体（门 water.enabled）：绑 water.comp.spv + 色输入/depth/water_out + scene data 子区（header/SSR/water）+ 灯数组 + env cubemap/sky sampler，填 WaterPush 发 dispatch。资源全借自 RT 缓存/Resources/SceneDataService/Environment，零自有 GPU 资源；门关 = 构造首行早退
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/vfx_sim_body.cppm"  # VFX 粒子模拟 compute 节点体（门 vfx.enabled，bodyOwned）：上传三表 + spawn/simulate 两段 dispatch + 四条图外同步边（上传→sim / 粒子跨帧写前 / spawn→simulate / sim→draw）。组数按活动实例区间算，CPU 不数活粒子
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/vfx_draw_body.cppm"  # VFX 粒子绘制 graphics 节点体（门 vfx.enabled）：task+mesh+frag 管线（设备规格核对），图属 vfx_out 颜色附件 beginRendering + 动态状态 + 逐活动批直派 drawMeshTasksEXT（按 kVfxMaxTaskGroupsPerDraw 拆）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/bloom_pass.cppm"  # HDR bloom 链的四段 compute 节点体（门 bloom.enabled）：按 BloomStage 绑各自 shader 与描述符（prefilter 另绑 sceneHeader 读曝光），填生成的 Bloom*Push 发 dispatch。四张 RT 双槽由装配层一次 ensure，本类只借；门关 = 构造首行早退
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/transmission_pass.cppm"  # P2b 标准透射的背景色副本 compute 节点体（只在 material.transmission 装饰落图时构造）：绑 transmission_copy.comp.spv + scene_hdr 采样槽 + transmission_color storage 槽，填 TransmissionCopyPush{width,height} 发 dispatch。资源全借自 RT 缓存/SceneDataService；没透射场景完全不构造 ⟹ 不插 pass/不领 RT/不建 shader object
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/material_debug_pass.cppm"  # A3d-1 材质标定 debug 视图 compute 节点体（只在 diagnostics.material_debug != off 落图时构造）：绑 material_debug.comp.spv + G-buffer/depth + material_debug storage + binding 54，填 MaterialDebugPush 发 dispatch。门关 = 构造首行早退（不领 RT/不建 shader object）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/meshlet_cull_body.cppm"  # S4b-3b：`meshlet_cull` 的 bodyOwned 节点体（图首 compute pass 的 dispatch/组数/buffer barrier 归它）。缝 = dispatch 所有权那一半：图只管位置/附件/图像 barrier，服务管 buffer barrier；非拥有引用 + 当帧 FrameDrawList 指针，生命周期契约写在文件头
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/evssm_moments_body.cppm"  # 下一批收口第 1 刀：`evssm_moments` 的 bodyOwned 节点体（方向光 EVSSM 矩链）。缝 = dispatch/同步所有权那一半：图管 pass 位置、图属多 mip 矩图附件与逻辑依赖（shadow_map 入、矩图出、light 读），本节点体持有 EvssmShadow 并录级间 barrier 链；跨 pass 布局由图的布局链统一产出
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/fsr_body.cppm"  # 阶段 1：可替换上采样节点（`aa.fsr`）的 bodyOwned compute 节点体。缝 = dispatch/黑盒实现所有权那一半：图管 pass 位置 / upscale_out 附件 / 输入三图与输出布局链，本节点体持有 vendor FsrUpscaler、录 dispatch 并紧接重绑 descriptor heap；resize 重建走 preFrame
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own.cppm"  # 阶段 3 自家上采样（默认 `aa.fsr` 实现）节点体登记入口：终图含 upscale_prepare_inputs 时登记 8 条 ComputePassBody（共享 runtime）。缝 = dispatch/状态机/录制所有权（图管 23 附件规格与布局链）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own_core.cppm"  # 同上（分区接口 :core）：UpscaleOwnRuntime 槽表/状态字段 + 8 pass 节点体适配器（主接口不 re-export）。拆的判据 = 职责边界：:setup 构造期装配 vs :record 逐帧录制，共享类型必须有跨分区落点
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own_setup.cppm"  # 同上（实现分区 :setup）：23 附件 ensure + 槽表/缺槽对账 + 1×1 缺省资源一次性清零；构造期失效形态
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own_bindings.cppm"  # 同上（实现分区 :bindings）：逻辑绑定→heap 槽解析（吃生成物接口表 + 资源表，吐 (名,槽) 纯值列表）；拆的判据 = import 闭包预算 + 输入输出类型（槽解析 vs shader 烘焙）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own_shaders.cppm"  # 同上（实现分区 :shaders）：16 个 ping-pong shader object 烘焙（makeMappedCompute；:bindings 列表 → HeapSlot）；:shaders 不再拉生成物/资源表闭包，降到预算内
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own_record.cppm"  # 同上（实现分区 :record）：逐帧状态机推进（与 vendor 同源标量/reset/相位）+ 清命令（kdxbase upscale_actions 决策、GENERAL 布局 + General→General 自屏障）+ 8 pass push/dispatch 与节点体登记
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/upscale_own_optimizer.cppm"  # 同上（实现分区 :optimizer）：阶段 3B-2b-4 dev-only host 优化器帧边界编排（waitIdle → invalidate training_dparams 映射 → 读 36B 梯度 + 当前参数缓冲 → 语义梯度 → upscale_optimizer 步进 → 原子写候选参数文件）；拆的判据 = 职责边界（host 读回/落盘链路 vs :record 的逐帧常量/清值/dispatch），纯数学步进住 kdxbase upscale_optimizer，缓冲写入复用 syncTrainableParams 单源
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/hi_z_body.cppm"  # 批 1D：`hi_z` 的 bodyOwned 节点体（共享 Hi-Z 深度金字塔）。缝 = dispatch/同步所有权那一半：图管 pass 位置 / 图属多 mip 金字塔附件 / depth→compute 布局链，本节点体持有 HiZBuilder 并录 mip0 init + 逐级降采样与 hi_z_chain 级间边
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/gtao_body.cppm"  # 批 2B：`gtao_trace` compute 节点体（GTAO 半分辨率 trace，ao 单生产者槽的屏幕空间实现）。缝 = dispatch 所有权那一半：图管 pass 位置 / gtao_raw 附件 / depth+hi_z+normal→gtao_raw 布局链与组数，本节点体只绑 shader object + GtaoTracePush + dispatch；与 hi_z_body 分文件因为依赖面不同（本模块还要 SceneDataService 的 sceneHeader/sceneSsr 子区，不持金字塔数据层）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/ssgi_body.cppm"  # 批 3B：`ssgi_trace` compute 节点体（SSGI 半分辨率 trace，gi 单生产者槽的屏幕空间实现）。缝 = dispatch 所有权那一半：图管 pass 位置 / ssgi_raw 附件 / scene_hdr+depth+hi_z+normal→ssgi_raw 布局链与组数，本节点体只绑 shader object + SsgiTracePush + dispatch；与 gtao_body 分文件因为依赖面不同（还要统一场 rtgiGrid0..8/rtgiEmissiveGrid0..8 + rtgiGridSampler 的 miss 回落）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/ssgi_temporal_body.cppm"  # 批 4B：`ssgi_temporal` / `ssgi_spatial` compute 节点体（SSGI 过滤阶段：时域重投影/累积 + à-trous 联合双边）。缝 = 与无状态 trace 分开的「带跨帧历史状态的过滤阶段」所有权：两张 history generation 基准 + dispatchedOnce + 历史事件判据住本模块；资源全借槽号，零自有 GPU 资源
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/di_tile_body.cppm"  # 批 1B-2：`di_tile_cull` compute 节点体（光栅直接光 Tiled 光源剔除，bodyOwned）。缝 = dispatch + buffer 边所有权那一半：图管 pass 位置 / di_tile_lights 附件与逻辑依赖，本节点体绑 g_hiZ/g_diTileOut/sceneHeader/lightArray/diTileLightBuffer + DiTileCullPush + 按 tile 网格 dispatch，并在 dispatch 后发 di_tile_cull_to_readers buffer 边（buffer 档对图 plan-only）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/izb_service.cppm"  # 下一批收口第 2 刀：IZB 数据层生命周期（IzbShadow 懒构造 / extent 漂移重建 / 三枚 buffer 附件登记与写上界对账）。缝 = 生命周期所有权：节点体在 assembleBackEnd 构造、早于 Renderer，不能持 Renderer；服务被两者共享 ⟹ resize 重建后节点体每次 record 现取，无悬空/UAF
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/izb_pass_bodies.cppm"  # 同上：IZB 的两个图内节点体（`izb_create` compute = create/prime/dump/mask 清零；`izb_mask` graphics = 零附件渲染 + shadow0 段重放）。缝 = 录制所有权那一半，位置/附件/边归图
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/passes/point_evssm_bodies.cppm"  # 下一批收口第 3 刀：点光 EVSSM 的两个图内节点体（`point_evssm_face` graphics = 深度图集逐面 tile；`point_evssm_moments` compute = 矩派生 + 降采样），共享同一个 PointEvssmShadow。缝 = 录制所有权那一半（同 izb_pass_bodies），位置/附件/边归图
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_realtime.cppm"        # 实时链共享去噪尾（à-trous ×3 + upsample）的节点体接口：`RtgiAtrous` / `RtgiUpsample`，另带 ReSTIR 生产段共用的射线远界常量 `kRtgiTraceTMaxPlaceholder`。2026-12-08 legacy 生产段（trace / skynee / temporal / history_fix，连同实现分区）退役后只剩这两类。缝 = compute_registry 头注释那条分工的 image 侧实例：图管位置/附件/布局/校验，本模块管绑 shader object + 填 push + 发 dispatch。资源全是**借来的槽号**（A/B/diffuse 归 RT 缓存、depth/normal/metalrough 采样槽归装配层）⟹ 零自有 GPU 资源
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_realtime_denoise.cppm"  # 2026-11-10 第三刀：`RtgiAtrous`（×3 实例）+ `RtgiUpsample` 的实现分区 `:denoise`。缝 = 三条职责边界：① 数据流方向相反——生产段**产出** rtgi_fixed/fixed2，本分区两类**消费**它们再产出 rtgi_diffuse_full，中间隔着「m1 是 L、m2 是它的二阶矩」这条已定稿契约；② 失效形态不同轴——生产段 = 采样/方差/先验/NEE/历史判据（GI 能量偏、噪、去遮挡糊），本分区 = 核半径/半→全坐标映射/**输入图选错**（边缘糊、GI 平移半像素、描述符指 A 而图边指 B）；③ 本刀改的正是这条边界（à-trous 的 g_m2 从 fixed2 换成 temporal 的 denoise_accum2，是"去噪尾读生产段哪张图"第二次被改，而生产段四类一个字没动）。触发点 = `:impl` 实测 484/500 代码行（本刀加 m2 选槽与两个 helper 之前 457），再混住即超线。先例 = `:decorate_rtgi` / `:decorate_rtgi_denoise` 那两次按"链段"拆，本分区是同一条边界在节点体侧的那一半。**拆区那一步是纯搬移**（函数体逐字不动，非注释行多重集差 0）；同日第四刀把 accum2/hist2 改回 rgba32f 后，本分区的 m2 两档同格式，`ensureAtrousInputSlots` 的 `m2IsMomentFormat` 分叉参数随之删除
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_realtime_detail.cppm"  # 2026-11-10 第三刀：`refuseRtgiRealtime`（装配失败统一构造）抽成**接口分区** `:detail`。为什么必须抽：它原住 `:impl` 的匿名 namespace，而匿名 namespace 跨不了分区——`:impl`（生产段）与 `:denoise`（去噪尾）两个兄弟分区都要用。逐字先例 = `render_graph:decorate_helpers`（同一次遇到的同一问题、同一个解法：接口分区 + 分区内导出，主接口不 re-export ⟹ 公开面零增长）。前缀字符串 `"rtgi realtime: "` **两方共用同一个**是刻意的：启动日志 `grep "rtgi realtime"` 要仍能把这六条节点体的失败一网打尽，分成两条前缀就是给排查看板开第二个入口。**纯搬移**（函数体逐字不动）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_di.cppm"            # ReSTIR DI Stage 4b 的节点体组 `RtgiDiInitial/Temporal/Spatial/Final`（门 `rtgi.di`）。独立模块的理由 = 另一条子系统：输入只有 G-buffer + TLAS + Stage 2 的 DI 灯 buffer，输出 `rtgi_di_out`，不读写 GI 的任何附件；失效形态（灯采样/RIS/temporal/spatial 合并）与 rtgi_restir 的 reservoir 记账不同轴。门关 = 构造首行早退 + 图侧不申报/不插 pass
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_di_impl.cppm"       # 同上：装配体（`rtgi_di_out` ensure + 8 条 binding 映射 + record 的 push/dispatch/frameIndex）留在实现分区
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_restir.cppm"        # ReSTIR GI 第 1 段（门 `rtgi.restir`）：`restir_init` + `restir_resolve` 两条 pass 的**节点体**。为什么不并进 rtgi_realtime（拆的判据 = 臂，不是文件余量）：两条臂的生产段节点体没有一行共享、准入判据保证永不同时在场，而那个接口 unit 已 500+ 行——混住会让「对照臂的出厂锚」与「实验臂的读数」共用一份文件头，两份契约互相解释不清。资源以借来的槽号为主（TLAS/颜色表/两张天空表/实例几何表归烘焙的 traceSlots、三张 reservoir 与 fixed/fixed2 归 RT 缓存、depth/normal 采样槽归装配层）；唯一的自有 GPU 资源 = spatial 的邻居偏移表，已拆到下一行 `rtgi_restir_offsets`。init 有一条「必须先于 RtgiBake 析构」红线（它只拷槽号，不持引用）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_restir_impl.cppm"    # 同上：装配体（三张 reservoir 的 ensure 循环 + makeMappedCompute 的 11/6 条 binding 映射 + 两条 record）留在实现分区。⚠ resolve 的映射表**没有** sceneHeader（那份 SPV 连 `import scene` 都没有）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_restir_detail.cppm"  # 同上：跨 pass 共享的装配 helper 接口分区 `:detail`（refuseRtgiRestir + ensureRestir{Storages,Sampled,Histories} + kRestirAllHistNames）。拆的判据 = 职责边界（共享槽位领取/失败构造/历史名表 vs 各 pass 的 binding 映射与 record），不是行数余量：A3c 给 resolve 加 MASK 三件套后 :impl 实测 505/500 代码行（加前 499），按护栏纪律拆；形态逐字照 `rtgi_realtime:detail`（主接口不 re-export ⟹ 公开面零增长），函数体纯搬移逐字未动
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_restir_offsets.cppm"  # 同上：ReSTIR GI spatial 的**邻居偏移表**（图案定义 + 本模块唯一一枚自有 GPU 资源）自 `rtgi_restir` 拆出。拆的判据 = 所有权方向 + 生命周期阶段，不是文件余量（虽然 `rtgi_restir_impl` 拆前 487/500 代码行也是事实）：① 其余四条 pass 节点体只**借**槽号（烘焙 traceSlots / RT 缓存 / 装配层采样槽），析构各只毁一枚 shader object，而本单元**创建并持有** VmaBuffer —— 那份文件头原本写的「零自有 GPU 资源」被规格 §2.7 邻居图案那一刀打破了，"借"和"有"混在一个文件头里，那条生命周期红线就只能对一半读者说话；② 本单元全部工作在构造期一次做完（生成 → memcpy → 写描述符），之后逐帧只读，节点体是每帧 record 的执行体，失效形态不同轴（图案/地址错 vs 合并代数错）；③ `makeRestirNeighborOffsets` 是纯函数（按 AGENTS 那条唯一判据今天就能在 `just test` 里测），`createRestirNeighborOffsetTable` 必须吃 device + resources —— 拆开之后"哪一半可测"由 import 面说，不再靠注释说。元素契约不在这里定义（住 `shaders/restir_gi_offsets.slang` → 生成物），本模块只消费
     "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_denoise.cppm"        # denoise 形状去噪尾（门 `rtgi.denoise_shape`）三条 pass 的节点体：`rtgi_denoise_pack`（一入四出）+ `rtgi_denoise_temporal`（两出七入，第三刀起一阶矩与二阶矩共用同一条 EMA）+ `rtgi_denoise_unpack`（恒等出口）。为什么不并进 rtgi_realtime（拆的判据 = 门 + 失效形态，不是文件余量）：① 本模块**不引用 RtgiBake**，那个文件头承载的「必须先于 RtgiBake 析构」红线在这里根本不存在，抄进来就是让一条不适用的红线去解释这三个类；② 失效形态不同轴——其余节点错 = 画面糊/噪/拖影/平移半像素，本模块的错法是**接错图**（描述符指 A 而图边指 B，画面照动、compile 照过、VVL 照静默）与**历史闭环断了**（换代帧把已作废的旧图混进来）；③ 触发拆分的实测读数 = 当时的 rtgi 节点体实现分区拆前 449/500 代码行，两条节点体约 80 行，混住即超线（先例 = 上面 rtgi_restir 那次按「臂」拆）。资源全是借来的槽号（fixed/fixed2 采样槽、denoise 各图的存储槽、两张历史都归 RT 缓存）⟹ 零自有 GPU 资源、无生命周期红线
     "${CMAKE_CURRENT_SOURCE_DIR}/frame/gi/rtgi_denoise_impl.cppm"    # 同上：装配体（各 2 条 binding 映射 + 两条 record 的三行命令流）留在实现分区，接口 unit 不拉进 shader 工厂的整套声明。🔴 两枚 push 只吃 `resolvedRtExtent(..., kRtgiSignalScale, ...)` 这一对尺寸，与 à-trous / upsample **同一个口径**——不同口径的话尾部一列/一行静默留在上一帧值里，而本门的恒等锚不会红在正确的位置
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shader_hot_reload.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/renderer/shader_hot_reload_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/ecs.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/input/input_sdl.cppm"     # 唯一的 SDL 设备翻译层（键盘/鼠标/手柄 → 规范化快照 + 遗留 InputEvents；手柄热插拔/轮询/径向死区）。拆的判据 = 输入输出类型与依赖方向：只有本 TU 认识 SDL_Gamepad/SDL_Event，而 kdxbase 的 input_types/input_map 零 SDL；换 wx 前端只换这一层。判据 = tests/test_input_map.cppm（规范化值 + 死区纯函数）+ 手柄合成快照驱动相机的单测
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/rigid_motion.cppm"  # D 批：逐帧刚性平移激励更新接缝（从 animationSystem 拆出，缝 = 姿态采样 vs 刚体位移）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/animation_instance.cppm"  # P3-play：**逐实例**动画求值接缝（从 animationSystem 拆出）。缝 = 生命周期阶段 + 调用频次：ecs_impl 管「一帧一次」的簿记（spin / 灯钟 / 速度快照 / 调色板容量与发布序），本模块管「一实体一次」的求值（这枚实例播哪个 clip、时间多少、采哪份调色板、要不要 CPU 蒙皮位置）；失效形态不同轴（前者错=整帧历史/速度错位，后者错=某只箱子半开/主角脚不迈）。触发点 = 加「有 AnimationState 组件走实例、没组件走全局」这条分支前 ecs_impl.cppm 实测 493/500 代码行，按 rigid_motion / velocity_motion 先例拆，不压行数。判据 = tests/test_animation_state.cppm（时间数学在 kdxbase 的 animation）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/velocity_motion.cppm"  # 债-212：逐帧判「哪些非蒙皮刚体搬动过」（从 animationSystem 拆出，缝 = 姿态采样 vs 判据读数；快照用 absolute 不随原点跳，先比后换）。拆的触发 = ecs_impl 加本逻辑后 510/500 代码行贴护栏，按 rigid_motion 先例拆
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/restir_window_tick.cppm"  # 债-215：帧循环侧**唯一**的重投影位移生产点（systems 链后 / drawFrame 前写 RestirHistoryLive）。丝 = 生命周期阶段（帧循环看得到本帧与上一帧矩阵，渲染器零 entt）；判据与阈值住在 kdxbase 的 restir_window，节点体只读载体。先例 = velocity_motion / rigid_motion；判据 = tests/test_restir_window.cppm 的接线对账
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/ecs_impl.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/ecs_frame_diag.cppm"      # 批 14.3：帧循环诊断旁路分区（截图时序 / 帧时间统计）。债-215 追加 logFrameClock（帧号钟标定，自 ecs:impl 按「观测旁路 vs system 语义」搬入）：债-215 加帧循环 tick 后 ecs_impl 实测 501/500 贴线，按职责拆而不是压注释；本分区只读 registry 的时钟、不参与画什么
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/ecs_frame_input.cppm"     # 帧首「外部世界 → registry」边界翻译分区（SDL 事件翻译 / resize 重建 / 配置热重载 / picking 回读 + SDL 合成事件注入探针 tick），自 ecs_impl 拆出（拆前 ecs_impl 497/500 代码行；2026-11-26 T1a 又纯搬入 tickInputProbes——新增 sim 参数与 FrameClock 赋值后 ecs_impl 502/500，而脚本化探针与 eventSystem 是同一根 SDL 事件管的读写两头、同属帧首外部源这一拍；判据 = 三条同时落在同一条缝：生命周期阶段全是"帧首 system 链之前那一拍"、数据流方向全是"外部源 → context"（:impl 留下的 animation/bounds/projection/taa 是 registry→registry 纯几何变换、无外部源）、可选性同构（钩子未装配/门未开 = 零调用）；可机械复核的推论 = 本分区不出现 ViewProjection/RenderOrigin/FrameDrawList，:impl 拆完不出现 SDL_Event；接口分区先例 = 上一行 :frame_diag）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/ecs/ecs_frame_sim.cppm"        # 确定性 T1b-1：帧循环里「本帧跑几步 / 步号 / 丢步限频记账」的调度旁路分区，自 ecs:impl 拆出（拆前 renderSystem 认知复杂度 18 > 15、ecs_impl 同时 499/500 贴线）。拆的判据 = 职责边界：:impl 决定「这一帧画什么」，本分区只把墙钟样本解析成步号/步数/丢步并限频点名，不读时钟源、不碰 registry；可见性只在 ecs 内部（接口分区，先例 :frame_diag / :frame_input）。判据 = tests/test_sim_clock.cppm（调度纯函数）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/param_pages.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/debug/param_pages_impl.cppm"
)

# ── 七层清单顺序：kdxbase(0) → kdxgfx(1) → kdxscene(2) → kdxframe(3) → kdxgame(4) → kdxeditor(5) → kdx(6) ──
# 依赖方向只有「高层 → 同层或低层」；内核四库不得 import game/editor 层模块。
# `kdx/game/<子域>/` 的目录前缀与库一一对应：mesh_editor = 游戏领域层的 doc 模型/序列化 +
# 规则/投影/试玩；editor = 编辑器层的生产（会话/命令/工具/协议/UI）。doc 序列化与游戏逻辑
# 不许 import 编辑器层类型（`rules_layers` 的静态逆向边闸门守住）。
set(KDX_GAME_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map.cppm"  # 格子地图 SoA（kdxgame，纯 CPU）：主接口 = 整图构造/派生列/全量对账/64×64 脏块集合；值类型与单条不变量在 :model 分区。判据 = tests/test_mesh_cell_map.cppm；不碰 ECS/渲染
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_model.cppm"  # mesh_cell_map:model —— 值类型（SoA 列/摆放/portal/link/style-camera）+ 单条不变量（checkPlacement/checkPortal/checkLink/script/style 校验）；主接口 export import 重新导出，分区不 import 主接口（断环）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_io.cppm"  # CellMap 的 Lua wire format（kdxgame，纯 CPU）：接口（键表/版本/解析上限/声明）+ 规范化字节契约；实现分 `:parse`/`:write` 两分区（超 500 行后按读/写职责拆）。判据 = tests/test_mesh_cell_map_io.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_io_parse.cppm"  # mesh_cell_map_io 解析分区（`:parse`）：版本/表头/RLE/links/provenance/上限 + 源码入口；键名走主接口 wire_keys 单一来源
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_io_entity_parse.cppm"  # mesh_cell_map_io:entity_parse —— 实体表（placements/portals）与共享字段适配器读取分区（`:parse` 代码行护栏拆出；:parse 复用同一份适配器，不各写一套）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_io_style_parse.cppm"  # mesh_cell_map_io:style_parse —— P4 v2 style 基础风格段读取分区（`:parse` 代码行护栏拆出；类型/空组/未知键/值域走 validateCellMapStyle 单一真相源）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_io_write.cppm"  # mesh_cell_map_io 写出分区（`:write`）：固定键序/缩进、RLE 合并、std::to_chars 最短往返（整数补 .0）、Lua 字符串转义、非法地图拒写
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_map_doc.cppm"  # 网格编辑器 doc 的磁盘出口与内容摘要（kdxgame，纯 CPU）：toLuaSource 规范化 + 同目录 tmp/rename 原子写 + FNV-1a 64 内容哈希（D7）；保存目标由调用方给源树配置目录，不写 build 副本
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_terrain_io.cppm"  # 地形 sidecar 导入（kdxgame，纯 CPU、零设备）：terrain sidecar（四列 RLE + links + mesh/mesh_hash）+ doc（表头 + 摆放）→ 一张整图；表头逐字段对账、mesh 全文件 SHA1 对账、links 键**必填**（与 cell_map doc 的可缺省刻意不同）、doc 里出现列/links = 两份真相直接拒。判据 = tests/test_mesh_terrain_io.cppm（M1–M9 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_apply.cppm"  # CellMap → ECS 投影（kdxgame，游戏领域层）：只产出领域结果 `CellMapApplyResult`（不 import 编辑器通道 ApplyReport）；Placement.asset 直接选池、objectSlot 升序；先 park 全池到 y=-50 再按 id 分配，失败全在写前判定。判据 = tests/test_mesh_cell_apply.cppm（M1–M22 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_apply_impl.cppm"  # mesh_cell_apply 的实现单元（`:impl`）：接口答类型与契约（目录条目/池/绑定/运行时快照 + 轴序映射 + 三份量拼写），本单元答 registry 执行（组实例发现、容量/健全性校验、组矩阵写入、绑定回填）。判据不变 = tests/test_mesh_cell_apply.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/cellmap/mesh_cell_convert.cppm"  # 场景实体 → Placement 纯换算（kdxgame，纯 CPU）：世界矩阵分解 + 占格/层/朝向/scale 吸附 + 偏差预览/越界与重叠拒绝 + 同 asset 整组计划；判据 = tests/test_mesh_cell_convert.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/mesh_play_rules.cppm"  # 试玩**格子规则查询层**（kdxgame，纯 CPU、零设备、不写日志、**不含状态机**）：cellWalkable（界内∧Walkable∧非Blocked∧placement==kNoPlacement）/ canStep（同层可站；跨层只认显式 link，双向命中都算；只许正交相邻一格）/ levelAt / flagsAt / placementAt / cellCenterWorld / levelSurfaceY / unitMeters / findPlacementByAsset / placementCenterWorld。只有查询：走格顺序/progress/朝向/E 射程判定全部住 kdx/data/scripts/play_demo.lua，这十一条同时是 PlayScript 的 FFI 面。判据 = tests/test_mesh_play_rules.cppm（M1–M6 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/vfx_preview.cppm"  # 编辑器 VFX 预览纯值控制器（kdxgame，零设备零 ECS）：两格锚点换算（复用 mesh_play_rules 格心/表面 y）+ VfxPreviewSession 独立预览句柄（停旧/起新/Stop 清空/错误原样点名；不写 doc）；判据 = tests/test_vfx_preview.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/play_script_context.cppm"  # play_script 共享 FFI 上下文分区（非 export；PlayVec3/PlayError/Result 别名/PlayScriptContext/ready/vfxRuntime/handleFromDouble；拆出守 :impl 500 行护栏）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/play_script_vfx_ffi.cppm"  # play_script VFX FFI 分区（非 export；play_vfx / vfx_duration / vfx_marker / vfx_cancel / vfx_skip / vfx_set_paused / vfx_set_time_scale 实现）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/play_script.cppm"  # 试玩控制器**宿主**接口（kdxgame）：PlayScript（持一台 lua_cpp embed::State + 两个入口句柄）+ PlayTargets（两枚实体/整图快照/尺度）+ PlayRequest（scene.lua 的 play 块经 ctx 送进来）+ PlayProbeInput（无头探针的输入替身）。住 kdxgame 而非 main:play = **测试要能链到真宿主**（tests 不链入口模块）；不能住 kdxscene = FFI 要调 mesh_play_rules 与游戏领域层（分层闸门禁内核 import 游戏层）。先例形态 = kdxscene 的 physics_script。🔴 宿主不含玩法
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/play_script_impl.cppm"  # play_script 的实现分区（`:impl`）：FFI 词汇表（PlayVec3/PlayError + 30 条 extern（29 条带 context 的引擎面：一半转发 mesh_play_rules 查询、三写 Transform/AnimationState、7 条 VFX 播放/查询/时钟；外加无 context 的 log）+ 宿主上下文（Extern 携带，无文件静态指针）+ State 生命周期（load 跑 on_start / frame 类型化实参调 on_frame）。契约清单 = PlayScript::ffiContractJson()，对账 = just lua-stub-check + tests/test_play_script.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/entity_script.cppm"  # 每实体**事件驱动** Lua 脚本宿主接口（kdxgame）：EntityScriptHost（按脚本文件去重共享 State，pimpl 挡 Lua 类型）+ EntityScriptBinding（placementId/scriptPath/可选实体）+ EntityScriptTargets（整图快照/主角/尺度/可选 SceneActivationMailbox）+ EntityScriptError。钩子只有 on_start/on_interact（v1 无 on_frame）。住 kdxgame 的理由同 play_script：测试要能链到真宿主，内核层不许反向 import 编辑器层。判据 = tests/test_entity_script.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/play/entity_script_impl.cppm"  # entity_script 的实现分区（`:impl`）：FFI 词汇表（EntityVec3/EntityError + 18 条 extern：17 条带 context = 格子/输入/主角查询 + self_* 读写 + 中性事件/request_portal，外加无 context 的 log）+ 宿主上下文（Extern 携带，无文件静态指针）+ 每文件一台 State 的装载/入口表/逐绑定 on_start。契约清单 = EntityScriptHost::ffiContractJson()，对账 = just lua-stub-check + tests/test_entity_script.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/project/project_model.cppm"  # 通用项目模型（kdxgame，纯 CPU、零设备）：project.lua 严格解析（format/id/name/entry_scene/scenes，未知键/重复 id/坏 entry 点名）+ 隐式项目推断（scene_profile / scenes 扫描 / 单场景）+ 入口优先级（显式请求 > manifest > scene_profile > 默认）。项目层归游戏/编辑器层，核心运行时仍只认 configDir（docs/编辑器通用设计.md §8.2）；判据 = tests/test_project_model.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/project/project_create.cppm"  # 从地形导出物创建最小项目骨架（kdxgame，纯 CPU）：校验 terrain sidecar + mesh SHA1 → 自包含 data/cell_map.lua（terrain_mesh/hash provenance）+ 单场景 main（地形实体）+ project.lua/最小全局档；不覆盖非空目录、不引用演示资产。判据 = tests/test_project_create.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/mesh_editor/project/project_model_health.cppm"  # 项目 CPU 健康检查（kdxgame，纯 CPU）：结构化 issue（severity/scope/file/field/message/sceneId）——入口存在、场景档可解析（复用 loadSceneConfigProfile 的合并链）、cell_map/terrain 可解析、脚本存在、portal 目标在清单、实体池容量覆盖 asset id；模型存在性只在显式 assetRoot 下查（运行期 CWD 口径，默认不误报）。判据 = tests/test_project_model.cppm
)

# ── kdxeditor：编辑器层（kdxgame 之上的生产/工具/协议/UI）────────────────────────────
# `game/editor/` 全清单：编辑器会话/撤销命令（生产）、工具与支撑、通道/协议、wx/ImGui 编辑器 UI。
# 依赖 = kdxgame（doc 模型/序列化 + 游戏领域逻辑）+ 内核；内核与 kdxgame 都不得反向 import 本层。
set(KDX_EDITOR_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/cellmap/mesh_cell_edit.cppm"  # 撤销命令格式与 apply/revert（kdxeditor，纯 CPU）：cell 多通道 + placement 增删改，工作副本两阶段提交保证失败零修改，派生列重建 + 脏块标记；判据 = tests/test_mesh_cell_edit.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/cellmap/mesh_cell_session.cppm"  # CellMap 会话层（kdxeditor，纯 CPU）：doc 唯一权威 + CellMapCommand 撤销/重做栈 + 每次成功操作/撤销/重做各领一个发布序号；拒绝与无变化不入栈不发布，载荷整图 toLuaSource。不碰 ECS/UI/渲染，只产出 DocSnapshot；判据 = tests/test_mesh_cell_session.cppm（M1–M9 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/protocol/editor_channel.cppm"  # 编辑器线程 → 引擎线程的单槽快照通道（doc/view 覆盖写 + 有界命令队列 + status/report 事实槽）；generation = 单调递增发布序号（不是内容版本，撤销重放领新号），view 带 docGeneration 供引擎裁决适用性。编辑器语义而非内核原语 ⟹ kdxeditor；判据 = tests/test_editor_channel.cppm（9 例原样）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/protocol/editor_protocol.cppm"  # wx 控件 ↔ 内核的**类型化协议**（kdxeditor：零 wx/SDL/ECS/Vulkan）：意图 LWW（工具/稳定 asset id/跟随）+ 有界有序命令 FIFO（满即拒）+ 整快照观测（revision 单调，含资产表/拒绝原因）。四条车道语义分道，不合并成邮箱；票据通道不预埋（设计稿 §4）。类型 EditorTool/EditorEngineState/EditorAssetEntry 从 editor_ui_link 搬来（面板只 import 协议）。判据 = tests/test_editor_protocol.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/protocol/editor_protocol_impl.cppm"  # 同上（实现分区单元，与接口同登记 FILE_SET；拆的判据 = 接口瘦身——接口只留类型/声明，互斥保护的车道实现 + 请求形状构造住本例）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/protocol/editor_ui_link.cppm"  # 编辑器**引擎内部**状态面（gizmo/叠加层/选中镜像/停止旗标/状态行）；wx 控制面已迁到 editor_protocol。零 wx/SDL/registry ⟹ kdxeditor；判据 = main:cell_map_ui 交互驱动与画面内叠加层共用
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/cellmap/mesh_placement_tool.cppm"  # 摆放工具的纯算术面（kdxeditor，纯 CPU）：世界→格吸附 floor 边界、足迹层号范围、id 分配/yaw 90° 步进/等比适配与缩放手柄 clamp；进出只有数字与只读 CellMap，不改 doc/不入栈/不发布。判据 = tests/test_mesh_placement_tool.cppm（M1–M8 变异红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/cellmap/mesh_cell_support.cppm"  # CellMap 驱动无状态支撑面（mesh_cell_support）——目录查表 + 三向箭头几何发布 + Gizmo 命中/拖动/提交计算 + 辅助线投影；零 ECS/零 ImGui，相机/渲染尺寸由 app 传 CellMapView。判据 = 纯算术测试 + 驱动/叠加层共用
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/cellmap/mesh_cell_overlay.cppm"  # 画面内三向箭头/辅助线的**中性绘制原语构建**（mesh_cell_overlay）——只读 EditorUiLink 发布量产出 OverlayFrame，不 include ImGui/不建窗口；game/editor 的 editor::imgui::makeOverlayDraw 负责画，app 只注册（kdx/app 零 ImGui.h）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/imgui/editor_imgui.cppm"  # 编辑器 ImGui 包装模块（kdxeditor: game/editor，命名空间 Knodax::editor::imgui）：ImGui 宿主 Layer + 中性 OverlayFrame → ImDrawList 的 makeOverlayDraw。所有编辑器 ImGui 依赖收在这一个包装命名空间里（未来 HUD 另立 hud::imgui）；裸用 ImGui 由 imgui_namespace_checks 拦截。
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/imgui/editor_imgui_impl.cppm"  # editor_imgui 实现分区：imgui.h / SDL3 / Vulkan 后端的唯一 GMF include 面；内核四库与 kdxgame 都不链接 imgui。
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_glyph_button.cppm"  # 编辑器侧栏自绘图标按钮（kdxeditor: game/editor；模式按钮 + 命令栏的 24×24 SVG 线性图标，按 DPI 光栅化，hover/tooltip，无外部贴图；无 wx 构建空实现）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_cell_panel.cppm"  # CellMap 编辑器 wx 面板（kdxeditor: game/editor；原 app/main_cell_panel）：pimpl 藏 wx 类型，只经 EditorProtocol 说话；app 的 main_wx 只负责窗口/视口/输入/引擎线程。
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_cell_panel_extra.cppm"  # CellMap 面板扩展区（场景/脚本/Portal/Link/摄像机覆盖/场景实体转换；自 editor_cell_panel 拆出守 500 代码行；pimpl 藏 wx）
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_cell_style_panel.cppm"  # P4 CellMap 基础风格编辑页（kdxeditor：wx pimpl + EditorProtocol submitStyle FIFO；无 wx 编译为空实现）。判据 = tests/test_editor_protocol.cppm / mesh_cell_* 系列
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/protocol/editor_ticket.cppm"  # 跨所有权边界的一次性操作票据通道（kdxeditor，纯 CPU）：TicketChannel<Op,Result>（任意线程 submit/poll、owner 帧边界 drain、恰好一次/FIFO/容量 8/退场 cancelPending）+ 首批两个真实消费者（F1 机位回执、性能汇总查询）与 1Hz 性能票据客户端；判据 = tests/test_editor_ticket.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/protocol/editor_camera_pose.cppm"  # F1 机位回执执行器（kdxeditor，纯 CPU/零设备）：读 Camera 按历史 [camera_saved] 口径写日志并回传姿态；由当前相机 owner 子系统（shader_playground / cellmap）注册调用；判据 = tests/test_editor_ticket.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/param/param_bridge.cppm"  # 参数面板的线程安全值通道（kdxeditor: game/editor，零设备）：ParamPage ↔ 纯值快照/写请求，渲染参数从 ImGui 搬 wx 弹窗的唯一跨线程面。拆的判据 = 输入输出类型（值 vs 回调）与线程边界：回调只在引擎线程读，GUI 线程只拿快照/提交写；判据 = tests/test_param_bridge.cppm
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/param/param_panel_engine.cppm"  # 参数面板引擎线程驱动（kdxeditor: game/editor）：帧边界取写请求 → buildDebugParamPages → 应用 → 汇总帧率/profiler → 发布 ParamPanelSnapshot。拆的判据 = 生命周期阶段（帧边界一个 tick vs ParamPage 的纯构建；无 wx/设备）；判据 = tests/test_param_bridge.cppm + 无头面板序列化
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_param_panel.cppm"  # 渲染参数 wx 弹窗组（kdxeditor: game/editor）：ParamBridge 纯值通道，页面按快照存在性出现（水面仅 water.enabled；“选中”仅选中实体并自动弹出），提供“窗口”菜单与“性能”小窗；单页控件拆到 editor_param_page。
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_param_page.cppm"  # 渲染参数单页 wx 容器（kdxeditor: game/editor）：滚动窗口 + 结构签名（标签/种类/范围变了才重建行）+ ParamEntryRow 生命周期；事件与控件映射住 editor_param_row。拆的判据 = 职责边界（页面容器 vs 单行条目控件 vs 面板菜单）。
    "${CMAKE_CURRENT_SOURCE_DIR}/game/editor/wx_ui/editor_param_row.cppm"  # 渲染参数单行条目 wx 控件（kdxeditor: game/editor）：ParamEntryView 六类条目 ↔ wxSlider/wxSpinCtrl/wxCheckBox/wxColourPickerCtrl/数值框/静态文本；事件提交 ParamWrite 回引擎线程，刷新不覆盖聚焦输入框。拆的判据 = 单条目职责 + 500 行上限。
)

set(KDX_APP_MODULE_SOURCES
    # ── 入口 —— 含 main()，**必须**留在可执行文件 ──
    "${CMAKE_CURRENT_SOURCE_DIR}/app/entry/main.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_common.cppm"  # main 接口分片 main:contract_common（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_startup.cppm"  # main 接口分片 main:contract_startup（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_scene_io.cppm"  # main 接口分片 main:contract_scene_io（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_editor_session.cppm"  # main 接口分片 main:contract_editor_session（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_editor.cppm"  # main 接口分片 main:contract_editor（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_assets.cppm"  # main 接口分片 main:contract_assets（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_graph_types.cppm"  # main 接口分片 main:contract_graph_types（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_graph.cppm"  # main 接口分片 main:contract_graph（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_assets_ops.cppm"  # main 接口分片 main:contract_assets_ops（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_scene_ops.cppm"  # main 接口分片 main:contract_scene_ops（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_pipeline_setup.cppm"  # main 接口分片 main:contract_pipeline_setup（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_pass_registration.cppm"  # main 接口分片 main:contract_pass_registration（按用途拆分主接口；各分区按需 import，降低 import 闭包）：阶段 3b 起兼持渲染特性节点体登记的窄服务面（RgFeatureBodyCtx / RgFeatureBodyFn / RendererFeatureHooks）与 9 个 feature 分区包装函数 + rendererFeatureHooks() 声明（表定义在 main:subsystems）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_tlas_slots.cppm"  # main 接口分片 main:contract_tlas_slots（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_rtgi.cppm"  # main 接口分片 main:contract_rtgi（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_subsystems.cppm"  # main 接口分片 main:contract_subsystems（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_meshlet.cppm"  # main 接口分片 main:contract_meshlet（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_contract_render_backend.cppm"  # main 接口分片 main:contract_render_backend（按用途拆分主接口；各分区按需 import，降低 import 闭包）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_impl.cppm"  # 进程层（module main:impl）：持久层（实例/设备/交换链/Resources/GPU profiler）+ runEngine 外层循环；单个场景世界住 main:scene_world
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_scene_world.cppm"  # 单个场景世界的一次装配 + 帧循环（module main:scene_world）：从原 main:impl 的 runEngine try 块按「进程活得久 vs 场景重建」这条生命周期缝整体搬出（声明序 = 析构序契约逐字保留）；返回即世界析构，换场/卸载的下一个动作才安全
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_scene_capability.cppm"  # 启动期图编译能力快照纯值构造分区（graphCapabilityOf；阶段 3B-2a 加 upscaleTraining 后 main:scene_world 508/500、runSceneWorld 104/100，按职责拆出：只吃设备/配置/训练位吐 RgCapability，零设备调用零 GPU 资源）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_tuning_contexts.cppm"  # 方案 A 拆分（main:scene_world 实测 500/500 贴线、加一行即 501）：配置 → registry 每帧调参 ctx 映射分区（wireTuningContexts）。缝 = 职责边界（值类型配置映射 vs 世界装配/帧循环；零 GPU 对象），函数体逐字搬移、消费同一纯函数 shouldExportEmissiveFixtureLights；先例 = main:rtgi_emissive 从 rtgi_boot 拆出守 500
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_scene_host.cppm"  # 运行期场景宿主（module main:scene_host）：单槽 latest-wins 意图来源（编辑器协议 / KDX_SCENE_PROBE）、换场前 CPU 校验（场景档/机位/模型存在性/CellMap 可解析）、来源期望对账（scene.stale_source）、空场景等待循环；状态机本体在 kdxbase 的 runtime_scene
    "${CMAKE_CURRENT_SOURCE_DIR}/app/entry/main_entry.cppm"  # 进程入口分派（--wx vs 普通引擎），自 main:impl 拆出（wx 分支把 main_impl 推到 503/500、runEngine 134/120）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_shell_state.cppm"  # 编辑器外壳的非 wx 支撑状态（module main:shell_state）：项目清单检查（复用 kdxgame 的 project_model + project_model_health）、最近项目用户级状态文件、项目目录绝对化、引擎线程入口。拆的判据 = 职责（任何 GUI 外壳共用的事实与 IO、零 wx 类型）vs main:wx 的 wx 控件与事件；触发点 = main_wx 实测 383/500 代码行，加项目大厅与会话切换必超线
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_animation.cppm"  # 启动期动画预检分区（容量 + clip 存在性），自 main:impl 拆出（B2 加入 clip 预检后 main:impl 515 > 500、main() 123 > 120；判据 = 生命周期阶段「实体注册之后、帧循环之前」+ 输入输出「registry+资产+配置 → 抛或 INFO」，与 main:impl 的「装配顺序/悬空指针」失效形态不重叠 → 文件头）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_shadow_slots.cppm"  # 烘焙后光追槽解析分区（rtao / contact_shadow / point_shadow 三枚 TLAS 蕴含判点 + 一次查完的打包），自 main:impl 拆出（该文件实测 489/500 代码行，本刀加第三枚蕴含判点会顶破；判据 = 生命周期阶段「烘焙之后、Renderer 装配之前」+ 输入输出类型「吃图事实/档位 + 烘焙产物，吐 TLAS 槽或异常」，与 main:impl 的主启动流失效形态不重叠 → 文件头）。阶段 3b 起兼持 shadow 系图内节点体静态登记（原 main_scene 的 registerEvssmMoments / registerIzbPasses / registerPointEvssmPasses 原样搬入 + 三个静态钩子包装 registerEvssm/Izb/PointEvssmFeatureBodies）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_shadow_resolve.cppm"  # S3d 启动期 shadow 解析→装配事实（:shadow_resolve）：吃能力快照/runtime，写解析 mode；缝 = 生命周期阶段「ShaderRegistry 构造之前」+ 输入输出类型，与 main:graph / main:impl 帧循环骨架不重叠；触发点 = main() 142/120 代码行、认知 22/15
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_rtgi.cppm"  # RTGI 装配数据准备分区（实例颜色/几何表 + gridParamsFrom），自 main:impl 拆出（该文件顶到 500 行代码上限；判据 = 只吃 registry/AssetTable 吐烘焙输入，不碰启动流）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_rtgi_grid_bake.cppm"  # 方案 A 拆分（main:rtgi_boot 实测 530/500）：RTGI **网格烘焙驱动**分区（RtgiBakeInput 成形 + 自发光采样/回调注入 + 镜面阶段编排）。缝 = 生命周期阶段「门开时驱动 RtgiBake 一个模块」+ 导入面收窄（rtgi_emissive_bake / rtgi_specular_bake / render_list / frame_draw_list 只此处用）；先例 = 原 main_rtgi_emissive 从 rtgi_boot 拆出（该文件已随方案 A 删除：事后独立自发光烘焙 + mergeFieldPlanes 覆写不再存在）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_rtgi_boot.cppm"  # RTGI **启动期驱动**分区（buildSceneBlas/Tlas + 探针/烘焙/GT 的门开驱动），自 main:impl 拆出（债-164 加 RT 原点后 main:impl 508 > 500；判据 = 生命周期阶段「门开时按固定时序驱动四个 RTGI 模块」+ fail-fast，与 main:rtgi 的"数据整形"、main:impl 的"主启动流"失效形态互不重叠 → 文件头）。方案 A 起自发光场前置并入 runRtgiGridBake 的 RtgiBakeInput（回调注入），网格烘焙驱动拆到 main_rtgi_grid_bake.cppm，main:rtgi_boot 回到有余量
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_skinned_boot.cppm"  # 骨骼动画 C1 动态 BLAS 启动装配分区（逐蒙皮实例建 BLAS + animation/rtgi/dynamic_tlas 准入合同），自 main:rtgi_boot 拆出（加本函数后 499/500 贴线；判据 = 生命周期阶段「实体注册后、TLAS 前，只产动态 BLAS」+ 输入输出「registry+AssetTable+RtAssembly → 抛或 BLAS」，与 rtgi_boot 的「驱动 TLAS/探针/烘焙/GT 那串」失效形态不重叠 → 文件头）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_startup.cppm"  # 启动前置分区（四份 lua 加载 + 尺寸契约 + 建窗 → StartupConfigs / PreWindow），自 main:impl 拆出（拆掉 main:graph 后 main:impl 仍 408/500 且 main() 顶在 120 行上限，按阶段抽的 helper 需要落点；判据 = main.cppm 早已把这五个函数成组 export、PreWindow 注释即"启动前置产物"，本刀接口面零新增）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_graph.cppm"  # 渲染意图图分区（render_graph.lua 加载 + 六个装饰失败出口 + compileRenderGraph），自 main:impl 拆出（该文件已顶到 500 行代码上限，实测 499/500，且 main() 单函数顶到 120 行上限；判据 = 吃 RgGraphDesc / 吐 CompiledGraphResult 的一族，与"进程怎么活起来"无交集）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_meshlet_graph.cppm"  # S4b-3b 两段图编译的终图阶段（早图 C1 / 终图 Renderer + 图像 slot 兼容核对），自 main:impl 拆出。缝 = 生命周期阶段 + 输入输出（只吃配置/能力/registry/服务/早图，吐终图或抛，不碰设备/窗口）；触发点 = main() 实测 120/120 代码行红线，按阶段拆不压行数
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_scene.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_scene_fsr.cppm"  # main:scene_fsr —— FSR 装配接线（生效判据 / 申报 / 抖动 / 时域互斥）。缝 = 职责边界：本分区只回答「FSR 这一路接不接」，与 main:scene 的「按依赖序装配对象」不同轴；触发 = 主接口拆片后 main_scene.cppm 涨到 503/500 代码行，按职责拆出而非压行数（2026-12-28）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_scene_cull.cppm"  # main:scene_cull —— GPU 剔除候选表（registry 三组件 → 表）+ GpuCull 分配 + 静态 DGC 门/条目数快照。缝 = 职责边界：本分区回答「从 ECS 抽候选表并把剔除器/DGC 快照装配好」（失效 = 抽错/漏抽），与 main:scene 的「按依赖序装配设备对象」不同轴；触发 = 阶段 1 接入 upscale 节点后 assembleBackEnd 函数体 105 > 100 且 main_scene.cppm 贴 500 文件红线，按职责整体拆出而非压行数（2026-12-30）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_fsr_node.cppm"  # main:fsr_node —— 阶段 1 上采样节点的装配层接线（registerFsrBody：图事实 `upscale`/自家 8 pass → 节点体登记；阶段 4b 起训练分支迁 kdxsub_training，本分区不 import 训练模块）。缝 = 职责边界（节点接入 vs main:scene_fsr 的「FSR 接不接」判断），且不被 main:scene 显式 import（声明在 contract_render_backend，照 main:hi_z 先例），守住 main_scene/main_scene_fsr 的 import 闭包预算
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_fsr_node_ensure.cppm"  # main:fsr_node_ensure —— ensureUpscaleOutSlot（tonemap 条目先领 upscale_out sampled 槽）。缝 = 职责边界（启动期 ensure 槽 vs 节点体登记）；触发 = main:fsr_node 闭包 60/60（阶段 3B-2b-2b 需加载 GT），graph_rt_spec 只属 ensure 槽，按既有两条职责拆出
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_ao.cppm"  # main:ao —— AO 单生产者槽装配接线（rtao / gtao_upsample 互斥条目 + GTAOTraceBody 登记）。缝 = 职责边界：本分区只回答「AO 两条互斥实现哪条落图、条目与节点体怎么接入」，与 main:scene 的「按依赖序装配后处理链与执行器」不同轴；触发 = 批 2B 接 GTAO 后 main_scene.cppm 实测 506/500 代码行，按职责拆出而非压行数（2026-12-29）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_ssgi.cppm"  # main:ssgi —— SSGI trace 节点体登记（registerSsgiTraceBody：图事实判据 + 按名领槽）。缝 = 职责边界：本分区只回答「gi.ssgi 落图后 SsgiTraceBody 怎么登记」，与 main:scene 的「按依赖序装配后处理链与执行器」不同轴；触发 = 批 3B 接线写进 main_scene.cppm 会顶破 500 行红线（实测 483/500），按职责拆出而非压行数（2026-12-29）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_di.cppm"  # main:di —— 光栅直接光 Tiled 剔除节点体登记（registerDiTileCullBody：图事实判据 + 按名领 Hi-Z 槽 + buffer active 态核对）。缝 = 职责边界：与 main:ssgi/main:ao 同一条拆法，只回答「di.raster 落图后 DiTileCullBody 怎么登记」，守住 main_scene.cppm 500 行红线（2026-12-29）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_hi_z.cppm"  # main:hi_z —— 共享 Hi-Z 金字塔装配层接线（ensureLightHiZSlot：light binding 85 槽先于 addLightEntry 领 + registerHiZBody：图事实判据节点体登记）。缝 = 职责边界：与 main:di/main:ao/main:ssgi 同一条拆法，只回答「共享 hi_z 在装配层怎么接入」；触发 = 阶段 3 批 3B 接线后 main_scene.cppm 实测 508/500 代码行，按职责拆出而非压行数
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_static_point_shadow.cppm"  # main:static_point_shadow —— 静态点光八面体阴影图集启动期烘焙的装配层接线（docs/raster_di_plan.md 阶段 2 批 2B）：收集灯记录 + 静态 mesh/transform FNV 指纹 + 取 TLAS 槽/rtOrigin → 调 kdxgfx 的 runStaticPointShadowBake。缝 = 职责边界（输入快照成形 vs GPU 烘焙/缓存），且 main_di 闭包 59/60 无余量、main_rtgi_boot 只经 :contract_rtgi 调用不新增 import
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_material_debug.cppm"  # main:material_debug 分区：A3d-1 材质标定 debug 视图的启动期装配（图事实→material_debug RT 双槽→MaterialDebugPass 登记）。拆的判据 = 职责边界（可受门关闭的 debug 片段装配 vs main:scene 后处理链/后端主干），并使 main_scene.cppm 回到 500 代码行红线内
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_vfx.cppm"  # main:vfx 分区：VFX 特性的一整段装配（运行时 + GPU 池 + vfx_sim/vfx_draw 节点体 + preRenderList 帧槽（renderlist 之前，点光同帧）；门 = 终图里有 vfx_sim pass）。拆的判据 = 职责边界（装配 VFX 设备对象 vs main:scene 主干的后处理链/执行器装配），并使 main_scene.cppm 回到 500 代码行红线内
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_scene_entities.cppm"  # scene.lua → 实体那一族（module main:scene_entities）：物理形状推断/刚体挂载/模型与预设 entity 注册/灯 entity 注册/脚本模板捕获，自 main:scene 拆出（G1 bloom 接线后实测 514 > 500 代码行）。缝 = 本单元回答"实体怎么进 registry"，main:scene 回答"渲染后端怎么拼起来"；入口 registerSceneEntities 的声明仍在主接口，纯搬移（非注释行多重集差 0）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/physics/main_physics.cppm"  # 物理启动期装配分区（刚体世界 + 脚本 system 的 on_start），自 main:impl 拆出（合并 restir-standard 后 main:impl 508 > 500；判据 = 生命周期阶段「实体注册之后、后端装配之前把 ECS 事实交给 Jolt」，与 main:impl 的主启动流、main:scene 的实体注册/后端装配失效形态不重叠 → 文件头）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_assets.cppm"  # 资产上传 + 逐资产/逐光源管线条目烘焙分区（A0/A1/A2 + env + C1 + 克隆 + light 条目），自 main:scene 拆出（该文件已顶到 500 行代码上限，实测 500/500；缝在"资产驱动 vs 图形态驱动"的数据流上，判据 → main_assets.cppm 文件头）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_placement_catalog.cppm"  # sidecar 资产元数据（size/groupId）→ CellMap 摆放目录的分区（`main:placement_catalog`），自 main:assets 拆出（加资产组后实测 468/500 代码行，先拆再改）。缝 = 产物只有子系统消费（ctx 目录 + 读数），与上传/烘焙的失效形态不同轴；⚠ 阶段 3a 删除了全仓无调用点的 wireSubsystemsAfterAssets 挂点：本函数当前无接线（本体与测试保留，留待后续单独接线并做 A/B 画面锚），主路径不 import。🔴 asset id 是**逻辑 id = 模型首现序**（cell_map 的历史口径），成员表 primAssets 映射物理图元；单图元场景两者相等 ⟹ 旧日志逐位不变
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_gi.cppm"  # GI 链节点体登记与装配分区（对照臂四条 / 实验臂 restir 四条），自 main:scene 拆出（该文件 465/500，而 ReSTIR 第 3 段要往 registerRestirProduction 再加一条节点体登记；缝 = **被测对象是不是 GI 的时域/探针语义**——本单元每个 throw 都判 GI 的蕴含关系，main:scene 的每个 throw 判后端装配顺序，两类失败无一条重合；判据 → main_gi.cppm 文件头）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/main_subsystem_contract.cppm"  # 通用子系统身份与启动 profile 契约分区接口（ActiveSubsystems / StartupProfileSelection / StartupProfileState / resolveSubsystemStartupProfile / subsystemShaderHotReloadAllowed）；从 main.cppm 拆出，缝 = 子系统身份+启动 profile 选择/查询这一族中性契约 vs 启动流/挂点/渲染/编辑器 API；直接触发 = main.cppm 加 playground profile 字段后实测 506/500 代码行，拆完主接口 export import 转出口、既有 importer 零改动
    "${CMAKE_CURRENT_SOURCE_DIR}/app/registry/main_subsystems.cppm"  # 通用子系统生命周期挂点分区（module main:subsystems）：主路径只调中性阶段函数，阶段 3a 起唯一汇总静态 SubsystemHooks 表（cellmap/playground/training/audio），按 registry ctx 的 ActiveSubsystems 分发（按表遍历 × contains × 回调非空，不再写字符串 if）；启动期 profile 选择先经 validateSubsystemHookIds 对账再按表调 startupProfile。拆的判据 = 职责边界（通用注册表/挂点分发 vs 各子系统的业务实现），只允许本分区 import 子系统实现分区。阶段 3b 起 registry zone 同时持第二张静态表 kRendererFeatureHooks[]（渲染特性节点体登记 hooks，定义 rendererFeatureHooks()），均显式表序驱动、无全局构造自注册
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_wiring.cppm"
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_map.cppm"  # P2b-2c：CellMap 编辑器的**唯一**引擎侧接线（main:cell_map）——旧 4×4 编辑器路径已删除；缝 = 接线（通道/首版/帧首 drain/view 选中投影）vs 交互驱动（main:cell_map_ui）vs 无头脚本（main:cell_map_probe）vs wx 控件（game/editor/editor_cell_panel），失效形态不同轴。driver/probe/静态三形态共用帧首 drain；声明 cellmap 子系统才由 main:subsystems 的通用挂点分发，文档缺失/解析失败启动期响亮报错
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_map_doc.cppm"  # 阶段 3a：CellMap 文档读取/解析/换场预检分区（module main:cell_map_doc；kCellMapPath / cellMapConfigPath / cellMapDocPresent / loadInitialCellMapAt / precheckCellMapDoc，纯 CPU）。缝 = 职责边界（doc 装载解析/预检 vs main:cell_map 的会话/池/drain 接线 vs main:cell_style 的渲染投影；触发 = main_cell_map 加 SubsystemHooks 描述符后实测 538/500 代码行，按职责拆出而非压行数）；行为逐位保留，判据 = test_subsystem_hooks 源码树对账 + 既有 cellmap 测试
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_map_ui.cppm"  # P2b-2b：CellMap 交互驱动（main:cell_map_ui）——把 wx 面板命令与鼠标射线翻成 CellMapSession 命令并发布 doc/view；与 main:cell_map 的「通道接线」、main:cell_map_probe 的「无头脚本」失效形态不同轴（命令没到 vs 通道断 vs 帧号写错），不 import 待删的旧网格探针
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_map_camera.cppm"  # main:cell_map_camera：CellMap 编辑器的相机输入控制权分区（声明 cellmap 时注册 CameraControlHook，读 InputActions 经通用 applyCameraActions 消费、FollowRigActionGate active 时让位给试玩跟随 rig）。拆的判据 = 职责边界（相机输入 owner 注册 vs 文档/会话/风格/驱动接线；与 subsystem_playground 的 hook 同构互斥），直接触发 = main_cell_map.cppm 加 hook 后实测 505/500 代码行
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_map_control.cppm"  # main:cell_map_control：交互驱动的**控制车道**分区（意图/命令/会话操作/观测发布）。拆的判据 = 职责边界（控制准入与执行 vs 鼠标/gizmo/拾取交互），直接触发 = main_cell_map_ui 实测 537/500 代码行；成员定义住同模块另一分区，类声明仍在 main:cell_map_ui
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_style.cppm"  # P5：CellMap 基础风格 doc → 渲染器运行期状态的唯一单向适配层（main:cell_style）——基线捕获 + hot 字段投影（SceneEnv/Light/SceneVisibilityPolicy）+ postCamera 隐藏槽位投影（HiddenObjectSlots）+ 环境来源切换 needsReload 归因；kdxapp 组合根，kdxscene/kdxgame 零互 import
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/cellmap/main_cell_map_probe.cppm"  # P2b-2b：CellMap 无头验收脚本（main:cell_map_probe）——KDX_EDITOR_PROBE 四段 cell-* 脚本 + 每步 doc/view 发布与验收日志；与旧网格探针互不依赖（不 import Probe/ProbeStep/driveProbe），P2b-2c 删旧时零牵动
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/play/main_play.cppm"  # P3-play：村庄试玩的**引擎接线**分区（main:play）——play.lua 存在性开关 + 严格解析、池槽→实体、挂 AnimationState、每帧写主角 Transform、E 交互换宝箱 clip、postCamera 帧槽（既有槽则串接不覆盖）。拆的判据 = 生命周期阶段 + 职责：规则住 kdxgame 的 mesh_play（纯值，可离线钉），本分区只做「配置→ECS 事实→帧槽」；失效形态是「接线时序/池认不出/组件没挂上/帧槽被占」，与「判错一格」不同轴。无 play.lua = 一行都不做（village / mesh_cell 旧锚逐字节不变就是这条的判据）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/audio/main_audio.cppm"  # 音频生命周期挂载点分区（main:audio，阶段 3a 迁入 app/subsystems/audio/ 并导出 audioSubsystemHooks）：audio.lua 门关零副作用；经 audio_host 挂载动态库插件、把 GameEventQueue/AudioHost 放进 ctx 并把更新串到 postCamera 尾部（必须在 wirePlay 之后，同帧玩法事件→音频）。失效形态 = 动态库/设备/文件失败时回滚不挂载，不阻断游戏与渲染
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_rpc.cppm"  # RPC 生命周期分区（main:rpc）：app 持久的插件宿主 + 场景 provider 单槽 + /quit 分流；diagnostics.rpc 门关零 dlopen/零线程。从 main:scene_host 拆出 = 它已顶 500 行护栏，且这是独立职责（跨场景调试面 vs 场景记账/裁决）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_mode.cppm"  # 模式宿主（main:mode）：持 ModeStack + ControlDispatcher，帧边界 drain 协议的外壳模式命令（进入/停止试玩、返回编辑器）→ dispatcher 准入 → Start 前查已装载 PlayScript → 应用栈 → 发布模式观测 → 清本帧 InputActions → 退出试玩时 PlayScript::reset 丢弃运行态。拆的判据 = 职责（模式事实的接线 vs 编辑器交互驱动 main:cell_map_ui vs wx 控件 game/editor/editor_cell_panel）；无 EditorProtocol 的路径不创建它，行为不变
    "${CMAKE_CURRENT_SOURCE_DIR}/app/runtime/main_imgui_wiring.cppm"  # P2b-2d：编辑器 ImGui 宿主装配分区（main:imgui_wiring）——InputFilter.consume / Renderer 帧末钩子 / 编辑器叠加层绘制回调；宿主实现与三向箭头绘制在 game/editor 的 editor_imgui（editor::imgui），app 只接线、零 ImGui 类型
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/main_wx.cppm"  # wxWidgets 外壳分区（wxFrame + 视口 + 操作面板 + 引擎线程）；无 wx 构建时退化成拒绝入口
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/wx_wayland.cppm"  # 原生 Wayland 视口桥主接口（聚合 iface + impl 两个分区）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/wx_wayland_iface.cppm"  # 原生 Wayland 视口桥接口分区（WaylandViewport / WaylandHost 声明，零 GTK 头）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/wx_wayland_impl.cppm"  # 原生 Wayland 视口桥实现分区（GTK Wayland 头只在本 GMF）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/wx_input.cppm"  # wx 键码 → SDL 键码 + 事件投递（wx 外壳专用）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/wx_project_create.cppm"  # 项目大厅目录/地形选择对话框 + 从地形新建项目动作（wx 外壳；main_wx 守 500 行拆出）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/shell/wx_ui_shot.cppm"  # wx UI 自动截图（KDX_WX_UI_SHOT → 顶层控件 gtk_widget_draw → PNG + 视口矩形 sidecar；自 wx_input 按职责拆出守 500 行红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_meshlets.cppm"   # ★1-a1i：簇区间表装配（★1-a1 挂号 ①：装配接线不再塞 main_scene）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_meshlet_mdi.cppm"   # ★M-1a/b：阴影段真 MDI 行表的接线分区（行表 GPU buffer 分配 + 条目烘焙与回填），自 main:meshlets 拆出（拆前 main:meshlets 460/500；判据 = 源码里 ★M-1a 那条分隔线本就把这块自成一段，四个函数不引用该分区任何文件内符号，与「簇 buffer 环 + 逐簇条目」的事实面不重叠）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_meshlet_tables.cppm"  # ★18-B2：簇轴「建表半区」分区（区间表 + 阴影 LOD 表），自 main_meshlets 拆出（500 行红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_shadow_proxy.cppm"    # N10 P2：阴影代理钉段表装配分区（读 MustL0 段 + texel 门读数表），自 main:meshlet_tables 拆出（同款 500 行红线）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/render_features/main_shadow_lod.cppm"      # ★18-B2：阴影簇路径**选级表**（MeshletShadowLodTable）的逐模型扫描 / 成本表 / 逐资产对账 / 生效分区，自 main:meshlet_tables 拆出（拆前实测该文件 441/500 代码行，而近级 c0 分立 D 这一步还要往里加第二遍扫描 + 第二张成本表 + 第二套反查表；缝 = **输入面不同**：选级表按选级 D 重复扫同一份产物、区间表根本不认识 D，两类失败无一条重合 → main_shadow_lod.cppm 文件头。拆后本单元实测 223/500）
)


# ── 阶段 4a：子系统 shared library 编译清单（模块—目标边界拆出；文件仍在 app zone）──
# 两份清单各对应一个独立 CMake 目标：静态契约库 kdxsub_contracts（纯类型、零 out-of-line
# 符号）与共享库 kdxsub_playground（shader_playground 实现模块）。缝 = 模块—目标边界：
# 可被独立/外部模块 import 的契约与子系统实现必须脱离 main:* 分区；文件仍住原目录，
# 按下方 KDX_DIR_LIST_PAIRS / KDX_DIR_ZONE_PAIRS 登记层根与 zone 表（不搬家）。
set(KDX_SUB_CONTRACT_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/subsystem_camera_contract.cppm"  # 阶段 3a：子系统与核心相机所有权交互的纯契约（CameraPoseTicketOwner / FollowCameraState；自 main:contract_startup 原样搬出）。缝 = 契约下沉（main:* 分区不能被独立/外部模块 import，而 subsystem_playground / main:cell_map_camera / main:cell_style / main:play 都要认识这两枚 ctx 类型）；对外面 = 两枚 struct，消费方 = 上述子系统 + main:scene_world / main:mode / main:wiring（经 contract_startup shim 零改动）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/contracts/subsystem_hooks.cppm"  # 阶段 3a：子系统静态生命周期描述符 SubsystemHooks（全部窄函数指针字段、无 std::function/无全局构造自注册；id 必填，其余默认 nullptr）。缝 = 契约下沉 + 注册点类型化（main:subsystems 从字符串 if 退化为静态表遍历）；对外面 = SubsystemHooks 及各回调别名，消费方 = 各子系统描述符导出 + main:subsystems 唯一静态表 + tests/test_subsystem_hooks.cppm；不 import uploaded_assets/vk_renderer/shader_registry/audio_config（afterRenderer 收窄、AfterAssets 删除，守闭包 ≤60）
)
set(KDX_SUB_PLAYGROUND_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/playground/subsystem_playground.cppm"  # shader_playground 子系统实现模块（module subsystem_playground，阶段 4a 独立模块）：承接默认运行 profile 解析/投影（playground.lua → 场景档名/anchor/rtgi_di）+ `/camera` 相机命令语义（锚点 profile 下 409 且不注册交互相机 hook）（旧 debug_rpc_camera 整体迁入；rpcCameraPoseJson 唯一编码住 kdxbase camera_rpc，wirePlaygroundSubsystem 装配 CameraRpcService 并做 cellmap/playground 相机所有权过渡判据），由 main:subsystems 按声明名调用；清单驱动 shader 热重载机制在公共内核 kdxframe，本模块只承接开关/锚点约束
)

# ── 阶段 4b：training 子系统共享库编译清单（模块—目标边界拆出；文件仍住原 base/frame/app zone）──
# 三份清单同属 kdxsub_training SHARED（KDX_TRAINING=ON 才建目标；OFF 仍登记 ⟹ 清单/唯一性/zone
# 闸门保持）。为什么拆三份：base/frame/app 各自层根与 zone 表不同（KDX_DIR_LIST_PAIRS /
# KDX_DIR_ZONE_PAIRS 逐清单映射），同层归属闸门与分层规则才能用同一份解析。训练配置/数据集/
# 拆分与训练契约生成物从 kdxbase 移出、训练节点体/附件规格工厂从 kdxframe 移出、描述符从
# main:training 独立成 subsystem_training；训练特征体登记再拆一模块 `training_feature_body`
# （守新单元闭包 ≤60）。Stage 5 起训练附件名/工厂（training_graph_attachments）与 buffer
# 登记/屏障（training_buffer_registration / training_buffer_barriers）全归本库。
set(KDX_SUB_TRAINING_BASE_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/training_contract_types_generated.cppm"  # 阶段 3B-2a dev-only 训练 loss 段 buffer 元素契约（TrainingPixel/TrainingScalar/TrainingAccumCell；training_contract.slang 经反射生成，GPU StructuredBuffer 共用；Stage 5 债-242 从 kdxbase 移入训练目标归属，文件仍住 kdx/generated，生成器不受 KDX_TRAINING 控制）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/training_compute_push_types_generated.cppm"  # Stage 6（债-242）：训练 14 枚 compute shader 的 push struct 契约（自基础 compute_push_types_generated 拆出，disjoint 名单；生成器不按 KDX_TRAINING gating，OFF configure 仍生成/校验，本模块只编进训练目标）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/training_compute_exec_metadata_generated.cppm"  # Stage 6（债-242）：训练 14 枚 compute shader 执行元数据（shader 键→entry/stage/numthreads/pushStruct/字段表；唯一符号前缀 TrainingCompute；经编译器注册表登记，基础生成物不再含训练条目）
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/training_compute_bindings_generated.cppm"  # Stage 6（债-242）：训练 14 枚 compute shader binding 名→号表（唯一符号前缀 TrainingCompute；运行时 makeMappedCompute 走 extraTables 显式传表，编译器经注册表查）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/training_dataset.cppm"  # dev-only 训练数据加载接口（gt-dynamic-seq-v1 manifest + KDXRAW01：GT 单帧/多帧窗口 + 四输入帧；kdxbase 零设备；拆的判据 = 值类型/声明 vs JSON/IO 解析体，解析住 :impl）。阶段 4b 起编入 kdxsub_training
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/training_dataset_impl.cppm"  # 同上实现分区（manifest 单次装载 + GT 单帧/窗口共享校验 + 输入帧规格表/半精度解码/有限 fail-fast；half→float 吃 raw_image::rawHalfToFloat 单源）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/training_split.cppm"  # dev-only 训练/留出划分列表接口（外置 gt-split-v1，不改 gt-dynamic-seq-v1 schema；kdxbase 零设备）：严格解析/归一化/留出隔离 + 查询 helper；拆的判据 = 值类型/声明 vs JSON 解析体
    "${CMAKE_CURRENT_SOURCE_DIR}/base/upscale_training/training_split_impl.cppm"  # 同上实现分区（根键白名单/非空数组/相对路径/归一化去重/train-validation 重叠 fail-fast）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/training_config.cppm"  # 阶段 4b：dev-only `training.lua` 配置纯值类型 + loadTrainingConfig 声明（自 runtime_config/runtime_config_training 迁出；接口闭包不含 Lua 解析 → 描述符模块守 60 预算）
    "${CMAKE_CURRENT_SOURCE_DIR}/base/config/training_config_impl.cppm"  # 同上实现分区（training_config:impl）：严格解析体（Lua 角色/键白名单/值域/optimizer 跨键约束，逐字自 runtime_config:training 迁入）
)
set(KDX_SUB_TRAINING_FRAME_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/training_graph_attachments.cppm"  # Stage 5（债-242）：训练图自持附件名/格式常量 + pass 名常量 + 14/19 图像附件规格工厂（自 render_graph_contracts / render_graph_training 迁入；frame 层可被训练 app 向下 import，仅依赖 kdxstd+render_graph）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/training_pass.cppm"  # 阶段 3B-2a/3B-2b-1/3B-2b-2b/阶段 4 dev-only 训练 loss+反向段节点体接口（只声明 registerTrainingBodies，装配层闭包零增长）：图里有 training_* pass 时登记节点体，门关 = 零构造
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/training_pass_runtime.cppm"  # 同上（接口分区 :runtime）：训练运行时构造期装配（GT/prev GT/velocity 校验 + host-visible buffer + 切片 3a GPU-only 定点累加 buffer + 描述符槽 + 14/19 图附件 ensure + 线性 clamp sampler/参数缓冲只读槽）。P4-B2 删除 5 条 recipe 反向 pass 专属手抄槽（通用体按 desc 从 RT 缓存/图事实解析）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/training_pass_shaders.cppm"  # 同上（接口分区 :shaders）：保留专用 pass 的 shader object 烘焙 + P4-B2 通用 RecipeBackwardBody（按 RgComputeExecutionDesc 解槽/建相位 shader/写反射 push + 从编译图展开活跃 recipe 反向体登记）。拆的判据 = 职责边界（shader 烘焙/通用反向体 vs 资源装配/保留专用节点体）
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/training_pass_prev_out.cppm"  # 同上（接口分区 :prev_out）：切片 3a 时间维 warp 转置 adjoint 三 pass（clear/adjoint/finalize）节点体录制。拆的判据 = 职责边界（K>1 prev-out 历史 seed 的旁路数据流 vs :impl 的 K=1 反向链）+ :impl 行数余量
    "${CMAKE_CURRENT_SOURCE_DIR}/frame/upscale/training_pass_impl.cppm"  # 同上（导出分区 :impl）：保留专用节点体（upload/loss/reduce/dparams/temporal）录制 + 图事实判据/形态对账/登记装配；5 条 recipe 反向体在 :shaders 通用体。P4-B2 分区声明用 export module（不 import 主接口）守住 import 闭包 60 预算
)
set(KDX_SUB_TRAINING_APP_MODULE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/subsystem_training.cppm"  # 阶段 4b：training 子系统 app 侧静态描述符（module subsystem_training，编入 kdxsub_training SHARED；自 main:training 分区独立）：trainingSubsystemHooks（afterRenderer/loadConfig/registerGraphExtensions 三个回调声明，实现住分区）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_feature_body.cppm"  # 同上（独立模块，守新单元闭包 ≤60）：训练节点体登记面——prepareTrainingFeatureSharedStates（共享 parity/optimizer 进 ctx）+ registerTrainingFeatureBodiesForGraph（registerFsrBody 之后加载 GT 并 registerTrainingBodies）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_graph_extension.cppm"  # 同上（Stage 2，债-242）：训练图扩展注册薄接口（只声明 registerTrainingGraphExtensions；不把特性编译器闭包带进调用方）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_graph_extension_impl.cppm"  # 同上（实现分区 :impl）：训练自持图扩展描述符——upscale.train feature/loss schema/意图与 backprop 种子/资源登记/plan 脚本/命名能力位/词表
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_graph_vocabulary.cppm"  # 同上（Stage 3，债-242）：训练自持 Lua 图词表（附件/pass 名 + 特性 id；compute state 复用 training_pass_states），经扩展注册供 prelude 运行期追加
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_buffer_registration.cppm"  # Stage 5（债-242）：训练图 buffer 附件字节数登记（GT/prev GT/velocity/scalar/dparams/accum 6 枚；自 render_graph_training 迁入，读训练生成物 sizeof 单源）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_buffer_barriers.cppm"  # Stage 5（债-242）：训练图外部 buffer 屏障规则（GT/prev GT/velocity 上传 + accum 三跳；自 render_graph_assembly_buffers 迁入）+ 经 RgGraphExtensionDesc::externalBufferBarriers 注册的合并回调
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_view_catalog.cppm"  # Stage 4（债-242）：训练自持数学视图声明表（19 Image + 6 Buffer + temporal 两态 span）+ trainingViewCatalogExtension（经扩展 onRegister 登记进 math_view_catalog）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_recipe_catalog_rcas.cppm"  # 同上（训练 recipe 数据 1/3）：rcas 参考臂 5 条 BoundaryOpSpec + rcas recipe（门牌 1）+ 3 条 loss/reduction 声明（@recipe-data 标记区）
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_recipe_catalog_mask.cppm"  # 同上（训练 recipe 数据 2/3）：pass5/6 遮罩 seed 链 reactivity / instability recipe（门牌 2/3）+ 13 条边界适配器
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_recipe_catalog_accum.cppm"  # 同上（训练 recipe 数据 3/3）：pass7 双伴随 accum / accum_lr recipe（门牌 4/5）+ 6 条边界适配器
    "${CMAKE_CURRENT_SOURCE_DIR}/app/subsystems/training/training_recipe_catalog.cppm"  # 同上（训练 recipe 目录顶层组合）：按 rcas → mask → accum 拼成 trainingRecipeCatalogExtension（经扩展 onRegister 登记进 math_recipe_catalog）
)

# ── 归属完整性闸门（configure 期，违反即 FATAL_ERROR）────────────────────
# 新增 .cppm 后若忘了登记到某个库，这里**点名报错**。刻意不用「GLOB 后减掉已登记」
# 的老做法：那时新文件会静默落进 kdx，而现在 kdx 只该有 main* —— 静默落进去等于
# 把一个 Vulkan 模块编进入口，错误一路漂到链接期才炸，且症状与真因无关。
# 「忘登记」在这里是**响亮失败**，这比任何默认落点都安全。
# 🔴 **递归 GLOB**（2026-11-12 分层目录搬迁刀 0）：原先只 glob `kdx/*.cppm` +
# `kdx/generated/*.cppm`，模块搬进子目录后这道闸门**就看不见它们了**——忘登记的新文件
# 落在子目录里既不进磁盘清单、登记面也不含它，数量比对两边一起少一个 ⟹ 照样相等、照样绿。
# 那是"加了东西反而让判据失效"的形态（同 AGENTS 红线 3 的 layoutDrift 教训）。
# 本刀落地时实测过一次：旧 glob + 已搬 85 个文件 → configure 当场 FATAL「磁盘 215 / 登记 300」，
# 这条 FATAL 本身就是判据还在响的证据。
file(GLOB_RECURSE KDX_ALL_MODULE_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cppm")
set(KDX_REGISTERED_MODULE_FILES
    ${KDX_BASE_MODULE_SOURCES} ${KDX_GFX_MODULE_SOURCES}
    ${KDX_SCENE_MODULE_SOURCES} ${KDX_FRAME_MODULE_SOURCES}
    ${KDX_GAME_MODULE_SOURCES} ${KDX_EDITOR_MODULE_SOURCES}
    ${KDX_APP_MODULE_SOURCES}
    ${KDX_SUB_CONTRACT_MODULE_SOURCES} ${KDX_SUB_PLAYGROUND_MODULE_SOURCES}
    ${KDX_SUB_TRAINING_BASE_MODULE_SOURCES} ${KDX_SUB_TRAINING_FRAME_MODULE_SOURCES}
    ${KDX_SUB_TRAINING_APP_MODULE_SOURCES}
    ${KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES} ${KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES})
# ── 模块 → 目标唯一性闸门（configure 期，先于任何去重）────────────────────
# 旧写法 list(REMOVE_DUPLICATES) 会把同一文件被两份清单登记**吞掉**——于是「一个模块只编
# 进一个目标」只能靠人看清单（阶段 4 shared library 的硬前提）。逐文件在全部清单来源里数
# 出现次数，>1 即 FATAL 点名（同一清单内重复也算）。
set(_kdx_module_list_vars
    KDX_BASE_MODULE_SOURCES KDX_GFX_MODULE_SOURCES KDX_SCENE_MODULE_SOURCES
    KDX_FRAME_MODULE_SOURCES KDX_GAME_MODULE_SOURCES KDX_EDITOR_MODULE_SOURCES
    KDX_APP_MODULE_SOURCES KDX_SUB_CONTRACT_MODULE_SOURCES KDX_SUB_PLAYGROUND_MODULE_SOURCES
    KDX_SUB_TRAINING_BASE_MODULE_SOURCES KDX_SUB_TRAINING_FRAME_MODULE_SOURCES
    KDX_SUB_TRAINING_APP_MODULE_SOURCES
    KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES)
set(_kdx_seen_module_entries "")
set(_kdx_duplicate_module_entries "")
foreach(_mod_listvar IN LISTS _kdx_module_list_vars)
    foreach(_f IN LISTS ${_mod_listvar})
        string(FIND "|${_kdx_seen_module_entries}|" "|${_f}|" _seen_pos)
        if(NOT _seen_pos EQUAL -1)
            list(APPEND _kdx_duplicate_module_entries "${_f}（重复登记于 ${_mod_listvar}）")
        else()
            string(APPEND _kdx_seen_module_entries "|${_f}")
        endif()
    endforeach()
endforeach()
if(_kdx_duplicate_module_entries)
    string(REPLACE ";" "\n    " _pretty_dups "${_kdx_duplicate_module_entries}")
    message(FATAL_ERROR
        "同一 .cppm 被多份模块清单重复登记（每个模块必须恰好属于一个目标/库）：\n"
        "    ${_pretty_dups}\n"
        "请只保留职责归属正确的那一处；模块→目标唯一性是阶段 4 shared library 的前提。")
endif()
set(_unregistered "")
foreach(_f IN LISTS KDX_ALL_MODULE_FILES)
    get_filename_component(_abs "${_f}" ABSOLUTE)
    if(NOT _abs IN_LIST KDX_REGISTERED_MODULE_FILES)
        list(APPEND _unregistered "${_f}")
    endif()
endforeach()
if(_unregistered)
    string(REPLACE ";" "\n    " _pretty "${_unregistered}")
    message(FATAL_ERROR
        "以下 .cppm 未登记到任何引擎模块清单（kdxbase/kdxgfx/kdxscene/kdxframe/kdxgame/kdxeditor/kdx/kdxsub_contracts/kdxsub_playground/kdxsub_training_base/kdxsub_training_frame/kdxsub_training_app/kdxsub_graph_contracts/kdxsub_graph_compiler）：\n"
        "    ${_pretty}\n"
        "请把它加进 kdx/CMakeLists.txt 中职责归属正确的那一份清单。新增模块时先问"
        "「它需不需要 Vulkan 设备」——不需要的进 kdxbase（该层保证无设备可测）。")
endif()
list(LENGTH KDX_ALL_MODULE_FILES _n_all)
list(LENGTH KDX_REGISTERED_MODULE_FILES _n_reg)
if(NOT _n_all EQUAL _n_reg)
    message(FATAL_ERROR "模块归属数量不符：磁盘上 ${_n_all} 个，登记 ${_n_reg} 个（清单里有文件已不存在？）")
endif()

# ── 目录 ↔ 清单一致（刀 0 新增的**第二份事实**）───────────────────────────
# 动机不是"整齐"：清单说你在 kdxbase、目录说你住在 kdx/base/ —— 这是**两条互相独立**的
# 陈述，让它们对账才是判据。在此之前归属只有清单一份事实，登记错库没有任何东西能核对
# （`rules_layers.py` 只在 import 边恰好反向时才抓到，而"错库里没有 import 边"的模块
# 永远不响）。搬完之后，把文件放错目录 = configure 直接 FATAL 点名。
# 目录前缀与清单一一对应（= 各库 + 入口）；`generated/` 例外：那里住反射产物，按产物不按层摆。
# 双 game 子域各占一个库：mesh_editor → kdxgame（游戏领域/doc），editor → kdxeditor（编辑器）。
# 根下散落的 .cppm 没有层归属——FATAL。
set(KDX_DIR_LIST_PAIRS
    "KDX_BASE_MODULE_SOURCES=base"
    "KDX_GFX_MODULE_SOURCES=gfx"
    "KDX_SCENE_MODULE_SOURCES=scene"
    "KDX_FRAME_MODULE_SOURCES=frame"
    "KDX_GAME_MODULE_SOURCES=game/mesh_editor"
    "KDX_EDITOR_MODULE_SOURCES=game/editor"
    "KDX_APP_MODULE_SOURCES=app"
    "KDX_SUB_CONTRACT_MODULE_SOURCES=app"
    "KDX_SUB_PLAYGROUND_MODULE_SOURCES=app"
    "KDX_SUB_TRAINING_BASE_MODULE_SOURCES=base"
    "KDX_SUB_TRAINING_FRAME_MODULE_SOURCES=frame"
    "KDX_SUB_TRAINING_APP_MODULE_SOURCES=app"
    "KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES=scene"
    "KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES=scene")
set(_misplaced "")
foreach(_pair IN LISTS KDX_DIR_LIST_PAIRS)
    string(REPLACE "=" ";" _kv "${_pair}")
    list(GET _kv 0 _listvar)
    list(GET _kv 1 _want)
    foreach(_f IN LISTS ${_listvar})
        file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}" "${_f}")
        string(FIND "${_rel}" "/" _slash)
        if(_slash EQUAL -1)          # 根下散落 = 没认领任何一层
            list(APPEND _misplaced "${_rel}（住在 kdx/ 根下，未落进任何层目录；应住 kdx/${_want}/）")
            continue()
        endif()
        if(_rel MATCHES "^generated/")
            continue()
        endif()
        if(NOT _rel MATCHES "^${_want}/")
            list(APPEND _misplaced "${_rel}（登记在 ${_listvar}，应住 kdx/${_want}/，实际 kdx/${_rel}）")
        endif()
    endforeach()
endforeach()
if(_misplaced)
    string(REPLACE ";" "\n    " _pretty "${_misplaced}")
    message(FATAL_ERROR
        "模块所在目录与它登记的库不一致（目录 = 层，两份事实必须同一句话）：\n"
        "    ${_pretty}\n"
        "要么把文件搬进对应子目录，要么改它登记的清单——别只改一半。")
endif()

# ── 目录 ↔ zone 一致（阶段 1 启用；docs/引擎分层细化_规范.md §1 / §4）────────
# 层内路径必须形如 kdx/<layer>/<zone>/<file>.cppm（第一段 zone 命中本层 KDX_*_ZONES；
# 允许 <zone>/<feature>/... 供将来特性子目录）；generated/ 受控叶区例外。
# 清单变量 → zone 表变量 的映射显式写在这里（单一来源，不按名字猜）。
set(KDX_DIR_ZONE_PAIRS
    "KDX_BASE_MODULE_SOURCES=KDX_BASE_ZONES"
    "KDX_GFX_MODULE_SOURCES=KDX_GFX_ZONES"
    "KDX_SCENE_MODULE_SOURCES=KDX_SCENE_ZONES"
    "KDX_FRAME_MODULE_SOURCES=KDX_FRAME_ZONES"
    "KDX_GAME_MODULE_SOURCES=KDX_GAME_ZONES"
    "KDX_EDITOR_MODULE_SOURCES=KDX_EDITOR_ZONES"
    "KDX_APP_MODULE_SOURCES=KDX_APP_ZONES"
    "KDX_SUB_CONTRACT_MODULE_SOURCES=KDX_APP_ZONES"
    "KDX_SUB_PLAYGROUND_MODULE_SOURCES=KDX_APP_ZONES"
    "KDX_SUB_TRAINING_BASE_MODULE_SOURCES=KDX_BASE_ZONES"
    "KDX_SUB_TRAINING_FRAME_MODULE_SOURCES=KDX_FRAME_ZONES"
    "KDX_SUB_TRAINING_APP_MODULE_SOURCES=KDX_APP_ZONES"
    "KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES=KDX_SCENE_ZONES"
    "KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES=KDX_SCENE_ZONES")
set(_zone_misplaced "")
foreach(_zpair IN LISTS KDX_DIR_ZONE_PAIRS)
    string(REPLACE "=" ";" _zkv "${_zpair}")
    list(GET _zkv 0 _zlistvar)
    list(GET _zkv 1 _zonevar)
    set(_zroot "")
    foreach(_pair IN LISTS KDX_DIR_LIST_PAIRS)
        string(REPLACE "=" ";" _kv "${_pair}")
        list(GET _kv 0 _listvar)
        list(GET _kv 1 _want)
        if(_listvar STREQUAL _zlistvar)
            set(_zroot "${_want}")
            break()
        endif()
    endforeach()
    if(_zroot STREQUAL "")
        message(FATAL_ERROR
            "KDX_DIR_ZONE_PAIRS 的 ${_zlistvar} 在 KDX_DIR_LIST_PAIRS 里没有层根映射")
    endif()
    set(_zone_list ${${_zonevar}})
    foreach(_f IN LISTS ${_zlistvar})
        file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}" "${_f}")
        if(_rel MATCHES "^generated/")
            continue()
        endif()
        if(NOT _rel MATCHES "^${_zroot}/")
            list(APPEND _zone_misplaced
                "${_rel}（不在本层根 kdx/${_zroot}/ 下）")
            continue()
        endif()
        string(REGEX REPLACE "^${_zroot}/" "" _zsub "${_rel}")
        string(FIND "${_zsub}" "/" _zslash)
        if(_zslash EQUAL -1)
            list(APPEND _zone_misplaced
                "${_rel}（直接躺在层根 kdx/${_zroot}/，缺 <zone>/ 段；应住 kdx/${_zroot}/<zone>/…，合法 zone = ${_zone_list}）")
            continue()
        endif()
        string(REGEX REPLACE "/.*$" "" _zone "${_zsub}")
        if(NOT _zone IN_LIST _zone_list)
            list(APPEND _zone_misplaced
                "${_rel}（未知 zone '${_zone}'；层根 kdx/${_zroot}/，法定 zone 表 ${_zonevar} = ${_zone_list}）")
        endif()
    endforeach()
endforeach()
if(_zone_misplaced)
    string(REPLACE ";" "\n    " _pretty "${_zone_misplaced}")
    message(FATAL_ERROR
        "模块所在目录与层内 zone 表不一致（阶段 1 起必须住 kdx/<layer>/<zone>/<file>.cppm）：\n"
        "    ${_pretty}\n"
        "要么把文件搬进合法 zone 子目录，要么改 kdx/CMakeLists.txt 的 zone 表/清单——别只改一半。")
endif()


# kdxcore 的第三方依赖（**故意不含 Vulkan / SDL3 / VMA / imgui**——那层是 kdx 的）
find_package(glm CONFIG REQUIRED)
find_package(EnTT CONFIG REQUIRED)
find_package(httplib CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(libpng CONFIG REQUIRED)
find_package(libjpeg-turbo CONFIG REQUIRED)
find_package(freeimage CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
# Jolt Physics（刚体物理，纯 CPU；kdxbase 的 physics 模块私有链接，头只进实现分区 GMF）
find_package(Jolt CONFIG REQUIRED)
# tinygltf 是 header-only 且该 vcpkg port 不导出 CMake target：find_path 取头文件目录。
# SYSTEM = -isystem——第三方头内警告不进本项目 -Werror 面。
find_path(TINYGLTF_INCLUDE_DIRS tiny_gltf.h REQUIRED)


# NVIDIA Aftermath GPU crash dump（诊断能力，编译期开关；默认关，排查 NV 崩溃时开）
# 用法：just config 前设 KDX_AFTERMATH=ON，或 cmake -DKDX_AFTERMATH=ON
option(KDX_AFTERMATH "Enable NVIDIA Aftermath GPU crash dumps (Linux/NVIDIA only)" OFF)
if(KDX_AFTERMATH AND UNIX AND NOT APPLE)
    set(AFTERMATH_SDK_DIR "${CMAKE_SOURCE_DIR}/../Aftermath")
    target_include_directories(kdxgfx PUBLIC "${AFTERMATH_SDK_DIR}/include")
    target_link_libraries(kdxgfx PUBLIC "${AFTERMATH_SDK_DIR}/lib/x64/libGFSDK_Aftermath_Lib.x64.so")
    target_compile_definitions(kdxgfx PUBLIC KDX_AFTERMATH=1)
endif()
# ── 第三方依赖（分层 find_package，各库只拿自己用得到的）────────────────────
find_package(glm CONFIG REQUIRED)
find_package(EnTT CONFIG REQUIRED)
find_package(httplib CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(libpng CONFIG REQUIRED)
find_package(libjpeg-turbo CONFIG REQUIRED)
find_package(freeimage CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
# tinygltf 是 header-only 且该 vcpkg port 不导出 CMake target：find_path 取头文件目录。
# SYSTEM = -isystem——第三方头内警告不进本项目 -Werror 面。
find_path(TINYGLTF_INCLUDE_DIRS tiny_gltf.h REQUIRED)
find_package(Vulkan REQUIRED)
# loader 守卫（2026-10-02 事故：vcpkg 自 build 的 feature-reduced loader 劫持 RUNPATH
# = 窗口模式 wayland_surface 缺失，headless 免疫故测试全绿）——见文件头注释。
include(${PROJECT_SOURCE_DIR}/cmake/KdxVulkanLoaderGuard.cmake)
find_package(SDL3 CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
# basisu（UASTC 编码 + BC7/BC5 转码，P2c 纹理压缩）。vcpkg port 导出 `basisu::basisu_encoder`
# 静态库，**已含** transcoder 源（v2.1 CMake 的 ENCODER_LIB_SRC_LIST 里有 basisu_transcoder.cpp），
# 不需要另 vendor 一份。头文件在 include/basisu/{encoder,transcoder}/。
find_package(basisu CONFIG REQUIRED)

# ── kdx_basisu_bridge：**C++17 的第三方 glue**（P2c）──────────────────────────
# 🔴 这个目标**不是** C++23、**不是** modules TU，且**必须**如此：
#   · basisu 的 README 明说只支持 C++17，新标准不受支持；
#   · 它的头一旦被任何 `.cppm` 的 GMF include，就会把整套 C++17 头序列化进 BMI，
#     污染整条 import 链（含全部 tests/）。
# 所以它单独一个静态库、单独 `CXX_STANDARD 17`，对外只暴露 `kdx/basisu_bridge.h` 那份
# **C ABI**（`extern "C"` + POD），由 `texture_compress`（kdxbase）作为唯一消费者。
# 与 tinygltf_impl.cpp / vam_impl.cpp 同一族：第三方库的实现单元，写不成模块。
add_library(kdx_basisu_bridge STATIC "${CMAKE_CURRENT_SOURCE_DIR}/basisu_bridge.cpp")
target_include_directories(kdx_basisu_bridge PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(kdx_basisu_bridge PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)
target_link_libraries(kdx_basisu_bridge PUBLIC basisu::basisu_encoder)
# 第三方头（basisu 自身）与它带进来的 zstd 依赖不该吃本项目的 -Werror 面。
target_compile_options(kdx_basisu_bridge PRIVATE -w)

# ── kdx_physics_jolt_bridge：Jolt 的 C ABI 隔离层（刚体物理）──────────────
# 🔴 为什么不直接把 `Jolt::Jolt` 链到 kdxbase：Jolt 的 CMake target 往消费者接口挂
# `-mavx2 / -mfma / -pthread / JPH_USE_*`。这些选项落到 kdxbase 的全部模块 TU 上会
#   ① 与 kdxstd 的 PCM 编译配置不一致 → clang `module-file-config-mismatch`（实测）；
#   ② `-mfma` 改整层浮点收缩行为 → 本仓大量逐位锚点不允许。
# 所以 Jolt 的 include / 编译选项只活在这一个非模块 TU 里，对外 = `physics_jolt_bridge.h`
# 的 C ABI（POD + extern "C"），由 physics:impl 消费。先例 = 上面 basisu 桥接。
add_library(kdx_physics_jolt_bridge STATIC "${CMAKE_CURRENT_SOURCE_DIR}/physics_jolt_bridge.cpp")
target_include_directories(kdx_physics_jolt_bridge PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(kdx_physics_jolt_bridge PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)
target_link_libraries(kdx_physics_jolt_bridge PRIVATE Jolt::Jolt)
# Jolt 头是第三方；它的警告不进本项目 -Werror 面（与 basisu 同口径）。
target_compile_options(kdx_physics_jolt_bridge PRIVATE -w)

# ── kdxbase：整层无设备依赖（闭包不含 kdxvk / VmaRaii / QueueFamilyManager）────
add_library(kdxbase STATIC tinygltf_impl.cpp)
target_sources(kdxbase PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_BASE_MODULE_SOURCES}
)
target_compile_features(kdxbase PUBLIC cxx_std_23)
# GLM 宏清单的唯一来源在**顶层 CMakeLists.txt** 的 `KDX_GLM_DEFINES`（含引入理由与实测成本，
# 债-147）。此处**只引用不重列**——重列就是第二份会漂的副本，而宏不一致对 header-only 的
# glm 不报错、只让某些 TU 静默不受管。
# PUBLIC = 沿 kdxbase→kdxgfx→kdxscene→kdxframe 逐层传递。
# KDX_TRAINING_ENABLED（阶段 4b）：1 = KDX_TRAINING ON（训练子系统/SPV/plan/测试进构建）；
# 0 = OFF（清单登记保留，运行期 subsystems 清单不登记 training；PUBLIC 传递到 kdx/kdx_tests 与
# kdxsub_* 目标，保证 `#if KDX_TRAINING_ENABLED` 各处取值一致）。
target_compile_definitions(kdxbase PUBLIC ${KDX_GLM_DEFINES}
    KDX_TRAINING_ENABLED=$<BOOL:${KDX_TRAINING}>)
# 🔴 刀 4b-0：预设数据档的路径**不在这里定义**。本仓对运行期资源的惯例是"CWD 相对路径 +
# 构建期 copy_if_different"（`cmake/KdxRuntimeAssets.cmake` 头部两行），configs / models /
# skybox / env 全走那条，本档也走（→ 该文件里的 `copy_proc_preset_data`）。
# 引擎侧读的是相对路径常量 `kProcPresetDataRelativePath`（唯一出处在 kdx/procedural_preset_data.cppm）。
# 曾经在这里烘一个 `${CMAKE_CURRENT_SOURCE_DIR}/data/...` 的**绝对路径**，后果是"把 build 目录
# 拷走 / 源码树挪位置 ⟹ 引擎起不来"，而且出厂 bistro 会因为一个它根本不用的调试资产参数
# 多一条启动失败路径（owner 实测：mv 走数据档 → just smoke RC=1）。
# 只有 `kdx_tests` 需要绝对路径（它的 CWD 不是 build/kdx/），先例 = KDX_GATE_LINT_GOLDEN_DIR，
# 定义在 tests/CMakeLists.txt。
target_include_directories(kdxbase SYSTEM PUBLIC ${TINYGLTF_INCLUDE_DIRS})
target_link_libraries(kdxbase
    PUBLIC
        kdxstd
        kdxlogger
        glm::glm
        EnTT::EnTT
        lua_core
    PRIVATE
        httplib::httplib
        nlohmann_json::nlohmann_json
        # 刚体物理（Jolt 5.6；纯 CPU）的 C ABI 隔离层。**不是** Jolt::Jolt：后者的
        # 接口编译选项会撞模块 PCM / 改浮点收缩（理由 → kdx_physics_jolt_bridge 定义处）。
        # 静态库的 PRIVATE 依赖会以 LINK_ONLY 传给最终可执行/测试，所以 tests 不需要
        # 再 find_package 一次。
        kdx_physics_jolt_bridge
        PNG::PNG
        libjpeg-turbo::jpeg-static
        freeimage::FreeImage
        ZLIB::ZLIB
        # P2c 纹理压缩的 C ABI 桥（texture_compress 是唯一消费者）。PRIVATE：C 头不出 kdxbase
        # 的链接面，但 include 目录要 PUBLIC 传下去——texture_compress:impl 的 GMF 要 include 它。
        kdx_basisu_bridge
)
# 桥接的**头**目录必须 PUBLIC（`#include "basisu_bridge.h"` 在 texture_compress:impl 里），
# 而库本体 PRIVATE（C ABI 符号在 kdxbase 里就闭合，消费者不需要再链一次 basisu）。
target_include_directories(kdxbase PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# 反射生成物在 kdxbase 的 FILE_SET 里 → 反射产物必须先于它就绪
add_dependencies(kdxbase reflection_check)

# ── kdxgfx：Vulkan 抽象 + 设备 / 资源。vam_impl 是 VmaRaii 模块的实现 TU ─────
# include 面归属：SDL3 头由 sdl3window.cppm（vulkan_window，本库）的 GMF include；
# imgui 头由 game/editor/editor_imgui_impl.cppm（**kdxeditor**）的 GMF include → 挂 kdxeditor。
add_library(kdxgfx STATIC vam_impl.cpp)
# 外部 wl_surface 的 VkSurfaceKHR 创建（wx 原生 Wayland 视口）需要 Vulkan 的 Wayland WSI
# 类型；kdxvk.cppm 与 sdl3window.cppm 必须用同一个宏编译，否则 vk::WaylandSurfaceCreateInfoKHR
# 在 BMI 里不存在。
target_compile_definitions(kdxgfx PRIVATE VK_USE_PLATFORM_WAYLAND_KHR)
target_sources(kdxgfx PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_GFX_MODULE_SOURCES}
)
target_link_libraries(kdxgfx
    PUBLIC kdxbase Vulkan::Vulkan
            # VMA 的 C 头被 kdxgfx/kdxscene/kdxframe 的多个 GMF 直接 include
            # （`#include <vk_mem_alloc.h>`）——GMF include 不随模块传递，所以每个
            # 编译这些 TU 的 target 都要拿到 include 面 ⟹ PUBLIC（Linux 靠系统装的
            # VMA 头掩盖了这条，vcpkg/Windows 上没有系统头，PRIVATE 会当场找不到）。
            GPUOpen::VulkanMemoryAllocator
    PRIVATE SDL3::SDL3
            # 批 14.5：FSR 3.1.4 upscaler VK 后端。PRIVATE 足够——fsr_upscaler 走 pimpl，
            # vendor 头只出现在它的 impl partition 里，不外泄 BMI；PRIVATE 也就不把
            # vendor include 面灌进 kdxscene/kdxframe。（其 PRIVATE 宏 FFX_FSR3UPSCALER
            # 只影响 .cpp 侧排列表实例化，头文件无条件编译守卫。）
            ffx_fsr3upscaler_vk)
add_dependencies(kdxgfx reflection_check)   # features_generated 在本库

# ── kdxsub_graph_contracts：图中性契约共享库（阶段 4c，规范 §4.3）──────────────────
# 模块清单 = KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES（文件仍住 kdx/scene/render_graph/，不搬家）。
# 为什么 SHARED：render_graph:buffers 持有**进程级可变注册表**（buffer 附件尺寸/句柄/AS 名）——
# STATIC 会按链接目标各留一份，执行层注册写到 exe、编译器读空表静默坏（§3.5.2/3.5.4 类型身份
# 与单例唯一）。契约模块只有纯值类型 + 注册表/格式/事实/规格工厂，不拖执行层/运行期对象
# （vk_swapchain / render_target_cache / scene_context 的 ensure* 装配已拆去 render_graph_rt_slots，
# 留 kdxscene）。对外链接面：kdxscene PUBLIC 链本库，凡 import render_graph 的目标（kdxframe/
# kdxeditor/kdx/tests）经它拿到同一份 BMI 与符号。
add_library(kdxsub_graph_contracts SHARED)
target_sources(kdxsub_graph_contracts PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_SUB_GRAPH_CONTRACT_MODULE_SOURCES}
)
target_compile_features(kdxsub_graph_contracts PUBLIC cxx_std_23)
target_compile_definitions(kdxsub_graph_contracts PUBLIC ${KDX_GLM_DEFINES})
target_link_libraries(kdxsub_graph_contracts PUBLIC kdxbase kdxgfx)
add_dependencies(kdxsub_graph_contracts reflection_check)

# ── kdxsub_graph_compiler：图编译器独立共享库（阶段 4c，规范 §4.3 硬验收）──────────────
# 模块清单 = KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES（编译核 + 特性编译器 + plan 前端 +
# math recipe/view 目录 + 图编译器窄公共入口 graph_compiler / graph_compiler_plans / graph_compiler_recipe）。文件仍按 scene zone 归属，目标只是
# 编译清单聚合（每模块恰好进一个目标，configure 期唯一性闸门覆盖）。不链 kdxscene/kdxframe/app：
# 执行层只能经中性契约（render_graph）或窄公共入口（graph_compiler / graph_compiler_plans / graph_compiler_recipe）消费编译器，不得反向被依赖。
# KDX_SOURCE_ROOT：lua_plan_provider 的 Lua plan 源树路径（开发态 data/plans/...），原挂 kdxscene，
# 随模块迁入必须同挂本目标，否则源树路径静默失效。
add_library(kdxsub_graph_compiler SHARED)
target_sources(kdxsub_graph_compiler PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES}
)
target_compile_features(kdxsub_graph_compiler PUBLIC cxx_std_23)
target_compile_definitions(kdxsub_graph_compiler PRIVATE ${KDX_GLM_DEFINES})
target_compile_definitions(kdxsub_graph_compiler PRIVATE "KDX_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
target_link_libraries(kdxsub_graph_compiler
    PUBLIC kdxsub_graph_contracts
    PRIVATE kdxbase kdxgfx
)
add_dependencies(kdxsub_graph_compiler reflection_check)

# ── kdxscene：场景数据 / 渲染图 / 资产 ─────────────────────────────────────
add_library(kdxscene STATIC)
target_sources(kdxscene PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_SCENE_MODULE_SOURCES}
)
# 阶段 4c：kdxscene 的非编译器模块 import 契约模块（render_graph / offgraph_contract）与
# 编译器公共入口（graph_compiler，供装配层/dynamic_render_graph 调 applyFeaturePlan / compileRenderGraph）。
# contracts PUBLIC：kdxframe/kdxeditor/kdx/tests 经传递依赖拿同一份 BMI/符号；compiler PRIVATE：
# 静态库的链接需求以 LINK_ONLY 传给最终可执行/测试，而它们本身也显式链 compiler 目标。
target_link_libraries(kdxscene PUBLIC kdxbase kdxgfx kdxsub_graph_contracts PRIVATE kdxsub_graph_compiler)
# Lua plan 源树路径宏已随 lua_plan_provider 迁到 kdxsub_graph_compiler（见该目标定义处）。
add_dependencies(kdxscene reflection_check)

# ── kdxframe：帧执行 / ECS 帧循环 / 调试面 / 面板页 ─────────────────────────
add_library(kdxframe STATIC)
target_sources(kdxframe PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_FRAME_MODULE_SOURCES}
)
# imgui 的 include 面在 kdxeditor（editor_imgui_impl.cppm 的 GMF）——见 kdxgfx 段注，内核四库与 kdxgame 不链接 imgui
target_link_libraries(kdxframe
    PUBLIC kdxbase kdxgfx kdxscene
    PRIVATE httplib::httplib nlohmann_json::nlohmann_json)
# Phase 10 批 10.4 shader 热重载（清单驱动，设计稿 §4.4）：fork slangc 按构建期
# shader_manifest.tsv 重编源树 shaders/ 所需三件套（slangc 路径 / 源目录 / 清单路径；
# 编译 flags 由清单逐条携带，不再经编译期宏复制一份 SLANG_FLAGS）。
# 归属 **本库**：grep 核对仅 shader_hot_reload / shader_hot_reload:impl 使用这些宏。
target_compile_definitions(kdxframe PRIVATE
	"KDX_SLANGC_PATH=\"${SLANGC_EXECUTABLE}\""
	"KDX_SOURCE_SHADER_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/shaders\""
	"KDX_SHADER_MANIFEST_PATH=\"${CMAKE_CURRENT_BINARY_DIR}/generated_shaders/shader_manifest.tsv\"")
add_dependencies(kdxframe reflection_check)

# ── wxWidgets 外壳（P2 第一刀）：GUI 主循环住 wx，引擎线程渲染到包装的视口 X11 窗 ──
# 只认 Linux/X11（XWayland）：原生 Wayland 下 wx 普通子控件没有独立 surface（spike §4.1），
# 需要下一刀的自建 wl_subsurface + 外部 VkSurfaceKHR，本块不假装支持。
# wx 与 GTK 都是第三方头——只在 wx 外壳（main:wx / wx_input）与 game/editor 的 wx 面板里出现
# （模块内部 ifdef 守门）；内核四库不链接 wx。
set(KDX_WX_EDITOR_AVAILABLE FALSE)
if(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        # vcpkg 装的 GTK3 才有 pkg-config 文件；系统 GTK 头/库不同树会静默串版本，
        # 所以必须把 vcpkg 的 pkgconfig 目录放到最前（spike 同款做法）。
        set(ENV{PKG_CONFIG_PATH}
            "${CMAKE_BINARY_DIR}/vcpkg_installed/${VCPKG_TARGET_TRIPLET}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
        pkg_check_modules(GTK3 QUIET IMPORTED_TARGET gtk+-3.0)
        pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
    endif()
    find_package(wxWidgets CONFIG QUIET)
    if(wxWidgets_FOUND AND GTK3_FOUND AND WAYLAND_CLIENT_FOUND)
        set(KDX_WX_EDITOR_AVAILABLE TRUE)
    endif()
endif()

# ── kdxgame：游戏领域层（doc 模型/序列化 + 规则/投影/试玩）─────────────────────────
# 只依赖内核 kdxbase（场景组件/配置/时间类型都在 kdxbase）；不链接 imgui / wx，也不 import 编辑器层。
add_library(kdxgame STATIC)
target_sources(kdxgame PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_GAME_MODULE_SOURCES}
)
target_link_libraries(kdxgame PUBLIC kdxbase)
target_compile_features(kdxgame PUBLIC cxx_std_23)
target_compile_definitions(kdxgame PUBLIC ${KDX_GLM_DEFINES})
add_dependencies(kdxgame reflection_check)

# ── kdxeditor：编辑器层（生产/工具/协议/UI；kdxgame 之上、kdx 入口之下）───────────────
# 依赖方向 kdx(app) → kdxeditor → kdxgame/kdxframe/kdxscene/kdxbase；内核四库与 kdxgame 零反向边。
# 只有本库链接 imgui（editor::imgui 包装是唯一 imgui 头/符号面）与条件 wx 面板。
add_library(kdxeditor STATIC)
target_sources(kdxeditor PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_EDITOR_MODULE_SOURCES}
)
target_link_libraries(kdxeditor PUBLIC kdxgame kdxframe kdxscene kdxbase)
target_compile_features(kdxeditor PUBLIC cxx_std_23)
target_compile_definitions(kdxeditor PUBLIC ${KDX_GLM_DEFINES})
target_link_libraries(kdxeditor PRIVATE imgui::imgui)
if(KDX_WX_EDITOR_AVAILABLE)
    target_link_libraries(kdxeditor PRIVATE wx::core wx::base)
    target_compile_definitions(kdxeditor PRIVATE KDX_WX_EDITOR=1)
endif()
add_dependencies(kdxeditor reflection_check)

# ── kdxsub_contracts：子系统共享契约静态库（阶段 4a；纯类型、零 out-of-line 符号）──
# 模块清单 = KDX_SUB_CONTRACT_MODULE_SOURCES（文件仍住 app/contracts zone，不搬家）。
# 为什么独立 STATIC 目标：kdx 可执行与 kdxsub_playground (SHARED) 都要 import 同一份契约
# 模块（SubsystemHooks / CameraPoseTicketOwner / FollowCameraState）——拷第二份或把契约
# 编进 .so 都会制造跨库类型身份分裂。静态库链进 .so 只带 BMI 身份与被引用对象，纯类型
# 模块零 out-of-line 符号（不产生双份定义）。链接面按模块实际 import 补全：
# subsystem_hooks imports base/gfx/scene 模块，subsystem_camera_contract imports
# editor_ticket（kdxeditor，纯 CPU 契约、不拖 imgui/wx）。
add_library(kdxsub_contracts STATIC)
target_sources(kdxsub_contracts PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_SUB_CONTRACT_MODULE_SOURCES}
)
target_compile_features(kdxsub_contracts PUBLIC cxx_std_23)
target_link_libraries(kdxsub_contracts PUBLIC kdxbase kdxgfx kdxscene kdxeditor)
target_compile_definitions(kdxsub_contracts PUBLIC ${KDX_GLM_DEFINES})
add_dependencies(kdxsub_contracts reflection_check)

# ── kdxsub_playground：shader_playground 子系统共享库（阶段 4a 第一试点）──────────
# 模块清单 = KDX_SUB_PLAYGROUND_MODULE_SOURCES（文件仍住 app/subsystems/playground/）。
# 构建边界不是 C ABI 插件边界：同工具链、同标准/宏/PIC，kdx 可执行直接链接并 import
# 模块 BMI（不 dlopen、不卸载、不设 C ABI 壳）。引用它的主路径仍只有 main:subsystems
# （静态表里调用 playgroundSubsystemHooks()）；未声明 shader_playground 时零挂载行为不变。
# kdxeditor 的依赖只来自 editor_ticket / editor_camera_pose 两个纯 CPU 契约模块（不 import
# imgui/wx，.so 不拖 UI）。
add_library(kdxsub_playground SHARED)
target_sources(kdxsub_playground PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_SUB_PLAYGROUND_MODULE_SOURCES}
)
target_compile_features(kdxsub_playground PUBLIC cxx_std_23)
target_link_libraries(kdxsub_playground
    PUBLIC kdxsub_contracts
    PRIVATE kdxbase kdxgfx kdxscene kdxeditor
)
target_compile_definitions(kdxsub_playground PRIVATE ${KDX_GLM_DEFINES})
add_dependencies(kdxsub_playground reflection_check)

# ── kdxsub_training：dev-only 训练子系统共享库（阶段 4b；KDX_TRAINING 默认 ON）─────────
# 三份模块清单（base/frame/app，文件仍住原 zone 不搬家）+ KDX_TRAINING 构建开关。
# 依赖方向：子系统库允许依赖 kdxsub_contracts（契约）与 kdxsub_graph_compiler（训练节点体
# 的通用 recipe 反向体消费 graph_compiler_recipe 公共入口）；反向（核心/图编译器 import 训练模块）禁止。
# SHARED（非 STATIC）的同 4a/4c 理由：跨 .so 只一份模块实现/类型身份，kdx/kdx_tests 直接链接
# 并 import 同一份 BMI（不 dlopen、不设 C ABI 壳）。OFF：不建本目标（也不链/不编 SPV/plan/测试）。
if(KDX_TRAINING)
add_library(kdxsub_training SHARED)
target_sources(kdxsub_training PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_SUB_TRAINING_BASE_MODULE_SOURCES}
          ${KDX_SUB_TRAINING_FRAME_MODULE_SOURCES}
          ${KDX_SUB_TRAINING_APP_MODULE_SOURCES}
)
target_compile_features(kdxsub_training PUBLIC cxx_std_23)
target_compile_definitions(kdxsub_training PRIVATE ${KDX_GLM_DEFINES})
target_link_libraries(kdxsub_training
    PUBLIC kdxsub_contracts
    PRIVATE kdxbase kdxgfx kdxscene kdxframe kdxsub_graph_contracts kdxsub_graph_compiler
)
add_dependencies(kdxsub_training reflection_check)
endif()


# kdx 可执行文件：vam_impl（VMA 编译单元）+ SPV 产物 + **剩余**模块（GLOB 减去 kdxcore）
# ── kdx 可执行文件：SPV 产物 + 入口模块（main*，含 main()）─────────────────
# 入口**只能**住这里：CMake CXX_MODULES FILE_SET 只有本 target 能 import 自己的
# 模块，且 main() 合法于分区实现单元。
add_executable(kdx ${KDX_SPV})
target_sources(kdx PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_APP_MODULE_SOURCES}
)
target_link_libraries(kdx PRIVATE kdxframe kdxgame kdxeditor kdxsub_contracts kdxsub_playground kdxsub_graph_contracts kdxsub_graph_compiler kdxaudio_host kdxrpc_host)
if(KDX_TRAINING)
    target_link_libraries(kdx PRIVATE kdxsub_training)
endif()
target_compile_features(kdx PRIVATE cxx_std_23)
if(KDX_WX_EDITOR_AVAILABLE)
    # wx::core / wx::base（vcpkg 的 wxWidgetsConfig.cmake）+ GTK3（只取 GDK X11 的 XID）
    target_link_libraries(kdx PRIVATE wx::core wx::base PkgConfig::GTK3 PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(kdx PRIVATE KDX_WX_EDITOR=1)
    message(STATUS "Knodax wx editor: enabled (wxWidgets + GTK3)")
else()
    message(STATUS "Knodax wx editor: disabled (wxWidgets/GTK3 not found; --wx will refuse)")
endif()

add_dependencies(kdx reflection_check)
add_dependencies(kdx kdxsub_graph_contracts kdxsub_graph_compiler)
if(KDX_TRAINING)
    add_dependencies(kdx kdxsub_training)
endif()
# shader DEP 表检查（批 12.3d-D1）：R1/R3 只读源树，R4（stride 对账）现场编探针，
# 三者都不读已构建 SPV，与编译并行（挂法同 reflection_check，详见 cmake/KdxChecks.cmake 内注释）。
add_dependencies(kdx shader_dep_check)
# 批 7：构建期 shader 编译配方清单（目标在 cmake/KdxChecks.cmake 定义；ALL 已覆盖，
# 这里再挂显式依赖确保 `--target kdx` 也产出清单）。
add_dependencies(kdx shader_manifest)
# 源码检查必须等编译产物就绪（libclang 读半写 BMI 会 crash，坑 4c，
# 详见 cmake/KdxChecks.cmake 头注释）。
add_dependencies(source_checks kdx)

find_package(Vulkan REQUIRED)

# kdxstd/kdxlogger/glm/EnTT/lua_core 经 kdxbase 的 PUBLIC 传递；此处只补 Vulkan 侧的直接依赖
target_link_libraries(kdx PRIVATE Vulkan::Vulkan)
target_compile_definitions(kdx PRIVATE ${KDX_GLM_DEFINES})  # 清单唯一来源见 kdxbase 处（债-147）
# Phase 10 批 10.3 配置热重载：监视**源树** configs/（D7——build 副本会被 just build
# 内容比对静默覆盖复原，监听它无意义）；运行期路径不存在 = warn + 关（优雅降级）
target_compile_definitions(kdx PRIVATE "KDX_SOURCE_CONFIG_DIR=\"${PROJECT_SOURCE_DIR}/configs\"")
# 物理脚本热重载（2026-11-18）：`scene.lua` 的 physics.script 是 **CWD（build/kdx）相对路径**，
# 源树镜像 = PROJECT_SOURCE_DIR/kdx/<path>（例：data/scripts/physics_demo.lua → kdx/data/scripts/physics_demo.lua）。
# 用 CMAKE_CURRENT_SOURCE_DIR（= 仓库的 kdx/）而不是 PROJECT_SOURCE_DIR：build/kdx 镜像的是 kdx/，
# 不是仓库根（2026-11-18 实测：用仓库根会去 repo/data 找一个不存在的文件）。
target_compile_definitions(kdx PRIVATE "KDX_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
# Phase 10 批 10.4 shader 热重载（清单驱动）：保留与原 kdx 入口一致的 slangc 路径/
# 源目录宏（编译 flags 由 shader_manifest.tsv 逐条携带，不再注入编译期 flags 宏）
target_compile_definitions(kdx PRIVATE
	"KDX_SLANGC_PATH=\"${SLANGC_EXECUTABLE}\""
	"KDX_SOURCE_SHADER_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/shaders\"")
find_package(SDL3 CONFIG REQUIRED)

find_package(VulkanMemoryAllocator CONFIG REQUIRED)
target_link_libraries(kdx
    PRIVATE
    SDL3::SDL3
    GPUOpen::VulkanMemoryAllocator
    )

# ─── 编辑器 ImGui（editor::imgui，kdxeditor）与 wx 外壳；内核四库/kdxgame 不直接链接 imgui ───
