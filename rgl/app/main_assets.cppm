module;
#include <entt/entt.hpp>
#include <fmt/format.h>
#include <filesystem>  // 模型旁的簇产物 / environment.hdr 存在性探测（GMF 例外清单成员）

// 入口模块 main 的分区实现单元（module main:assets;）——**资产装配**这一族：把 configs/scene.lua
// 描述的东西搬进 GPU，并烘出「画它 / 打光给它」所需的管线条目。
//
// 【为什么从 main:scene 拆出来】main:scene 已顶在「单文件代码行 ≤ 500」上限（实测 500/500）。
// 上限不是要绕的，是要找缝的。缝在这里：main:scene 剩下的函数全在回答"**渲染后端怎么拼起来**"
// （读 CompiledGraphResult 的装饰标志 → 领后处理 RT 槽 → 构造候选表 / GpuCull / DGC / Renderer），
// 而搬过来的这一族回答"**scene.lua 里的东西怎么进 GPU**"（解析模型 → 上传顶点/纹理 → 传 env →
// 按材质与光源烘管线条目）。
//
// 职责边界（与 main:scene 对读）：
//   本单元 = 资产上传（A1 解析+顶点 / A2 纹理 / env cubemap / 簇产物加载与上传；
//            A0 内建几何上传已随该子系统删除）
//          + **逐资产与逐光源**的管线条目烘焙（C1 模型条目 + 阴影/IZB 条目、picking/highlight
//            克隆条目、deferred light 条目）+ 装配期对账（BLEND 图元 vs 图与环境前提）；
//   main:scene = 场景实体注册（C2/C2b）+ **按图形态**装配后处理链条目（assembleHdrAoChain 的
//            ao / tonemap / taa / ssr_trace / ssr_apply / velocity / ao_apply）+ 候选表 /
//            GpuCull / DGC / Renderer（C3）。
//   ⟹ 判据 = 烘出来的条目是"**画东西 / 打光**"的（本单元）还是"**后处理**"的（main:scene）。
//
// ⚠ 一条**如实记下的不完美**：gBufferSlotsAndLightEntry 跟着搬过来了，而它吃两枚图形态标志
//   （deferredMode / ssrDecorated）当**闸门**。上面那条"资产驱动 vs 图形态驱动"的缝对它只成立
//   一半。搬它的理由是另外两条更硬的：① 它烘的是 **light 光照条目**，按上面的判据属本单元；
//   ② 它与 bakePipelineEntries 共用 evssmMomentsSlotOf（幂等发号）——留在 main:scene 会把这对
//   helper 劈成跨分区调用，把"单一来源"换成"多一条接口声明"。两害相权取其轻。
//
// 时序契约（跨调用的先后由 main_impl 的 `main()` 调用点承载，本单元只保证单次调用内部不乱）：
//   uploadModelAssets → uploadEnvironment → validateBlendSupport → bakePipelineEntries
//   → addDiagnosticCloneEntries →（main:meshlets 的叠加装配）→ registerSceneEntities。
//   env 上传必须在 C1 烘焙**之前**（addModelEntry 查 getEnvTexture 烘 binding 4/5）；BLEND 对账
//   必须在 C1 **之前**（env 缺失的真实崩溃点就是 C1 的 vkCreateShadersEXT，实测放 C3 跑不到）。
//
// 可见性同姊妹分区：声明在 main.cppm（export），定义在本单元（不带 export）。启动期 expected
// 解包 helper `orThrow` 现由本单元与 main:scene 共用，已提到 main.cppm 保持单一来源。
module main:assets;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import vk_device;
import vk_resources;
import vk_swapchain;
import sampler_library;  // SamplerLibrary（架构债务续账步骤 4a/4b）
import environment;  // Environment（架构债务续账步骤 3）
import render_target_cache;  // RenderTargetCache（架构债务续账步骤 2）
import gltf_loader;
import aa_target;  // aaTargetModel()/kModelKey（细线抗锯齿靶内存合成，批 12.6 T4）
import procedural_presets;  // RTGI 批 2：proc_* 预设清单（类型名/键/几何/外观一处）
import procedural_model;    // diagnoseUploadableModel（空模型不许进 uploadModelMeshes 的判据本体）
import model_importer;
import texture_pool;
import scene_config;
import scene_context;
import shader_registry;
import asset_table;
import asset_profile;  // 债-161 批 B：sidecar 装载 + 对账 + 风格合并（装载点在本分区 uploadModelFile）
import scene_sidecar_defaults;  // sidecar `scene` 段的合并（优先级规则本体在那个字模块，本分区只接线）
import mesh_cell_apply;   // PlacementAssetCatalog / placementInfoFromNativeSize（CellMap 摆放盒目录）
import play_script;      // P3-play：PlayRequest（scene.lua 的 play 块 → ctx；时序与摆放盒目录同一条）
import meshlet_asset;  // ★0-b2：loadMeshletAsset（产物读取侧，纯 CPU 无设备）
import meshlet_geometry;  // ★1-a0：uploadMeshletGeometry（簇产物 4 段的 GPU 侧持有者，rlgfx）
import render_graph;
import render_graph_runtime_plan;  // S4.5：变体矩阵的唯一声明（builtinRuntimeResourcePlan / RgPassRole）
import diagnostics;
import shadow_config;  // shadowConfig() + activeShadowFormPlan()（IZB mask 条目门，批 N6b）
import rllogger;

