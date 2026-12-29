module;
#include <stddef.h>  // offsetof 宏（不经 import 传递）
export module frame_draw_list;
import kdxglm;

import kdxstd;
import vk_resources;
import lights_types_generated;
import material_types_generated;  // DrawArgs（Phase 7b cullArgs：GPU culling 候选 args）
import scene_forward_types_generated;  // 前向头 SceneLight（C API 反射生成，替换原 LightDataGpu）
import scene_data;  // kSceneShadowCascadeCount（阴影 VP 区容量；单向依赖：scene_data 不认识本模块）
import shadow_config;  // PointShadowMode / PointShadowPolicy（点光阴影策略块的 CPU 来源，I2 Phase 1b）
import mdi_rows;    // MdiShadowRow（★M-1b：真 MDI 行表的行类型；FrameDrawList::mdiSegments 的行）
import compute_push_types_generated;  // CullPush（cull.comp.slang push constant 的反射生成物 = CullFrameInput 的布局单源）
import rtgi_tlas_desc;  // TlasInstanceDesc（RTGI 逐帧 refit 的实例描述；kdxbase 纯值模块，**不是** rt_assembly——见那个模块的头注释）
import history_events;  // HistoryEvents（B2：历史 reset 事件位集，taaSystem 算一次、全消费者同源）
import animation;  // C1：SkinnedPositionBatch（CPU 蒙皮 position，执行器据此 refit 动态 BLAS）

