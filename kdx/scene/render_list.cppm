module;
export module render_list;
import kdxglm;
import kdxentt;

import kdxstd;
import material_types_generated;  // Phase 4：统一 DrawArgs 超集（Phase 4 时 scalar 100B，Phase 7b+ 起 4B = 仅 objectIndex）
import scene_forward_types_generated;  // 前向头 SceneLight + ObjectDraw（Phase 10 批 10.2a 单源化）
import frame_draw_list;
import mdi_rows;    // ★M-1b：MdiShadowRow/MdiShadowSegment（采集上下文的存储类型；kdxbase 纯 CPU）
import vk_resources;
import environment;  // Environment（irradianceSH，架构债务续账步骤 3）
import asset_table;
import scene_context;
import coordinate_space;  // Origin<Tag> / Space*（债-219 刀B：原点身份进接缝签名）
import scene_data;    // kActiveShadowCascades（阴影段清单的级数；阴影 draw 构造接缝入参）
import meshlet_lod;   // MeshletShadowLodTable（★18-B2 阴影远级联 LOD 选级表，collectShadowCasters 入参）
import meshlet_ranges;  // ClusterRangeTable（债-105 起 collectMeshletOverlay 抬为接缝，接口侧要这个入参类型）
import shadow_proxy_types;  // ShadowProxyTable（N10 P3 钉段：collectShadowCasters 入参，kdxbase 纯 CPU）
import runtime_config;  // SsrTuning / WetTuning（批 15.1 参数面 + 批 15.2A 湿面参数：系数唯一默认值载体，fill*Params 入参）
import camera;
import animation;  // C1：SkinnedPositionBatch（CPU 蒙皮结果，逐 objectSlot 帧局部列表）