namespace RGL {

namespace {

/**
 * ★0-b2 簇产物加载（**只加载、只校验、只打日志**——不上传 GPU、不画任何东西）。
 *
 * 边界（docs/mdi_plan.md §9 ★0-b2 + 主 agent 拍板）：GPU 上传归 ★1-a（那里才需要
 * buffer usage flags 与 shader 契约）。门关 = 调用方根本不进本函数（逐位不变是
 * **构造性成立**，不是测出来的）；门开 = 数据进 CPU 并打印统计，**图像仍逐位不变**
 * （这条比"门关不变"更强：它证明加载路径是惰性的）。
 *
 * 🔴 **不抛异常**：产物是可选加速资产（§7.8 拍板 3「缺失 → 回落现行路径」），坏产物
 * 不能砖掉引擎。失败打 WARNING 带可归因错误串（读取侧每条校验各返回不同错误串，
 * 见 meshlet_asset 文件头校验清单）；产物缺失打 INFO——**别静默**，静默会让"门开了
 * 但没产物"被读成"门开了但没生效"。
 * @param modelFile 模型路径（CWD 相对）；产物路径约定 = 本路径 + `.meshlets.bin`
 * @param store 装配层容器（所有权落点理由 → MeshletAssetStore 注释）
 * @return 加载成功 = 容器内该产物的稳定引用（★1-a0 直接喂上传，省一次查表）；
 *         未加载（缺产物 / 坏产物）= nullptr（本函数已按形态各打过一条 INFO/WARNING）
 */
const MeshletAsset* loadMeshletForModel(const std::string& modelFile, MeshletAssetStore& store) {
	const std::string binPath = modelFile + ".meshlets.bin";
	auto* lg = RLLogger::getInstance();
	std::error_code ec;
	if (!std::filesystem::exists(binPath, ec)) {
		if (lg)
			lg->info("meshlet: 门开但 {} 无簇产物（{} 不存在）：走现行路径", modelFile, binPath);
		return nullptr;
	}
	auto loaded = loadMeshletAsset(binPath);
	if (!loaded) {
		if (lg)
			lg->warn("meshlet: 产物加载失败 {}：{} —— 回落现行路径", binPath, loaded.error());
		return nullptr;
	}
	const auto& h = loaded->header;
	if (lg)
		lg->info("meshlet: {} ← {} 已加载: prims={} clusters={} groups={} "
				 "nodes={} levels={} vertices={} l0Tris={} sourceSha1={}",
			modelFile, binPath, h.primCount, h.clusterCount, h.groupCount, h.nodeCount,
			h.levelCount, h.vertexCount, h.l0TriangleCount, loaded->sourceSha1Hex.substr(0, 8));
	// std::map 节点地址稳定（插入后不搬家）⟹ 返回的指针在容器存活期内一直有效。
	return &store.byFile.emplace(modelFile, std::move(*loaded)).first->second;
}
/**
 * 资产 sidecar 的**装载点**（债-161 批 B；plan §3「装载期合并」+ A6「同名兄弟文件一对一」）。
 * 三态出口与失败口径（判据本体在 asset_profile，此处只定**启动语义**）：
 *  - 文件缺失 → 返回 nullopt（门关 = 现状行为逐位不变）+ loadAssetProfile 自己的 warn；
 *  - 登记错（解析/类型/重名）、计数对账失配、登记名 0 命中 → **抛**（拒启动，消息点名
 *    登记值与实得值）。sidecar 是**显式登记**，登记错了炸在登记处，比带着错值渲染完再
 *    归因便宜一整条链（同 validateBlendSupport 把 VVL 崩溃提前到装配期那条裁决）。
 * 顺序契约：对账在风格合并**之前**——对账失败时 `prim.style` 一个都没写，不留半成品状态。
 * @param modelFile 模型路径（CWD 相对，= UploadedModel::file）
 * @param model     已解析的 loader 产物（就地写 primitives[].style）
 * @return 已装载的 profile（交 UploadedModel 持有，unitScale 与后续 Phase 消费）；门关 = nullopt
 * @note 任一失败 → 抛 std::runtime_error（orThrow 口径）
 */
std::optional<AssetProfile> loadAndMergeProfile(const std::string& modelFile, GltfModel& model) {
	auto profile = orThrow(loadAssetProfile(sidecarPathFor(modelFile)),
		"资产 sidecar 装载失败");
	if (!profile)
		return {};  // 门关：无 sidecar = 无对账、无合并、无登记（warn 已在 loader 里出过）
	const uint32_t prims = static_cast<uint32_t>(model.primitives.size());
	const uint32_t mats = countDistinctMaterialIndices(model);
	orThrow(reconcileAssetCounts(*profile, prims, mats), "资产 sidecar 对账失败");
	orThrow(applyProfileStyles(model, *profile), "资产 sidecar 风格合并失败");
	// 生效证据（谁申请不等于谁执行：门开了到底吃没吃到，得在日志里读得到，不能只靠截图反推）
	if (auto* logger = RLLogger::getInstance())
		logger->info("asset profile: {} ← {} 生效 unitScale={} prims={} mats={} styles={}",
			modelFile, sidecarPathFor(modelFile), profile->asset.unitScale, prims, mats,
			profile->materials.size());
	return profile;
}

/**
 * pattern 回落审计（债-161 批 B）：把「`material_styles` 兼容层正在被依赖」在装载期
 * **一次一个材质名**地点名（不在 resolvePipelineSpecName 里出声的理由：它是纯函数，而 C1
 * 每图元调一次、叠加条目再调一次 = 出厂规模下 3000+ 行同一条 warn）。
 * 🔴 判据与查序**同源**：匹配本体只有 `patternStyleForMaterial` 一份；「未登记」的判据 =
 * 装载期合并没写进 `prim.style`；unlit 图元不吃名字路由（与查序同一条顺序，两处不会给出
 * 不同答案）。出厂态 materialRules 为空 ⟹ 首行早退 = 零日志零成本。
 */
void warnPatternFallbacks(const SceneConfig& scene, const GltfModel& model,
	const std::string& modelFile) {
	if (scene.materialRules.empty())
		return;
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	std::vector<std::string_view> seen;
	for (const auto& prim : model.primitives) {
		if (prim.unlit || prim.style || std::ranges::find(seen, prim.materialName) != seen.end())
			continue;
		const std::string* hit = patternStyleForMaterial(scene, prim.materialName);
		if (!hit)
			continue;
		logger->warn("scene: 材质 '{}' 走 material_styles pattern 回落（风格 '{}'）——pattern 表是"
			"退役中的兼容层，请登记进 {} 的同名 sidecar（.rgl.lua）",
			prim.materialName, *hit, modelFile);
		seen.push_back(prim.materialName);
	}
}

/** deferred light 条目的阴影描述槽（Phase 11 批 11.2）。为何抽出成函数而不内联：它为
 *  assembleBackEnd 多了一个返回值分支（认知复杂度 +1，已触 15 阈值）。
 * 与 bakePipelineEntries 里的同名 ensure 幂等（按名缓存，同尺寸/格式 → 同槽，不重建图）。
 * @param rtCache RT 缓存
 * @return 阴影图 SAMPLED_IMAGE 堆槽（light 条目 binding 12）
 * @throws std::runtime_error RT 创建 / 槽分配失败
 */
uint32_t deferredShadowSlotOf(RenderTargetCache& rtCache) {
	auto slot = ensureShadowMapSlot(rtCache, kShadowMapSize);
	if (!slot)
		throw std::runtime_error(fmt::format("deferred: 阴影图 RT 创建失败: {}",
			slot.error().describe()));
	return *slot;
}

/** EVSSM 矩图槽（批 11.6d-2）：发号 + 失败抛出收进 helper（assembleBackEnd 复杂度
 *  红线先例：调用点零分支）。幂等（bakePipelineEntries 已发过号则直接复用同号）。 */
uint32_t evssmMomentsSlotOf(Resources& resources) {
	return orThrow(resources.ensureEvssmSampleSlot(), "EVSSM 矩图槽发号失败");
}

/**
 * 骨骼动画 B1a 启动读数（**从资产表读，不从 loader 平行数组读**）：每模型一条骨架 bundle
 * 摘要 + 每条蒙皮顶点流一行（文件 / prim / 顶点数 / 字节 / jointCount / BDA 地址 hex）。
 * 抽成独立函数的原因 = uploadModelFile lambda 的认知复杂度已触红线，而这段"上传后出声"
 * 自成一体（只读、不参与上传决策）；本批无渲染消费者，它是主要可观测证据。
 */
void logSkinStreams(const std::string& key, const GltfModel& model, const AssetTable& assets,
	std::span<const uint32_t> assetIds) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	if (!model.skeletons.empty())
		logger->info("skin bundle: {} nodes={} skeletons={} clips={}（值拷贝进 AssetTable）",
			key, model.nodes.parents.size(), model.skeletons.size(), model.animations.size());
	for (size_t i = 0; i < model.primitives.size(); ++i) {
		const auto& prim = model.primitives[i];
		if (prim.joints.empty())
			continue;
		const auto& asset = assets.get(assetIds[i]);
		logger->info("skin stream: {} prim {} vertices={} bytes={} jointCount={} addr={:#x} "
			"(16B/vertex, BDA, no descriptor slot)",
			key, i, prim.joints.size(), prim.joints.size() * sizeof(SkinVertex),
			asset.jointCount, asset.skinVertexAddress);
	}
}

/**
 * 接触/点光阴影 **pass 自己**的条目变体（写各自的附件，不参与 light 的绑定矩阵）。
 * 缝 = 消费面不同：这一族由 pass.state/entryState 直接选中；下面的 light 族是被消费的
 * 绑定表，按 IZB × contact × point 组合烘进条目。两族失效形态不同轴，故拆开。
 * rt 档 SPV 带 RayQueryKHR capability：tlasSlot == 0（没有烘焙 TLAS）时不能建，
 * 这是能力门而不是当前档位门。
 */
void buildShadowPassVariants(ShaderRegistry& pipelines,
	const std::array<uint32_t, 5>& gbSlots, const RgRuntimeResourcePlan& plan,
	uint32_t depthSlot, uint32_t pointSampler, uint32_t tlasSlot) {
	for (const auto& variant : plan.entryVariants) {
		if (variant.key.role == RgPassRole::contactShadow) {
			if (variant.key.contactMode == ContactShadowMode::rayTraced && tlasSlot == 0u)
				continue;
			[[maybe_unused]] const auto idx = pipelines.addContactShadowEntry(
				variant.key.contactMode.value_or(ContactShadowMode::screenSpace), depthSlot,
				pointSampler, gbSlots[2], gbSlots[1], tlasSlot, variant.stateName);
		} else if (variant.key.role == RgPassRole::pointShadow) {
			if (tlasSlot == 0u)
				continue;
			[[maybe_unused]] const auto idx = pipelines.addPointShadowEntry(
				gbSlots[2], gbSlots[1], tlasSlot, variant.stateName);
		}
	}
}

}  // namespace