namespace Knodax {

// 绘制契约（ECS 规范 4：渲染 system 产出、执行器盲执行的唯一接口）。
// 2026-09-02 拆自 vkrenderer：struct 与 Renderer 执行器解耦——ecs/截图落盘模块/main 只
// import 本模块即可表达契约，不必拖入整个 Renderer（Vulkan 执行层）。
//
/**
 * 一次绘制（FrameDrawList 的条目；由渲染 system 每帧产出，drawFrame 消费）：
 *   pipeline   = 管线表下标（直接取自资产记录 MeshAsset.pipelineIndex——
 *                启动期经 ShaderRegistry::bindPipelineToAsset
 *                写回，每帧路径零字符串查找，构造后稳定；见 render_list_impl）
 *   pushData   = 本次 draw 的 push constant，布局随管线（CPU 内存录制时读取——
 *                vkCmdPushDataEXT 只要求内存活到录制结束，故帧局部存储即可）
 *   groupCount = drawMeshTasksEXT 的 X（Y/Z 现状恒 1，见 vkrenderer draw 循环）
 */
export struct DrawCall {
	uint32_t pipeline;                    // 管线表下标（ShaderRegistry::entries 下标）
	std::span<const std::byte> pushData;  // push constant 字节序列（DrawArgs，帧局部存储）
	uint32_t groupCount;                  // mesh task group 数（资产记录 MeshAsset.groupCount）
	// ── ★M-1b 真 MDI（docs/mdi_plan.md §19.2 D3：两字段带默认值 = 现行行为，既有全部
	// 聚合构造点零改动）🔴 drawCount > 1 是唯一判据：此时 groupCount 被忽略（GPU 逐行读
	// 行表里的 groupCountX，含 gcX=0 的空转行），push 的 word0 = rowBase（12B 尺寸不变）。
	uint32_t argsOffset = 0;              // 行表字节偏移（= mdiShadowRowLocation 同源 pair 的 argsOffset）
	uint32_t drawCount = 1;               // >1 = 一次 vkCmdDrawMeshTasksIndirectEXT（行数 = 行表段内行数）
};

/**
 * 阴影 pass 的 push constant（Phase 11 批 11.2，8B，与 DrawArgs 不共用块）。
 *
 * **为何不直接给 DrawArgs 加一个 cascadeIndex 字段**：DrawArgs 是 material.slang
 * 的全局共享契约（9B1 条模型管线条目全部按它烘焙 binding mapping，改布局
 * = 整表重建）；而阴影只需多带一个索引。两者的区别在 shader 侧已有例子（体积几何
 * 与牌展示两类管线各自带推理块）。
 *
 * 两个字段都是**纯索引**（AGENTS bindless 原则）：objectIndex 索 scene data 各
 * per-object 表（与 DrawArgs.objectIndex 同值），cascadeIndex 索阴影 VP 区槽。
 */
export struct ShadowDrawArgs {
	uint32_t objectIndex = 0;   // 与 DrawArgs.objectIndex 同值（MeshRef.objectSlot）
	uint32_t cascadeIndex = 0;  // 阴影图分块号（对应 shadow.mapDrawSource 名后缀）
};
static_assert(sizeof(ShadowDrawArgs) == 8,
	"ShadowDrawArgs layout drifted from shadow.mesh.slang ShadowDrawArgs (scalar layout)");

/**
 * 阴影段**簇路径** pass 的 push constant（簇化轴 ★18-B1，12B；spec = "shadow_meshlet"）。
 *
 * = `ShadowDrawArgs` 的两字段原样 + 一枚 `clusterStart`。为什么不复用 8B 那份：本管线要多带
 * 一个选级偏移，而 8B 那份是 shadow.mesh.slang 与 izb_mask 共用的既有契约（改了 = 既有条目的
 * argsSize 全表重烘焙）。§18.3 三条扩法里选「偏移走 push constant」正是为了这条：零 scene
 * data 变更、零反射重跑、旧 shadow 管线一字节不动。
 *
 * 三个字段全是**纯索引/偏移**（AGENTS bindless 原则）。
 *
 * 🔴 ★M-1b MDI 变体（spec "shadow_meshlet_mdi"）下**同尺寸换语义**（§19.2 D1）：word0 =
 * `rowBase`（行基址，不是 objectIndex）、word2 = reserved（clusterStart 进行表 word[4]）。
 * 尺寸不变 = 条目 argsSize 与执行器通用 push 路径一字节不动——这正是 D1 选 12B 复用块的理由。
 */
export struct ShadowMeshletDrawArgs {
	uint32_t objectIndex = 0;    // 与 DrawArgs.objectIndex 同值（MeshRef.objectSlot）
	uint32_t cascadeIndex = 0;   // 阴影图分块号（同 ShadowDrawArgs.cascadeIndex）
	/**
	 * 🔴 **相对 `ObjectClusterRange::base` 的偏移**，不是全局簇下标——口径 = 批 A 的
	 * `MeshletLodPrimRange::start`（meshlet_lod.cppm）。shader 侧 `cluster = base +
	 * clusterStart + (groupID.x >> 1)` 里 base 由 `readObjectClusterRange(objectIndex)` 提供，
	 * 两者拼起来才是簇下标；传全局下标会在「同资产多 prim / 多实例」上错（base 被加两遍）。
	 */
	uint32_t clusterStart = 0;
};
static_assert(sizeof(ShadowMeshletDrawArgs) == 12,
	"ShadowMeshletDrawArgs layout drifted from shadow_meshlet.mesh.slang ShadowMeshletDrawArgs (scalar layout)");

/**
 * 真 MDI 阴影段的**一个级联段**（★M-1b，docs/mdi_plan.md §19.2 D4 / §19.5）。
 *
 * CPU 侧行表（帧局部，与 DrawCall::pushData 同一条生命周期规则：录制期读取即完成使命），
 * 执行器录制期经 `MeshletShadowArgsService::upload(frameSlot, firstRow, rows)` 落 GPU。
 * 🔴 `loc` 的两个字段 = **同一次** `mdiShadowRowLocation(sliceRows, frameSlot, firstRow)`
 * 的返回（§19.5：`argsOffset` 与 `rowBase` 各算一遍迟早漂，漂了 = shader 读错行 = 画错几何
 * 且不报错）。采集侧只准经那一个具名入口算一次并把整对存下来；`sliceRows` 取载体的
 * `sliceRows()`（装配层 ctx 搬入），帧槽起点 = `firstRow`（段在 slice 内的行号，由采集侧
 * 按级联打包，录制期 upload 用同一对输入 → 落点与读数构造性同源）。
 *
 * `taskCount`（债-113）= 本段 task 数 = Σ 各行 `groupCountX`（★M-3T-c 起 gcX 的单位就是 task）。
 * 🔴 **唯一产地 = 构建器的聚合锚 `MdiShadowRowTable::sumGroupCountX`**（该锚已被不变量 3 逐行
 * 对账过），录制侧只搬运不重算 —— 它是 `mdi.tasks` 计数器的读数来源，而那条计数器的意义就是
 * 「task 形态的收益会不会静默回退」，所以**只准有一个出处**：在录制侧另算一遍 = 锚与读数分家，
 * 也正是「把行表语义漏进盲执行器」（ECS 规范 4）的入口。
 */
export struct MdiShadowSegment {
	uint32_t cascadeIndex = 0;      // 阴影图分块号（0..k-1；2026-11-01 起含 c0，见 §18.6 修订）
	uint32_t firstRow = 0;          // 本段在**一个帧槽 slice 内**的起始行号（行序 = 候选序）
	uint32_t rowCount = 0;          // 本段行数（= 本帧可切候选数，各级联同值；含 gcX=0 空行）
	uint32_t taskCount = 0;         // 本段 task 数 = Σ gcX（唯一产地 = 构建侧锚，见上）
	uint32_t pipeline = 0;          // MDI 管线条目下标（asset.shadowMeshletMdiPipelineIndex）
	uint32_t frameSlot = 0;         // 🔴 算 pair 依据的帧槽号（录制侧核对同帧，失配 = 契约破）
	Knodax::MdiShadowRowLocation loc;  // argsOffset + rowBase（同源 pair，唯一产地见上）
	std::span<const Knodax::MdiShadowRow> rows;  // 本段行（帧局部存储，规则同 pushData）
};

/**
 * 零值点光阴影策略块 = `point_shadows = "off"/"rt"` 的线上形态，也是每帧填充的起点。
 *
 * 🔴 显式逐字段清零，不用 `PointShadowPolicyBlock{}`：glm::vec4 的默认构造在本项目的 GLM
 * 宏配置下**不清零**（同 CullFrameInput 头注释那条），空聚合初始化留给数组元素的是未初始化字节
 * ——而本块每帧被无条件整块拷进 scene data，脏字节会让旧档的"构造性逐位不变"变成巧合。
 * @return 全零块（flags.x = policyActive = 0）
 */
export inline PointShadowPolicyBlock emptyPointShadowPolicyBlock() {
	PointShadowPolicyBlock block;
	block.selection = glm::vec4{0.0f};
	block.rt = glm::vec4{0.0f};
	block.evssm = glm::vec4{0.0f};
	block.flags = glm::vec4{0.0f};
	block.overrides.fill(glm::vec4{0.0f});
	return block;
}

/**
 * 零值点光 EVSSM face 数据块（I2 Phase 3a）= `off`/`rt`/`rt_ssp` 档的线上形态，也是每帧填充的
 * 起点。
 *
 * 🔴 显式逐字段清零，理由同 emptyPointShadowPolicyBlock：glm::vec4 默认构造在本项目 GLM 宏
 * 配置下不清零，而本块每帧被整块拷进 scene data。`lightTileBase` 是唯一非零默认：全 −1 =
 * 「场景灯不在图集」→ 采样端回退 RT/旧路径；只有入选灯的下标才被改成 tileBase。
 * @return 全零块（lightTileBase = −1，lightParams.w = selected = 0）
 */
export inline PointShadowFaceBlock emptyPointShadowFaceBlock() {
	PointShadowFaceBlock block;
	const ObjectMatrix zeroMatrix{
		.c0 = glm::vec4{0.0f}, .c1 = glm::vec4{0.0f},
		.c2 = glm::vec4{0.0f}, .c3 = glm::vec4{0.0f}};
	block.viewProj.fill(zeroMatrix);
	block.nearRange.fill(glm::vec4{0.0f});
	block.lightPositionRange.fill(glm::vec4{0.0f});
	block.lightParams.fill(glm::vec4{0.0f});
	block.lightAtlas.fill(glm::vec4{0.0f});
	block.lightTileBase.fill(glm::vec4{-1.0f});
	return block;
}

/**
 * 后端枚举 → 线上码（schema 常量 = 唯一声明点，见 scene_forward_schema.lua；
 * shader 侧同名锚点在 point_shadow_policy.slang）。
 * @param backend 后端
 * @return kPointShadowBackend{Off,RtSsp,Evssm}
 */
export inline uint32_t pointShadowBackendCode(PointShadowBackend backend) {
	switch (backend) {
		case PointShadowBackend::off: return kPointShadowBackendOff;
		case PointShadowBackend::rtSsp: return kPointShadowBackendRtSsp;
		case PointShadowBackend::evssm: return kPointShadowBackendEvssm;
	}
	return kPointShadowBackendOff;  // 不可达（枚举穷尽）
}

/**
 * 分层度量枚举 → 线上码（初版只有 view_depth；枚举扩展时这里必须同步，switch 穷尽无 default）。
 * @param metric 度量
 * @return kPointShadowLayerMetricViewDepth
 */
export inline uint32_t pointShadowLayerMetricCode(PointShadowLayerMetric metric) {
	switch (metric) {
		case PointShadowLayerMetric::viewDepth: return kPointShadowLayerMetricViewDepth;
	}
	return kPointShadowLayerMetricViewDepth;  // 不可达（枚举穷尽）
}

/**
 * 档位 → policyMode 码：off/rt = legacy（0，旧档不用策略），其余三档各自一码。
 * @param mode 点光阴影档位
 * @return kPointShadowPolicyMode{Legacy,RtSsp,Evssm,Hybrid}
 */
export inline uint32_t pointShadowPolicyModeCode(PointShadowMode mode) {
	switch (mode) {
		case PointShadowMode::off:
		case PointShadowMode::rt: return kPointShadowPolicyModeLegacy;
		case PointShadowMode::rtSsp: return kPointShadowPolicyModeRtSsp;
		case PointShadowMode::evssm: return kPointShadowPolicyModeEvssm;
		case PointShadowMode::hybrid: return kPointShadowPolicyModeHybrid;
	}
	return kPointShadowPolicyModeLegacy;  // 不可达（枚举穷尽）
}

/** 该档位是否在运行期消费策略块（off/rt = 不读 = 构造性逐位不变）。 */
export inline bool pointShadowPolicyRuntimeActive(PointShadowMode mode) {
	return mode == PointShadowMode::rtSsp || mode == PointShadowMode::evssm
		|| mode == PointShadowMode::hybrid;
}

/**
 * 该档位是否需要**点光 EVSSM face 数据/管线**（只有 evssm/hybrid；`rt_ssp` 是 RT 后端，
 * 不建 face 图集也不选灯）。
 *
 * 单一判据：`render_list_point_shadow::selectPointEvssmLights`（要不要选灯）与
 * `ShaderRegistry::addPointFaceShadowClone`（要不要建 face 管线克隆）同吃这一条——
 * 两处各写一遍 `mode == evssm || mode == hybrid` 迟早一处漏改，症状是「数据选了灯、没有管线画」
 * 或反之（都静默）。
 * @param mode 点光阴影档位
 * @return true = evssm/hybrid
 */
export inline bool pointShadowEvssmDataActive(PointShadowMode mode) {
	return mode == PointShadowMode::evssm || mode == PointShadowMode::hybrid;
}

/**
 * `PointShadowPolicy` 配置 → `PointShadowPolicyBlock` 线上字节（**唯一编码点**，纯函数）。
 *
 * 契约（scene.slang 那个 struct 有逐字段语义）：
 *  · off/rt → **全零块**（flags.x = 0；旧档不读 = 构造性逐位不变，不是"读了恰好等于默认"）；
 *  · rt_ssp/evssm/hybrid → 各码 + nearDistance/SSP/EVSSM 预算 + flags.x = 1；
 *  · overrides 逐条写（容量 = 生成物的数组长度；解析器已拒超容量，这里再夹一次是防越界写）。
 *
 * 为什么不 clamp 数值：取值域是解析器的职责（fail-fast，见 PointShadowPolicy 注释）；
 * 这里只做**有损类型收窄**（double → float，场景参数的量级下无意义损失）。
 * @param mode   点光阴影档位（决定 policyMode 与 active）
 * @param policy 已解析/校验的策略块
 * @return 线上块（off/rt = 全零）
 */
export inline PointShadowPolicyBlock pointShadowPolicyBlockOf(
	PointShadowMode mode, const PointShadowPolicy& policy) {
	PointShadowPolicyBlock block = emptyPointShadowPolicyBlock();
	if (!pointShadowPolicyRuntimeActive(mode))
		return block;
	block.selection = glm::vec4{
		static_cast<float>(pointShadowBackendCode(policy.nearBackend)),
		static_cast<float>(pointShadowBackendCode(policy.farBackend)),
		static_cast<float>(pointShadowLayerMetricCode(policy.layerMetric)),
		static_cast<float>(policy.nearDistance)};
	block.rt = glm::vec4{static_cast<float>(policy.nearSsp),
		static_cast<float>(policy.evssmMaxLights),
		static_cast<float>(policy.evssmFaceResolution),
		static_cast<float>(policy.evssmExponent)};
	block.evssm = glm::vec4{static_cast<float>(policy.evssmSearchRadius),
		static_cast<float>(policy.evssmMaxPenumbra),
		static_cast<float>(pointShadowPolicyModeCode(mode)), 0.0f};
	const size_t count
		= std::min(policy.overrides.size(), size_t{kPointShadowOverrideCapacity});
	block.flags = glm::vec4{1.0f, static_cast<float>(count), 0.0f, 0.0f};
	for (size_t i = 0; i < count; ++i) {
		const PointShadowLightOverride& o = policy.overrides[i];
		block.overrides[i] = glm::vec4{static_cast<float>(o.lightIndex),
			static_cast<float>(pointShadowBackendCode(o.backend)), static_cast<float>(o.ssp),
			static_cast<float>(o.nearDistance)};
	}
	return block;
}

/**
 * 场景级每帧动态数据（Phase 5 批次 2，bindless）：渲染 system 产出、drawFrame 消费——
 * CPU 写 staging[currentFrame] + 录制期 vkCmdCopyBuffer 拷进 scene data buffer
 *（布局契约见 scene.slang SceneLight / scene_forward_types_generated）。objectMatrices 按
 * **对象矩阵槽**（MeshRef.objectSlot，实例级；DrawArgs.objectIndex = 同值——Phase 6
 * instancing：同 asset 多实例各持独立槽，**非**资产 id 索引），span 指向渲染 system
 * 帧局部存储（录制期读取即完成使命，同 DrawCall.pushData 生命周期规则）。
 */
export struct SceneFrameData {
	SceneLight light;  // scene data @0 头单灯（readSceneLight 消费，布局见 scene_forward_types_generated）
	// Phase 5.5 env 参数（scene data 头 @48/@52，原 16B 保留区启用；shader 端
	// pbr.slang readEnvParams 字面量一致）：x=envIntensity y=envMipRange（=L−1，0 = 无环境）
	glm::vec2 envParams{0.0f};
	// Phase 8 收尾：tonemap 曝光（scene data 头 @56 保留区，tonemap.frag 直读；
	// ACES 前线性倍率，1.0 = 直通旧行为）
	float exposure = 1.0f;
	// Phase 11 批 11.4：SSAO 施加强度（scene data 头 @60，头部保留区最后一格；
	// tonemap.frag `lerp(1, ao, strength)` 的 strength，0 = 逐位旁路）
	float aoStrength = 0.0f;
	// Phase 8 批次 ④a：漫反射辐照度 radiance SH9（scene data 尾区 kSceneDataIrradianceOffset，
	// 9×vec4 .xyz=系数，scene.slang irradiance(N) 消费）；renderListSystem 每帧从
	// Resources::getEnvIrradianceSH 填。
	std::array<glm::vec4, 9> irradianceSH{};
	// Phase 5.5 批次 4：天空盒 clip→world 矩阵（scene data @64，sky.slang skyClipToWorld；
	// = inverse(proj·view)，renderListSystem 每帧从 ViewProjection 推导）
	glm::mat4 skyInvViewProj{1.0f};
	std::span<const glm::mat4> objectMatrices;  // scene data @256 对象矩阵表（spin·world，按 objectSlot 索引）
	// Phase 7b+（NV DGC 规避）：per-object MVP 表（scene data @kSceneDataMvpTableOffset，
	// 按 objectSlot 索引，值 = 原 DrawArgs.mvp 位级一致；shader readObjectMvp）
	std::span<const glm::mat4> objectMvps;
	// Phase 7b+（续）：per-object 材质/几何表（scene data @kSceneDataDrawTableOffset，
	// 按 objectSlot 索引；shader readObjectDraw 消费，DrawArgs 仅剩 objectIndex）。
	// Phase 10 批 10.2a 单源化：条目类型 = scene_forward_types_generated 的 ObjectDraw
	//（scene.slang struct 经 C API 反射生成 + 逐字段 offsetof static_assert，手写
	// ObjectDrawGpu 已删；布局 @0 totalTri|vertOff|roughnessMetallic / @16 baseColor /
	// @32 emissive，emissive.w = MASK alphaCutoff）
	std::span<const ObjectDraw> objectDraws;
	// P2a：per-object 材质扩展表（scene data 尾区 kSceneDataObjectMaterialExtOffset，按 objectSlot
	// 索引；clearcoat/sheen/透射参数/法线 Y 约定，字段 → scene.slang ObjectMaterialExt）。
	// 与 objectDraws 同为帧局部存储 span，录制期由 Renderer::writeSceneStaging 读取；
	// 空 span = 整区全 0（无扩展的老场景路径：shader 侧 normalYSign 0 归 +1、hasShadingExt 假）。
	std::span<const ObjectMaterialExt> objectMaterialExts;
	// 骨骼动画 B1a：per-object 蒙皮表（scene data @kSceneDataObjectSkinOffset，按 objectSlot
	// 索引；renderListSystem 从 MeshAsset 的 BDA/关节数填，jointCount 恒 0 = **本批零消费者**）。
	// 与 objectDraws 同为帧局部存储 span，录制期由 Renderer::writeSceneStaging 读取。
	std::span<const ObjectSkin> objectSkins;
	// 骨骼动画 B1a：关节调色板区（scene data @kSceneDataJointPaletteOffset，mat4 列主序，
	// 资产局部空间 jointWorld·inverseBind）。**本批恒空 span** ⟹ 写端把整区清 0；B1b 才产数据。
	std::span<const glm::mat4> jointPalettes;
	// D 批（债-35 ②）：上一帧调色板/每槽偏移/对象矩阵快照（animationSystem 在清空前换出，
	// mirrorObjectTables 镜成 span）。门 velocity.object_motion 关 = 三件全空 ⟹ 执行器零命令。
	// 与 objectSkins 配套：写端按本帧 ObjectSkin.paletteOffset 把 prev palette 重排到同一下标，
	// 使 shader 用同一个 paletteOffset 读本帧与上一帧调色板。
	std::span<const glm::mat4> prevJointPalettes;
	std::span<const uint32_t> prevPaletteOffsetBySlot;
	std::span<const glm::mat4> prevObjectMatrices;
	// 债-212：逐 objectSlot 的 moved 位（纯 CPU 侧，不进 scene data）。1 = 本帧 absolute 世界
	// 矩阵与上一帧不同 ⟹ 即使 jointCount=0（非蒙皮刚体）也要走 velocity_skinned prepass，
	// 否则它的物体自身速度进不了速度附件（TAA/FSR 拖影）。门关 = 空 span = 零新增 draw。
	// 生命周期同 objectMatrices（RenderListState 帧局部存储，活到录制结束）。
	std::span<const uint8_t> movedObjectSlots;
	// P2-I I1：前向灯数组（运行期容量，每帧由 fillLightData 按灯实体数填；不再有 8 槽上限）。
	// lightCount = 有效槽数；写入端（Renderer::updateForwardLightBuffer 的调用点）显式校验
	// 不超过 Resources::forwardLightCapacity；超了报错不截断。scene data 头 @0 单灯
	// （eyePos/ambient 共享项）与之独立填，消费方见 scene.slang readSceneLight。
	uint32_t lightCount = 0;
	std::vector<GpuLight> lightArray;
	// DI 专用灯数组（Stage 2，`docs/restir_di_plan.md`）：容量由 Resources::ensureDiLightSlot
	// 按场景灯数运行期分配（不再固定 16）。字段 = 同一反射契约 `GpuLight`；fillLightData 每帧
	// 重新填满（不留上帧残值）。
	uint32_t diLightCount = 0;
	std::vector<GpuLight> diLightArray;
	// Phase 11 批 11.2：级联阴影光空间 VP（scene data 尾区 kSceneDataShadowMatrixOffset，
	// 索引 = cascade 号，列主序，shader scene.slang readShadowViewProj 消费）。区容量 =
	// kSceneShadowCascadeCount（一次留够 4 槽，见 scene_data.cppm 该区注释）；5a-1 只写
	// [0]（单级、拟合场景包围球、相机无关 = 无爬行），[1..3] 留单位阵（尚无消费者）。
	std::array<glm::mat4, kSceneShadowCascadeCount> shadowViewProj{};
	// 阴影采样参数（迁移批 S-2 起 = scene data 阴影参数区 `ShadowParamsBlock`（binding 29）
	// 的九个字段，字段序即下面声明序；写入端 writeSceneStaging 按生成 struct 整块 memcpy，
	// 本文件不再有「逐字段基址常量」——旧 kSceneDataShadowSplitsOffset 等 9 个已删）：
	//  · shadowSplits —— 每级远截止（线性视深，选级用；当前未切分 = 全小值、全落级 0）
	//  · shadowTexelSizes —— 每级阴影图 texel 的世界尺寸（2·r/mapSize，normal offset 用）
	//  · shadowParams —— (x=normalOffsetScale, y=总开关, z=shadowFar, w=保留)
	//  · shadowDepthBias —— 🔴 逐级 NDC 深度偏置（索引 = cascade，债-157）：
	//    = kShadowDepthBiasWorld / 该级光空间盒深度跨度（CPU 换算，见 render_list_impl
	//    的 shadowDepthBiasNdc）⟹ 每级「NDC 值 × 该级跨度」都等于同一个世界常数。
	glm::vec4 shadowSplits{1e9f, 1e9f, 1e9f, 1e9f};
	glm::vec4 shadowTexelSizes{};
	glm::vec4 shadowParams{};
	glm::vec4 shadowDepthBias{};
	// · shadowAtlas —— (图集边长, 单块边长, 分块列数, 保留)；shadow.slang 用它把级联块的
	// 光空间 uv 叠到图集上（与图装饰的分块子矩形同源）。
	glm::vec4 shadowAtlas{2048.0f, 1024.0f, 2.0f, 0.0f};
	// · shadowPcss —— 批 11.5 PCSS 参数（半影全宽系数 2·tan(θ/2), blocker 搜索半径[图集纹素],
	//   半影半径上限[图集纹素], 保留）。只有 -DPCSS_SOFT 变体消费（scene.slang readShadowPcss）；
	//   原版 SPV 不读该字段 = 门关红线。默认值 = diagnostics 默认（tan(0.53° 全宽)、16、32）
	glm::vec4 shadowPcss{0.00925f, 16.0f, 32.0f, 0.0f};
	// · shadowEvssm —— 批 11.6 EVSSM 参数（半坡 tan(θ/2), 搜索半径[图集纹素 mip0 域],
	//   半影半径上限[图集纹素], 矩链最大 mip）。只有 -DEVSSM_SOFT 变体消费（scene.slang
	//   readShadowEvssm）；原版 SPV 不读该字段 = 门关红线。
	glm::vec4 shadowEvssm{0.00465f, 24.0f, 48.0f, 7.0f};
	// · shadowEvssmConst —— 批 11.6 EVSSM 常量 vec4（x = EVSM 指数 c，yzw 留白）。只有
	//   -DEVSSM_SOFT 变体消费（scene.slang readShadowEvssmExponent）；原版 SPV
	//   不读该字段 = 门关红线。值 = vk_resources kEvssmExponent（唯一权威源，
	//   生产/消费/fallback 三方同源——禁在此写死字面量）。
	glm::vec4 shadowEvssmConst{kEvssmExponent, 0.0f, 0.0f, 0.0f};
	// ── 批 12.6 TAA（时域抗锯齿）帧间载荷，scene data TAA 区（迁移批 S-4 起 = 契约
	//    TaaParamsBlock 的六字段，binding 30 载体；字段序即下面声明序）──
	// 口径（**改动前必读**，全量推导 → scene_data.cppm kSceneDataTaa* 区注释）：
	//   重建世界坐标 = 本帧**抖动后**逆矩阵（与深度缓冲配套）；投回上一帧 = 上一帧
	//   **抖动后**矩阵（产出**抖动网格**坐标），随后在 taa.frag 减 c_{t−1} 落回**基空间**
	//   历史网格。生产者 = ecs taaSystem。
	// 默认值 = **完全旁路**（params.y historyValid = 0 → taa.frag 直接输出本帧）。
	glm::mat4 taaPrevViewProj{1.0f};
	glm::mat4 taaMotion{1.0f};  ///< prevSpin · inverse(curSpin)（spin 关 = 单位阵）
	/// (feedback, historyValid, **本帧内容位移 c_t** x/y px)
	/// ⚠ zw 自批 13.5 起被 taa.frag **真正使用**（输入侧 un-jitter）；此前装 jitterPx
	///   但 shader 从未读它（死载荷）。口径 = `taa_jitter.cppm::contentShiftPx`，非 jitterPx。
	glm::vec4 taaParams{0.0f};
	/// · taaPrevContentShift —— 批 13.5 历史基空间修正：**上一帧内容位移** c_{t−1}
	///   (x, y = 像素, z/w 保留)，契约字段 TaaParamsBlock::prevContentShift（复用批 13.2
	///   基空间偏移删除后
	///   空出的槽 ⟹ **零布局变更**）。taa.frag 把抖动网格的 prevUv 减它才落到基空间历史网格。
	///   默认值 = 全 0 ⇒ 减法逐位恒等（TAA 关 / jitter_scale=0 走这条，BIT-IDENTICAL 基线）。
	glm::vec4 taaPrevContentShift{0.0f};
	/// · taaInputKernel —— 批 13.8 输入侧 un-jitter 的**重建核选择**（x = 0 双线性 / 1 CR 4×4 /
	///   2 Lanczos3 6×6，yzw 保留），契约字段 TaaParamsBlock::inputKernel。默认 0 = 走改前那条 `SampleLevel`
	///   ⟹ **逐位今天**（门红线 = `just shot` sha256）。消费者 = taa.frag `sampleInputColor`。
	glm::vec4 taaInputKernel{0.0f};
	/// · taaClipControl —— 批 13.11 **历史裁剪消融门**（x = clip_mode：0 现行 / 1 关盒 /
	///   2 绕 centroid 扩 1.5× / 3 box9 / 4 软裁剪 / … / 10 臂 8 + α 逐像素 / 11 记忆挂重投影位移 /
	///   **13 臂 11 + α 也吃 gate**（批 13.15b，债-69 修法；⚠ 12′ 预留给 FSR3 加性可信度）
	///   （判据与两条已知缺陷 → `phase13_plan.md` §1.14、§1.21）；y = 软裁剪 λ（mode=4）/
	///   decay（mode=7~11/13），**z = 短窗端点（臂 10 与臂 13 读）**），
	///   契约字段 TaaParamsBlock::clipControl。默认 0 = 现行那条硬裁剪 ⟹ **逐位今天**（门红线 = `just shot` sha256）。
	///   为什么要有：`clipToAabb` 在 blend 之前替换历史 ⟹ 一次裁剪 = 一次历史重置，而 1px 高对比
	///   细线的 box5 随抖动相位双峰 ⟹ 静止机位残余 97.8% 住在这条路上（`git:调试历史` 2026-10-06）。
	glm::vec4 taaClipControl{0.0f};
	// ── 去噪尾的相机快照（**不进 scene data buffer**：无 shader 消费者，纯 CPU 侧）。
	//    矩阵与 jitter 字段是 vendor 去噪尾（2026-11-20 已删除）留下的共用点，保留不改结构；
	//    历史 reset 判据 B2 起统一走下面的 `historyEvents`（不再有第二份 bool）。
	/// 本帧 world→view（非抖动）。
	glm::mat4 denoiseView{1.0f};
	/// 上一帧 world→view。
	glm::mat4 denoisePrevView{1.0f};
	/// 本帧**未抖投影**（view→clip；外部参考实现的 `viewToClipMatrix`，**不是** proj·view）。
	glm::mat4 denoiseViewToClip{1.0f};
	/// 上一帧**未抖投影**（外部参考实现的 `viewToClipMatrixPrev`）。
	glm::mat4 denoisePrevViewToClip{1.0f};
	/// 当前世界 → 上一帧 view（= `prevView · payloadMotion`；外部参考实现的 `worldToViewMatrixPrev`）。
	/// 世界空间随场景自旋/渲染原点差变化，单给 `prevView` 会让外部参考实现的 `mv.z` 与
	/// `Xprev` 重建错一个刚体变换。
	glm::mat4 denoiseWorldToViewPrev{1.0f};
	/// 本帧相机抖动（像素，[-0.5,0.5]）。aa=off ⇒ 0。
	glm::vec2 denoiseJitter{0.0f};
	/// 上一帧相机抖动。
	glm::vec2 denoisePrevJitter{0.0f};

