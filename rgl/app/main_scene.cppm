module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:scene;）——**场景实体注册 + 渲染后端装配**：
// C2/C2b 实体注册、按图形态装后处理链条目（assembleHdrAoChain）、候选表 + GpuCull +
// deferred + DGC + Renderer（assembleBackEnd）。接口瘦身惯例不变：main.cppm 只有声明 +
// 轻量 struct，函数体在本叶子单元；main() 在姊妹分区 main:impl（main_impl.cppm），经主接口
// 声明可见本单元定义（同模块，无需互 import）。
//
// 【2026-10-26 拆分区】本文件原顶在「单文件代码行 ≤ 500」上限（实测 500/500），**资产上传与
// 管线条目烘焙**那一族（uploadModelAssets / uploadEnvironment / validateBlendSupport /
// bakePipelineEntries / addDiagnosticCloneEntries / loadMeshletForModel /
// gBufferSlotsAndLightEntry + 两个幂等发号 helper）已搬进姊妹分区 main:assets
// （main_assets.cppm），拆法与判据写在那份文件头。启动流里两族的先后顺序由 main() 的调用点
// 承载，未改。
module main:scene;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import vk_device;
import vk_resources;
import scene_data;  // kSceneMatrixCapacity + SceneDataService（架构债务续账步骤 1）
import sampler_library;  // SamplerLibrary（架构债务续账步骤 4a/4b）
import environment;  // Environment（架构债务续账步骤 3）
import render_target_cache;  // RenderTargetCache（架构债务续账步骤 2）
import gltf_loader;
// aa_target 的直接 import 已随本单元的键解析退场：合成模型的键与模型本体统一由
// main.cppm::modelDedupKeyOf + procedural_presets 提供（定义在姊妹分区 main:assets）
import model_importer;
import texture_pool;
import physics_types;      // PhysicsShape / PhysicsMotion（entities[].physics → RigidBody）
import physics_scene_types;  // PhysicsMeshTemplates / PhysicsMeshTemplate（脚本 spawn 的网格模板）
import physics_presets;    // physicsShapeOfPreset（proc_* 的碰撞形状与渲染几何同源）
import procedural_presets;  // proceduralPresetOf（proc_* 的渲染几何与去重键）
import scene_config;
import scene_context;
import shadow_config;  // ContactShadowMode（接触阴影档位与图事实的合取，债-178）
import runtime_config;  // RtgiDenoiseTuning / RtgiDenoiseLive（assembleBackEnd 的 `rtgiDenoise`
                        // 入参 = 启动期快照；本分区**在这里**把它装进活值载体、emplace 进
                        // registry.ctx()，再把 shared_ptr 递给 assembleRtgiTrace。不判值域、
                        // 不填默认值、不拷进节点体 → `RtgiDenoiseLive` 声明处）
import restir_window;   // 债-215：RestirHistoryLive（运动自适应窗的单一真相源载体）。
                        // 与 denoiseLive 同型：装配期 emplace 一次进 ctx，帧循环写位移、
                        // 节点体只读；静止档取本函数的 rtgiRestirHistory 入参，运动档派生
import taa_jitter;  // fsrJitterPhaseCount（抖动相位数，纯函数层；批 14.5 第四批）
import shader_registry;
import rtgi_realtime;  // 共享去噪尾节点体：RtgiAtrous / RtgiUpsample
import rtgi_restir;    // ReSTIR GI 生产段（门 `rtgi.realtime`）：RtgiRestirInit / Temporal /
                       // Spatial / Resolve
import compute_registry;  // 同上：ComputeRegistry（节点体的登记处）
import meshlet_cull_body;  // S4b-3b：图首 meshlet_cull 的 bodyOwned 节点体
import water_pass;         // 水面 v0：屏幕空间 compute 节点体（门 water.enabled）
import transmission_pass;  // P2b：透射背景色副本 compute 节点体（图事实 transmissionDecorated）
import meshlet_cull_service;  // S4b-3b：节点体借用的剔除服务（所有权在装配层）
import pass_vocabulary;   // S4b-3b：kMeshletCullState（compute 档 state = 注册表条目名）
import offgraph_sync;     // OffGraphSync（图外同步发射账，本函数造、Renderer 用）
import rtgi_bake;         // 同上：RtgiBake::traceSlots（TLAS / 颜色表 / 天空表的槽位来源）
import gpu_cull;
import vk_indirect_commands;
import vk_renderer;
import vk_swapchain;
import render_graph;
import asset_table;
import diagnostics;
import rllogger;