/**
 * G-buffer 领槽 + **全部 light / 接触阴影 / 点光阴影条目变体**（Phase 7 D1；批 15.1 前半
 * 把领槽条件放宽到 `deferredMode || ssrDecorated` 后抽成 helper 控 assembleBackEnd 行数）。
 * 领槽 = ensureDeferredGBufferSlots（幂等，light / ssr 条目复用同一组槽号）；light 条目
 * 仅 deferred 建（无 G-buffer 附件的自定义图接不了 light pass）。
 *
 * S4.5a-2：变体名单**只从 `builtinRuntimeResourcePlan()` 派生**，本函数不手写任何组合。
 * 两张阴影附件都是资源表里的 reserved 孤儿（已进 base），故启动期无条件领真 RT 槽；
 * 基础 light 条目仍绑 1×1 白纹理（出厂逐位不变），只有 key 带 flag 的变体绑真槽，
 * 运行期由 `selectVariantStates` 决定选哪条。档位实参只表达图事实与配置的合取，
 * 本函数不再据此决定「建不建条目」——唯一的例外是 rt 档按 TLAS 在场与否做能力门
 * （SPV 带 RayQueryKHR capability，没开能力时建条目会被 VVL 拒绝）。
 * 🔴 position/normal 两个参数都是 uint32_t，写反不报错：射线原点读到 oct 法线、法向读到
 * 位置 = 一片脏影而日志全绿（kGBufferAttachments 序：2 = position / 1 = normal）。
 * @param contactTlasSlot 接触阴影 pass 的 TLAS 堆槽（仅 rayTraced 读；判点在 main:shadow_slots）
 * @param pointTlasSlot 点 shadow pass 的 TLAS 堆槽（仅 "rt" 读）
 */