	// ── Phase 15 批 15.1 SSR（屏幕空间反射）帧载荷，scene data 尾区 SSR 区（迁移批 S-3 起
	//    = 契约 SsrParamsBlock 的 viewProj / params / gate 三字段，binding 31 载体）──
	/// 本帧**抖动后** proj·view（与 @64 skyInvViewProj 严格互逆、与深度缓冲配套；口径与
	/// 「为什么不让 shader 自己求逆」→ scene_data.cppm kSceneDataSsrOffset）。生产者 =
	/// fillSsrViewProj（render_list_impl，可测接缝）。交付时无消费者 = 写它不改像素。
	glm::mat4 ssrViewProj{1.0f};
	/// · ssrParams —— SSR 系数（vec4）= (SceneBounds.radius, maxDistanceRadii,
	///   thicknessPx, biasPx)：x = 尺度无关参数锚点（口径 → scene_data.cppm SSR 区注释），
	///   yzw = 由它导出的三个无量纲系数（configs/runtime.lua
	///   `ssr` 块，**每帧量**）。生产者 = fillSsrParams（render_list_impl，可测接缝）。
	glm::vec4 ssrParams{0.0f};
	/// · ssrGate —— SSR 粗糙度门控（vec4）= (roughFull, roughCutoff, blurScale, 0)。
	///   与场景尺度无关，故与 ssrParams 分槽（分组理由 → scene_data.cppm 该区注释）。
	///   z = blurScale（批 15.3B，ssr_apply 螺旋模糊半径系数，全分辨率 px 口径）。
	///   生产者同 fillSsrParams（一次填两槽，两槽永远同源同帧）。
	glm::vec4 ssrGate{0.0f};
	// ── Phase 15 批 15.2 子步 A 湿面参数，scene data 尾区 @723968 ──
	/// · wetParams —— 湿面身份调制系数子区 @723968（vec4）= (strength, dark, roughLo,
	///   roughHi)：x = 总开关兼强度（0 = 关 = 消融档，**默认 1.0 = 开**）。湿面**身份**
	///   （哪些面湿）不占参数 = 1 − smoothstep(ssrGate.x, ssrGate.y, roughness)，与 SSR
	///   门控同区间同源（理由 → scene_data.cppm 湿面区注释）。生产者 = fillWetParams
	///   （render_list_impl，可测接缝）。消费者 = deferred_geometry.frag.slang 湿面调制（15.2B）。
	glm::vec4 wetParams{0.0f};
	/// · wetSpatial —— 湿面空间变化参数子区 @723984（vec4）= (rippleAmp, puddleFreqRadii,
	///   0, 0)。与 wetParams 语义分组不同（身份调制系数 vs 空间变化形状参数），故分槽
	///   （分组理由照 ssrParams/ssrGate 那条，→ scene_data.cppm 该区注释）。
	///   生产者同 fillWetParams（一次填两槽，两槽永远同源同帧）。
	glm::vec4 wetSpatial{0.0f};
	// ── 水面 v0 参数区，scene data 尾区 kSceneDataWaterOffset（binding 53 的
	//    `WaterParamsBlock`；P1-E2 起 16 个 vec4，含水体掩码）──
	/// · waterView = (水位, 波尺度, 波速, 法线强度)
	glm::vec4 waterView{0.0f};
	/// · waterOptics = (折射, 吸收距离尺度, 泡沫深度, 泡沫强度)
	glm::vec4 waterOptics{0.0f};
	/// · waterShallow = (浅水色 rgb, F0)
	glm::vec4 waterShallow{0.0f};
	/// · waterDeep = (深水色 rgb, 浅→深混合距离)
	glm::vec4 waterDeep{0.0f};
	/// · waterAbsorption = (吸收系数 rgb, 反射权重倍率 saturation(F × gain))
	glm::vec4 waterAbsorption{0.0f};
	/// · waterReflection = (环境未上传时的反射回落色 rgb, 水面粗糙度)
	glm::vec4 waterReflection{0.0f};
	/// · waterMaskShapes —— 水体掩码形状（E2），每项 = 世界 XZ 的 (ax, az, bx, bz) 胶囊轴
	///   （a == b = 圆盘；渲染原点相对，fillWaterParams 减 origin.xz）。数量 7 =
	///   `kWaterMaskShapeCapacity`（runtime_config；本模块不 import 配置层，尺寸同步由
	///   vkrenderer_scene_staging 的 `WaterParamsBlock` 整块契约与聚合初始化兜底）。
	std::array<glm::vec4, 7> waterMaskShapes{};
	/// · waterMaskRadii = 形状 0..3 的半径（<= 0 = 空槽）
	glm::vec4 waterMaskRadii{0.0f};
	/// · waterMaskRadii2 = 形状 4..6 的半径（w 保留）
	glm::vec4 waterMaskRadii2{0.0f};
	/// · waterMaskParams = (有效形状数, 软边宽度[米], 保留, 保留)
	glm::vec4 waterMaskParams{0.0f};
	// ── 标准透射参数区（P2b），scene data 尾区 kSceneDataTransmissionOffset（binding 56 的
	//    `TransmissionParamsBlock`）──
	/// · transmissionViewport = (渲染宽, 渲染高, 1/宽, 1/高)：透明段把 SV_Position.xy 折成
	///   屏幕 uv（采样 transmission_color / point_shadow）的唯一分辨率来源。
	///   🔴 单一真相源 = registry 的 `RenderExtent`（渲染网格，与投影/抖动同口径），由
	///   renderListSystem 经参数传入 fillTuningTail 写入——**不**手抄第二个分辨率来源。
	glm::vec4 transmissionViewport{0.0f};
	// ── 簇化轴 ★1-a1i：per-object 簇区间表，scene data 尾区 @724224（stride 16 × 4096）──
	/// · clusterRanges —— 按 objectSlot 索引的 `ObjectClusterRange` 表（scene data 尾区
	///   kSceneDataClusterRangeOffset）。**生产者不是本 system**：装配层启动期用
	///   `meshlet_ranges::scanClusterRanges` 扫簇产物 groups → registry ctx `ClusterRangeTable`，
	///   renderListSystem 每帧只搬 span（生命周期规则同 objectDraws：录制期读取即完成使命）。
	///   门 `meshlet.assets` 关 = ctx 里根本没有那张表 = 空 span ⟹ 该区保持全 0。
	///   读取点 = meshlet.mesh.slang（`base + (groupID.x >> 1)` = 全局簇下标（★1-a1ii-α″ 去索引发射后每簇固定 2 槽：
/// 半区号 = `groupID.x & 1`，每槽 ≤ 85 三角，3×85 = 255 ≤ maxMeshOutputVertices）），
	///   写它不改任何像素（门关逐位不变的构造性保证 = 方案 B 追加尾区，见 scene_data 该区注释）。
	std::span<const ObjectClusterRange> clusterRanges;
	// ── RTGI 探针网格参数，scene data 尾区 @790016（144B = 9×vec4）──
	/// · rtgiGrid —— (enabled, resX, resY, resZ)：x = 1 ⟹ light.frag 采样网格并加 GI；
	///   0 = 门关 / 设备不支持线性过滤 32F ⟹ shader 早退（9 枚纹理读都不读）。
	///   生产者 = fillRtgiParams（render_list_impl，可测接缝；值来自 ctx `RtgiGridTuning`）。
	glm::vec4 rtgiGrid{0.0f};
	/// · rtgiOrigin —— **相对渲染原点**的 AABB 下角（xyz，w 留白）。G-buffer 的 P 是相对
	///   渲染原点的 ⟹ 这里也必须是相对的，否则远工作点上 GI 整体平移（同 RtgiTlasSnapshot 那条减法）。
	glm::vec4 rtgiOrigin{0.0f};
	/// · rtgiExtent —— AABB 边长（xyz，w 留白）。采样坐标换算见 scene.slang RtgiParamsBlock。
	glm::vec4 rtgiExtent{0.0f};
	/// · aoParams —— (x = **保留位，恒 0**, **y = rtgi.direct_gt 门**,
	///   **z = 实时消费门**, **w = 半→全 uv 换算常数**)。
	///   x 曾是 AO 通道编码（1 = SSAO / 2 = RTAO），通道选路删除后恒 0；vec4 布局保留。
	///   AO 只在 light/transparent 施加（只剩 RTAO，乘 GI 间接漫反射）⟹ taa / ao_apply /
	///   tonemap 恒跳过整图乘法。
	///   y=1 ⟹ 🔴 debug-only：light.frag 的 GI 项改采 binding 47 的屏幕空间逐像素直接辐照度
	///   （`readRtgiDirectGt`；默认 0 = 出厂 bake 逐位不变）。
	///   z=1 ⟹ 实时单帧消费：`rtgiIrradiance` 改采 binding 52 的 `rtgi_diffuse_full` 并乘 π
	///   （`readRtgiRealtime`；= 图事实 `rtgiTraceDecorated`，默认 0 = 逐位不变）。
	///   w = `kRtgiSignalScale`（消费者把全分辨率像素折回半分辨率网格，不在 shader 里写死）。
	///   生产者 = fillRtgiParams（值来自 SceneEnv::directGt /
	///   RtgiGridTuning::realtimeConsume + render_graph 的常量）。
	glm::vec4 rtgiAoParams{0.0f};
	/// · surfaceParams —— (x = 表面探针消费门, yzw = 渲染原点 − RT 原点)（阶段 3；生产者 =
	///   fillRtgiParams，值来自 ctx `RtgiGridTuning::surfaceConsume/rtOrigin`）。x=1 ⟹
	///   `rtgiIrradiance` 先走「表面探针 + 最近 K 查找」（binding 48..51，`readRtgiSurfaceEnabled`）；
	///   yzw 把 P（渲染原点相对）平移进探针表所在的 **RT 原点空间**（double 域做差后收窄）。
	///   默认 0 = 出厂逐位不变（门关写 0 的口径 → fillRtgiParams 注释）。
	glm::vec4 rtgiSurfaceParams{0.0f};
	/// · reservedGi0 / reservedGi1 —— 探针 GI 删除后留下的两格布局占位；
	///   reservedGi0.x = 自发光烘焙探针场消费门（`emissiveBakeConsume`），
	///   y = 主表面自发光抑制位（`emissiveBakeConsume && emissiveFixtureLights`），
	///   z = `hitDirectLightsEmpty`（restir_init 绑定的灯数组里没有有效非灯具灯，
	///       `rtgiHitRadiance` 跳过整段逐灯循环），
	///   w = `volumeIncludesEmissive`（自发光场已并入主体体场，消费端不重复叠加/采样）；
	///   reservedGi1 保留。保留它们是为了不改动 RtgiParamsBlock 的 144B 布局与其后各
	///   scene data 区的基址。
	glm::vec4 reservedGi0{0.0f};
	glm::vec4 reservedGi1{0.0f};
	/// · rtgiGridShift —— xyz = **渲染原点 − RT 原点**（探针与 TLAS 住 RT 原点空间，P 住渲染相对空间）。
	///   与 rtgiSurfaceParams.yzw 是同一个差、**不同载体**（那三个的门是 surfaceConsume，
	///   门关写 0 是它有单测钉的既有契约）。double 域做差后收窄。生产者 = fillRtgiParams。
	glm::vec4 rtgiGridShift{0.0f};
	/// · finalParams —— (x = **ReSTIR final 出射 radiance 门**, y = **ReSTIR DI 点光源直出门**,
	///   z = **SSGI 接管门**, w 保留 0)（2026-11-11 标准 BRDF final 那一刀加的第九条；
	///   2026-11-21 加 y；docs/ssgi_gtao_plan.md 阶段 3 加 z）。
	///   x=1 ⟹ `rtgi_diffuse_full` 装的是**出射 radiance**，light/transparent 的 GI 项直接加它，
	///   不走 `rtgiDiffuse`（那条会再乘 π 与 albedo/π = 双乘 albedo）。读取面唯一 =
	///   `rtgi.slang::readRtgiFinalBrdf`。y=1 ⟹ `light.frag` 采 binding 57 的 `rtgi_di_out`
	///   并直接加；读取面唯一 = `rtgi.slang::readRtgiDiConsume`。z=1 ⟹ SSGI 接管 GI 漫反射
	///   （light.frag 不叠加 RTGI 漫反射，SSGI apply 合入 scene_hdr）；读取面唯一 =
	///   `rtgi.slang::readRtgiSsgiConsume`。
	///   生产者 = fillRtgiParams，值来自 ctx `RtgiGridTuning::restirFinalBrdf` / `diConsume` /
	///   `ssgiConsume`（都是**图事实**，不是配置意图，理由逐字同 realtimeConsume 那条）。
	///   默认 0 = 出厂逐位不变（门关走旧的 rtgiDiffuse 分支 / DI 分支不进）。
	glm::vec4 rtgiFinalParams{0.0f};
	/// · prevRtgiGridShift —— xyz = **上一帧渲染原点 − RT 原点**（债-211；w 恒 0）。
	///   历史表面点住上一帧渲染相对空间，shader 用 `prevSceneToScene` 按两帧 shift 之差搬回
	///   本帧相对空间。double 域做差后收窄；生产者 = fillRtgiParams（入参 = taa.payloadPrevOrigin）。
	glm::vec4 rtgiPrevGridShift{0.0f};
	// ── I2 Phase 1b：点光阴影策略区（scene data 尾区 kSceneDataPointShadowPolicyOffset，
	//    binding 73 的 `PointShadowPolicyBlock`；docs/I2_混合阴影_plan.md §3.1/§3.4）──
	/// · pointShadowPolicy = 策略块的完整线上形态，由 fillPointShadowPolicy
	///   （render_list:scene_tail）从 ShadowConfig 每帧填一次；编码唯一产地 =
	///   pointShadowPolicyBlockOf（本模块，下面）。
	///   🔴 off/rt 两档写**全零块**（policyActive = 0）= 旧档不读 = 构造性逐位不变；
	///   rt_ssp/evssm/hybrid 才带码。默认 = 全零（构造路径未填时也不留脏字节）。
	PointShadowPolicyBlock pointShadowPolicy = emptyPointShadowPolicyBlock();
	// ── I2 Phase 3a：点光 EVSSM face 数据区（scene data 尾区 kSceneDataPointShadowFaceOffset，
	//    binding 74 的 `PointShadowFaceBlock`）──
	/// · pointShadowFaces = 48 面 view-proj/nearRange + 8 灯的（渲染相对位置, range）/半径/near/
	///   tileBase/入选标志 + 图集布局 + 32 项场景灯下标 → tileBase 映射。由
	///   render_list_point_shadow::selectPointEvssmLights 每帧填（唯一编码点）。
	///   🔴 off/rt/rt_ssp 写 `emptyPointShadowFaceBlock()`（selected = 0、映射全 −1）= 无消费者
	///   = 构造性逐位不变；只有 evssm/hybrid 两档才选灯。
	PointShadowFaceBlock pointShadowFaces = emptyPointShadowFaceBlock();
};

/**
 * 把 `SceneFrameData` 的 RTGI 参数区（上面十条 vec4）**整块**序列化进 scene data staging 的尾区。
 *
 * 🔴 **为什么是一条 memcpy 而不是「逐字段拼一个 `RtgiParamsBlock` 再拷」**：拼块用的是聚合
 * 初始化，**没列出来的字段被静默零初始化**——历史上给契约加了三条字段，`fillRtgiParams` 也照写
 * 了，而拼块列表停在旧的五条 ⟹ shader 读到全零、那条 GI 分支一次都不进，画面却照出而
 * errors=0、VVL 0、反射 0 问题（申报与生效分家，正是 AGENTS 项目哲学第 1 条点名的形态）。
 * 逐字段列表的失效方式是**少写一条而全绿**，编译器不出声、反射对账不出声（它只对布局，
 * 不对"每个字段都有人写"）。整块拷贝把这一类从根上删掉：
 * **新增字段自动跟着走**，漏了就是下面那条 static_assert 红（编译期）。
 *
 * 前提 = 「`SceneFrameData` 这十条**连续**、顺序 = 契约字段序、总宽 == 契约宽」，由下面两条
 * 编译期断言钉住（不是靠注释）。字段**序**对不对（CPU 声明序 vs shader 字段序）memcpy 管不了，
 * 由 `tests/test_rtgi_params` 的「十条各填不同哨兵 ⟹ 逐 16B 落点」用例钉（那条同时抓换序）。
 *
 * 与 `scene_data::writeClusterRangeRegion` 同一条先例：写侧做成**无设备**的自由函数，
 * 判据就能留在 `just test` 的毫秒级层（`Renderer::writeSceneStaging` 要 VkDevice，测不到）。
 * @param staging 整块 scene data staging（长度须 ≥ `kSceneDataRtgiOffset + kSceneDataRtgiBytes`）
 */
export inline void writeRtgiRegion(std::span<std::byte> staging, const SceneFrameData& scene) {
	static_assert(offsetof(SceneFrameData, rtgiPrevGridShift) - offsetof(SceneFrameData, rtgiGrid)
			== kSceneDataRtgiBytes - sizeof(glm::vec4),
		"SceneFrameData 的 RTGI 十条 vec4 不再连续/总宽不等于契约宽（新增字段没接上整块拷贝）");
	static_assert(offsetof(SceneFrameData, rtgiGrid) % alignof(RtgiParamsBlock) == 0,
		"rtgiGrid 未对齐到契约对齐（整块 memcpy 的源必须本身就是那个布局）");
	std::memcpy(staging.data() + kSceneDataRtgiOffset, &scene.rtgiGrid, kSceneDataRtgiBytes);
}

/**
 * 每帧 GPU culling 输入（Phase 7b 批次 5；render system 产出 → drawFrame 经 push
 * constant 传给 culling compute）：planes 与 CPU 剔除路径同源同值（extractFrustum
 * 产物）——GPU/CPU 对账基准一致的保证。
 *
 * **形态 = 类型别名，不是改名**（批次 B2-1′-b 下刀）。两个名字各管一件事，删掉任何一个都会
 * 丢信息：`CullFrameInput` 是 **C++ 侧的概念名**——它说的是"每帧 GPU culling 输入、由 render
 * system 产出"这件事，比 shader 侧那个只描述字节的 `CullPush` 信息量大（改名 = 纯 churn，且
 * 把"谁生产它"这条从名字里抹掉）；而**布局**必须单源于 `cull.comp.slang`（100B：@0 planes[6]
 * float4 | @96 sequenceCount u32，scalar layout 无尾 pad ≤ maxPushDataSize 256B）。别名同时
 * 满足两者——原先这里是手写镜像 struct + 一条 sizeof assert，即布局的第二份真相源，已删；
 * 布局与字段偏移现由 compute push 反射（`kdx_reflect_compute_push`）的生成物自带 assert 担保。
 *
 * 🔴 **前提：生成物没有任何默认成员初始化器**（手写版的 `planes[6]{}` / `sequenceCount = 0`
 * 随镜像一起删，且**不能加回去**——生成物是产物，加初始化器 = C++ 侧偷偷改契约）。而
 * `render_list_impl` 里 `FrameDrawList fresh;` 是默认初始化、`glm::vec4` 默认构造在本项目的
 * GLM 宏配置下（只有 RADIANS / DEPTH_ZERO_TO_ONE，无 ZERO_UNINITIALIZED）**不清零**
 * ⟹ 两个字段都**依赖调用点先写后读**：
 *   · planes        ← render_list_impl 每帧无条件 std::copy（唯一生产者，该函数无早退路径）
 *   · sequenceCount ← cull_driver_impl 在 recordCullPass **之前**填（= GpuCull::candidateCount）
 * 新增读取点若排在上述写入之前，读到的是未初始化值——不报错、非确定性，比布局错更难查。
 */
export using CullFrameInput = CullPush;

/**
 * 高亮过滤判据（唯一实现）：`slots` 升序（render_list 产出，见 FrameDrawList::highlightSlots），
 * 命中返回 true。空集合 = 无选中 = 一律 false（高亮 pass 零 draw）。
 * 独立的理由：执行器里有 draw 循环，判据抽出来才能在没有设备的单测里对
 * 「空集 / 命中 / 未命中 / 乱序」四条下断言，而不是靠截图猜。
 * @param slots 本帧要高亮的 objectSlot（必须升序）
 * @param objectSlot 待判 draw 的实例槽
 * @return 该 draw 是否属于高亮集
 */
export [[nodiscard]] inline bool highlightMatches(
	std::span<const uint32_t> slots, uint32_t objectSlot) {
	return !slots.empty() && std::ranges::binary_search(slots, objectSlot);
}

/**
 * 每帧绘制列表：顺序 = 绘制顺序（Phase 5 透明排序已落地：不透明段在前、透明段按
 * 相机距离 back-to-front 排；Phase 7 culling 输出的落点）。
 * Phase 5.5 批次 4 曾有三段（opaque/skybox/transparent），skybox 段与 skyboxStart 边界
 * 已随 forward 绘制机制删除（2026-10-18 图变体收敛刀②.2）：现在两段 = [0,
 * transparentStart) + [transparentStart, size)——边界字段与段序**与 Phase 6 RenderGraph
 * pass 序列同构**（机械翻译：每段 = 一个 Pass，边界 = 依赖边）。
 * drawFrame 段首各 applyDynamicState 一次（不透明写深度关混合 / 透明关深度写开混合），
 * 段内逐 draw 循环不变（盲执行契约保持）。
 */
export struct FrameDrawList {
	/// 本帧引擎帧号（= TaaState::frameIndex = FrameTime::frameId；0 起）。水面波纹等
	/// 「帧号纯函数」的确定性动画自变量；不读墙钟，固定 --start-frame 可跨进程复现。
	uint32_t frameId = 0;
	std::vector<DrawCall> calls;
	uint32_t transparentStart = 0;
	// Phase 11 批 11.2：阴影段（**独立向量，不属于 calls**）。为什么不拼进 calls：
	// calls 的段边界（transparentStart）被 GPU culling 的候选序对账与
	// cull_driver 重放路强依赖（采样候选表 = CPU opaque 段序），插一个新段就要重新对账；
	// 而阴影段的可见集与主视野不同（下方“源几何”备注），属于独立通道。
	// drawSource = "shadow" + 分块号字符串（见 scene_context::shadowDrawSource）。
	std::vector<DrawCall> shadowCalls;
	// 簇化轴 ★1-a1ii-α：簇路径**影子叠加**段（**独立向量，不属于 calls**，shadowCalls 同法）。
	// 为什么不拼进 calls：opaque 段序被 GPU culling 候选序对账（collectCpuObjectSlots）与
	// cull_driver 重放路强依赖，插叠加 draw 会在非默认 cull 档打破对账；独立向量 = 对账
	// 零感知。执行点 = executePassDraws 通用分支在 opaque 段之后盲执行（同 pass 同状态）；
	// `cull_replay=gpu_sync` 走 cullDriver 分支 = 叠加静默跳过（本批不接 DGC，★1-b 再议）。
	// 门 `meshlet.assets` 关 = 资产无 meshlet 条目 = 本向量恒空（逐位不变的构造性保证）。
	std::vector<DrawCall> meshletCalls;
	// 阴影段的**分块边界**（kSceneShadowCascadeCount + 1 个）：boundaries[0] = 0，boundaries[c+1] = 级 c 的段尾。
	// 为何不用 4 个独立向量：这 4 段在**同一张图集**上、为 4 个 pass 交替渲染，
	// 序号连续才是自然的；拼一个向量 + 边界数组与 calls/transparentStart 的现有风格一致。
	// 长度固定为 kSceneShadowCascadeCount + 1，未启用的级区间为空（段边界相等 → 该 pass 零 draw）。
	std::array<uint32_t, kSceneShadowCascadeCount + 1> shadowBoundaries{};
	// ★M-1b 真 MDI：阴影段每级联的**行表段**（一生效级联一条，**从 c1 起**——c0 的 draw 由
	// 逐条支路发，不进 MDI 行表：多 draw 合并的收益在近级不抵一条 draw 的编排成本）。与
	// shadowCalls 的关系：本向量非空时，shadowCalls 的 c1..c3 段里**每一条**管线=MDI 条目的
	// DrawCall（drawCount>1）都对应本表同 cascadeIndex 的段；执行器录制期先逐段 upload 落
	// GPU，再盲执行 shadowCalls（MDI 分支读 DrawCall 自带的同源 pair 字段，不自算偏移）。
	// 门关（meshlet.mdi_shadow=false / 无载体 / 容量不足）= 本向量恒空 + shadowCalls 无
	// drawCount>1 条目 = 零 upload 零 barrier 零新命令（逐位不变的构造性保证）。
	std::vector<MdiShadowSegment> mdiSegments;
	// ── I2 Phase 3a：点光 EVSSM face 阴影段（evssm/hybrid 档；独立向量，理由同 shadowCalls）──
	// 顺序 = faceSlot 主序（faceSlot = slot×6+face，slot 按灯下标升序），face 内 = 候选序。
	// off/rt/rt_ssp 档恒空（不选灯 = 不发射）；GPU 深度 pass 在后续 worker 接。
	std::vector<DrawCall> pointShadowCalls;
	// pointShadowCalls 的 face 边界（kPointShadowEvssmFaceCapacity + 1 = 49 项）：
	// [boundaries[f], boundaries[f+1]) = faceSlot f 的 draw 段；未选中的 face 段为空（两界相等）。
	std::vector<uint32_t> pointShadowBoundaries;
	// pointShadowCalls 的 push 字节持有存储：DrawCall::pushData 是 span，必须活到录制结束
	// （同 pushData 生命周期规则）。emit 先 reserve 精确总数再逐条 push ⟹ span 指向的元素
	// 不会被 realloc 搬走；每个元素 = 一条 draw 的 ShadowDrawArgs{objectSlot, faceSlot}。
	std::vector<ShadowDrawArgs> pointShadowArgs;