namespace RGL {

namespace {

/**
 * 批 14.5 第四批：把「抖动要不要开、序列周期是多少」写进 SceneEnv（抽函数控复杂度）。
 *
 * ⚠ 相位数**必须用与 FsrUpscaler 完全相同的两个尺寸**算：`initFsr` 传的是
 * `swapchain.getRenderExtent()` / `swapchain.getExtent()`（vkrenderer_offgraph.cppm:180），
 * vendor 内部拿同一对尺寸自己算 `JitterSequenceLength()`（`ffx_fsr3upscaler.cpp:1010`）。
 * 两边不一致 ⟹ shader 里的历史寿命衰减按错的周期算，**不报错、不崩，只是糊得没道理**。
 * 这也是把这两行放在装配层、而不是塞进 taaSystem 的理由：尺寸来源只有一处，且 ecs
 * 不许 import FSR 模块（分层红线）。
 */
void wireFsrJitter(entt::registry& registry, Swapchain& swapchain, bool fsrUsable,
	bool fsrJitter) {
	auto& env = registry.ctx().get<SceneEnv>();
	env.fsrJitter = fsrUsable && fsrJitter;
	env.fsrJitterPeriod = env.fsrJitter
		? fsrJitterPhaseCount(swapchain.getRenderExtent().width, swapchain.getExtent().width)
		: 0u;
	if (!env.fsrJitter)
		return;
	if (auto* lg = RLLogger::getInstance())
		lg->info("fsr_jitter: 抖动已接入投影并申报给 FSR（相位 {} = 渲染 {} / 上屏 {}）",
			env.fsrJitterPeriod, swapchain.getRenderExtent().width,
			swapchain.getExtent().width);
}

/** 按实体类型推断碰撞形状（proc_* 预设数据档；其他类型 = nullopt）。 */
std::optional<PhysicsShape> inferPhysicsShape(const SceneEntityDesc& ent) {
	return physicsShapeOfPreset(ent.type, ent.scale);
}

/** 解析盒形状：显式 half_extents 优先，否则继承推断值；都没有 = 抛。 */
PhysicsShape boxPhysicsShape(const SceneEntityDesc& ent, const PhysicsEntityDesc& phys,
	const std::optional<PhysicsShape>& inferred) {
	PhysicsShape shape;
	shape.kind = PhysicsShapeKind::box;
	if (phys.halfExtents.x > 0.0f) {
		shape.halfExtents = phys.halfExtents;
	} else if (inferred && inferred->kind == PhysicsShapeKind::box) {
		shape.halfExtents = inferred->halfExtents;
	} else {
		throw std::runtime_error(fmt::format(
			"scene: entity type '{}' physics box needs half_extents (no preset box geometry)",
			ent.type));
	}
	return shape;
}

/** 解析球形状：显式 radius 优先，否则继承推断值；都没有 = 抛。 */
PhysicsShape spherePhysicsShape(const SceneEntityDesc& ent, const PhysicsEntityDesc& phys,
	const std::optional<PhysicsShape>& inferred) {
	PhysicsShape shape;
	shape.kind = PhysicsShapeKind::sphere;
	if (phys.radius > 0.0f) {
		shape.radius = phys.radius;
	} else if (inferred && inferred->kind == PhysicsShapeKind::sphere) {
		shape.radius = inferred->radius;
	} else {
		throw std::runtime_error(fmt::format(
			"scene: entity type '{}' physics sphere needs radius (no preset sphere geometry)",
			ent.type));
	}
	return shape;
}

/**
 * 把一条 `entities[].physics` 解析成碰撞形状（注册期一次；渲染几何与碰撞体同源）。
 *
 * 优先级：显式 `shape` → 显式几何（half_extents / radius）→ 类型推断（proc_* 数据档，
 * 如 proc_box 的盒）。任何"既没有显式几何、也推断不出"的组合都**抛**（启动期点名实体类型），
 * 不猜一个和渲染几何对不上的碰撞体——那会让画面有箱子、物理里是个更小/更大的箱子，
 * 而两者都不报错（本项目最忌的形态）。
 * @param ent 场景 entity 声明（`physics` 必非空；调用方保证）
 * @return 局部空间碰撞形状（scale 已折入半轴/半径）
 * @throw std::runtime_error 类型不支持 auto 且未给显式几何
 */
PhysicsShape resolvePhysicsShape(const SceneEntityDesc& ent) {
	const PhysicsEntityDesc& phys = *ent.physics;
	const std::optional<PhysicsShape> inferred = inferPhysicsShape(ent);
	if (phys.shape && *phys.shape == PhysicsShapeKind::box)
		return boxPhysicsShape(ent, phys, inferred);
	if (phys.shape && *phys.shape == PhysicsShapeKind::sphere)
		return spherePhysicsShape(ent, phys, inferred);
	if (phys.halfExtents.x > 0.0f)
		return boxPhysicsShape(ent, phys, inferred);
	if (phys.radius > 0.0f)
		return spherePhysicsShape(ent, phys, inferred);
	if (inferred)
		return *inferred;
	throw std::runtime_error(fmt::format(
		"scene: entity type '{}' has physics but no inferable shape; set physics.shape "
		"and half_extents/radius", ent.type));
}

/**
 * 给一枚 primitive entity 挂刚体（注册期；`body` 句柄留 0 由 `registerPhysicsBodies` 填）。
 * @param rg 场景 registry
 * @param target 承载 Transform + MeshRef + CullSphere 的 primitive entity
 * @param ent 场景 entity 声明（`physics` 必非空）
 */
void attachRigidBody(entt::registry& rg, entt::entity target, const SceneEntityDesc& ent) {
	if (!ent.physics)
		return;
	auto& rb = rg.emplace<RigidBody>(target);
	rb.shape = resolvePhysicsShape(ent);
	rb.motion = ent.physics->motion;
	rb.mass = ent.physics->mass;
	rb.friction = ent.physics->friction;
	rb.restitution = ent.physics->restitution;
	rb.initialAbsolute = rg.get<Transform>(target).absolute;
}

/**
 * 模型/preset entity → 它唯一的 primitive child（第一版物理/脚本模板只支持单 primitive）。
 *
 * 为什么先找 child 而不是挂在场景根：现行 ECS 无层级求值，根 Transform 不会传给子节点
 * （见 scene_context::RigidBody 说明）。多 primitive 模型要物理时另开一刀，**不在这里
 * 静默只动第一个 child**——那会让另外几个 primitive 留在原地，看起来像"模型裂开"。
 * @param rg 场景 registry
 * @param root `registerScene` 返回的场景根
 * @param ent 场景 entity 声明（错误消息用）
 * @return 唯一 primitive entity
 * @throw std::runtime_error primitive 数 != 1
 */
entt::entity findSinglePrimitive(entt::registry& rg, entt::entity root,
	const SceneEntityDesc& ent) {
	entt::entity only = entt::null;
	uint32_t count = 0;
	rg.view<Relationship, Transform, MeshRef, CullSphere>().each(
		[&](entt::entity e, const Relationship& rel, const Transform&, const MeshRef&,
			const CullSphere&) {
			if (rel.parent != root)
				return;
			only = e;
			++count;
		});
	if (count != 1)
		throw std::runtime_error(fmt::format(
			"scene: entity type '{}' has {} primitives ({}); physics / script templates "
			"need single-primitive models", ent.type, count, ent.file));
	return only;
}

/** 记录 proc_box / proc_sphere 的渲染资产模板（供 physics_script 用 FFI spawn 实体）。 */
void capturePhysicsTemplate(entt::registry& rg, entt::entity primitive, std::string_view type) {
	PhysicsMeshTemplates* templates = rg.ctx().find<PhysicsMeshTemplates>();
	if (!templates)
		templates = &rg.ctx().emplace<PhysicsMeshTemplates>();
	PhysicsMeshTemplate tmpl;
	tmpl.meshAsset = rg.get<MeshRef>(primitive).asset;
	tmpl.materialAsset = rg.get<MaterialRef>(primitive).material;
	const auto& cull = rg.get<CullSphere>(primitive);
	tmpl.cullCenter = cull.center;
	tmpl.cullRadius = cull.radius;
	tmpl.valid = true;
	if (type == "proc_box")
		templates->box = tmpl;
	else if (type == "proc_sphere")
		templates->sphere = tmpl;
}

/** 模型 / 合成 preset entity 注册（含 physics 挂载与脚本模板捕获；非 model/preset = 跳过）。 */
void registerModelEntities(entt::registry& registry, const UploadedAssets& assets,
	const SceneConfig& scene, Resources& resources, AssetTable& table) {
	for (const auto& ent : scene.entities) {
		const std::optional<std::string> synthKey = modelDedupKeyOf(ent);
		if (ent.type != "model" && !synthKey)
			continue;
		auto& um = assets.models[assets.modelOf.at(synthKey ? *synthKey : ent.file)];
		// unitScale = 该模型 sidecar 的资产单位修正（债-161 批 B；无 sidecar = 1.0f = 逐位不变，
		// 恒等由 applyUnitScale 的早退保证，见 scene_config::rootTransformOf 头注释）
		const entt::entity root = registerScene(registry, *um.model,
			std::span<const uint32_t>(um.assetIds),
			std::span<const uint32_t>(um.textureIds.base), resources, table,
			rootTransformOf(ent, um.unitScale()),
			ent.motion.value_or(glm::dvec3{0.0}), ent.visibilityGroup);
		const bool templateType = ent.type == "proc_box" || ent.type == "proc_sphere";
		if (!ent.physics && !templateType)
			continue; // 旧场景（bistro 等）连 child 都不找，逐位不变
		const entt::entity only = findSinglePrimitive(registry, root, ent);
		attachRigidBody(registry, only, ent); // 缺省 physics = 首行早退
		if (templateType)
			capturePhysicsTemplate(registry, only, ent.type);
	}
}

}  // namespace

/** C2/C2b：模型/预设/灯 entity 注册 + 实例矩阵槽容量契约。 */
void registerSceneEntities(entt::registry& registry, const UploadedAssets& assets,
						   const SceneConfig& scene, Resources& resources, AssetTable& table) {
	// 湿面图案的**世界锚**（债-152）：装配期算一次并 emplace，运行期只读——锚必须逐帧恒量
	// （锚随帧变 = 图案换一种方式滑），做成每帧量就是把「按构造不会变」降级成「目前没变」。
	// 放本函数而不是 main：这里已经在遍历 `scene.entities`（根平移 = 锚的唯一样本），且
	// main_impl 的 `main()` 与文件代码行都贴着上限。缺它则 renderListSystem 的
	// get<WetAnchor>() 当场抛，不静默按零锚跑（零锚 = 远工作点上图案又跟着原点走）。
	registry.ctx().emplace<WetAnchor>(WetAnchor { .position = wetSceneAnchorOf(scene) });

	// C2：场景实体注册（per **entity**——同文件各实例独立 rootTransform/矩阵槽；
	// 材质经 addMaterial find-or-add 去重，重复注册返回既有 id）
	// 批 12.6 T4：aa_target 与 model 同路（差别只在去重键 = 合成模型的固定键）
	// RTGI 批 2：全部 proc_* 预设同理（清单 = procedural_presets.cppm）。键**必须**与 main:assets
	// 的上传循环算出同一个值，故两边都调 modelDedupKeyOf（各写一份 type == 链 = 两份真相，
	// 漏改一处即 modelOf.at() 抛）
	registerModelEntities(registry, assets, scene, resources, table);
	// scene data 容量契约（Phase 5 批次 2，Phase 6 instancing 改**实例矩阵槽**计数
	//——资产共享后 meshSize < 槽数才是常态）：对象矩阵表按实例槽索引，超容量 =
	// 矩阵表越界写（staging 上传处有防御报错，此处启动期先拦截）
	if (const uint32_t slotCount = registry.ctx().get<NextObjectSlot>().next;
		slotCount > kSceneMatrixCapacity)
		throw std::runtime_error(fmt::format(
			"scene instances ({}) exceed object matrix capacity ({})",
			slotCount, kSceneMatrixCapacity));
	if (auto logger = RLLogger::getInstance())
		logger->info("instancing: {} unique models / {} primitive instances (matrix slots)",
			assets.models.size(), registry.ctx().get<NextObjectSlot>().next);

	// C2b：灯 entity 注册（Phase 7 灯 entity 化，ECS 规范 3：画不画 = 实体有无）。
	// 数据源 = scene.lights（scene_config 保证非空：lights 段缺 → 回落 [light]）。
	// 每灯一个 entity + Light 组件；index = lights 列表位（正序契约：index 0 = 主光
	// 进 scene data @0 头单灯，全数组按 index 落灯数组区）。灯无资产/上传/矩阵槽，逻辑内联最简。
	for (uint32_t i = 0; i < scene.lights.size(); ++i) {
		auto e = registry.create();
		auto& L = registry.emplace<Light>(e);
		L = scene.lights[i];
		L.index = i;
	}
}

/**
 * rtao 通道的 gbuffer_normal 堆槽（`assembleHdrAoChain` 的 rtao 分支，抽函数降认知复杂度；
 * 抽的判据 = 这段是**一条蕴含关系的对账**，与「领 HDR/AO/阴影槽」那条主干不同轴）。
 *
 * nullopt（ssao 档）= 不建 rtao 条目，逐位不变。有值 = 建 `rtao` 条目要烘的那枚法向槽。
 *
 * 🔴 法向槽取 `gbSlots[1]`（= `kGBufferAttachments` 的 normal 条目，与 addSsrTraceEntry /
 * RtgiRealtime 同一个来源），而 gbSlots 只在 `deferredMode || ssrDecorated` 才领——rtao 通道的
 * 图侧判据已经保证图里有 gbuffer_normal（`planRtao` 的 `missingRole`），而那张附件只在
 * deferred 图里存在 ⟹ deferredMode 必真 ⟹ 本处必有值。写成硬失败而不是三目兜底：
 * 「今天不可达」依赖的是另一个函数的分支条件（同 `assembleRtgiTrace` 的判据 3 那条）。
 */
std::optional<uint32_t> rtaoNormalSlotOrThrow(std::optional<uint32_t> rtaoTlasSlot,
	const std::optional<std::array<uint32_t, 5>>& gbSlots) {
	if (!rtaoTlasSlot)
		return {};
	if (!gbSlots)
		throw std::runtime_error(
			"ao.mode = \"rtao\" 但 G-buffer 槽表不在场（gbSlots 无值）——RTAO 采 gbuffer_normal，"
			"而它只在 deferred 装配里领槽。装饰器的 gbuffer_normal 判据与这条对不上 = 装配接线"
			"被改过，查 gBufferSlotsAndLightEntry 的 deferredMode 分支");
	return (*gbSlots)[1];
}

/**
 * AO 通道条目装配（2026-11-06 双通道重构）：**两条互斥通道选一条建**。
 *
 * 抽函数的判据 = 「建哪条管线条目」与「图上那条 AO pass 的 state 叫什么」必须**同门**，
 * 而这件事与 `assembleHdrAoChain` 的主干（领 HDR / AO / 深度 / 阴影槽 + 色输入优先级链）不同轴。
 * 顺手把 `assembleHdrAoChain` 的认知复杂度压回红线内（分支只有一处，早返回）。
 *
 * 判据取**图事实**（`rtaoTlasSlot` 有值 ⟺ `ao.rtao` plan 落图）而不是配置意图：选了 rtao 档
 * 而装饰没落图时若照样建 rtao 条目 = 建了一条没有 pass 执行的条目，而真正的 AO pass 查不到
 * 条目 = Renderer 构造期 throw 点名 state（今天 `ao.rtao` plan 的结构化拒绝会先拒启动，两者
 * **暂时**等价；吃图形态 = 把"暂时等价"变成"结构上不可能不等价"）。
 */
void addAoChannelEntry(ShaderRegistry& pipelines, uint32_t depthSlot, uint32_t samplerSlot,
	std::optional<uint32_t> rtaoTlasSlot,
	const std::optional<std::array<uint32_t, 5>>& gbSlots) {
	if (const auto normalSlot = rtaoNormalSlotOrThrow(rtaoTlasSlot, gbSlots); normalSlot) {
		[[maybe_unused]] auto rtaoIdx = pipelines.addRtaoEntry(depthSlot, *normalSlot,
			*rtaoTlasSlot, samplerSlot);
		return;
	}
	[[maybe_unused]] auto aoIdx = pipelines.addAoEntry(depthSlot, samplerSlot);
}

/**
 * HDR 累加链 + SSAO 装配（Phase 8 批次 ① / Phase 11 批 11.4；assembleBackEnd 私有调用）。
 *
 * 装四样东西，顺序即依赖：
 *   1. scene_hdr RT（rgba16_sfloat）+ 其 SAMPLED_IMAGE 堆槽；
 *   2. ao RT（r8_unorm）+ 其堆槽；
 *   3. 深度图 SAMPLED_IMAGE 堆槽（ensureDepthSampleSlot；深度图 usage 自本批起含 eSampled）；
 *   4. ao 条目（binding 4 = 深度槽 / 5 = **AO 专用 point sampler**）+ tonemap 条目
 *      （4 = scene_hdr / 5 = 共享 sampler / **6 = ao 槽**）。
 *      ao 不能用共享 sampler：共享那份是 LINEAR + mipmap LINEAR，而 D32Sfloat 深度图
 *      不可过滤（invalid usage），且深度插值无物理意义——见 SamplerLibrary::ensurePointSampler。
 *
 * 为何无条件建（不分图形态）：内建 deferred 图含 ao + tonemap pass（forward 图已随刀②.2
 * 删除）；
 * 自定义图可能两者都不含，条目闲置无害（管线表条目不绑定即零成本）。
 *
 * 槽号契约：RT 槽与深度槽都在两个 add*Entry **之前**领——槽号一经 bake 进管线 binding
 * 即终身有效；后续 resize 换图只重写描述符内容（RenderTargetCache::ensure / 
 * Resources::recreateDepthImage），绑定不失效。
 *
 * @param swapchain 交换链层（RT extent）
 * @param resources 资源层（深度采样槽）
 * @param samplers 共享 sampler（ao/tonemap 的 binding 5）
 * @param rtCache RT 缓存（ensure/heapSlot）
 * @param pipelines 管线表（建 ao/tonemap 条目）
 * @param taaDecorated 批 12.6：TAA 已装饰落图（启动期落 `aa.taa` plan 的结果；旧 decorateTaaPass 已退场）。true =
 *        **基础图**的 tonemap 色槽走 taa_out；false = 基础图仍走原色链。S4.5 起
 *        taa_out/taa_hist 与 taa 条目变体在 resident 模式无条件常驻（运行期可切换）
 * @param velocityDecorated 批 14.4：速度场已装饰落图。S4.5 起 velocity RT/条目无条件常驻；
 *        本参数只保留给调用点语义（当前函数体不消费）
 * @param fsrEnabled      批 14.5：FSR upscaler 门（装配层已把
 *                        「velocity 真的进了图」并进本参数，见 main_impl）
 * @param ssrDecorated    批 15.1 前半：SSR pass 已装饰落图（批 15.3B 起 = trace + apply
 *                        两个 pass）。true = **基础图**的色链终点按 SSR 参与；S4.5 起
 *                        ssr_trace/ssr_applied 与 ssr 条目无条件常驻，tonemap/taa 另有
 *                        `tonemap_ssr` / `taa_ssr` 变体条目，由 pass.entryState 选择
 * @param gbSlots         SSR 条目要烘的 G-buffer 5 槽（ensureDeferredGBufferSlots 产物；
 *                        nullopt = 自定义图无 G-buffer，SSR 条目不建）
 * @param rtaoTlasSlot    `ao.mode = "rtao"` **且图事实 rtaoDecorated** 时有值 = 烘焙持有的那枚
 *                        TLAS 堆槽（`RtgiBake::traceSlots()->tlas`，来源唯一化见
 *                        `assembleBackEnd` 里的 `rtaoTlasSlotOrThrow`）。有值 ⟹ 建 **rtao 通道**
 *                        的条目（`addRtaoEntry`，条目名 = state = "rtao"，多绑 gbuffer_normal =
 *                        `gbSlots[1]` + TLAS = 本参数）；nullopt ⟹ 建 SSAO 条目，**逐位不变**。
 *                        🔴 判据取**图事实**而不是配置意图（同 `taaDecorated` 那条纪律）：图上那条
 *                        AO pass 的 state 没被改成 "rtao" 时本处若照样建 rtao 条目 = 建了一条
 *                        没有 pass 执行的条目，而真正的 pass 查不到条目 = 构造期 throw。
 * @return 水面 pass 的色输入采样槽（P1-E1）= tonemap 在 water 之前那一档的色链终点
 *         （scene_hdr / ssr_applied / taa_out / ao_applied）。调用方只在 `waterDecorated`
 *         时把它交给 `WaterPass`（binding 0 必须与图上 water pass 的输入名同源）。
 */
uint32_t assembleHdrAoChain(Swapchain& swapchain, Resources& resources,
	SamplerLibrary& samplers, RenderTargetCache& rtCache, ShaderRegistry& pipelines,
	bool taaDecorated, [[maybe_unused]] bool velocityDecorated, bool fsrUsable = false,
	bool aoApplyDecorated = false, bool ssrDecorated = false, bool waterDecorated = false,
	const std::optional<std::array<uint32_t, 5>>& gbSlots = {},
	std::optional<uint32_t> rtaoTlasSlot = {}) {
	const auto hdrSlot = orThrow(ensureSceneHdrSlot(rtCache, swapchain), "scene_hdr RT 创建失败");
	const auto aoSlot = orThrow(ensureAoSlot(rtCache, swapchain), "ao RT 创建失败");
	const auto depthSlot = orThrow(resources.ensureDepthSampleSlot(), "深度采样槽分配失败");
	// Phase 11 批 11.2：阴影图槽。**无条件建**（不看 diagnostics.shadow_pass）——光照管线条目
	// 无条件烘焙它（否则开关时描述绑定的图从未被任何 pass 转布局 = 采样就报 VVL）。
	// 门控在渲染侧：关时阴影段零 draw，图内全 1.0 = 无遮挡 → 成片逐位不变。
	orThrow(ensureShadowMapSlot(rtCache, kShadowMapSize), "阴影图 RT 创建失败");
	// ── AO 通道选路（两条互斥，同一时刻只有一条在图上）──
	// 条目下标由 Renderer 构造期按 state 名（"ao" / "rtao"）取；选哪条、以及"缺 G-buffer 槽表
	// 就硬失败"的理由 → addAoChannelEntry / rtaoNormalSlotOrThrow。
	addAoChannelEntry(pipelines, depthSlot, samplers.ensurePointSampler(), rtaoTlasSlot, gbSlots);
	// 批 12.6 TAA（S4.5 起 resident 模式无条件领槽/建条目；taaDecorated 只决定基础图色链）：
	// ① 两幅 TAA RT 在 addTaaEntry 之前领槽（同 scene_hdr 契约：槽号烘进 binding，
	//    resize 只重写描述符）；② **tonemap 的色输入槽换成 taa_out**——描述符绑定
	//    是启动期烘死的（binding → 固定 heap 槽），图上的输入名改写只管 barrier，
	//    真正把"tonemap 读哪张图"换掉的是这里换烘焙槽号（两条通道必须同时换，
	//    漏一条 = 读旧图或布局链错）。
	// S4.5：resident 模式无条件领 TAA 两槽 + 建条目变体；taaDecorated 只决定**基础图**
	// 用哪条色链（出厂图逐位不变），不决定资源/条目是否在。
	const auto taaSlots = orThrow(ensureTaaSlots(rtCache, swapchain), "TAA RT 创建失败");
	// 批 15.1 前半：ssr_applied 槽（同 scene_hdr 契约：槽号一经烘进管线 binding 即终身有效，
	// resize 只重写描述符内容）。S4.5 起 deferred 图无条件领两槽（运行期可切换）。
	// 批 15.3B：trace RT（半分辨率）同段领槽——两槽都在两个 addSsr*Entry 之前。
	// S4.5：SSR 两槽同样无条件领（deferred 图才有 G-buffer 条目可建；自定义图跳过）。
	std::optional<uint32_t> ssrSlot, ssrTraceSlot;
	if (gbSlots) {
		ssrTraceSlot = orThrow(ensureSsrTraceSlot(rtCache, swapchain), "ssr_trace RT 创建失败");
		ssrSlot = orThrow(ensureSsrAppliedSlot(rtCache, swapchain), "ssr_applied RT 创建失败");
	}
	// 批 14.5 第二批：色输入优先级 **FSR > TAA > scene_hdr**。FSR 在图里时它读
	// taa_out/scene_hdr、写自己那张私有图，这里把它的输出采样槽**烘进 tonemap 条目**——
	// 零拷贝（不新建图附件、不动图词表），先例 = EvssmShadow 的 momentsSampleSlot。
	// ⚠ 判据由调用方算好传进来（`fsrUsable`），本函数**不再自行判断**：槽号一旦烘进管线条目
	//   就必须有人写描述符，两处判据漂移 = 读到未初始化描述符（`Renderer::initFsr` 是另一处）。
	// 批 14.5 第三批：ao_apply 在图里时**图**已把 tonemap 的色输入换成 ao_applied
	//（`planAoApply` 的 `redirectInput` 干的；旧 `decorateAoApplyPass` 已随长程计划 §7 T7b2b2 退场），
	// 所以烘进条目的堆槽必须跟着换——否则「图说采 A、描述符
	// 指向 B」= 采到没转布局的图（VVL 报布局不符）。
	// 批 15.1 前半：优先级 **water_out > ao_applied > taa_out > ssr_applied > scene_hdr**
	//   （P1-E1 把水面加到链头）——ssr_applied 档插在 scene_hdr 之上：SSR 与 taa / ao_apply /
	//   water 是**串联**（SSR 先合成、它们后处理），plan 落图序保证 tonemap 在链尾看到的永远
	//   是链头产物。FSR 开时整条被 FSR 的**零拷贝输出槽**顶掉（批 14.5 第二批那条路），
	//   FSR 自己读链头（`graphFsrColorInput`，与这里同序）。
	// 写法 = 顺序覆盖（低优先级先赋、高优先级后覆盖），与嵌套三目逐位等价；用三目会把
	// 本函数认知复杂度推过 15 的检查红线（每层嵌套 +2）。
	// S4.5：ao_applied 槽也常驻（变体条目要绑它）；基础图仍按实际装饰档选色链终点。
	const uint32_t aoAppliedSlot = orThrow(ensureAoAppliedSlot(rtCache, swapchain),
		"ao_applied RT 创建失败");
	// 水面 v0（P1-E1 起接后处理链尾）：water_out 的 sampled 槽（与 WaterPass 构造期 ensure
	// 同一份 RT）。水面读的是 tonemap **当前**色输入 = 下面 graphColorSlot 在 water 覆盖前的值
	// （scene_hdr / ssr_applied / taa_out / ao_applied）——WaterPass 的 binding 0 必须绑它，
	// 图上的输入名与烘焙槽号由同一个图事实选择。仍按顺序覆盖写法保持与上面同形。
	std::optional<uint32_t> waterColorSlot;
	if (waterDecorated)
		waterColorSlot = orThrow(ensureWaterOutSlot(rtCache, swapchain.getRenderExtent()),
			"water_out RT 创建失败").sampled;
	uint32_t graphColorSlot = hdrSlot;
	if (ssrDecorated && ssrSlot)
		graphColorSlot = *ssrSlot;
	if (taaDecorated)
		graphColorSlot = taaSlots[0];
	if (aoApplyDecorated)
		graphColorSlot = aoAppliedSlot;
	const uint32_t waterInputSlot = graphColorSlot;  // 水面 pass 读的那张（water 覆盖前）
	if (waterColorSlot)
		graphColorSlot = *waterColorSlot;
	const uint32_t colorSlot = fsrUsable
		? orThrow(resources.ensureFsrSampleSlot(), "FSR 输出采样槽领取失败") : graphColorSlot;
	// 基础 tonemap = 旧路径（FSR 或实际末级色链）；变体条目各自绑固定色链终点。
	[[maybe_unused]] auto tonemapIdx = pipelines.addTonemapEntry(colorSlot, aoSlot,
		samplers.ensureShared());
	if (ssrSlot)
		[[maybe_unused]] auto tonemapSsrIdx = pipelines.addTonemapEntry(*ssrSlot, aoSlot,
			samplers.ensureShared(), "tonemap_ssr");
	[[maybe_unused]] auto tonemapTaaIdx = pipelines.addTonemapEntry(taaSlots[0], aoSlot,
		samplers.ensureShared(), "tonemap_taa");
	[[maybe_unused]] auto tonemapAoIdx = pipelines.addTonemapEntry(aoAppliedSlot, aoSlot,
		samplers.ensureShared(), "tonemap_ao");
	if (waterColorSlot)
		[[maybe_unused]] auto tonemapWaterIdx = pipelines.addTonemapEntry(*waterColorSlot, aoSlot,
			samplers.ensureShared(), "tonemap_water");
	// 批 15.1 前半：SSR 专用 pass 的条目。批 15.3B 拆成 **trace + apply 两条目**（图上
	// 也是两个 pass）。色输入**恒为 scene_hdr**——ssr plan 排在 velocity/taa/
	// ao_apply 之前（目录 `after` 申报 + `checkAdoptionOrder` 拦住错序），两 pass 读的本帧成片
	// 永远是 light 的产物（次序不对就拒绝落图，不会读到下游）。G-buffer normal/position/metalrough = 烘 5/6/7（镜像 light.frag 通道号）；
	// 深度复用 ao 那一份采样槽（不另领，先例同 velocity）。
	if (ssrSlot) {
		// trace：G-buffer 通道号镜像 light.frag：[0]=albedo（binding 9，fresnel F0）/[1]=normal/
		// [2]=position/[3]=metalrough/[4]=emissive（binding 13，MaterialClass tag：IBL 相减必须
		// 与 light.frag 同分类口径）。sampler = 共享 LINEAR，只服务命中点那一次取色
		// （逐像素自身量全 Load）。env 减法源（11/12）在条目内烘。
		[[maybe_unused]] auto ssrTraceIdx = pipelines.addSsrTraceEntry(hdrSlot, (*gbSlots)[1],
			(*gbSlots)[2], (*gbSlots)[3], depthSlot, (*gbSlots)[0], samplers.ensureShared(),
			(*gbSlots)[4]);
		// apply：读 scene_hdr（直通基准 Load）+ ssr_trace（模糊 taps Sample）+ metalrough
		// （半径自变量）。env **不再需要**——减法留在 trace（裁决 → ssr_trace.frag 文件头）。
		[[maybe_unused]] auto ssrIdx = pipelines.addSsrApplyEntry(
			hdrSlot, *ssrTraceSlot, (*gbSlots)[3], samplers.ensureShared());
	}
	// 批 14.5 第三批：AO 施加专用 pass 的条目。色输入 = SSR 在图时 ssr_applied、否则
	// scene_hdr——本 pass 的跳过条件保证「taa 在图里就不插」，所以它读的是装饰器插入序
	// 上自己上游的那张成片（SSR 先插 ⟹ 上游 = ssr_applied），不可能需要读 taa_out。
	// S4.5：ao_apply 基础条目常驻；色输入保持旧路径（FSR 档用 ssr_applied 或 scene_hdr）。
	// 非 FSR 档 ao_apply 不会被选中（语义槽要求 aa.fsr），变体留给 FSR 路径重做时再拆。
	// 🔴 色输入必须按**图事实** `ssrDecorated` 选，不能按 `ssrSlot` 是否存在：S4.5 起
	// `ssr_applied` 槽在 deferred 图里**无条件常驻**，而 `--aa fsr`（不开 SSR）时图上的
	// `ao_apply` 读的是 `scene_hdr`；若这里按槽存在绑 `ssr_applied`，那张图没人写 = 黑图，
	// 且 `errors=0`。`--ssr --aa fsr` 两条路径恰好一致，所以只有单开 FSR 会复现。
	// 该式与 `planAoApply` 的 `sampledColorName` 同源（都是「SSR 在图里吗」这一个布尔）。
	const uint32_t aoApplyColorSlot = ssrDecorated && ssrSlot.has_value() ? *ssrSlot : hdrSlot;
	[[maybe_unused]] auto aoApplyIdx = pipelines.addAoApplyEntry(
		aoApplyColorSlot, aoSlot, samplers.ensureShared());
	// S4.5：taa 基础条目绑 scene_hdr；SSR 在图时由 `taa_ssr` 变体绑 ssr_applied。
	[[maybe_unused]] auto taaIdx = pipelines.addTaaEntry(
		hdrSlot, taaSlots[1], depthSlot, samplers.ensureShared(),
		samplers.ensurePointSampler(), aoSlot);
	if (ssrSlot)
		[[maybe_unused]] auto taaSsrIdx = pipelines.addTaaEntry(
			*ssrSlot, taaSlots[1], depthSlot, samplers.ensureShared(),
			samplers.ensurePointSampler(), aoSlot, "taa_ssr");
	// 批 14.4 速度场：S4.5 起同样常驻（条目/RT 与 pass 是否在图解耦）。
	// 深度采样槽复用 ao 那一份（上面已 ensureDepthSampleSlot）。
	orThrow(ensureVelocitySlot(rtCache, swapchain), "velocity RT 创建失败");
	[[maybe_unused]] auto velIdx = pipelines.addVelocityEntry(depthSlot);
	return waterInputSlot;
}

/** 批 14.5 第二批：FSR 生效判据（装配层一次算完，**不懒**）。四条全真才接：门 + velocity
 *  真的进了图（FSR 的 motionVectors 输入就是那张图）+ 设备有 shaderFloat16/Int16（FSR 的
 *  SPIR-V 声明了这两个 capability，见 vkdevice.cppm 同批注释）+ 三个输入附件齐备。
 *
 *  🔴 **第三条（齐备）的唯一来源 = `render_graph` 的图事实查询面 `graphFsrInputs`**
 *  （债-129 S1a 收口）。收口前这里自己写一份 `(has(taa_out) || has(scene_hdr)) && …`，
 *  **色输入那一档漏了 `ao_applied`**，与 `Renderer::initFsr` 的三分支链条件集不同
 *  （4 条 vs 3 条）——两处判据各写一份策略，就是这次正交化要治的病本体。
 *
 *  🔴 **第一条与第二条不在查询面里**，且不是偷懒：velocity 附件在图里 ≠ 有人在写它
 *  （装饰落图才是），而「装饰落没落」今天只有装饰器知道 → S1b 把它变成图带出的来源记录。
 *  设备能力是设备事实（GateEnv 那一档）。
 *
 *  之所以不能留到运行期再判：装配层要把 FSR 的输出采样槽**烘进 tonemap 管线条目**，烘了却
 *  没人写描述符 = 读到未初始化描述符。`Renderer::initFsr` 是同一判据的另一半（它只查齐备
 *  那一条，不满足即抛）——两半现在共享同一个 `graphFsrInputs`，漂移在**共享的那一半**上
 *  结构性不可能；剩下的两半本来就该只有一处判。
 *
 *  抽成函数而不是内联在 `assembleBackEnd` 里，是因为内联版把该函数的认知复杂度推到 20、
 *  函数体推到 101 行，双双超 style 红线。
 */
bool computeFsrUsable(DeviceContext& device, const CompiledRenderGraph& graph,
	bool fsrEnabled, bool velocityDecorated) {
	const bool inputsReady = graphFsrInputs(graph.attachments).complete();
	const bool usable = fsrEnabled && velocityDecorated && device.shader16Supported() && inputsReady;
	if (fsrEnabled && !usable) {
		if (auto* lg = RLLogger::getInstance())
			lg->warn("aa=\"fsr\" 开门但接不起来（velocityDecorated={} shader16={} 输入齐备={})"
				" ⟹ 不接 FSR，tonemap 色输入保持图内色链终点（水面在场时 = water_out）",
				velocityDecorated, device.shader16Supported(), inputsReady);
	}
	return usable;
}

/**
 * 批 14.5 第七批：**TAA 与 FSR 时域互斥**——这不是画质偏好，是结构关系。
 *
 * FSR3-upscaler 自己就是带累积的时域升频器 ⟹ 接在 TAA 后面 = 两个时域滤波器串联
 * = 双重模糊，**就算抖动簿记全修对也一样**。让它可配 = 等着被人配出"画面糊了"再当
 * 调参问题去调（本 phase 已在这上面烧掉一整批）。
 *
 * 🔴 **批 14.6 之后本函数的拦截路径已结构上不可达**：`fsrUsable` 蕴含 `aa == fsr`、
 * `taaDecorated` 蕴含 `aa == taa`，而 `aa` 是一个槽位只有一个值的 enum——「两个都开」
 * 这种配置**根本写不出来**（这正是三态取代两个布尔的目的：旧失效形态 = 引擎静默把
 * 配置里的 true 判关，申报值与生效值分家）。留着它是**防御性断言**而不是机制：若哪天
 * 有人把接线改回两个独立来源，本函数会当场 warn 出声，而不是让串联悄悄上线。
 *
 * 判据取 `taaDecorated`（**实际图形态**）而非配置推导值：配置为真但装饰
 * 失败时色输入并不是 taa_out，拦它属于误拦（先例 = AO 施加点、`fsrUsable` 本身）。
 *
 * @param fsrUsable    FSR 真的接进了图（含 velocity 装饰成功）
 * @param fsrTemporal  runtime.lua `fsr` 块的 temporal 调参
 * @param taaDecorated TAA pass 真的在编译图里
 * @return 实际生效的时域开关（被拦时 = false，并出 warn）
 */
bool resolveFsrTemporal(bool fsrUsable, bool fsrTemporal, bool taaDecorated) {
	// **生效锚点**：本函数曾在 TAA 在图时把调参**判关**，而配置里写的仍然是 `true`
	// ⟹ 只看配置会以为开着。与 `fsr_jitter` 那条同族：申报值与生效值必须现场可读。
	// 判据（`tools/smoke.py --fsr-temporal` 的双向核对）读的是 `/state` 的 fsr 段
	// （temporalEffective / temporalConfig，能力观测批 2）——本行给人读，改文案不弄坏判据；
	// 但「申报 vs 生效」这对事实**必须继续进 fsr 段**，那才是契约。
	// 为什么写在**本函数**而不是调用方：`assembleBackEnd` 的认知复杂度已经压线（实测加两行
	// 即超 15 被 source_checks 点名），而"生效状态"本来就是本函数的职责所在。
	const auto logState = [&](bool effective) {
		if (!fsrUsable)
			return;  // FSR 没接进图 ⟹ 本键无意义，不往启动日志里加噪声
		if (auto* lg = RLLogger::getInstance())
			lg->info("fsr temporal: {}（配置键 fsr_temporal = {}，TAA 在图 = {}）",
				effective ? "开 = vendor 累积历史" : "关 = 纯空间 EASU+RCAS",
				fsrTemporal ? "true" : "false", taaDecorated ? "true" : "false");
	};
	if (!fsrUsable || !fsrTemporal || !taaDecorated) {
		logState(fsrTemporal);
		return fsrTemporal;
	}
	if (auto* lg = RLLogger::getInstance())
		lg->warn("fsr_temporal 与 TAA 互斥（两个时域滤波器串联 = 双重模糊）："
				 "已强制时域关，退化为纯空间升频");
	logState(false);
	return false;
}


/**
 * C3：GPU culling 候选表（candidate = 不透明 primitive）。
 *
 * ## 为什么从 `assembleBackEnd` 拆出来（判据 = 职责，不是行数）
 *
 * 那一段是「**从 registry 抽数据**」：输入 = registry 的三个组件 + 资产表，输出 = 一张表，
 * 没有装配时序、没有设备调用、失败形态是「抽错/漏抽」。`assembleBackEnd` 是「**按依赖序装配
 * 对象**」：它的每一行都在维护一条时序契约（谁必须先构造、谁的槽号必须先存在），失败形态是
 * 悬空指针与构造期 throw。两类行混在一个函数里，改装配序的人会误动数据判据，反之亦然。
 * 拆完 `assembleBackEnd` 的代码行也从贴线（103 > 100，source_checks 点名过）回到有余量。
 *
 * 🔴 **守卫与迭代序与 render_list 的 CPU 路径完全一致**（同 view、同守卫）——GPU 输出固定槽
 * 非紧凑，重放序与 CPU opaque 段序逐位一致（截图 BIT-IDENTICAL 的前提）。透明段不入候选
 * （CPU 排序路径不受 GPU culling 影响）。这三条是**判据**，搬家时一条都不能变。
 */
std::vector<CullEntry> buildCullCandidates(const AssetTable& assets, entt::registry& registry) {
	std::vector<CullEntry> cullEntries;
	registry.view<MeshRef, MaterialRef, CullSphere>().each(
		[&](const MeshRef& meshRef, const MaterialRef& matRef, const CullSphere& cull) {
			const auto& asset = assets.get(meshRef.asset);
			if (asset.pipelineIndex == kInvalidPipelineIndex)
				return;
			if (asset.groupCount == 0)
				return;
			const auto& mat = assets.getMaterial(matRef.material);
			if (mat.isTransparent())
				return;
			// 🔴 **指定初始化**不是风格选择（债-118 实测教训）：位置聚合初始化与字段名**无关**——
			// CullEntry 现在是反射生成物，改 cull_tables.slang 的字段名会编译失败，但**同类型字段换序**
			// （objectSlot/pipelineIndex/groupCount… 全是 uint32_t）在位置初始化下照样编得过、值静默串位。
			// C++20 要求指定初始化按声明序书写 ⟹ 换序也编不过。两个洞一起堵，本处才是"改布局要编译期
			// 知道"的承重墙（同款理由逐字见 gpu_cull_impl.cppm 的 FanoutPush 注释）。
			cullEntries.push_back(CullEntry{.centerX = cull.center.x, .centerY = cull.center.y, .centerZ = cull.center.z,
				.radius = cull.radius, .objectSlot = meshRef.objectSlot, .pipelineIndex = asset.pipelineIndex,
				.groupCount = asset.groupCount, .totalTriangles = asset.triangleCount, .vertexOffset = asset.vertexOffset,
				.baseColor = mat.baseColor, .roughnessMetallic = roughnessMetallic(mat)});  // 字段序单源 = asset_table::roughnessMetallic
		});
	return cullEntries;
}

/**
 * DGC 三条路的产物（`assembleDgcPaths` 的返回）。至多一个非空——互斥判据见那个函数。
 */
struct DgcPaths {
	std::unique_ptr<DgcCommands> dgc;         ///< NVIDIA DGC execute 路（null = 不走这条）
	std::unique_ptr<DgcStaticCommands> dgcStatic;  ///< RADV 静态 execute 路（null = 不走这条）
};

/**
 * DGC 命令生成子系统的**选路 + 构造 + 启动日志**（从 `assembleBackEnd` 拆出）。
 *
 * ## 这条缝按什么切（判据 = 失效形态，不是行数）
 *
 * 本函数回答的问题只有一个：「这台设备的间接命令走哪条路」。三条路互斥
 * （NVIDIA `graphicsIndirect` → DGC execute；RADV 静态 spike → 静态 execute；都不是 → CPU
 * 读回重放），判据全部关于**设备能力 + 候选表是否非空 + 构造有没有抛**，失效形态是
 * 「选错路」与「构造失败却没回落重放」。`assembleBackEnd` 回答的是「按什么依赖序装配对象」，
 * 失效形态是悬空引用与构造期 throw。两类行混在一起，改装配序的人会误动选路判据，反之亦然
 * （同 `buildCullCandidates` 那次拆分的判据，逐字见它的头注释）。
 *
 * 🔴 **互斥判据在本函数内**：`dgc` 非空 ⟹ 不再构造 `dgcStatic`（两条 execute 路同时在场 =
 * 下游不知道听谁）。搬移时这条判据一个字都没改，只是从三元表达式变成了 `if`（见下面那条注释）。
 *
 * @param device             设备（能力位 `getDgcSupport()` 从这里现取，不在调用方算第二份）
 * @param pipelines          管线表（DGC 的 execution set 容量 = 2×条目数）
 * @param cull               已构造的 GpuCull（候选表 = 序列 pipelineIndex 的唯一来源）
 * @param dgcStaticEnabled   静态路的门（调用方算：能力 ∧ 诊断门 ∧ 候选表非空）
 * @param dgcStaticEntryCount 候选表**之外**的条目数快照（sky/light 等杂项条目此刻还没加入，
 *                             DgcStaticCommands 必须与 GpuCull 用同一个 N，见构造注释）
 * @return 一对至多一个非空的指针（都空 = 读回重放路）
 */
DgcPaths assembleDgcPaths(DeviceContext& device, ShaderRegistry& pipelines, GpuCull& cull,
	bool dgcStaticEnabled, uint32_t dgcStaticEntryCount) {
	const auto& dgcSup = device.getDgcSupport();
	// Phase 7b：DGC 命令生成（NVIDIA 路）：仅 graphicsIndirect 能力时构造（RADV =
	// compute only → null → Renderer 读回重放路）。管线表定后建（execution set
	// 容量 = 2×entries，成员 = **候选条目**——判据与理由见 DgcCommands 构造注释）；
	// 构造异常（容量超设备上限 / 候选间 fragment 输出接口不一致等）回落重放路
	//（lambda 独立计分）
	auto makeDgc = [&]() -> std::unique_ptr<DgcCommands> {
		if (!device.getDgcSupport().graphicsIndirect || !cull.active())
			return nullptr;
		try {
			// 候选表即序列 pipelineIndex 的唯一来源（execSlot = 2×pipelineIndex）——把同一份
			// 表交给 DGC，而不是让它在整张管线表里猜哪些条目会被序列引用。
			return std::make_unique<DgcCommands>(device, pipelines, cull.entries(),
				2);  // framesInFlight=2（preprocess 槽 ×2，11142）
		} catch (const std::exception& e) {
			if (auto* logger = RLLogger::getInstance())
				logger->warn("dgc: 构造失败回落读回重放: {}", e.what());
		}
		return nullptr;
	};
	// 静态 shader DGC 路（RADV spike）：IES 未建且门控开时构造；异常回落读回重放
	// （流 buffer 已随 GpuCull 分配但无人消费——仅多占显存，像素路径无影响）
	auto makeDgcStatic = [&]() -> std::unique_ptr<DgcStaticCommands> {
		if (!dgcStaticEnabled || !cull.active())
			return nullptr;
		try {
			return std::make_unique<DgcStaticCommands>(device, pipelines,
				cull.candidateCount(), dgcStaticEntryCount, 2);
		} catch (const std::exception& e) {
			if (auto* logger = RLLogger::getInstance())
				logger->warn("dgc static: 构造失败回落读回重放: {}", e.what());
		}
		return nullptr;
	};
	// 🔴 两条**分开**求值，不许写成 `DgcPaths{makeDgc(), makeDgc() ? ... }`：那会把 makeDgc
	//    调两次 = 建两遍 execution set（第二遍的返回值只用来判空，第一遍的对象直接丢掉）。
	DgcPaths paths{.dgc = makeDgc()};
	if (!paths.dgc)
		paths.dgcStatic = makeDgcStatic();
	// 清晰选路日志（启动期一次）：哪个设备走 DGC execute / 静态 execute / 读回重放。
	// 末尾附 `cull_replay`（债-30 方案 C）：本行说的是**能力**选了哪条，而"opaque 段到底
	// 由谁驱动"由该门决定（cpu/gpu_lagged = CPU 剔除驱动，下面三条都不会被走到）。
	if (auto* logger = RLLogger::getInstance()) {
		std::string devName(device.getPhysicalDevice().getProperties().deviceName.data());
		if (paths.dgc && paths.dgc->active())
			logger->info("DGC path: device='{}' graphicsIndirect={} computeIndirect={} static={} -> DGC execute (vkCmdExecuteGeneratedCommandsEXT) [cull_replay={}]",
				devName, dgcSup.graphicsIndirect, dgcSup.computeIndirect, dgcSup.staticGraphicsIndirect, cullReplayName(diagnostics().cullReplay));
		else if (paths.dgcStatic && paths.dgcStatic->active())
			logger->info("DGC path: device='{}' graphicsIndirect={} computeIndirect={} static={} -> DGC static execute ({} entries × vkCmdExecuteGeneratedCommandsEXT) [cull_replay={}]",
				devName, dgcSup.graphicsIndirect, dgcSup.computeIndirect, dgcSup.staticGraphicsIndirect,
				paths.dgcStatic->entryCount(), cullReplayName(diagnostics().cullReplay));
		else
			logger->info("DGC path: device='{}' graphicsIndirect={} computeIndirect={} static={} -> 读回重放 (CPU 回退) [cull_replay={}]",
				devName, dgcSup.graphicsIndirect, dgcSup.computeIndirect, dgcSup.staticGraphicsIndirect, cullReplayName(diagnostics().cullReplay));
	}
	return paths;
}

/** C3 候选表 + GpuCull + deferred + HDR + DGC + Renderer（装配时序见接口注释）。 */
RenderBackEnd assembleBackEnd(DeviceContext& device, Swapchain& swapchain, Resources& resources,
	SceneDataService& sceneData, SamplerLibrary& samplers, Environment& env,
	RenderTargetCache& rtCache, AssetTable& assets,
							  ShaderRegistry& pipelines, CompiledGraphResult&& graphResult,
							  entt::registry& registry,
							  bool fsrEnabled, bool fsrTemporal, bool fsrJitter,
							  RGL::RtgiBake* rtgiBake, RGL::RtgiBake* diBake,
							  uint32_t rtgiAccumSlot,
							  uint32_t rtgiDiOutSlot,
							  uint32_t rtgiRestirCandidates,
							  bool rtgiRestirSpatial,
							  uint32_t rtgiRestirSpatialSamples, float rtgiRestirSpatialRadius,
							  uint32_t rtgiRestirHistory,
							  bool rtgiDenoiseShape, const RtgiDiModeConfig& diMode,
							  std::optional<uint32_t> rtaoTlasSlot,
							  const PostBakeTlasSlots& postBakeSlots,
							  RtgiDenoiseTuning rtgiDenoise, bool rtgiDenoiseSplitTail,
							  MeshletCullService* meshletCullService) {
	const bool deferredMode = graphResult.deferredMode;
	const bool taaDecorated = graphResult.taaDecorated;
	const bool velocityDecorated = graphResult.velocityDecorated;
	const bool aoApplyDecorated = graphResult.aoApplyDecorated;
	const bool ssrDecorated = graphResult.ssrDecorated;
	// 债-178 接触阴影：图事实（不是配置意图，理由 → CompiledGraphResult::contactShadowDecorated
	// 那条「带出实际图形态」的纪律）。下面两处消费它：领那张 R8 图的采样槽 + 建条目（都在
	// gBufferSlotsAndLightEntry 里，与 light 条目同一处，因为槽号必须先于条目烘进 binding）。
	const bool contactShadowDecorated = graphResult.contactShadowDecorated;
	// 🔴 **档位与图事实的合取**（判据本体 → CompiledGraphResult::contactShadowDecorated 那条）：
	// 图事实决定「有没有这条 pass」，配置档位决定「哪一份 SPV」。图没落图就把档位折成 off，
	// 于是下游只需要一个值、且不可能出现「有条目没 pass」。
	const ContactShadowMode contactMode = contactShadowDecorated
		? postBakeSlots.contactShadow : ContactShadowMode::off;
	// 前向点光硬阴影：同样的「档位与图事实合取」。图里没落那条 pass 就折成 off，于是下游
	// gBufferSlotsAndLightEntry 只需一个值、不可能出现「有条目没 pass」。档位来源 =
	// activeShadowFormPlan().pointShadows（与图装饰同一份决策表，由 main_impl 传入）。
	const PointShadowMode pointMode = graphResult.pointShadowDecorated
		? postBakeSlots.pointShadows : PointShadowMode::off;
	// 批 13.6：AO 施加点标志 = **实际图形态**（`aa.taa` plan 落没落图），**不是**配置推导值
	// （`aaWantsTaa()`）。true ⟹ AO 已在 tonemap **之前**施加过，tonemap 跳过；false ⟹ 没有更早的
	// 施加点（S3-C 起装饰失败即拒启动，false 只剩「aa 不要 taa」一种来源），AO 留在 tonemap 施加。
	// 取错源 = AO 双施或零施。消费者 = scene data @723600.z → fillTaaData / tonemap.frag。
	// 批 14.5 第三批：来源从「只有 taa」变成**两个**——`taaDecorated`（AO 乘在 taa.frag 里，
	// 批 13.6）或 `aoApplyDecorated`（AO 乘在专用 ao_apply pass 里，与"谁做时域"解耦）。
	// 两者**互斥**：`planAoApply` 的第一条判点就是「taa 在图里」= `orderConflict`（旧
	// `decorateAoApplyPass` 的同一跳过条件，该装饰器已随长程计划 §7 T7b2b2 退场）。
	// 🔴 2026-11-06：原来还有第三个来源 `|| SceneEnv::aoInLighting`，随那枚键一起删。今天 AO
	// **恒**在 light/transparent 施加（两条通道都是，只是施加点不同），tonemap 那一侧的判据
	// 直接吃 `readAoMode()`（scene.slang），不再需要本标志替它记「light 有没有乘过」。
	registry.ctx().get<SceneEnv>().aoAppliedPreTemporal = taaDecorated || aoApplyDecorated;
	// C3：GPU culling 候选表（本体见 `buildCullCandidates`——拆出去的判据是职责：那一段是
	// 「从 registry 抽数据」，本函数是「按依赖序装配对象」，两者失效形态不同轴）。
	const std::vector<CullEntry> cullEntries = buildCullCandidates(assets, registry);
	// 静态 shader DGC 路选路（spike，git:docs/archive/radv_static_dgc_spike.md）：IES 路缺席
	// （非 graphicsIndirect）但全集含 MESH 且 diagnostics.dgcStatic 开 → per-entry 流
	// 随 GpuCull 分配（fanout kernel 输出）。N = 此刻管线表条目数——sky/light 条目在
	// 其后加入、非 candidate，DgcStaticCommands 必须用同一数保证流布局一致。
	const auto& dgcSup = device.getDgcSupport();
	const uint32_t dgcStaticEntryCount = static_cast<uint32_t>(pipelines.entriesView().size());
	const bool dgcStaticEnabled = !dgcSup.graphicsIndirect && dgcSup.staticGraphicsIndirect
		&& diagnostics().dgcStatic && !cullEntries.empty();
	// GpuCull 堆分配（Renderer 持其指针，聚合返回时局部析构会悬空——见 RenderBackEnd
	// 注释）；先构造（sky/light 条目等杂项条目其后加入，见上 N 快照契约）
	auto cull = std::make_unique<GpuCull>(device, resources, sceneData, cullEntries,
		dgcStaticEnabled ? dgcStaticEntryCount : 0u);

	// 天空盒管线条目（addSkyEntry + SceneEnv 回填）已随 forward 绘制机制删除
	// （2026-10-18 图变体收敛刀②.2，git:docs/archive/图变体收敛_plan.md §6.2：deferred 的天穹对应物
	//  = env.intensity 总闸）。

	// Phase 7 D1：deferred 资源。装配序——env/models 已分配，此处才分配
	// G-buffer RT 堆槽（运行时段）+ 建 light 管线，再构造
	// Renderer（其构造期校验 drawLight pass 有 light 条目）。图无 deferred 光照 pass 时全跳过
	// （批 15.1 前半：领槽条件放宽到 ssr 也要槽，本体见 gBufferSlotsAndLightEntry）。
	// S4.5a-2：接触/点光阴影附件是资源表里的 reserved 孤儿，两张真 RT 由
	// gBufferSlotsAndLightEntry 无条件领（基础 light 条目仍绑白纹理，带 flag 的变体绑真槽）。
	// 档位只决定图拓扑（上面两枚合取值），不再决定「建不建条目」——条目按资源表恒建。
	const auto gbSlots = gBufferSlotsAndLightEntry(resources, samplers, rtCache, swapchain,
		pipelines, assets, deferredMode, ssrDecorated, rtgiAccumSlot, rtgiDiOutSlot,
		contactMode, postBakeSlots.contact, pointMode, postBakeSlots.point);
	// ReSTIR DI Stage 2：门开 = 领独立灯 buffer 的槽 + 分配（容量 16，覆盖 bistro 12 盏）。
	// 门关 = **根本不调** ⟹ 零分配/零槽/零 descriptor 写（构造性保证）。shader 消费者 =
	// deferred `light` pass 的 binding 57（`rtgi.di_out`，点光源直出）；每帧写入在
	// Renderer::writeSceneStaging。
	if (diMode.di) {
		orThrow(resources.ensureDiLightSlot(), "rtgi.di 灯 buffer 槽分配失败");
		// P3b-BUF：图只在计划里存 buffer 名字（`RgBufferBarrierPlan::buffer`），执行器到
		// 录制期才按名解析句柄 ⟹ 这里注册即可（后端装配期，早于任何 drawFrame）。句柄归
		// Resources；同名覆盖语义让运行期重建后重注册成为正常路径。门关 = 本行不进，
		// 也不会有任何计划引用这个名字。
		registerBufferHandle(kDiLightBufferResourceName, resources.diLightBufferHandle());
	}
	// D 批（债-35 ②）：上一帧历史 buffer，门 velocity.object_motion（默认 false = 出厂逐位不变）。
	// 门开才领槽/分配（393344B + 两枚描述符），门关 = 本行不进 ⟹ 零分配零槽零命令。
	// 判据源 = 装配前 wireStartupContexts 已 emplace 的 SceneAnimation（与 animationSystem 同一枚位）。
	const bool velocityObjectMotion = registry.ctx().get<SceneAnimation>().velocityObjectMotion;
	if (velocityObjectMotion)
		orThrow(resources.ensureVelocityHistorySlots(), "velocity 历史 buffer 槽分配失败");
	// 批 14.5 第二批：FSR 生效判据在装配层一次算完（判据本体见 computeFsrUsable）。
	const bool fsrUsable = computeFsrUsable(device, graphResult.graph, fsrEnabled,
		velocityDecorated);
	// 能力观测批 2：FSR **申报侧**两枚进 SceneEnv（`/state` fsr 段的 gateOpen /
	// temporalConfig 唯一来源；生效侧由 Renderer 访问器现取，不记第二份）。
	registry.ctx().get<SceneEnv>().fsrGateOpen = fsrEnabled;
	registry.ctx().get<SceneEnv>().fsrTemporalConfig = fsrTemporal;
	// 批 14.5 第四批：抖动解耦（判据与"为什么在装配层算相位数"见 wireFsrJitter）
	wireFsrJitter(registry, swapchain, fsrUsable, fsrJitter);
	const uint32_t waterInputSlot = assembleHdrAoChain(swapchain, resources, samplers, rtCache,
		pipelines, taaDecorated, velocityDecorated, fsrUsable, aoApplyDecorated, ssrDecorated,
		graphResult.waterDecorated, gbSlots, rtaoTlasSlot);

	// Phase 7b：DGC 命令生成（NVIDIA 路 / RADV 静态路 / CPU 读回重放）的选路与构造，
	// 含那条启动期选路日志。拆出去的判据 = 失效形态不同轴（选错路 vs 装配时序错），
	// 逐字见 `assembleDgcPaths` 的头注释。`dgcStaticEnabled` 与 `dgcStaticEntryCount`
	// 留在调用方算：前者要读候选表（本函数上面刚造完 cull），后者是**此刻**的管线表条目数
	// ——sky/light 等杂项条目在其后加入，那个 N 必须是加之前的快照（契约见 GpuCull 构造）。
	DgcPaths paths = assembleDgcPaths(device, pipelines, *cull, dgcStaticEnabled,
		dgcStaticEntryCount);
	std::unique_ptr<DgcCommands> dgc = std::move(paths.dgc);
	std::unique_ptr<DgcStaticCommands> dgcStatic = std::move(paths.dgcStatic);
	// Renderer 以 prvalue **直接初始化**进聚合并 move-init 的 RenderBackEnd 槽位——
	// 绝不 move Renderer：其成员 FrameCapturer::graph 是指向本对象 renderGraph 成员的
	// 引用，隐式 move 的成员拷贝保留旧绑定（= 本函数栈上旧对象），assembleBackEnd
	// 返回即悬空，G-buffer 直读路径 record()→slotOfName 解引用悬垂 vector → SIGSEGV
	// （2026-09-15 勘误）。raw 指针在 unique_ptr 移走前捕获（聚合元素按声明序求值：
	// cull/dgc/dgcStatic/computeRegistry 先 move、Renderer 后构造，对象本体不换地址）。
	// struct 内析构逆序 renderer→computeRegistry→dgcStatic→dgc→cull 不变，与拆分前 main 局部变量序一致。
	auto* cullRaw = cull.get();
	auto* dgcRaw = dgc.get();
	auto* dgcStaticRaw = dgcStatic.get();
	// compute pass 档第一刀：compute 条注册表（本刀恒空 = 出厂图无 compute pass，核对循环
	// 恒空转 ⟹ 逐位不变；构造序按成员声明纪律 = Renderer 之前、与 cull 同款堆分配 + 裸
	// 指针捕获，聚合元素按声明序求值：computeRegistry 先 move、Renderer 后构造）。
	auto computeRegistry = std::make_unique<ComputeRegistry>();
	auto* computeRegistryRaw = computeRegistry.get();
	// ── 降噪尾四枚的**活值**载体：唯一实例在**这一处**创建 ──────────────────────────────
	// 为什么住在装配层而不是节点体（判据 = 谁能在运行期写它）：节点体构造期拷一份 ⟹ 之后
	// runtime.lua 改档改不到那份（要重启 ~6 s），而热载回调只拿得到 registry。所以这里建一份、
	// emplace 进 ctx（存的是 **shared_ptr 本身**，不是值的副本 ⟹ 全进程只那一个对象），
	// 再把同一个 shared_ptr 交给两条尾的节点体。四枚的默认值来源**没有**因此多一处：
	// 装进去的就是调用点从配置取的那份，本行不填任何数 → `RtgiDenoiseLive` 声明处。
	// ⚠ 门关（`rtgi.realtime=false`）时本载体照样在场：à-trous 不在实时链的门内
	//   （`appendRtgiAtrousOnly` 那条尾），`sigma_luma` 出厂图也吃它。
	auto denoiseLive = std::make_shared<RtgiDenoiseLive>(RtgiDenoiseLive{.value = rtgiDenoise});
	registry.ctx().emplace<std::shared_ptr<RtgiDenoiseLive>>(denoiseLive);
	// ── 债-215：运动自适应窗的**单一真相源载体**（唯一实例、与 denoiseLive 同型）──
	// 位移由帧循环每帧写（restir_window_tick），窗长由 RtgiRestirTemporal::record 每帧读。
	// 静止档 = 配置 `rtgi.restir_history`（默认 8；0 = k4n 对照臂，不被自适应偷偷复活）；
	// 运动档 = min(静止档, 2) 的派生值，判据本体在 restir_window 的纯函数里，这里只填上限。
	// ⚠ 动态 GI 门关时也照样 emplace：帧循环无条件写它、零消费者即可，
	//    门关路径的判断仍由"载体在不在 ctx / 节点体在不在注册表"那条既有纪律承担。
	RestirWindowTuning restirWindowTuning;
	restirWindowTuning.staticWindow = rtgiRestirHistory;
	restirWindowTuning.motionWindow = rtgiRestirHistory < kRestirWindowMotion
		? rtgiRestirHistory : kRestirWindowMotion;
	auto restirWindowLive = std::make_shared<RestirHistoryLive>(
		RestirHistoryLive{.tuning = restirWindowTuning});
	registry.ctx().emplace<std::shared_ptr<RestirHistoryLive>>(restirWindowLive);
	// 实时链 compute pass 档第三刀：门开（= 调用方给了非空 rtgiBake）就构造 `rtgi_trace` 的节点体
	// 并登记。抽成 helper 而不是内联：本函数的认知复杂度已压线（`resolveFsrTemporal` 的头注释
	// 记的就是"内联版加两行即超 15 被点名"），而这段有三条独立失败判据。
	// 🔴 门关 = rtgiBake 恒 nullptr = 整段不进 = computeRegistry **恒空表** = 出厂图无 compute pass
	// ⟹ 执行器构造期那条「图里有 compute pass 而表里无条目即 throw」的核对循环空转，
	// 四枚截图锚逐位不变。
	assembleRtgiTrace(*computeRegistryRaw, device, resources, rtCache, sceneData, swapchain,
		gbSlots, rtgiBake, rtgiRestirCandidates,
		rtgiRestirSpatial, rtgiRestirSpatialSamples, rtgiRestirSpatialRadius,
		rtgiRestirHistory, rtgiDenoiseShape, rtgiDenoiseSplitTail,
		denoiseLive, restirWindowLive);
	// 图外同步发射账：所有权在本函数（不在 Renderer），堆分配 + 裸指针捕获与 computeRegistry
	// 同一条理由（跨 move 地址稳定）。
	auto sync = std::make_unique<OffGraphSync>();
	auto* syncRaw = sync.get();
	// S4b-3b：meshlet_cull 节点体登记（bodyOwned）。服务非空 = 终图里有图首 cull pass（终图
	// 判据在 main:meshlet_graph 已核对），缺条目 = Renderer 构造期 throw 点名 state。
	// 服务/发射账的所有权都在本函数之外的装配层（meshletAssembly / 本函数的 unique_ptr），
	// 节点体只持非拥有引用；重名 add 会当场抛（两个模块抢同一 state 名 = 装配错）。
	if (meshletCullService != nullptr)
		computeRegistryRaw->add(std::make_unique<MeshletCullBody>(*meshletCullService, *syncRaw),
			std::string{kMeshletCullState});
	// ReSTIR DI Stage 4b 的节点体登记已抽进 main:gi 的 `registerDiChain`（判据 = 被测对象是不是
	// GI 的时域语义，与本函数的后端装配顺序不同轴；门关 = 注册表里那条链缺席，图里也没有对应 pass）。
	registerDiChain(*computeRegistryRaw, device, resources, rtCache, sceneData,
		swapchain, diBake, gbSlots, graphResult.rtgiDiDecorated, diMode.pairwise, diMode.raytraced);
	// 水面 v0（2026-12-09）：门 = WaterTuning.enabled（创建期）。门关 = 不注册 body、不领
	// water_out RT、不建 shader object ⟹ 图里也没有 water pass（planWater 只在特性生效时落图）。
	// 门开时 body 构造期自己 ensure water_out 双槽并烘 compute mapping；色输入槽 =
	// assembleHdrAoChain 返回的 waterInputSlot（图上 water pass 读的那张，同一图事实解析）。
	if (graphResult.waterDecorated)
		computeRegistryRaw->add(std::make_unique<WaterPass>(device, resources, rtCache, sceneData,
			waterInputSlot, swapchain.getRenderExtent(), true), std::string{kWaterState});
	// 标准透射（P2b）：图事实 transmissionDecorated = 图里有 transmission_copy pass。
	// 没透射的场景**完全不构造**（不插 pass、不领 RT、不建 shader object）⟹ 默认场景逐位不变。
	// 构造期取 transmission_color 的 storage 槽（sampled 槽已在 C1 前由 wirePreBakeConsumerSlots 领）。
	if (graphResult.transmissionDecorated)
		computeRegistryRaw->add(std::make_unique<TransmissionCopyPass>(device, resources, rtCache,
			swapchain.getRenderExtent(), true), std::string{kTransmissionCopyState});
	// §P3a1/P3a2a：AS 资源名注册已上移到 main:impl 的 compileGraphOrThrow 之前（图编译先于本函数，
	// 而注册是它的拒绝面前提；注册表进程级、幂等）。本函数只消费已注册的名字。
	// 批 14.5 第七批：TAA 与 FSR 时域互斥（判据与理由见 `resolveFsrTemporal`）。
	const bool temporal = resolveFsrTemporal(fsrUsable, fsrTemporal, taaDecorated);
	return RenderBackEnd{std::move(cull), std::move(dgc), std::move(dgcStatic),
		std::move(computeRegistry), std::move(sync),
		Renderer(device, swapchain, resources, sceneData, env, rtCache, pipelines,
			*computeRegistryRaw, *syncRaw,
			std::move(graphResult.graph), std::move(graphResult.desc), cullRaw, dgcRaw, dgcStaticRaw,
			// 批 14.5：FSR 生效判据 = 配置键 **且** velocity 真的进了图（FSR 的 motionVectors
			// 输入就是那张图；装饰失败时本键自动失效。取实际图形态的先例 = AO 施加点）。
			// B2-5：highlight 的装饰申报单（门开 = 登记成可撤回；门关 = 留作「从零插上它」的
			// 配方）。原值只在装饰前问得到，所以只能由编译期这条链带进来。
			fsrUsable, temporal, std::move(graphResult.highlightPlan),
			std::move(graphResult.offGraphWork), diMode.di, velocityObjectMotion)};
}

}  // namespace RGL