std::optional<std::array<uint32_t, 5>> gBufferSlotsAndLightEntry(
	Resources& resources, SamplerLibrary& samplers, RenderTargetCache& rtCache,
	Swapchain& swapchain, ShaderRegistry& pipelines, AssetTable& assets, bool deferredMode,
	bool ssrDecorated, uint32_t rtgiAccumSlot, uint32_t rtgiDiOutSlot,
	[[maybe_unused]] ContactShadowMode contactShadow, std::optional<uint32_t> contactTlasSlot,
	[[maybe_unused]] PointShadowMode pointShadows, std::optional<uint32_t> pointTlasSlot) {
	std::optional<std::array<uint32_t, 5>> gbSlots;
	if (deferredMode || ssrDecorated)
		gbSlots = orThrow(ensureDeferredGBufferSlots(rtCache, swapchain),
			"deferred: G-buffer RT 创建失败");
	if (!deferredMode)
		return gbSlots;
	const uint32_t contactSlot = orThrow(ensureContactShadowSlot(rtCache, swapchain),
		"contact_shadow RT 创建失败");
	const uint32_t pointSlot = orThrow(ensurePointShadowSlot(rtCache, swapchain),
		"point_shadow RT 创建失败");
	const uint32_t whiteSlot = assets.getTexture(0).heapSlot;
	const uint32_t tlasSlot = contactTlasSlot.value_or(pointTlasSlot.value_or(0u));
	const uint32_t depthSlot = orThrow(resources.ensureDepthSampleSlot(), "深度采样槽分配失败");
	const uint32_t sharedSampler = samplers.ensureShared();
	const uint32_t pointSampler = samplers.ensurePointSampler();
	const uint32_t shadowSlot = deferredShadowSlotOf(rtCache);
	const RgRuntimeResourcePlan plan = builtinRuntimeResourcePlan();
	buildShadowPassVariants(pipelines, *gbSlots, plan, depthSlot, pointSampler, tlasSlot);
	// 批 11.6d-2 / AO / direct-GT 三枚槽恒领（条目 SPV 恒声明，mapping 烘后不能换槽）。
	const uint32_t evssmSlot = evssmMomentsSlotOf(resources);
	const uint32_t aoSlot = orThrow(ensureAoSlot(rtCache, swapchain), "ao RT 创建失败");
	const uint32_t directGtSlot = orThrow(resources.ensureDirectGtSlot(swapchain.getRenderExtent()),
		"direct_gt 纹理创建失败");
	for (const auto& variant : plan.entryVariants) {
		if (variant.key.role != RgPassRole::light)
			continue;
		[[maybe_unused]] const auto lightIdx = pipelines.addLightEntry(
			(*gbSlots)[0], (*gbSlots)[1], (*gbSlots)[2], (*gbSlots)[3],
			(*gbSlots)[4], sharedSampler, shadowSlot, pointSampler, evssmSlot, aoSlot,
			directGtSlot, rtgiAccumSlot, rtgiDiOutSlot,
			variant.key.contactShadow ? contactSlot : whiteSlot,
			variant.key.pointShadow ? pointSlot : whiteSlot, variant.stateName,
			variant.specName, variant.key.shadow);
	}
	return gbSlots;
}
/**
 * BLEND 图元的**装配期对账**（透明混合管线刀2，docs/透明混合管线_plan.md §1-4）。
 * 场景里没有 BLEND 图元 ⟹ 本函数**一条判据都不跑**（出厂 bistro = 122 OPAQUE + 10 MASK +
 * 0 BLEND，零成本零风险）。有 BLEND 而下面两条任一不过 = **拒启动**，不 warn + 继续：
 *
 * ① **图里没人消费透明段** ⟹ 整类几何静默不落地，而画面照出。这不是假想的：图变体收敛
 *    刀②.2 删 forward 之后就是这个状态，一直持续到本管线落地，而交付场景 0 BLEND 让它在
 *    仓库里静默躺了一天。判据 = 图事实 `graphDrawsTransparentSegment`（按 `pass.drawSource`
 *    而不是 state——要问的是"有没有人画那一段"）。
 * ② **没有 env cubemap** ⟹ 透明 frag 声明的 binding 4/5 拿不到 mapping
 *    （`addModelEntry` 只在 `Environment::get()` 非空时置 `hasEnv`），症状是建 shader 时
 *    VVL 报 `VUID-VkShaderCreateInfoEXT-flags-11292`——**2026-10-18 实测**（临时注释掉
 *    scene.lua 的 environment 段 + transparent.glb）确实起不来，方向是对的（响亮），
 *    但那条消息对不知情人等于天书，所以提前到装配期点名。
 *
 * 🔴 **时序契约 = `uploadEnvironment` 之后、`bakePipelineEntries` 之前**（调用点在本仓
 * main_impl 的 C1 前一行）。这条不是风格：②的崩溃就发生在 C1 烘焙里——本对账第一版放在
 * `assembleBackEnd`（C3），实测**根本没跑到**就先撞 VUID-11292（2026-10-18）。
 * 同理判据源只能是 `UploadedAssets` 里的 `GltfPrimitive.alphaModeBlend`，不能是
 * `AssetTable` 的材质记录——材质要到 C2 `registerScene` 才进表，那时 C1 早烘完了。
 *
 * 为什么住装配层而不是 gate_lint：lint 的契约明写「lint 不阻止启动（诊断门不该让程序起不来）」
 * （`main_impl.cppm::runGateLint` 头注释），而这两条的失败形态正是本仓反复登记的病
 * ——「配了能力却静默拿到出厂图」，与债-129 S3-C 把六个 warn 出口反转成 throw 同一条裁决。
 */
void validateBlendSupport(const UploadedAssets& uploaded, const Environment& env,
	const CompiledRenderGraph& graph) {
	const bool anyBlend = std::ranges::any_of(uploaded.models,
		[](const UploadedModel& um) {
			return std::ranges::any_of(um.model->primitives,
				[](const GltfPrimitive& p) { return p.alphaModeBlend; });
		});
	if (!anyBlend)
		return;
	if (!graphDrawsTransparentSegment(graph.passes))
		throw std::runtime_error(
			"场景含 alphaMode=\"BLEND\" 图元，但渲染图里没有任何 pass 的 draws = \"transparent\" —— "
			"透明图元会被静默丢弃（renderListSystem 照旧排那一段，只是没人画它）。"
			"修法：内建 deferred 图本来就带 transparent 段（删掉 configs/render_graph.lua 的 "
			"attachments/passes 两键即回落），自定义图请补一段 "
			"{ state = \"transparent\", draws = \"transparent\" } 并让它 load scene_hdr。");
	if (env.get() == nullptr)
		throw std::runtime_error(
			"场景含 alphaMode=\"BLEND\" 图元，但没有生效的 environment 段 —— "
			"透明前向着色（transparent.frag）要采 env cubemap（binding 4/5），没有 env 资产就烘不出 "
			"mapping，Vulkan 会在建 shader 时报 VUID-VkShaderCreateInfoEXT-flags-11292。"
			"修法：给该模型的 sidecar（出厂场景 = assets/bistro_exterior.rgl.lua 的 "
			"scene.environment 段）或全局 configs/scene.lua 的 environment 段配 hdr 或 dir/faces"
			"（全局写了来源字段就整块用全局来源；只写 intensity 不压来源）或把该资产的材质改成 OPAQUE。");
}
/** 接口注释见 main.cppm（声明处）——本单元是它的**唯一定义处**，main:scene 的注册循环经主接口调用。 */
std::optional<std::string> modelDedupKeyOf(const SceneEntityDesc& ent) {
	if (ent.type == "aa_target")
		return std::string(aaTarget::kModelKey);
	if (const auto preset = proceduralPresetOf(ent.type))
		return std::string(preset->key);  // 全部 proc_* 预设：合成模型的固定键
	return {};  // model（键 = ent.file，由调用方取）/ 未知类型
}

/** A1 解析/顶点上传（全几何槽先于任何纹理槽）+ A2 纹理上传。
 *  ★0-b2：A1 去重循环里挂簇产物加载（门与惰性边界 → 接口注释 + loadMeshletForModel）。
 *  ★1-a0：加载成功后同处挂簇产物 4 段 GPU 上传（边界与回落口径 → meshlet_geometry）。 */