	/** 点光第 f 个 face 槽的 draw 序列（f 越界或未选中 = 空 span）。
	 *  @param f faceSlot（0..kPointShadowEvssmFaceCapacity−1）
	 *  @return 该 face 的 draw 序列 */
	[[nodiscard]] std::span<const DrawCall> pointShadowSegment(uint32_t f) const {
		if (f + 1u >= pointShadowBoundaries.size() || pointShadowBoundaries[f] >= pointShadowBoundaries[f + 1])
			return {};
		return {pointShadowCalls.data() + pointShadowBoundaries[f],
			pointShadowBoundaries[f + 1] - pointShadowBoundaries[f]};
	}

	/** 阴影第 c 级的 draw 序列（c 超出已启用级数时返回空 span）。
	 *  @param c 分块号（受控于 boundaries 长度 = 区容量）
	 *  @return 该级的 draw 序列 */
	[[nodiscard]] std::span<const DrawCall> shadowSegment(uint32_t c) const {
		if (c + 1u >= shadowBoundaries.size() || shadowBoundaries[c] >= shadowBoundaries[c + 1])
			return {};
		return {shadowCalls.data() + shadowBoundaries[c], shadowBoundaries[c + 1] - shadowBoundaries[c]};
	}
	// Phase 10 批 10.7 / 网格编辑器批：点选高亮通道（**纯 CPU 侧**）——高亮 pass 录制期
	// 据此过滤 draw：只重放 objectSlot ∈ highlightSlots 的 draw。hasSelection=false /
	// 空 span → 该 pass 零 draw 空转。
	// 为什么按 slot 而不是按材质：材质是共享资产（16 根 proc_box 同材质），按材质过滤会把
	// 同材质的全部实体一起点亮 = 编辑器里点一格、亮一片。objectSlot 是**实例**身份，
	// 选中一格亮一格。集合而不是单值：一个选中实体可能由多个 primitive 组成（父子关系
	// 下的子树），render_list 把子树里的每一个 MeshRef.objectSlot 都收进来。
	// 走 FrameDrawList 而非让执行器问 ECS：执行器保持零 entt 依赖（ECS 规范 4 = 渲染
	// system 产出抽象 draw list、执行器只盲执行）。span 与 highlightSlots 同帧局部存储。
	// 过滤判据本体 = highlightMatches（唯一实现，执行器与单测同吃）。
	std::span<const uint32_t> highlightSlots;  // 本帧要高亮的 objectSlot（升序）
	bool hasSelection = false;                 // 本帧有无选中（Esc 取消 / 首帧 = false）
	// 批 14.5：FSR upscaler 的相机输入（**不进 scene data 缓冲**，纯 CPU 侧每帧量，
	// 执行器直接读）。走 FrameDrawList 而不是让执行器问 ECS = 规范 4（执行器零 entt）。
	// near/far 必须是**投影实际生效值**：projectionSystem 做自适应 near/far 并把结果写回
	// ViewProjection（ecs_impl.cppm:349-363），取 Camera 原值会按错的平面线性化深度。
	// fov 由 proj 矩阵反推（= 2·atan(1/proj[1][1])，glm::perspective 恒等式）——比读配置
	// 字段更硬：读的就是本帧真正用了的那个投影。单位 = 弧度。
	float fsrNear = 0.05f;
	float fsrFar = 1000.0f;
	float fsrFovVertical = 1.0f;
	/**
	 * 批 14.5 第四批：本帧**进投影矩阵那份抖动**（渲染像素单位，= `ViewProjection::jitterPx`
	 * 原值）。口径 = `docs/FSR输入契约.md` §3。
	 *
	 * ⚠ **本字段不是申报给 FSR 的值**——申报要用它经 `contentShiftPx` 换算后的**内容位移**
	 * （两者 **Y 轴反号**）。本注释此前写的是「传原始 Halton 值，不是内容位移 c_t」，
	 * **正好反了**，照它实现就把 Y 符号报错了一整个 Phase（地面真值实测：内容位移残差
	 * 0.029 vs 原始值残差 0.543）。换算点收在唯一消费者 `vkrenderer_offgraph.cppm`，
	 * 落地字段名已是 `FsrFrameInput::contentShiftX/Y`。
	 *
	 * ⚠ 这条是**成对约束**的一半：FSR 的 `jitterOffset` 必须恰好等于「本帧色输入实际带的
	 * 内容位移」。报多了报少了都不报错——vendor 零校验，症状是重建窗口偏移（糊或鬼影）。
	 * 另一半见 `fsr_upscaler_impl.cppm` 的 cancellation 标志。
	 */
	glm::vec2 fsrJitterPx{0.0f, 0.0f};
	/// 本帧相机位姿（未抖 proj/view）与上一帧**逐位相同**（taaSystem 判、fillTaaData 填）：
	/// 水面在静止相机 + 静水档用同一基像素上的跨帧历史压掉 TAA 抖动相位残差。
	bool cameraStatic = false;
	/// 本帧渲染原点（绝对层，`RenderOrigin::position`；相对坐标门关 = 0）。DI 灯表的
	/// `GpuLight.position` 是相对它的 float 值 ⟹ 判断「灯位有没有真的动」必须换回绝对层再比，
	/// 否则原点 snap 一步就被误读成所有灯整体平移（见 `Resources::updateDiLightBuffer`）。
	glm::dvec3 renderOrigin{0.0};
	/// 本帧 `restir_init` 实际消费的灯数组里**没有**有效非灯具灯（空数组或有有效灯 = false）。
	/// 生产者 = fillLightData；经 fillRtgiParams 写 scene data `reservedGi0.z`，
	/// `rtgiHitRadiance` 判它为真时跳过整个逐灯循环（零贡献灯具不追遮挡射线）。
	bool hitDirectLightsEmpty = false;
	/// 本帧历史 reset 事件位集（B2 单一来源 = `taaSystem` 的 `TaaState::historyEvents`，
	/// `fillTaaData` 填）。消费者一律经 `invalidatesTemporalHistory` 解释：
	/// 首帧 / resize / 相机跳切失效；原点 rebase / 材质换代只是通知位。
	HistoryEvents historyEvents = 0u;
	/// 跨帧历史可复用的通用判据（首帧 / resize / 相机跳切 = false；与去噪尾同源）。
	bool temporalHistoryValid = false;
	SceneFrameData sceneData;
	// Phase 7b：GPU culling 每帧输入（render_list 与 CPU 剔除同源填充；GpuCull 未激活
	// 时 Renderer 忽略——始终填充，零条件分支）
	CullFrameInput cullInput;
	// Phase 7b：GPU culling 候选 args（**逐 candidate、candidate 序**——与 GpuCull 表同序
	// 同守卫，render_list 与 main C3 双处契约）。mvp 在剔除测试**前**算（被剔候选也要有
	// 值——序列 CPU 侧全量装配）；重放/DGC 消费 = 与 CPU drawOne 位级同源的 DrawArgs。
	std::vector<Knodax::DrawArgs> cullArgs;
	/**
	 * P3 主相机剖视：本帧被隐藏组过滤的 objectSlot（升序）。`cullArgs` 仍按候选表**全量**
	 * 保留（cullArgs[i] ↔ entries[i] 顺序契约不变），本向量交给 CullDriver 在序列 staging 里
	 * 把对应行的 meshCmdX 写 0（cull shader 对 CPU 已置 0 的行保持不可见）⟹ GPU cull 的
	 * 可见集与 CPU opaque 段一致，DGC/读回重放都不会画隐藏几何。空 = 无隐藏（逐位不变）。
	 */
	std::vector<uint32_t> hiddenObjectSlots;
	/**
	 * RTGI **逐帧 refit TLAS** 的实例描述（门 `rtgi.dynamic_tlas`；执行器直接读，纯 CPU 侧每帧量）。
	 *
	 * 走 FrameDrawList 而不是让执行器扫 registry = ECS 规范 4（执行器零 entt；同 `cullInput.planes`
	 * 那条先例：场景侧每帧现算、执行器盲消费）。下标契约住在 `TlasInstanceDesc` 自己那里
	 * （🔴 `objectSlot` = TLAS 实例数组下标 = 颜色表下标），本字段只是把它从场景搬到执行器。
	 *
	 * 🔴 **门关 = 本字段恒空且无人读**（`Renderer::tlasRefit` 恒 nullptr ⟹ `recordTlasUpdate`
	 * 首行早退），生产侧也恒不填（采集侧按 ctx 的 `RtgiTlasSnapshot::refitActive` 判）。空 vector
	 * 的代价 = 一个 24B 成员 + 一次析构判空，出厂路径逐位不变。
	 *
	 * ⚠ `world` 是**绝对空间**（已把本帧 spin 复合进去，但**没减** RT 原点）——减原点是
	 * `placeTlasInstances` 那唯一一处的事，生产侧不许先减（否则第二个调用点会发明第二种次序）。
	 */
	std::vector<TlasInstanceDesc> rtgiTlasInstances;
	/**
	 * 骨骼动画 C1：本帧 CPU 蒙皮后的 position（逐蒙皮实例一条，带 objectSlot）。
	 * 与 `rtgiTlasInstances` 同源同门（`RtgiTlasSnapshot::refitActive`）：门关 = 空 span，
	 * 执行器据此早退、零命令零分配。存储活在 `RenderListState::skinnedPositions`（帧局部），
	 * 本字段只读 span，生命周期同 `sceneData.objectMatrices`。
	 */
	std::span<const SkinnedPositionBatch> skinnedPositions;
};

// 执行器可识别的 drawSource 段名 = pass_vocabulary::isKnownDrawSource（**单一真相源**
// = kAllDrawSources：两个精确段名 + 可变分块号的 "shadow" 前缀，分块号可变
// kActiveShadowCascades 1→4，写死字面量会在切级联时漏校验）。本模块只负责
// **段名 → draw 序列**的映射（下方 segmentSpan）；"合法吗"归词表，图校验里判。
// ⚠️ 本模块的 if 链与那张表不共享机制（表判合法、链做映射）——漂移由
// tests/test_render_graph.cppm 的「segmentSpan 覆盖 kAllDrawSources」用例拦。

/** 从阴影段名里解析分块号（"shadow" → 0，"shadow2" → 2；非 shadow 前缀 → 0，调用点保证只在
 *  阴影分支上调用）。不用 from_chars（kdxstd 不导出它），手扫后缀数字。 */
uint32_t shadowCascadeOf(std::string_view drawSource) {
	uint32_t v = 0;
	for (char ch : drawSource) {
		if (ch < '0' || ch > '9')
			continue;
		v = v * 10u + static_cast<uint32_t>(ch - '0');
	}
	return v;
}

/**
 * FrameDrawList 段名 → draw 序列（段名 = 机械映射，返回 span 而非下标区间）。
 *
 * **为何改 span**：阴影段存在独立向量 FrameDrawList::shadowCalls 里（见该字段注释：不拼进
 * calls 是为了不打破 GPU culling 的候选序对账契约），二者不共用索引空间 → 一个统一的
 * span 返回值比“返回下标对、由调用点自己取对应向量”不容易错。
 * @param drawSource 段名（"opaque" / "transparent" / "shadow" 或 "shadow1..3"；"skybox" 已随刀②.2 删除）
 * @param list 每帧绘制列表
 * @return 该段的 draw 序列（空段 = 空 span，无特判）
 */
export std::span<const DrawCall> segmentSpan(std::string_view drawSource,
	const FrameDrawList& list) {
	if (drawSource == "opaque")
		return {list.calls.data(), list.transparentStart};
	// 阴影段：独立向量 + 名字串前缀匹配，**后缀是分块号**（"shadow" = 0）。
	// 先判前缀再退到 transparent 兼容分支：退容分支返回【transparentStart, size)。
	// 漏掉前缀判断等于让 shadow pass 把透明段再画一遍进阴影图（静默错渲染）。
	if (drawSource.starts_with("shadow"))
		return list.shadowSegment(shadowCascadeOf(drawSource));
	return {list.calls.data() + list.transparentStart, list.calls.size() - list.transparentStart};
}

}  // namespace Knodax