namespace Knodax {

// renderlist system（ViewProjection + 场景实体 + 场景旋转 → FrameDrawList）拆出为独立
// 模块（2026-09-02）：ecs 帧循环骨架与最大块的 system 解耦——场景数据流
// （Transform/MeshRef/MaterialRef/材质资产/透明排序/光照接线/天空盒）集中一处。

/** 骨骼动画 B1b：paletteOffsetBySlot 的"本槽无调色板"哨兵（uint32_t max，永不等于真实
 *  起始下标——真实下标 ≤ kSceneDataJointPaletteCapacity=2048）。持此值的实例 jointCount=0。 */
export inline constexpr uint32_t kNoPaletteOffset = ~uint32_t{0};

/** Relationship 链上溯的深度上限（`collectHighlightSlots` 用）：手写组件没有环检测，
 *  选中实体若被写坏成环，逐祖先上溯必须停住——宁可少收一个槽，也不许帧循环挂死。 */
export inline constexpr uint32_t kMaxParentDepth = 64;

/**
 * 每帧 push constant 存储（帧数据：活过 renderSystem 循环，DrawCall 的 span 指向其中；
 * vkCmdPushDataEXT 录制时读取，只要求内存活到录制结束）。
 * Phase 4 归一（H1 解决）：单一统一 DrawArgs 超集（material_types_generated，Phase 4 时
 * scalar 布局 100B；Phase 7b+ bindless 化后 4B 仅剩 objectIndex，见 args 注释）
 * ——删旧双容器（内建几何单例 64B / model 每资产 96B，Phase 5 前）与 AssetKind 分支
 *（内建几何已删，现网几何一律走模型路）。
 * Phase 6 instancing：args/matrices 按 **objectSlot**（MeshRef.objectSlot，实例级——同
 * asset 多实例各持独立变换；容量 = NextObjectSlot.next，main 启动期契约检查
 * ≤ kSceneMatrixCapacity）索引，**非**资产 id。
 */
export struct RenderListState {
	std::vector<Knodax::DrawArgs> args;  // 每 objectSlot 一份（Phase 7b+ 起 4B = 仅 objectIndex；实例级索引）
	// 对象矩阵表（Phase 5 批次 2，bindless）：objectSlot 索引（实例级，Phase 6
	// instancing）的 spin·world，DrawArgs.objectIndex
	// 进 shader 索引本表（世界空间光照）。帧局部存储（FrameDrawList.sceneData 持 span，
	// 录制期拷贝进 staging，生命周期规则同 args）
	std::vector<glm::mat4> matrices;
	// Phase 7b+（NV DGC 规避）：per-objectSlot MVP 表（scene data 尾区上传，
	// 填值 = args[slot].mvp 同一份，位级一致；shader readObjectMvp 消费）
	std::vector<glm::mat4> mvps;
	// Phase 7b+（NV DGC 规避）：per-objectSlot 材质/几何表（scene data 尾区上传，
	// shader readObjectDraw 消费；DrawArgs 仅剩 objectIndex）
	std::vector<ObjectDraw> draws;
	// P2a：per-objectSlot 材质扩展表（scene data 尾区，按 objectSlot 索引；与 draws 同一条
	// resize-before-loop 红线）。条目由 fillObjectMaterialExt 从 MaterialAsset 映射，
	// mirrorObjectTables 镜成 SceneFrameData::objectMaterialExts。
	std::vector<ObjectMaterialExt> materialExts;
	// 逐 objectSlot 透射标记（0/1）：收集 TLAS 实例掩码（硬件层跳过透射面），与 materialExts 同源。
	std::vector<uint8_t> transmissiveSlots;
	// 骨骼动画 B1a：per-objectSlot 蒙皮表（scene data 尾区，按 objectSlot 索引；与 draws
	// 同一条 resize-before-loop 红线）。B1b：jointCount / paletteOffset 由 animationSystem
	// 本帧先写进 paletteOffsetBySlot，再由 renderListSystem 的 objectSkinOf 取真实值。
	std::vector<ObjectSkin> skins;
	// 骨骼动画 B1b：本帧关节调色板（资产局部空间 jointWorld·inverseBind，按 appended 顺序）
	// + 每 objectSlot 的起始下标（kNoPaletteOffset = 该槽本帧无调色板 → jointCount 置 0）。
	// animationSystem（animation 相位，在 renderlist 之前）每帧清空并填充；renderListSystem
	// 只读 mirror 进 scene data，**不 resize 掉**（resize 由 animationSystem 负责）。
	std::vector<glm::mat4> jointPalettes;
	std::vector<uint32_t> paletteOffsetBySlot;
	// D 批（债-35 ②）：上一帧调色板/偏移/对象矩阵的快照。animationSystem 在清空本帧三件**之前**
	// 从本帧三件 swap/copy 过来（本帧三件此刻还装着上一帧的值——animation 相位早于 renderlist）。
	// 门 `velocity.object_motion` 关 = 三件保持空、零分配（同 jointPalettes 的纪律）。
	// 生命周期：renderListSystem 把它们镜进 FrameDrawList::prevPalette 供 staging 上传，span 活到
	// 录制结束；palette 用 swap（O(1) 无分配），矩阵用 assign（每帧一次，仅门开）。
	std::vector<glm::mat4> prevJointPalettes;
	std::vector<uint32_t> prevPaletteOffsetBySlot;
	std::vector<glm::mat4> prevMatrices;
	// 债-212：上一帧**绝对层**世界矩阵（Origin-independent 的 moved 判据）。
	// 为什么不能拿 prevMatrices（相对矩阵）比：相机推拉时渲染原点每 6.25 cm 跳一次，
	// toRelativeModel 减原点 ⟹ 所有静态对象的相对矩阵都会跳，比较相对矩阵会把它们全部
	// 误标成 moved ⟹ 它们从「全屏 velocity pass 的相机速度」改走 prepass，逐字节不再不变。
	// absolute 是物理/刚体钩子的真相源（Transform::absolute），不随原点跳。仅门开分配。
	std::vector<glm::dmat4> prevAbsoluteMatrices;
	// 债-212：本帧哪些 objectSlot 的 absolute 与上一帧不同（非蒙皮的动对象：物理球 / 脚本搬动的箱子）。
	// 帧局部，animationSystem 每帧「先比后换」重算；mirrorObjectTables 只镜 span；
	// 门关 = 空 ⟹ 执行器零新增 draw。
	std::vector<uint8_t> movedSlots;
	// 骨骼动画 C1：本帧 CPU 蒙皮后的 position（逐蒙皮实例一条，带 objectSlot）。
	// animationSystem（animation 相位）在算完 palette 后填充；门关 / 无蒙皮 = 空、零分配。
	// 生命周期同 matrices：renderListSystem 只把它镜进 FrameDrawList 的 span（span 活到录制结束）。
	std::vector<SkinnedPositionBatch> skinnedPositions;
	// Phase 10 批 10.7 / 网格编辑器批：本帧要高亮的 objectSlot 集合（**纯 CPU 侧，不进
	// scene data**）。来源 = SelectedObject ctx 的选中实体及其子树（每个 MeshRef 收一个槽），
	// 升序保存供 highlightMatches 二分。不进 GPU 契约是刻意的：避免为「哪个物体被选中」
	// 新增 per-object 字节字段、触发 ObjectDraw 布局变更与 just reflect 重生成。
	// 帧局部存储，生命周期同 draws。
	std::vector<uint32_t> highlightSlots;
	// Phase 5.5 批次 4 天空盒 draw 的 push data（skyboxArgs）已随 forward 绘制机制删除
	// （2026-10-18 刀②.2）。
	// Phase 11 批 11.2：阴影段 push data（ShadowDrawArgs 8B，索引 = 分块号 × objectSlot）。
	// 每帧只写一次且值不随时间变（objectIndex 永丸、cascadeIndex 永丸）——
	// 故只 resize 不重填：resize 保留已有内容（对同一场景的相邻帧不会丢值）。
	// 但仍保留“每帧重填”的可读性：下方渲染时明确赋 cascadeIndex，不依赖初始值。
	std::vector<Knodax::ShadowDrawArgs> shadowArgs;
	// 簇化轴 ★18-B2：阴影段**簇路径** push data（ShadowMeshletDrawArgs 12B，索引 = 分块号 ×
	// objectSlot，与 shadowArgs 同一分块公式）。c1..c3 切簇路径后的 draw 指向它；🔴 与
	// shadowArgs 同一条 **resize-before-loop** 红线——实体循环内 realloc 会让先前存入
	// DrawCall 的 span 悬空（帧 0 确定性 UAF，见 renderListSystem 里那条原话注释）。
	std::vector<Knodax::ShadowMeshletDrawArgs> shadowMeshletArgs;
	// N10 P3 钉段 draw 的 12B push（🔴 与上面**分开两块**：同一 (级联, objectSlot) 可能有
	// 「常规选级段」+「钉段」两条 draw，共用 idx 会互相覆盖 clusterStart）。分块公式与
	// shadowArgs 同一条，同样受 resize-before-loop 红线约束（→ resizeFrameStorage）。
	std::vector<Knodax::ShadowMeshletDrawArgs> shadowMeshletPinnedArgs;
	// ── ★M-1b 真 MDI 阴影段（三件，全部帧局部，span 生命周期规则同 pushData）──
	// MDI 级联的 push 存储（**每级联 1 槽**，下标 = 分块号；内容是 {rowBase, cascade, 0}，
	// rowBase = 载体同源 pair 的 rowBase）。resize-before-loop：循环前固定 kActiveShadowCascades
	// 槽，emit 内不再 realloc（同 shadowArgs 那条 UAF 红线）。
	std::vector<Knodax::ShadowMeshletDrawArgs> shadowMeshletMdiArgs;
	// 行表存储：各级联段**首尾相接**的 24B 行（FrameDrawList::mdiSegments 的 rows span 指这里）。
	std::vector<Knodax::MdiShadowRow> mdiRows;
	// 各级联段描述（emit 产，renderListSystem 搬进 FrameDrawList::mdiSegments）。
	std::vector<Knodax::MdiShadowSegment> mdiSegments;
	// Phase 7 批次 4：CPU frustum culling 可见统计（renderListSystem 每帧填；可见/剔除计数）
	uint32_t visibleCount = 0;
	uint32_t culledCount = 0;
};

/**
 * ViewProjection + 场景实体 + 场景旋转 → FrameDrawList（registry ctx）context（单一 draw
 * 路径）。
 *
 * Phase 4 归一：统一 DrawArgs 超集（所有 shader 风格共享同一布局，material.slang 单一真相源，
 * Phase 4 时 scalar 布局 100B；Phase 7b+ bindless 化后 push 只剩 objectIndex 4B）——单一写入
 * 路径，零 AssetKind 分支（旧内建几何 64B / model 96B
 * 双 struct 分支删除，ecs_compliance_review H1 注记解决）。各风格经 objectIndex 进 scene data
 * 表取自己要的字段（model 取 mvp/totalTriangles/vertexOffset/baseColor）。
 * groupCount 经资产静态字段（MeshAsset.groupCount，上传期按 shader 契约派生，D6）：
 * model=ceil(tri/kTrianglesPerGroup)、0=不渲染（旧内建几何的固定单 group 形态已删）——
 * 每帧零推导零分支。
 * vertexOffset 经资产静态字段（MeshAsset.vertexOffset，批次 2 拼接顶点 buffer per-primitive
 * 偏移，上传期写入）；roughnessMetallic（批次 3 pbr 材质）写材质资产值（pbr frag 消费）。
 * 画不画 = 实体有无（数据驱动）。
 *
 * Phase 5 透明排序（roadmap 决策：排序在 renderSystem 内做，不单独建 system）：
 * 经 MaterialRef → MaterialAsset.isTransparent()（= alphaMode == "BLEND" 或标准透射
 * transmission > 0，判据本体 = gltf_material::isTransparentMaterial）分桶——
 * 不透明段保持实体迭代序（深度写正确），透明段按相机距离² 降序（back-to-front）稳定排序，
 * 产出 [opaque | transparent 远→近] 单列表 + transparentStart 边界
 *（drawFrame 段首各 applyDynamicState 一次，见 vkrenderer.cppm；原 skybox 段与
 * skyboxStart 边界已随 forward 绘制机制删除，2026-10-18 刀②.2）。MASK 材质留在不透明段
 *（Phase 8 C1：alpha-test discard 在 shader 内，cutoff 经 ObjectDraw.emissive.w；doubleSided
 * 的 cull 切换见 C2）；排序距离 = primitive 实体 world 平移列
 * 到相机位置的 distance2（无包围盒时的标准近似，legacy RenderQueue 同款思路）。
 *
 * Phase 7 批次 4 CPU frustum culling：视锥 6 面从 proj·view 提取（每帧一次），逐 entity
 * node-local 剔除球（CullSphere 组件）经 modelMatrix（spin·world）变换到世界后测——
 * 保守：跨界判可见，绝不误剔；可见/剔除计数写 state（仅计数变化时打日志）。
 *
 * 灯 entity 化（Phase 7，ECS 规范 3）：灯 = entity（Light 组件，画不画 = 实体有无），
 * 收集按 Light.index 落槽（不依赖 view 迭代序）：primary = index 0（写 scene data 头 @0
 * 单灯），前向灯数组按 index 填（P2-I I1：运行期容量，无编译期槽上限）。
 *
 * @param rg registry（读 ViewProjection/SceneSpin/Camera/SceneEnv/NextObjectSlot，
 *   遍历 Transform+MeshRef+MaterialRef+CullSphere 实体 view + Light 组件 view，写 ctx FrameDrawList）
 * @param resources 资源层（资产表：mesh/material 记录解析）
 * @param env 环境服务（irradianceSH 每帧拷入 scene data，架构债务续账步骤 3）
 * @param assets 资产表（mesh/material 记录解析；F 拆出不再经内核取）
 * @param state 每帧 push constant 存储（args/matrices 填充 + culling 统计）
 * @param frameSlot ★M-1b：本帧**录制槽**号（= `FrameSession::currentFrameSlot()`，由调用它的
 *   帧循环在 drawFrame **之前**取——slot 只在 drawFrame 末尾 advance ⟹ 采集与录制同值）。
 *   仅 MDI 生效档消费（同源 pair 的一半输入）；门关时传什么都不影响画面。
 * @param renderExtent 本帧**渲染网格**（registry `RenderExtent` 的值，由帧循环传入——kdxscene
 *   低于 kdxframe，不能反向 import ecs）。唯一消费者 = 透射参数区 viewport（binding 56），
 *   shader 用它把像素坐标折成 uv；它是分辨率的单一来源，别在 shader 里再写死一份。
 */
export void renderListSystem(entt::registry& rg, Knodax::Resources& resources,
	Knodax::Environment& envService, const Knodax::AssetTable& assets, RenderListState& state,
	uint32_t frameSlot, glm::uvec2 renderExtent);

/**
 * 每帧填阴影 scene data（尾区阴影 VP 区 + 阴影采样参数区，后者含逐级深度偏置）。定义在
 * partition render_list:shadow_data（实现分区，不写 export）。导出为**可测接缝**
 * （批 12.3d）：阴影总开关经 shadowPassEnabled 显式入参，测试无需单例即可打 enabled
 * 两态；调用点（renderListSystem）传形态决策表 `ShadowFormPlan::drawAtlas`。
 * 契约红线（未生效槽 splits 不得为 0 / texel 分母 = 单块边长 / params.z = shadowFar）
 * 随实现体注释，回归断言 = tests/test_render_list_shadow。
 * ⚠ 软影两区（shadowPcss / shadowEvssm）的调参**在实现内读 shadowConfig() 的两块**
 * （按档分立，批 N6b / 债-16⑤），不走本接缝的入参——入参承载"draw 开关"与"强制选级诊断键"
 * 两件事：这两枚的判据都是**写进 scene data 的字节**，无单例直打比 setShadowConfig 再读回
 * 更省一轮，也免掉测试改全局态（软影调参是"实现内读单例"的历史形态，别顺手把本键也并进去）。
 * @param out 出参：本帧 draw list（写 sceneData.shadowViewProj / Splits / TexelSizes / Params / DepthBias / Atlas）
 * @param shadowNear/shadowFar **量化后**的切分深度界（与 renderListSystem 建切片同源——
 *   splits 阈值与级联内容错位 = 边界处阴影闪跳）
 * @param volumes 各级光空间体（VP + XY 半宽；与剔除用同一批，先建体再同时用于剔除与矩阵）
 * @param shadowPassEnabled 阴影总开关（调用点 = 形态决策表 drawAtlas && 有效定向光存在；false 只影响
 *   shadowParams.y，其余字段照常填写）
 * @param forceCascade **诊断键**（`csm.force_cascade`）：>= 0 把全场景钉到该级采样，只覆写
 *   写进 scene data 的 splits（→ forceShadowCascadeSplits）。🔴 **级联几何一律不受影响**——
 *   入参 shadowNear/shadowFar 与 volumes 是真实几何，本键改的只是"片元被允许落在哪一级"，
 *   否则测的就不是"同一套级联几何下换采样源"。-1 = 关：函数原样返回 splits ⟹ **写进
 *   scene data 的字节逐位不变**（本仓「门关逐位不变」红线，锚 = just shot 出厂图 sha256）
 */
export void fillShadowData(FrameDrawList& out, float shadowNear, float shadowFar,
	std::span<const ShadowVolume> volumes, bool shadowPassEnabled, int forceCascade);

/**
 * P2a：`MaterialAsset` → per-object 材质扩展表条目（`ObjectMaterialExt`）的纯映射。
 *
 * 定义在 `:object_tables` 分区（per-object 表条目族），导出为**可测接缝**：映射错位不报错、
 * 只让画面上某类材质静默换了外观（法线翻向 / 清漆消失），所以字段级期望由
 * `tests/test_object_material_ext.cppm` 独立于实现钉死。
 *
 * 口径：
 *  - `transmission/ior/thickness/attenuationDistance/attenuationColor/clearcoat/
 *    clearcoatRoughness/sheenColor/sheenRoughness` = `MaterialAsset::materialExtensions` 逐字段直传
 *    （缺省值即 glTF 规范默认 = 无扩展）；
 *  - `normalYSign` = `normalYSignOf(mat.normalConventionDx)`（+1 标准 glTF/OpenGL，−1 DirectX
 *    兼容标记）——**每个对象都写 ±1**，绝不写 0（0 会被 shader 归 +1，但"表里是 0"与"表根本没写"
 *    从此不可区分，诊断时读不出来）。
 * @param ext 出参：本对象槽的表条目（整体覆写，不读旧值）
 * @param mat 材质资产（扩展参数 + 法线约定的唯一来源）
 */
export void fillObjectMaterialExt(ObjectMaterialExt& ext, const MaterialAsset& mat);

/**
 * 同时填 per-object 材质扩展表与 TLAS 透射标记（两表由同一 MaterialAsset 派生、逐槽同源）。
 * @param state 每帧状态 @param objectSlot 实例槽 @param mat 材质资产
 */
export void fillObjectMaterialTables(RenderListState& state, uint32_t objectSlot,
	const MaterialAsset& mat);

/**
 * 级联包围球（4 级，与写进 scene data 的 texel 尺寸同一套几何）。定义在 render_list_impl
 * （partition impl unit，实现侧不写 export）。
 *
 * 导出为**接缝**（N10 P2）：启动期的「texel 门在 8 档 × 4 级联下的活跃条目数」读数表
 * （`main:meshlet_tables` 的 shadow proxy INFO）必须与运行期吃**同一套**级联几何，否则那张表
 * 读的是另一个世界的数——`quantizeShadowDistance` / `cascadeSplitDistance` /
 * `frustumBoundingSphere` 三段组合各写一遍就是三个可漂点（抬出先例 = `meshletTaskCount`，
 * 因同款理由导出）。🔴 运行期唯一消费者仍是 `renderListSystem`，本批零行为变化。
 * @param viewProj 相机（**只用 proj 里的 fov/aspect**：视锥 8 角共球、半径与相机姿态无关，
 *        见 `frustumBoundingSphere` 闭式解那条注释 ⟹ 启动期可以喂规范机位）
 * @param shadowNear/shadowFar **量化后**的切分深度界（与 `fillShadowData` 同源）
 */
export std::array<Bounds, kActiveShadowCascades> computeCascadeSpheres(
	const ViewProjection& viewProj, float shadowNear, float shadowFar);

/**
 * 门开路径的本帧原点吸附粒度 = `rebaseSnapGranularity(本帧四级级联纹素)`（相对坐标批 5 第 1 刀；
 * 定义在 render_list_impl，实现侧不写 export）。
 *
 * 导出为**接缝**（`computeCascadeSpheres` / `shadowTexelSize` 的同款理由）：粒度链的三个环节住
 * kdxscene，而 `rebaseSnapGranularity` 住 kdxbase，胶水只能住在两侧都够得着的地方；而
 * 「projectionSystem 内部自己写一遍」= 粒度有两个来源，改一处另一处静默漂。
 * 🔴 消费方 = `ecs` 的 `projectionSystem`（唯一生产者）；判据 = tests/test_render_origin.cppm
 * 「两条粒度路径一致」+「粒度 NaN 必须响亮 throw」。为什么粒度不能由 `originSystem` 那样的
 * 前置 system 算：吸附粒度 ← 级联球半径 ← near/far，而 near/far 只在 `projectionSystem` 里算，
 * 同时 view 又要吃原点 —— 三者唯一同在的地方就是 `projectionSystem` 内部。
 * @param proj 本帧投影矩阵（只取 fov/aspect）
 * @param nearPlane 本帧实际生效近平面（未量化，量化在实现内做，与 renderListSystem 同源）
 * @param farPlane 本帧实际生效远平面（同上）
 * @return 吸附格距（2 的幂）；级联几何坏了 = NaN（不替调用方兜，见定义处注释）
 */
export double rebaseOriginGranularity(const glm::mat4& proj, float nearPlane, float farPlane);

/**
 * 阴影投影体候选（★18-B2 抬为可测接缝的契约类型；实体遍历内先攒，循环结束后才定光空间体）。
 *
 * 为何要两段：光空间盒的 Z 下界依赖**全部投影体**的 AABB，而剔除要用这个盒——顺序上必须
 * 先知道盒才能判"谁在盒内"。候选表只存标量，1591 个 primitive 也只有几十 KB。
 * 簇路径三字段（★18-B2）：`meshletPipeline == kInvalidPipelineIndex` = **本图元不切**（逐级都走
 * 旧 mesh 管线）。⚠ 2026-11-01 起**级号不再是判据**：可切就四级都切（含 c0）——级号参与判据
 * 会让同一块表面在两级得到不同答案（有影 / 没影），那就是随相机前后平移的级间硬缝。
 */
export struct ShadowCandidate {
	glm::vec3 center;     // 世界球心
	float radius;         // 世界球半径
	uint32_t objectSlot;  // = MeshRef.objectSlot（push.objectIndex）
	uint32_t pipeline;    // = asset.shadowPipelineIndex（旧 mesh 管线：不可切 / 无簇产物回落用）
	uint32_t groups;      // = asset.groupCount（旧管线的 task 数）
	/** 🔴 **MASK cutout 的旧 mesh 管线**（= asset.shadowMaskPipelineIndex）。非 kInvalid 时
	 *  `emitLegacyShadowDraw` 用它**取代** `pipeline`（同一条 draw、唯一差别 = frag 采 baseColor
	 *  的 alpha 后 discard）。与级号无关：四级同源 ⟹ 同一块材质在每级得到同一个答案。 */
	uint32_t maskPipeline = kInvalidPipelineIndex;
	// ── 簇路径（★18-B2 远级联 LOD）：发射条件四条 → collectShadowCasters ──
	uint32_t meshletPipeline = kInvalidPipelineIndex;  ///< = asset.shadowMeshletPipelineIndex（无效 = 不切）
	/** ★M-1b：真 MDI 条目下标（= asset.shadowMeshletMdiPipelineIndex）。kInvalid = 本帧没有
	 *  MDI 宿主（门关未烘 / 载体未建）⟹ emitShadowCasters 对可切候选继续走逐条簇 draw。 */
	uint32_t meshletMdiPipeline = kInvalidPipelineIndex;
	/** 🔴 **选级簇数**（LOD 表 bySlot[slot].count），**不是** task 数——×2 换算唯一真相源 =
	 *  render_list_impl 的 meshletTaskCount（emitShadowCasters 消费点执行）。 */
	uint32_t meshletGroups = 0;
	uint32_t clusterStart = 0;  ///< 相对 ObjectClusterRange::base 的偏移（原样进 12B push）
	// ── ★18-B2 近级（级联 c0）分立选级：emitShadowCasters 只在 **c0** 读这两个字段 ──
	/** 🔴 **c0 用**的近级选级簇数（由 `MeshletShadowLodTable::Entry::nearCount` 搬运）。
	 *  与上面 `meshletGroups`（= 远级 c1..c3 用）的差别只在**数值可以不同**，口径逐字同：
	 *  存**簇数**而不是 task 数（×2 唯一真相源仍是 `meshletTaskCount`）。
	 *  ⚠ 表里 `nearCount == 0` 是「未填 = 跟随远级」，那层回落**只在 `collectShadowCasters` 做一
	 *  次**（填成远级值）⟹ 走到本结构的候选，凡 `meshletGroups > 0` 必有 `nearMeshletGroups > 0`；
	 *  手搭候选的测试要自己填（否则 c0 发一条 task=0 的空 draw，那是测试的形态错、不是生产漏）。 */
	uint32_t nearMeshletGroups = 0;
	uint32_t nearClusterStart = 0;  ///< c0 用的 clusterStart（同 `clusterStart` 口径）
	// ── N10 P3 阴影代理**钉段**（`ShadowProxyTable` 的搬运，四字段全 0 = 本候选没有钉段）──
	// 🔴 表不存在（门关）= 装配层根本不建 = 这里全 0 = **一条 draw 都不多发**（"存在即生效"，
	// 与上面 meshletPipeline 的 kInvalid 同构）。判据本体不在这里（`pinActive`，kdxbase 纯函数），
	// 本结构只搬**事实**：产物局部半径 + 世界换算，不搬"该不该钉"的结论（结论逐级联变）。
	uint32_t pinnedStart = 0;      ///< 相对 ObjectClusterRange::base（与 clusterStart 同口径）
	uint32_t pinnedCount = 0;      ///< 被钉簇数（0 = 无钉段；≥1 才可能多发一条 c1..c3 的 draw）
	float pinnedRadius = 0.0f;     ///< 被钉簇段的包围球半径（**产物局部单位**，未乘 worldScale）
	float pinnedWorldScale = 0.0f;  ///< 产物局部单位 → 世界米（实体矩阵基向量长度，见 collect 侧）
};

/**
 * 收集阴影投影体候选（★18-B2 抬为可测接缝，fillShadowData 12.3d 先例：接口声明 export、
 * impl partition 定义、测试直打）。发射条件与簇路径四条判据 → 定义处注释；阴影总开关
 * （形态决策表 drawAtlas）仍在实现内读 shadowConfig() 单例（测试经 setShadowConfig 两态直打，
 * 先例 = tests/test_render_list_shadow 的按档分立用例）。
 * @param lodTable 阴影远级联 LOD 选级表（registry ctx；nullptr = 门关 = 候选全部不可切）
 * @param proxyTable N10 P3 阴影代理钉段表（registry ctx；nullptr = 门关 = 钉段四字段全 0）。
 *        🔴 **不新建收集函数**（二值形态候选集不变：谁投影不变，变的只是每个投影发几条），
 *        本函数是 ShadowCandidate 的唯一产地，钉段字段在这里填。
 * @param worldScale 实体矩阵的世界换算（产物局部单位 → 米）。🔴 调用点传的是它**已经算好的**
 *        那个 scale（同一个值也在算候选的世界包围半径），不在这里重算一遍（第二处公式迟早漂，
 *        口径 → scene_context 的 worldScaleOf）。
 */
export void collectShadowCasters(const Knodax::MeshAsset& asset, const Knodax::MaterialAsset& mat,
	const glm::vec3& worldCenter, float worldRadius, uint32_t objectSlot,
	const MeshletShadowLodTable* lodTable, const ShadowProxyTable* proxyTable, float worldScale,
	std::vector<ShadowCandidate>& out);

/**
 * 一枚级联的纹素尺寸（世界米）= `2·光空间体 XY 半宽 / 图集单块边长`。定义在 partition
 * render_list:shadow_data（实现分区，不写 export）。
 *
 * 导出为**接缝**（N10 P3 收口 P2 遗留）：这条式子原本写了两遍（`fillShadowData` 写进 scene data
 * 的 `shadowTexelSizes` 与 P2 启动期读数表），P3 的 emit 门是第三个消费者——三处各写一遍 =
 * 「采样端看到的纹素」与「CPU 判钉段用的纹素」可以静默分家，而分家的表现是"影子该钉的没钉"，
 * 画面上看不出来。分母取**单块边长**而不是图集整幅（5a-6 那条：按 2048 网格 = 吸到半纹素位置）。
 * 🔴 三处消费者：`fillShadowData` / `emitShadowCasters`（钉段 texel 门）/ `main:shadow_proxy`。
 */
export float shadowTexelSize(float xyRadius);

/**
 * 本帧下发给采样端的**逐级阴影深度偏置**（NDC 域，索引 = cascade）
 * = `kShadowDepthBiasWorld / 该级光空间盒深度跨度`。定义在 partition render_list:shadow_data
 * （实现分区，不写 export）。债-150 的换算点；债-157 把单值改成逐级。
 *
 * ## 为什么换算必须在 CPU 侧做
 * 采样端 `shadow.slang` 的 `ref = ndc.z - bias` 吃的是 **NDC 域**的值，而光空间正交投影把
 * 每一级的 `[tMin, tMax]` **线性**映到 `[0, 1]` ⟹ 在级 c 上一枚 NDC 单位恰等于「该级跨度」
 * 那么多米。把偏置钉在**世界光深域**（一个有物理含义的常数）、每次下发前除以该级跨度，
 * 采样端只按 cascade 取本级值。
 *
 * ## 🔴 为什么逐级（债-157）
 * 单值共享时只有一枚标量，除的只能是某一级的跨度（债-150 取级 0）⟹ 级 1..3 的物理当量
 * = `W × D_c/D_0` 仍随级联距离漂，`shadowFar` 换性能档会改远级当量（实测级 3 从
 * 25.787 → 14.465 mm）。逐级换算后每级 `bias_c × D_c = W` 都成立，`shadowFar` 只改几何、
 * 不改任何一级的物理当量。级 0 的标定关系不动：出厂跨度下它的商逐位 = 旧的 `0.0015f`。
 *
 * ## 退化跨度返回 0（不返回 inf / NaN）
 * 某级级联球半径 ≤ 0（near/far 退化）时该级跨度非正，除下去会得到 inf/NaN；而 NaN 进
 * `bias` 会让 `ref` 恒为 NaN、深度比较恒假 ⟹ **全图判成受光 = 阴影静默消失**，比「偏置不对」
 * 坏得多（形态同债-149 的「阴影贡献恰为 0 像素」）。出厂路径恒不走到这条（各级半径恒 > 0），
 * 它只兜住上游故障，且由单测钉住（反向用例）。未给到的级同样留 0。
 */
export glm::vec4 shadowDepthBiasNdc(std::span<const ShadowVolume> volumes);

/**
 * ★M-1b 真 MDI 采集上下文（docs/mdi_plan.md §19.2 D4 / §19.5）。非空 = 生效档事实
 * （ctx 里有 `MeshletMdiShadowActivation`，装配层判定一次，本层不重述条件——
 * `collectMeshletOverlay` 判据 5/6 同纪律）。三个数/两个口的来源各有红线：
 *  · `sliceRows` = 载体的 `sliceRows()`（装配层从 ring 读入——**别自己凑**，容量口径的
 *    唯一真相源是 `wireMeshletShadowArgs` 的闭式锚）；
 *  · `frameSlot` = `FrameSession::currentFrameSlot()`（ecs 帧循环在 drawFrame **之前**取，
 *    slot 只在 drawFrame 末尾 advance ⟹ 采集期与录制期同值；失配有机器核对，见执行器）；
 *  · `slices` = 载体的 `slices()`（帧槽轮转分母；**采集期**就查 `frameSlot < slices`——
 *    ring×2 的写安全前提是"只写本帧槽"，不留到录制期才现形，★M-1b 雷 3 处置）；
 *  · `rows` / `segments` = `RenderListState` 的帧局部存储（span 生命周期规则同 pushData，
 *    容量闸门在 `buildMdiShadowRows` 的调用点判，越界段整帧回落逐条 draw）。
 */
export struct MdiShadowEmitContext {
	uint32_t sliceRows = 0;
	uint32_t slices = 0;
	uint32_t frameSlot = 0;
	std::vector<MdiShadowRow>* rows = nullptr;
	std::vector<MdiShadowSegment>* segments = nullptr;
	/** MDI push 存储（固定 kActiveShadowCascades 槽、循环前 resize——同 shadowMeshletArgs 的
	 *  resize-before-loop 红线；下标 = 分块号）。内容 = {rowBase, cascadeIndex, 0}。 */
	std::vector<ShadowMeshletDrawArgs>* pushArgs = nullptr;
};

/**
 * ★M-1b：MDI 阴影段的**生效**载体（registry ctx，存在即生效，同 `MeshletSwitchOn` 一族的
 * 「装配层判定一次、消费者只搬事实」纪律）。emplace 者 = 装配层 bake 步骤（条目烘成 +
 * 行表载体已建 + binding 34 已烘），消费者 = `renderListSystem`。
 * 只带采集侧需要的闭式数，不带服务指针（render_list 不 import 设备层服务 = 接缝可无设备单测）。
 */
export struct MeshletMdiShadowActivation {
	uint32_t sliceRows = 0;  ///< 载体每帧槽行数（= ring->sliceRows()，容量闸门输入）
	uint32_t slices = 0;     ///< 帧槽数（= ring->slices() = FrameSession::kFramesInFlight，雷 3 采集期预检输入）
};

/**
 * 候选表 → 逐级光空间体 → 逐级阴影 draw（整段收口）。定义在 render_list_impl
 * （partition impl unit，实现侧不写 export）。
 *
 * 导出为**可测接缝**（债-149 结案批，`computeCascadeSpheres` / `emitShadowCasters` 同款理由）：
 * 本函数是「投影体 AABB 的初值」那条修复的**唯一落点**，而它的失效形态（坐标系零点恒被算进
 * 包围盒 → 光空间盒深度跨度被一条从零点拉到场景的长尾巴撑爆 → NDC 域常数深度偏置的世界当量
 * 随之线性膨胀 → 阴影整块消失）在截图上只有「有影 / 没影」两种读法，**量不出「跨度对不对」**；
 * 没有接缝，这条修复就只能靠闭式预测 + 实机差分担保（本项目反复实测的对手正是「看起来已完工」）。
 * 判据 = `tests/test_shadow_caster_aabb.cppm`（闭式上下界 + 整组候选沿光轴平移的不变量，
 * 变异红线：把初值改回 `{0.0f}` 它必红）。🔴 生产调用点仍只有一个（`renderListSystem`），
 * 抬接缝本身零行为变化。
 * @param light 主灯（光空间基）
 * @param slices 各级子视锥包围球（定 XY 半宽；**相对**渲染原点）
 * @param cands 投影体候选（AABB 由它们合成——🔴 累加初值不许是零点，失效链见定义处注释）
 * @param objectSlotCount shadowArgs 分块 stride
 * @param shadowArgs 出参：填 ShadowDrawArgs
 * @param shadowMeshletArgs 出参：填 ShadowMeshletDrawArgs（调用方循环前已 resize 到位）
 * @param shadowMeshletPinnedArgs 出参：N10 P3 钉段 draw 的 12B push（必须是另一块存储）
 * @param out 出参：逐级 draw 清单
 * @param origin **本帧渲染原点**（绝对层，调用点传 `RenderOrigin::position`）；逐位 0 = 门关
 * @param mdi ★M-1b：真 MDI 采集上下文（nullptr = 门关 = emit 走逐条形态，零新命令）
 * @param emitDraws false = 只建光空间体、不产 draw（无有效定向光时与 mode="none" 同效）
 * @return 各级光空间体（供 fillShadowData 写 scene data）
 */
export std::array<ShadowVolume, kActiveShadowCascades> buildShadowVolumes(
	const Light& light, const std::array<Bounds, kActiveShadowCascades>& slices,
	std::span<const ShadowCandidate> cands, uint32_t objectSlotCount,
	std::vector<ShadowDrawArgs>& shadowArgs,
	std::vector<ShadowMeshletDrawArgs>& shadowMeshletArgs,
	std::vector<ShadowMeshletDrawArgs>& shadowMeshletPinnedArgs,
	std::array<std::vector<DrawCall>, kActiveShadowCascades>& out,
	const glm::dvec3& origin, const MdiShadowEmitContext* mdi = nullptr,
	bool emitDraws = true);

/**
 * 候选 × 逐级光空间体 → 阴影 draw 清单（★18-B2 抬为可测接缝，同上先例）。级主序、级内
 * 实体迭代序；**draw 条数与切不切无关**（原位换管线形状：只换 draw 内容，不增减）。
 * 候选**可切就逐级都切**（含 c0，2026-11-01 起）→ 簇管线 + meshletTaskCount(簇数) + 12B push；
 * 不可切（无簇产物 / doubleSided / 门关）→ 旧 mesh 管线 + 8B push。级号**不参与**判据。
 * ⚠ ★18-B2 近级分立后「级号不参与」只指**切不切**这件事仍与级号无关（否则同一块表面在两级
 * 得到「有影/没影」两个答案 = 级间硬缝）；**取哪一套区间**按级号分：c0 取 `nearMeshletGroups`
 * / `nearClusterStart`，c1..c3 取 `meshletGroups` / `clusterStart`（两套同值时逐位不变）。
 * @param shadowMeshletArgs 出参：填 ShadowMeshletDrawArgs（帧局部存储，生命周期同 pushData；
 *        调用方**必须在实体循环之前** resize 到位——循环内 realloc = 先前 span 悬空）
 * @param shadowMeshletPinnedArgs 出参：N10 P3 钉段 draw 的 12B push（🔴 **必须是另一块存储**：
 *        同一 (级联, objectSlot) 现在可能有两条 draw，共用 `idx` 会让第二条把第一条的
 *        clusterStart 覆盖掉 = 常规段静默画成钉段。分块公式与上面同一条，同样循环前 resize）
 * 🔴 ★M-1b `mdi` 非空时的形态（生效档，§19.2 D4 孔洞流）：c1..c3 每级联的行表 =
 * **全部可切候选**（含本级不可见的，行照发、`gcX = 0`）按候选序喂
 * `buildMdiShadowRows`（不许自己拼行），产出一条 `MdiShadowSegment` + 一条
 * `DrawCall{pipeline=MDI 条目, pushData={rowBase, cascadeIndex, 0}, drawCount=行数,
 * argsOffset=同源 pair}`；不可切候选继续逐条旧 draw（**混合形态**，别塞进行表）。
 * 行序 = 候选序 = 今天的 draw 相对序（§19.1 逐位不变的前提）；MDI 条目在 out[c] 里的
 * 位置 = 本级联**首个可见可切候选**的位置（该级联无一可见时挂段尾——depth-only 图集的
 * 逐纹素 min 与 draw 序无关，§19.1 第三行；行**序**契约在行表内部仍成立）。
 * **压紧/重排 = 立刻让判据失去依据**。
 * 容量不足（3 段总行数 > sliceRows）/ 构建器不变量破 = WARNING + 本帧整体回落逐条
 * draw（不静默半切）；`mdi->segments` 保持空 ⟹ 执行器零新命令。
 */
export void emitShadowCasters(std::span<const ShadowCandidate> cands,
	std::span<const ShadowVolume> volumes, uint32_t objectSlotCount,
	std::vector<ShadowDrawArgs>& shadowArgs,
	std::vector<ShadowMeshletDrawArgs>& shadowMeshletArgs,
	std::vector<ShadowMeshletDrawArgs>& shadowMeshletPinnedArgs,
	std::array<std::vector<DrawCall>, kActiveShadowCascades>& out,
	const MdiShadowEmitContext* mdi = nullptr);

/**
 * 簇路径单条 draw 的 task 数（★1-a1ii-β-1 抬出 = **单一真相源**；定义在 render_list_impl，
 * 实现侧不写 export）。导出为**可测接缝**（债-105 与 `collectMeshletOverlay` 同批抬出：
 * 叠加段的 ×2 口径要在无 GPU 的单测里钉「同一入口」，此前它藏在 impl 的匿名 namespace 里，
 * `tests/test_shadow_lod_emit.cppm` 只能写字面 2 并把这登记成已知缺口）。
 * 恒 L0 档下每簇固定 **2 个任务槽**（去索引发射把每任务三角数压到 85，而 L0 簇中位 121 三角、
 * 71.2% 的簇 > 85）；槽数取反射生成的规格常量 `kSlotsPerCluster`，不写字面量 2。
 * 🔴 **三个消费者必须同式**：α 影子叠加段（`collectMeshletOverlay`）、β-1 原位取代段
 * （`makeOpaqueCall`）、★18-B2 阴影段簇路径（`emitShadowCasters`，入参 = LOD 选级簇数）。
 * @param clusterCount 本 draw 要画的簇数（主段 = L0 簇数；阴影段 = LOD 选级簇数；> 0，调用方守）
 */
export uint32_t meshletTaskCount(uint32_t clusterCount);

/**
 * 透明段 back-to-front 排序键的距离²（定义在 render_list_impl，实现侧不写 export）。导出为
 * **可测接缝**，先例 = 同文件 `meshletTaskCount`：生产点原本内联算键，单测只能逐行转录
 * 生产式，生产式一改就静默失守；抬成函数让判据直接吃真实现（债-135）。
 *
 * ## 空间契约（🔴 本函数存在的理由）
 * `sphereCenterRelative` 是**相对渲染原点**的世界包围球心（生产点 = `cull.center` 经
 * `modelMatrix` 变换得到的 `wc`）；`cameraAbsolute` / `originAbsolute` 是**绝对层**。唯一允许的
 * 换空间动作 = `coordinate_rebase::toRelative(cameraAbsolute, originAbsolute)`，让球心与相机
 * 同在相对系再相减。不许把绝对相机直接减相对球心（混空间），也不许用节点原点平移列
 * （旧 float 派生字段 `world` 的 [3]，字段已删除）代替球心（节点原点偏离几何中心的资产会排错层；同 entity 多个 primitive
 * 的键会完全相等 ⟹ `stable_sort` 视为已序 ⟹ 层序退化成 glb 文件序）。
 * 门关（origin = 0）下 `toRelative` 恒等，键退化为 `sphereCenterRelative − float(cameraAbsolute)`。
 * @param sphereCenterRelative 世界包围球心（**相对渲染原点**，float 契约）
 * @param cameraAbsolute 相机位置（**绝对层**，double）
 * @param originAbsolute 本帧渲染原点（**绝对层**，double，带 `SpaceRender` 身份；债-219 刀B）
 * @return 球心到相机的距离²（float，免 sqrt，排序单调等价）
 */
export float transparentSortDistanceSq(const glm::vec3& sphereCenterRelative,
	const glm::dvec3& cameraAbsolute, const Origin<SpaceRender>& originAbsolute);

/**
 * 簇化轴 ★1-a1ii-α：簇路径**影子叠加** draw 采集（实体遍历内调用，视锥剔除之后——叠加与本体
 * 同进同退）。定义在 render_list_impl（partition impl unit，实现侧不写 export）。导出为**可测
 * 接缝**（`collectShadowCasters` 同款先例）：债-105 给它加了第五枚条件（叠加段**自己的**门），
 * 而这块逻辑的全部判据只在这个纯函数里成立才有意义——回归断言 = `tests/test_meshlet_overlay`。
 *
 * 六条判据（任一不满足 = 零 draw）：
 *  1. 资产有叠加管线条目（门关 / 无产物 / 多产物回落 = `kInvalidPipelineIndex`）；
 *  2. 材质非 blend（透明段按距离排序，叠加不参与——画进独立向量会破坏其排序语义）；
 *  3. registry ctx 有簇区间表（门关 = 装配层根本不建）且不越界（表比实例矩阵槽短 = 不采）；
 *  4. 本 objectSlot 的 L0 簇数 > 0（无簇 = 零 group，连空 draw 都不发）；
 *  5. 🔴 **`meshlet.mode = "overlay"` 档生效**（债-105 新增，`overlayActive` 入参）——叠加段是 ★1-a1ii-α
 *     的验证脚手架（同批几何重画一遍、共面 + `eLess` 一像素不写），出厂默认不再连带它；
 *  6. β-1 原位取代**未**生效（`meshletInPlace` 入参）——同一批几何不能既原位取代又再叠加画第二遍。
 *
 * 🔴 判据 5/6 是**入参**而不是写在 `renderListSystem` 的调用点上，理由 = 条件集中在唯一可单测
 * 的纯函数里；调用点只负责把 ctx 的**生效事实**搬进来（`MeshletOverlayOn` / `MeshletSwitchOn`），
 * 不重述任何条件。
 * @param asset/mat 本实体资产与材质（判据 1 / 2）
 * @param table 簇区间表（nullptr = 门关 = 判据 3）
 * @param objectSlot = MeshRef.objectSlot（表下标 = shader objectIndex）
 * @param overlayActive 判据 5（ctx 有没有 `MeshletOverlayOn`）
 * @param meshletInPlace 判据 6（ctx 有没有 `MeshletSwitchOn`，与 `makeOpaqueCall` 同源）
 * @param pushData 与本体 draw 同源的 push 字节（帧局部存储，规则同 DrawCall::pushData）
 * @param out 叠加段收集向量（实体迭代序 = 确定性）
 */
export void collectMeshletOverlay(const Knodax::MeshAsset& asset, const Knodax::MaterialAsset& mat,
	const ClusterRangeTable* table, uint32_t objectSlot, bool overlayActive, bool meshletInPlace,
	std::span<const std::byte> pushData, std::vector<Knodax::DrawCall>& out);

/**
 * 每帧填灯数据（scene data 头单灯 + 运行期灯数组），并返回主灯。定义在
 * render_list_impl（partition impl unit，实现侧不写 export）。导出为**可测接缝**
 * （批 12.3d）：测试栈上 registry 直打落槽契约（按 Light.index 落槽 = 不依赖 view
 * 迭代序；P2-I I1 起容量按实体数/最大下标运行期分配，无固定槽截断），回归断言 =
 * tests/test_render_list_light。
 *
 * 相对坐标批 4 第二刀：两个**位置量**出口（SceneLight::eyePos@12 与 GpuLight::position）
 * 都在本函数内**先减渲染原点再收窄**（减法只由 coordinate_rebase::toRelative 的点版做，
 * 且两处吃**同一个** origin 入参 ⟹ 「三出口同空间」在灯这一侧是结构性的，不靠约定）。
 * 方向量（direction / 归一化后的 GpuLight.direction）平移不变，**不减**。
 * @param rg 引擎（读 Light 组件）
 * @param cameraPosition 相机**绝对层**世界位置（Camera::position，double）——收窄必须在
 *        减原点之后做（先收窄后减 = 大数进过 float32，本刀的全部意义消失）
 * @param origin 本消费者（渲染管线）自己携带的渲染原点（绝对层，**参数不是全局单例**）；
 *        门关恒 dvec3(0) ⟹ 两处减法恒等 ⟹ 落库逐位不变
 * @param out 出参：本帧 draw list（写 sceneData.light / lightCount / lightArray）
 * @param pointLightsViaDi ReSTIR DI 消费点光源（= 图事实 `rtgiDiDecorated`）。前向 `lightArray`
 *        **永远保留全部灯**（定向 + 点光 + VFX 闪光）；true 时 DI 独立数组只留点光（定向光槽
 *        为零辐亮度），DI 数组消费方 = `di.restir`（点光只采点光，不与 CSM 定向光双计）。
 *        前向点光的双计由 `pbr.slang::shadeLights` 的 `skipPointLights` 门（`light.frag`）
 *        跳过；透明段与 `restir_init` 仍消费完整前向数组。
 *
 * VFX 闪光灯（P3-c）：若 registry ctx 里有 `VfxFlashLights`（vfx 门开装配时写入），活动项
 * 作为额外点光追加在场景灯之后（前向数组与 DI 数组**都**追加），
 * 强度按 `remaining/duration` 衰减后写入 `GpuLight.color`。ctx 无该键（门关）= 零追加、
 * 与旧行为逐位一致；它们不是 ECS `Light`（不抢 index、不进 `simHash`、不进点光阴影选灯）。
 * @return 主灯（Light.index == 0；无灯 entity 时 = 默认 Light{}）——阴影矩阵与
 *         ambient 也要它（主灯 = 页面主光源）
 */
export Light fillLightData(entt::registry& rg, const glm::dvec3& cameraPosition,
	const glm::dvec3& origin, FrameDrawList& out, bool pointLightsViaDi = false);

/**
 * 每帧填 SSR 正向矩阵（scene data 尾区 kSceneDataSsrOffset = 本帧**抖动后** proj·view，
 * 与 @64 skyInvViewProj 严格互逆；口径 → scene_data.cppm 该区注释）。定义在
 * render_list_impl（partition impl unit，实现侧不写 export）。导出为**可测接缝**
 * （12.3d fillShadowData 同款先例）：口径契约「取 viewProj.proj（注入抖动那一份）而非
 * projUnjittered」必须两态可直打才有判据，回归断言 = tests/test_ssr_viewproj。
 * @param out      出参：本帧 draw list（写 sceneData.ssrViewProj）
 * @param viewProj 本帧实际投影上下文（proj = 注入抖动那一份，taaSystem 之后）
 */
export void fillSsrViewProj(FrameDrawList& out, const ViewProjection& viewProj);

/**
 * 每帧填 SSR 尾区的**两个参数子区**（scene data @723776 系数 vec4 + @723792 门控 vec4；
 * 口径 → scene_data.cppm 各区注释）。定义在 render_list_impl（partition impl unit，实现侧
 * 不写 export）。导出为**可测接缝**（fillSsrViewProj 同款先例）：回归断言 =
 * tests/test_ssr_params（两源结构：写入侧 C++ 常量、读回侧字面量 723776/723792）；
 * 上游配置往返（lua 文本 → loadRuntimeConfig）另测于 tests/test_scene_config。
 *
 * **一次填两槽**是刻意的：两槽永远同源同帧（同一个 SsrTuning 派生），拆成两个接缝 =
 * 允许出现"系数是新的、门控是旧的"这种半帧状态。
 *
 * @param out    出参：本帧 draw list（写 sceneData.ssrParams / sceneData.ssrGate）
 * @param bounds 本帧场景聚合包围球（boundsSystem 产物，空场景 radius = 0 原样透传——
 *               兜底住在消费端 shader，CPU 不做第二真相源）
 * @param tuning 本帧 SSR 系数（registry ctx，启动期由 RuntimeConfig 拷入；CPU 侧**不**
 *               clamp、不校验不变式，理由 → readSsrBlock 注释）
 */
export void fillSsrParams(FrameDrawList& out, const SceneBounds& bounds,
	const SsrTuning& tuning);

/**
 * 每帧填湿面尾区的**两个参数子区**（scene data @723968 身份调制系数 vec4 + @723984
 * 空间变化 vec4；口径 → scene_data.cppm 各区注释）。定义在 render_list_impl（partition
 * impl unit，实现侧不写 export）。导出为**可测接缝**（fillSsrParams 同款先例）：回归断言 =
 * tests/test_wet_params（两源结构：写入侧 C++ 常量、读回侧字面量 723968/723984）；
 * 上游配置往返（lua 文本 → loadRuntimeConfig）另测于 tests/test_scene_config。
 *
 * **一次填两槽**是刻意的：两槽永远同源同帧（同一个 WetTuning 派生），拆成两个接缝 =
 * 允许出现"系数是新的、空间参数是旧的"这种半帧状态。
 *
 * @param out    出参：本帧 draw list（写 sceneData.wetParams / sceneData.wetSpatial）
 * @param tuning 本帧湿面参数（registry ctx，启动期由 RuntimeConfig 拷入；CPU 侧**不**
 *               clamp、不校验不变式——`strength = 0` 是合法消融档，理由 → readWetBlock 注释）
 * @param origin 本帧渲染原点（`RenderOrigin::position`，绝对层，带 `SpaceRender` 身份）。
 *               🔴 是**参数不是全局**（与 toRelative 同一条纪律：调用点传进来，接缝不自己去读别人的 ctx）
 * @param anchor 场景锚（`WetAnchor::position`，绝对层，带 `SpaceWet` 身份，装配期写死）。
 *               wetSpatial.zw = `wetAnchorOffset(origin, anchor)` = 图案的世界锚定偏移（债-152）
 * 债-219 刀B：两枚原点身份不同，传反是编译错误。
 */
export void fillWetParams(FrameDrawList& out, const WetTuning& tuning,
	const Origin<SpaceRender>& origin, const Origin<SpaceWet>& anchor);

/**
 * 每帧填水面 v0 参数区（scene data 尾区 `kSceneDataWaterOffset`，binding 53 的
 * `WaterParamsBlock`；P1-E2 起十六个 vec4，含水体掩码）。定义在 render_list_impl
 * （partition impl unit）。
 * 导出为**可测接缝**（fillWetParams 同款先例）：回归断言 = 写入侧字段与 `WaterTuning`
 * 逐字段一致；上游配置往返 = tests/test_scene_config 的 water 块用例。
 *
 * @param out    出参：本帧 draw list（写 sceneData.waterView/.../waterMaskParams）
 * @param tuning 本帧水面参数（registry ctx，启动期由 RuntimeConfig 拷入；CPU 侧不 clamp）
 * @param origin 本帧渲染原点（水位减 y、掩码形状减 xz；是参数不是全局，纪律同 fillWetParams）
 */
export void fillWaterParams(FrameDrawList& out, const WaterTuning& tuning,
	const glm::dvec3& origin);

/**
 * RTGI 探针网格参数（scene data 尾区 `kSceneDataRtgiOffset`，3×vec4，light.frag 的 GI 项）。
 *
 * 口径：`rtgiGrid = (consume, resX, resY, resZ)`；`rtgiOrigin = aabbMin − origin`（**渲染
 * 相对空间**，收窄到 float——G-buffer 的 P 是相对的，同一条减法见 `RtgiGridTuning` 注释）；
 * `rtgiExtent = aabbMax − aabbMin`。门关（`consume = false`）写 0/1 仍全 0 以外的值无害：
 * shader 按 grid.x 早退，不读 origin/extent 的物理含义。
 * @param out    出参：本帧 draw list（写 sceneData.rtgiGrid / rtgiOrigin / rtgiExtent）
 * @param tuning 本帧网格参数（registry ctx，启动期由 RuntimeConfig 拷入）
 * @param origin 本帧渲染原点（`RenderOrigin::position`，绝对层，带 `SpaceRender` 身份；
 *               是参数不是全局，纪律同 fillWetParams）。`rtOrigin` 的差只在
 *               `originDelta` 里显式发生（债-219 刀B）
 * @param prevOrigin 上一帧渲染原点（`TaaState::payloadPrevOrigin`，带 `SpacePrev` 身份；
 *               债-211 写进 `prevRtgiGridShift = prevOrigin − rtOrigin`）。⚠ 不能传
 *               `taa.prevOrigin`：`taaSystem` 在 renderListSystem 之前已把它推进成本帧原点
 * @param directGt 🔴 debug-only 门 `rtgi.direct_gt`（SceneEnv::directGt；写 aoParams.y）——
 *                 true ⟹ light.frag 的 GI 项改采屏幕空间逐像素直接辐照度（binding 47）。
 *                 默认 false = 出厂 bake 逐位不变；语义 → runtime_config.cppm `rtgiDirectGt`
 *
 * `aoParams.x` 是保留位（恒 0，旧 AO 通道编码已随 SSAO 删除）；`aoParams.zw` 自实时单帧消费
 * 这一刀起占用（此前恒 0 的「保留」位）：z = `tuning.realtimeConsume`（图事实
 * `rtgiTraceDecorated`，1 ⟹ `rtgiIrradiance` 改采 `rtgi_diffuse_full` 并乘 π），
 * w = `kRtgiSignalScale`（历史半→全 uv 换算常数，消费者不写死）。
 * 门关 z 恰为 0、w 恒为那个常量 ⟹ **门关路径的尾区字节仍可预测**（w 不是脏值，是从常量导出的）。
 */
export void fillRtgiParams(FrameDrawList& out, const RtgiGridTuning& tuning,
	const Origin<SpaceRender>& origin, const Origin<SpacePrev>& prevOrigin,
	bool directGt, bool hitDirectLightsEmpty = false);

/**
 * 选中实体子树 → 高亮 objectSlot 集合（升序）。
 *
 * 判据 = 「这个实体是不是选中实体或它的后代」：逐 MeshRef 实体上溯 Relationship 链，
 * 命中选中实体就收它的槽。这样多 primitive 的模型（根 + N 个子实体）选一次亮整件，
 * 单 primitive 的格子（本 spike）亮一格。不建 parent→children 索引：那是同一关系的
 * 第二份表达（ECS 规范 1），而选中只发生在点击/发布视图时，O(实体数 × 深度) 足够。
 * 上溯有深度上限（`kMaxParentDepth`）：Relationship 是手写组件、没有环检测，坏数据
 * 宁可少收一个槽，也不许帧循环挂死。
 *
 * 定义住在接口 TU（不是 partition impl）：它是 ~20 行纯函数、零帧状态，且要能被单测
 * 直接打（判据 = tests/test_highlight_filter.cppm 的子树两例）。render_list_impl 已贴
 * 500 行文件上限，搬进来只会把它顶破。
 *
 * @param rg 场景 registry
 * @param selected 选中实体（entt::null = 输出空集合）
 * @param out 输出槽集合（先清空；升序，供 highlightMatches 二分）
 */
export void collectHighlightSlots(entt::registry& rg, entt::entity selected,
	std::vector<uint32_t>& out) {
	out.clear();
	if (selected == static_cast<entt::entity>(entt::null))
		return;
	for (const entt::entity e : rg.view<MeshRef>()) {
		entt::entity cur = e;
		for (uint32_t depth = 0; cur != static_cast<entt::entity>(entt::null)
			&& depth < kMaxParentDepth; ++depth) {
			if (cur == selected) {
				out.push_back(rg.get<MeshRef>(e).objectSlot);
				break;
			}
			const auto* rel = rg.try_get<Relationship>(cur);
			cur = rel ? rel->parent : static_cast<entt::entity>(entt::null);
		}
	}
	std::ranges::sort(out);
}

}  // namespace Knodax