UploadedAssets uploadModelAssets(DeviceContext& device, Resources& resources,
	SamplerLibrary& samplers, AssetTable& assets, const SceneConfig& scene,
	bool meshletAssets, MeshletAssetStore& meshlets, MeshletGeometryStore& meshletGeometry) {
	UploadedAssets out;
	// A1：解析 + 顶点上传（模型的顶点块走 geometry 段，N = 全模型 chunk；
	// 几何段内部连续性由 AssetTable::expectedGeometrySlot 校验）。
	// Phase 6 instancing：entities 按 **file 去重**——同文件多 entity = 一次解析
	// 一次上传（顶点/纹理/管线条目全部共享），每 entity 各注册一组 primitive
	// entity（独立 Transform + 独立实例矩阵槽 objectSlot）。资产与实例分离（ECS 规范 5）
	//（per-file 上传 lambda 独立计分）
	auto uploadModelFile = [&](const SceneEntityDesc& ent) {
		// 批 12.6 T4：aa_target = **内存合成**的 GltfModel（aa_target.cppm），键固定、
		// 与真模型走同一条去重/上传/注册路——不在 UploadedAssets 另立字段（那 = 第二份真相）
		// RTGI 批 2：全部 proc_* 预设同理（清单 = procedural_presets.cppm）。键的来源
		// 统一走 modelDedupKeyOf（与 main:scene 的注册循环同源 ⟹ 两处不可能算出不同的键，
		// 而"同一枚球摆多个位置"的差分判据正依赖「同键 = 只上传一份几何」这条）
		const std::optional<std::string> synthKey = modelDedupKeyOf(ent);
		const bool synthesized = synthKey.has_value();  // 合成模型：无路径 ⟹ 无 sidecar、无簇产物
		if (ent.type != "model" && !synthesized)
			return;
		const std::string key = synthesized ? *synthKey : ent.file;
		if (auto [it, inserted] = out.modelOf.emplace(key, out.models.size()); !inserted) {
			out.models[it->second].instances++;
			return;  // 同文件已上传（instancing 共享资产）
		}
		std::unique_ptr<GltfModel> mesh;
		std::optional<AssetProfile> profile;
		if (const auto preset = proceduralPresetOf(ent.type))
			mesh = std::make_unique<GltfModel>(*preset->model);  // 几何 + 外观都在预设清单里
		else if (synthesized)
			mesh = std::make_unique<GltfModel>(aaTargetModel());  // 零文件依赖、零新 shader
		else {
			auto modelResult = loadGltfModel(ent.file);
			if (!modelResult)
				throw std::runtime_error(modelResult.error().describe());
			mesh = std::make_unique<GltfModel>(std::move(*modelResult));
			// 债-161 批 B：sidecar 装载 + 对账 + 风格合并（在顶点上传**之前**——登记错了
			// 不该先付一遍 481MB 上传的钱；合成模型无"路径旁的 sidecar"）
			profile = loadAndMergeProfile(key, *mesh);
			warnPatternFallbacks(scene, *mesh, key);
		}
		// 🔴 空模型**不许**进 uploadModelMeshes（它会为一个 0 字节的块建 buffer：computeChunks
		// 无条件 push_back(0)）。判据本体在 procedural_model::diagnoseUploadableModel（rlbase，
		// 两半边由 tests/test_procedural_presets.cppm 的「上传前对账」那条钉住：预设非空 = 阳性，
		// 畸形几何的空模型必须出消息 = 反向）。本行只负责**出声**= 抛 → 启动期 catch 退出并点名
		// 是哪个键。合成模型的"空"来自畸形几何参数，文件模型的"空"来自资产本身没有图元。
		if (const auto why = diagnoseUploadableModel(*mesh, key))
			throw std::runtime_error(*why);
		auto assetIdsResult = uploadModelMeshes(device, resources, assets, *mesh);
		if (!assetIdsResult)
			throw std::runtime_error(assetIdsResult.error().describe());
		out.models.push_back(UploadedModel{.file = key, .model = std::move(mesh),
			.assetIds = std::move(*assetIdsResult), .instances = 1, .profile = std::move(profile)});
		// B1a 启动读数（判据 = 资产表回写值，见 logSkinStreams 注释）
		logSkinStreams(key, *out.models.back().model, assets, out.models.back().assetIds);
		// ★0-b2 簇产物加载 + ★1-a0 4 段 GPU 上传（按 file 去重后每文件至多一次）。门关 = 本块
		// 不执行（逐位不变构造性成立）；门开也只进 meshlets / meshletGeometry 两个容器 + 日志，
		// 不碰上面的上传路径、不建条目、不领 heap slot ⟹ 图像仍逐位不变。
		// 合成模型（key 不是文件路径，无"路径旁的产物"可言）不适用。
		// 上传的失败口径（WARNING + 不落容器）→ meshlet_geometry::uploadMeshletGeometryInto。
		if (!meshletAssets || synthesized)
			return;
		if (const MeshletAsset* loaded = loadMeshletForModel(key, meshlets); loaded != nullptr)
			uploadMeshletGeometryInto(*loaded, key, meshletGeometry, resources.getAllocator(), device.getDevice());
	};
	for (const auto& ent : scene.entities)
		uploadModelFile(ent);
	// A2：纹理上传（Phase 3）：先取白纹理——布局契约"纹理首槽 = 白 = 纹理段首槽"，
	// ensureWhiteTexture 带契约断言；产物在资产表
	for (auto& um : out.models) {
		auto textureIdsResult = uploadModelTextures(resources, samplers, assets, device, *um.model);
		if (!textureIdsResult)
			throw std::runtime_error(textureIdsResult.error().describe());
		um.textureIds = std::move(*textureIdsResult);
	}
	return out;
}
/** applySceneDefaultsFromSidecars 定义（声明与调用时序契约见 main.cppm；规则本体在 rlbase）。 */
void applySceneDefaultsFromSidecars(SceneConfig& scene, const UploadedAssets& assets,
	entt::registry& registry) {
	std::vector<SceneDefaultsSource> sources;
	for (const auto& um : assets.models) {
		if (!um.profile || !um.profile->scene)
			continue;
		// 键 = **sidecar 路径**而不是模型路径：合并冲突的消息要直接指到人该改的那个文件
		// （A6 一对一 ⟹ 两者一一对应，信息量在这里是 sidecar 那侧更有用）。
		sources.push_back(
			SceneDefaultsSource{.file = sidecarPathFor(um.file), .scene = *um.profile->scene});
	}
	orThrow(applySceneDefaults(scene, sources), "sidecar 场景默认合并失败");
	// 热重载要重放的那份输入（不存它 = 运行中碰一次 scene.lua 就把 sidecar 默认打回引擎默认；
	// 空 vector = 门关，重放一条都不动）。
	registry.ctx().emplace<SceneSidecarDefaults>(SceneSidecarDefaults{.sources = sources});
	// 🔴 补写 SceneEnv（wireSceneEnvContexts 跑在本调用**之前**，那时出厂 scene.lua 里已经没有
	// 这些值了）：不补 = 出厂 AO 强度停在引擎默认 0 ⟹ 截图锚必红（时序 → main.cppm 声明处）。
	// intensity / shBandGain 不在这里：它们由 uploadEnvironment（紧随本调用之后）统一回填。
	auto& envCtx = registry.ctx().get<SceneEnv>();
	envCtx.exposure = scene.exposure;
	envCtx.aoStrength = scene.aoStrength;
}

/**
 * P3-play：`scene.lua` 的 `play` 块 → ctx 里的 `PlayRequest`（**在场 = 本配置声明了试玩层**；
 * 空脚本 = 不 emplace ⟹ `main:play` 一行都不接，qa/configs/village 与 mesh_cell 旧锚逐字节不变）。
 *
 * 时序契约与 `buildPlacementCatalogFromSidecars` 逐字相同（所以就在它后面一行）：必须在
 * `wireHotReload`（→ `wireCellMapDrain` → `wirePlay`）**之前**进 ctx——试玩接线要认的池在那里建。
 * 为什么要经 ctx 走这一趟、而不是给 `wireFrameBoundaryServices` 加一个 `const SceneConfig&`
 * 参数：`main_impl.cppm` 实测 498/500 代码行，多一个参数就没地方放（按职责拆 main_impl 是
 * 另一刀的事，不该由本刀顺手做）；理由全文 → `play_script.cppm` 的 `PlayRequest` 注释。
 * 🔴 本函数只搬"哪份脚本 + 两枚资产身份"。速度/出生格/射程是**玩法参数**，住
 * `rgl/data/play_demo.lua`；在这里镜像一份就有两份真相（改一处漏一处的形态）。
 */
void buildPlayRequestFromSceneConfig(const SceneConfig& scene, entt::registry& registry) {
	if (scene.playScript.empty())
		return;
	registry.ctx().insert_or_assign<PlayRequest>(PlayRequest{
		.script = scene.playScript, .heroAsset = scene.playHeroAsset,
		.chestAsset = scene.playChestAsset});
	if (auto* logger = RLLogger::getInstance())
		logger->info("play: 配置就位 script='{}' hero_asset={} chest_asset={}（接线等 CellMap"
			" 会话建好之后）", scene.playScript, scene.playHeroAsset, scene.playChestAsset);
}

/** applySidecarDerivedFacts 定义（次序与"为什么要包成一步"见 main.cppm 声明处）。 */
void applySidecarDerivedFacts(SceneConfig& scene, const UploadedAssets& assets,
	entt::registry& registry) {
	applySceneDefaultsFromSidecars(scene, assets, registry);
	buildPlacementCatalogFromSidecars(assets, registry);
	buildPlayRequestFromSceneConfig(scene, registry);
}

namespace {

/**
 * 一个已上传模型 → 一条摆放盒目录条目。**没登记 `asset.size` = nullopt**（门关，不是错误：
 * proc_* 预设与所有旧 sidecar 都走这里）；登记了却用不了 = **抛**并点名文件：
 *  - 🔴 **不是单 primitive** ⟹ 拒启动。CellMap 的池按 `MeshRef.asset` 分组、一条摆放只吃一个
 *    asset id，而同一 file 的多个 primitive 各占一枚 id ⟹ 多部件资产会裂成多个池，
 *    症状是"摆一次只落一个部件，其余停在装配期位姿"。这种静默错位比拒启动难查一个量级，
 *    所以登记错了炸在登记处（多部件资产组本刀不支持）。
 *  - 尺寸不可用（非有限 / 非正）⟹ 拒启动。解析侧已把过一遍值域，这里兜的是"有人绕过
 *    loadAssetProfile 手填 profile"那种形态（0 会进摆放矩阵的除数）。
 * @note 抽成独立函数 = 认知复杂度红线（并回调用点是 18 > 15 实测），缝 = 逐资产判定 vs 目录装配。
 */
std::optional<PlacementAssetInfo> placementEntryOf(const UploadedModel& um) {
	if (!um.profile || !um.profile->asset.size)
		return std::nullopt;
	const size_t prims = um.model ? um.model->primitives.size() : 0u;
	if (prims != 1u || um.assetIds.empty())
		throw std::runtime_error(fmt::format(
			"资产 {} 的 sidecar 登记了 asset.size，但它是 {} 个图元 —— CellMap 摆放盒只支持"
			"**单 primitive** 资产（多部件会裂成多个池，摆放只落到第一个 asset id 上）。"
			"要么在导出侧合并图元，要么等资产组支持（本刀未做）。", um.file, prims));
	const auto entry = placementInfoFromNativeSize(um.assetIds[0], *um.profile->asset.size);
	if (!entry)
		throw std::runtime_error(fmt::format(
			"资产 {} 的 sidecar asset.size 不是可用的盒子尺寸（三枚都须有限且 > 0）", um.file));
	return entry;
}

/** 目录的启动读数：逐条 `asset=宽×高×深`。抽出来的理由同上一条（只出声、不参与判定）。 */
void logPlacementCatalog(const std::vector<PlacementAssetInfo>& entries) {
	auto* logger = RLLogger::getInstance();
	if (logger == nullptr)
		return;
	std::string ids;
	for (const PlacementAssetInfo& info : entries)
		ids += fmt::format("{}{}={:.3g}×{:.3g}×{:.3g}", ids.empty() ? "" : ", ", info.asset,
			info.width, info.height, info.depth);
	logger->info("cell_map: 资产目录 {} 条（asset=宽×高×深，米，来自 sidecar asset.size）：{}",
		entries.size(), ids);
}

}  // namespace

/**
 * buildPlacementCatalogFromSidecars 定义（声明与时序契约见 main.cppm）。
 *
 * ## 为什么这是一条独立的缝（不并进 applySceneDefaultsFromSidecars）
 * 那个函数答「这份资产在场时**场景**默认长什么样」，产物在装配期改写 SceneConfig；
 * 本函数答「这份资产**能不能被摆进网格盒**」，产物是一条只给 CellMap 编辑器看的目录。
 * 输入同一份 UploadedAssets，输出类型与消费者完全不同轴——并进去等于让一次调用同时管两件事。
 *
 * ## 门关（出厂逐位不变的半边）
 * 没有任何 sidecar 登记 `asset.size` ⟹ entries 为空 ⟹ **不 emplace**（ctx 里查不到这个类型）
 * ⟹ `main:cell_map` 原样用它自己的硬编码原型表。qa/configs/mesh_cell 的场景全是 proc_* 预设
 * （合成模型没有路径、也就没有 sidecar）⟹ 恒走这条回落路（另一半边 = geom 缺省 1.0 除 1 不变）。
 */
void buildPlacementCatalogFromSidecars(const UploadedAssets& assets, entt::registry& registry) {
	std::vector<PlacementAssetInfo> entries;
	for (const UploadedModel& um : assets.models)
		if (const auto entry = placementEntryOf(um))
			entries.push_back(*entry);
	if (entries.empty())
		return;  // 门关：ctx 里不建这个类型，编辑器回落原型表
	std::ranges::sort(entries, [](const PlacementAssetInfo& a, const PlacementAssetInfo& b) {
		return a.asset < b.asset;  // 目录序 = asset 升序（日志与池绑定同序，读数可逐条对账）
	});
	// 🔴 ctx 里放的是 `shared_ptr<const …>`，不是值本身。两条理由：
	// ① 消费侧（`main:cell_map` 的帧首 drain 闭包、交互驱动）要**跨帧**指着这张表，而 entt 的
	//    ctx 是 dense_map（元素内联、再 emplace 别的类型时会搬家）——放值就等于让消费侧押注
	//    "vector 的移动只搬堆缓冲"这种没人会去复核的语义。同文件 `EditorChannel` /
	//    `EditorUiLink` 的既有形态就是 shared_ptr 进 ctx，照它做。
	// ② const 让"装配期一次写入、之后只读"这条约束由类型兜住（改它 = 编译错，不是注释）。
	// 🔴 读数**从 ctx 里那份 catalog 打**，不从 `entries` 打：本函数原先是先
	// `std::move(entries)` 进 ctx、再 `logPlacementCatalog(entries)`，读的是**已搬空的**vector
	// ⟹ 村庄那轮端到端实测这一行恒打「资产目录 0 条（）」，而同一进程的池绑定行明明列着
	// asset=1..9（`git:docs/网格编辑器_语义与进度.md` P3-village）。目录建没建成功只有这一行
	// 能证明，读数说谎比没有读数更坏（会被读成"sidecar 一行都没生效"）。先建 shared_ptr、
	// 后出声 = 日志与 ctx 是同一份对象，结构上不可能再不一致。
	auto catalog = std::make_shared<const PlacementAssetCatalog>(
		PlacementAssetCatalog{.entries = std::move(entries)});
	registry.ctx().emplace<std::shared_ptr<const PlacementAssetCatalog>>(catalog);
	logPlacementCatalog(catalog->entries);
}

/** env cubemap 上传 + SceneEnv 回填（hdr 优先路径缺失回落 faces PNG）。 */
void uploadEnvironment(Resources& resources, Environment& env, DeviceContext& device,
					   const SceneConfig& scene, entt::registry& registry) {
	auto& envCfg = scene.environment;
	// 债-175 量具的接线点：三带增益写进 **SceneEnv ctx**（与 intensity/exposure/aoStrength
	// 同一个归属地），**不写进 Environment 服务**。理由 = 可热重载：住服务只能装载期生效，
	// 扫一档要重开一次进程（实测 12.8s）；住 ctx 则 main_wiring 的 scene.lua 重载回调改一下、
	// 下一帧由 renderListSystem 的拷贝处生效（实测 0.29s/档）。
	// 🔴 因此这里**没有**时序约束（不必早于 loadEnvCubeMap*）——增益根本不在装载路径上。
	// 默认恒等 ⟹ 下面两条上传路径与每帧拷贝逐位不变（三枚出厂截图锚的前提）。
	auto& envCtx = registry.ctx().get<SceneEnv>();
	envCtx.shBandGain = envCfg.shBandGain;
	if (!envCfg.shBandGain.isIdentity()) {
		// 注入档必须**出声**：量具要能区分"这一档看不出画面变化"与"旋钮根本没接上"，
		// 而这两者在像素上完全同形（tools/rtgi_band_threshold.py 读的就是这一行）。
		if (auto* logger = RLLogger::getInstance())
			logger->warn("env SH 带增益已注入 l0={} l1={} l2={}（受控偏差 = 本图**不是**出厂图，"
			             "读数不得当交付基线）",
				envCfg.shBandGain.l0, envCfg.shBandGain.l1, envCfg.shBandGain.l2);
	}
	if (!envCfg.hdr.empty()) {
		std::error_code ec;
		if (std::filesystem::exists(envCfg.hdr, ec) && !ec) {
			orThrow(loadEnvCubeMapHdr(resources, env, device, envCfg.hdr,
				envCfg.hdrSize, "scene.environment"), "environment");
			const auto& envAsset = *env.get();
			envCtx.intensity = envCfg.intensity;
			envCtx.mipRange = static_cast<float>(envAsset.mipLevels - 1);
			return;
		}
		if (auto* logger = RLLogger::getInstance())
			logger->warn("environment.hdr '{}' 不存在（本地素材），回落 faces PNG 路径",
				envCfg.hdr);
	}
	std::array<std::string, 6> paths;
	for (uint32_t f = 0; f < 6; ++f)
		paths[f] = fmt::format("{}/{}", envCfg.dir, envCfg.faces[f]);
	auto envResult = loadEnvCubeMapFiles(resources, env, device, paths, "scene.environment");
	if (!envResult)
		throw std::runtime_error(fmt::format("environment: {}", envResult.error().describe()));
	const auto& envAsset = *env.get();
	envCtx.intensity = envCfg.intensity;
	envCtx.mipRange = static_cast<float>(envAsset.mipLevels - 1);
}
/** 风格 → 管线规格名（GltfPrimitive 适配层；判据本体 = scene_config::resolvePipelineSpecName，
 *  搬出去的理由 = 那条 blend 护栏要能被 `just test` 打到，而 main 的模块分区只有可执行文件
 *  能 import。原 forward 半边（styleMap + 缺 style 抛错）已随刀②.2 删除，
 *  git:docs/archive/图变体收敛_plan.md §5。 */
std::string resolvePrimitiveSpecName(const SceneConfig& scene, const GltfPrimitive& prim) {
	// prim.style = sidecar 精确名登记的装载期投影（nullopt = 未登记 ⟹ 查序自行回落 pattern）
	return resolvePipelineSpecName(scene, prim.materialName, prim.unlit, prim.alphaModeBlend,
		prim.style ? std::string_view{*prim.style} : std::string_view{});
}
/** C1 管线条目烘焙（per unique 模型；风格派生 + 条目去重 + DIAG 分布日志）。 */
void bakePipelineEntries(UploadedAssets& uploaded, const SceneConfig& scene,
						 ShaderRegistry& pipelines, Resources& resources, SamplerLibrary& samplers,
						 AssetTable& assetTable, RenderTargetCache& rtCache,
						 uint32_t rtgiAccumSlot, uint32_t aoSlot) {
	const uint32_t samplerSlot = samplers.ensureShared();
	// Phase 11 批 11.2：阴影图槽必须在**模型条目烘焙之前**领掉（堆槽号由 ensure 时分配，
	// 烘焙后再拿到就太晚）。与 env 槽同轴（AGENTS：环境上传 = A2 后、addModelEntry 前）。
	// 无条件建（不看 diagnostics.shadow_pass）——光照管线无条件烘这个槽。
	// assembleHdrAoChain 里的同名 ensure 是幂等的（deferred light 条目用）。
	const auto shadowSlot = orThrow(ensureShadowMapSlot(rtCache, kShadowMapSize),
		"阴影图 RT 创建失败");
	// 批 11.6d-2：EVSSM 矩图槽条目传入前发号（binding 15 **无条件传入**，shadowSlot
	// 同纪律；门关 = -DEVSSM_SOFT 变体不声明该 binding = 批 M 过滤不烘，真描述符由
	// EvssmShadow 构造时覆写同槽）。幂等，失败处理收 evssmMomentsSlotOf。
	const uint32_t evssmSlot = evssmMomentsSlotOf(resources);
	for (auto& um : uploaded.models) {
		auto& model = *um.model;
		const auto& texIds = um.textureIds;
		// 管线条目（Phase 4 批次 2：按 (规格,顶点 slot,base 纹理 slot,normal slot,
		// orm slot,emissive slot) 六元组组合去重——同模型全 primitive 共享一个拼接顶点
		// slot，仅纹理槽差异决定条目拆分；纹理/sampler slot 烘焙进 binding mapping，每帧
		// 零成本；Phase 8 ③a 扩 normal/orm 槽、③ 扩 emissive 槽）。批次 3：风格派生（loader unlit
		// 字段即数据源，与 MaterialAsset 一致性由 registerScene 金丝雀保证）→ 风格键经
		// deferred_styles 表映射到管线规格名（缺表回落 deferred_geometry；forward 的 styles 表
		// 半边已随刀②.2 删除）。
		// 材质风格（债-161 批 B 换源）= 资产 sidecar 的精确名登记（装载期已并进
		// GltfPrimitive::style）；scene.lua material_styles 的 pattern 连连看退为**未登记时的
		// 兼容层**（默认集已清空，命中由装载期审计点名）。deferred 经 deferredStyleMap 落规格名
		// （植被/光源两路专属视觉对齐；deferred 变体把类别写进 G-buffer emissive.a，
		// light.frag 分支按类分支——债-131 的 isLamp 入口就是这条风格键，plan §1.2）。
		// 风格 → 管线规格名 = resolvePrimitiveSpecName 共享函数（★1-a1ii-α：派生逻辑抬出，
		// 叠加条目与本体条目同源；原 lambda 删除——独立计分注释随宿主一并搬至定义处）。
		auto addPrimitiveEntry = [&](const GltfPrimitive& prim, size_t i) {
			const uint32_t id = um.assetIds[i];
			const uint32_t entryIdx = pipelines.addModelEntry(
				resolvePrimitiveSpecName(scene, prim),
				assetTable.get(id).heapSlot,  // = 模型拼接顶点 slot（同模型全 primitive 相同）
				assetTable.getTexture(texIds.base[i]).heapSlot,
				assetTable.getTexture(texIds.normal[i]).heapSlot,
				assetTable.getTexture(texIds.orm[i]).heapSlot,
				assetTable.getTexture(texIds.emissive[i]).heapSlot,
				samplerSlot, shadowSlot, samplers.ensurePointSampler(), evssmSlot,
				rtgiAccumSlot, aoSlot);
			pipelines.bindToAsset(id, entryIdx);
			// Phase 11 批 11.2：阴影 depth-only 管线条目。按 vertexSlot 去重（addShadowEntry
			// 内部有表）——bistro 1591 个 primitive 共用约 8 个拼接块槽 → 仅 8 条目。
			// 无条件分支：门控关时条目与 shadowCalls 都为空，GPU 产生一个未被引用的管线
			// 条目（零成本；AGENTS「条目全按需建」纪律）。
			pipelines.bindShadowToAsset(id, pipelines.addShadowEntry(assetTable.get(id).heapSlot));
			// 🔴 MASK cutout（2026-11-01）：材质是 alphaMode="MASK" 才烘**第二条**阴影条目
			// （frag 采 baseColor 的 alpha 后 discard）。非 MASK 不调 ⟹ 不建条目 ⟹ 那些图元继续
			// 吃原版 SPV（交付图逐位）。判据来源 = 装载器写进 GltfPrimitive 的 alphaModeMask
			// （与 AssetTable::MaterialAsset 同一次解析，见 model_importer 的金丝雀对账）。
			if (prim.alphaModeMask)
				pipelines.bindShadowMaskToAsset(id,
					pipelines.addShadowMaskEntry(assetTable.get(id).heapSlot,
						assetTable.getTexture(texIds.base[i]).heapSlot, samplerSlot));
			// 批 11.3-1d 后半：IZB mask 条目（门关零创建；重放点经 vertexSlot 反查，
			// 不挂资产——同 vertexSlot 去重）。门 = shadow.lua 的 izb.on（N6b）
			if (activeShadowFormPlan().consumeIzbMask)
				static_cast<void>(pipelines.addIzbMaskEntry(assetTable.get(id).heapSlot));
		};
		// DIAG（configs/diagnostics.lua style_dist；Phase 4 批次 3 风格分布核查）：
		// per-primitive 风格（unlit/pbr）+ 规格名分布。（lambda 独立计分）
		auto logStyleDiag = [&] {
			if (!diagnostics().styleDist)
				return;
			std::map<std::string, uint32_t> styleCount;
			for (size_t i = 0; i < um.assetIds.size(); ++i)
				++styleCount[model.primitives[i].unlit ? "unlit" : "pbr"];
			if (auto logger = RLLogger::getInstance()) {
				std::string t;
				for (const auto& [style, cnt] : styleCount)
					t += fmt::format("{}={} ", style, cnt);
				logger->info("DIAG style dist ({} x{}): {} primitives → {} styles: {}",
					um.file, um.instances, um.assetIds.size(), styleCount.size(), t);
			}
		};
		// DIAG（configs/diagnostics.lua tex_dist；Phase 4 批次 2 纹理分布核查）：
		// per-primitive 纹理 slot 分布（验证新旧管线用同一批纹理）。（lambda 独立计分）
		auto logTexDiag = [&] {
			if (!diagnostics().texDist)
				return;
			std::map<uint32_t, uint32_t> texSlotCount;
			for (size_t i = 0; i < um.assetIds.size(); ++i)
				++texSlotCount[assetTable.getTexture(texIds.base[i]).heapSlot];
			if (auto logger = RLLogger::getInstance()) {
				std::string t;
				for (const auto& [slot, cnt] : texSlotCount)
					t += fmt::format("slot{}={} ", slot, cnt);
				logger->info("DIAG tex dist ({} x{}): {} primitives → {} distinct tex slots: {}",
					um.file, um.instances, um.assetIds.size(), texSlotCount.size(), t);
			}
		};
		for (size_t i = 0; i < um.assetIds.size(); ++i)
			addPrimitiveEntry(model.primitives[i], i);
		logStyleDiag();
		logTexDiag();
	}
}
/** 克隆管线条目（门 = diagnostics.picking；契约见接口注释）。 */
void addDiagnosticCloneEntries(ShaderRegistry& pipelines) {
	if (!diagnostics().picking)
		return;
	pipelines.addCloneEntries(ClonePurpose::picking, "generated_shaders/picking.frag.spv");
	pipelines.addCloneEntries(ClonePurpose::highlight, "generated_shaders/highlight.frag.spv");
}
}  // namespace RGL
