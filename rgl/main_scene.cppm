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
import scene_config;
import scene_context;
import shadow_config;  // ContactShadowMode（接触阴影档位与图事实的合取，债-178）
import taa_jitter;  // fsrJitterPhaseCount（抖动相位数，纯函数层；批 14.5 第四批）
import shader_registry;
import rtgi_realtime;  // 实时链 compute pass 档第三刀：RtgiRealtime（rtgi_trace 的节点体）
import ddgi_passes;    // DDGI M1-B：DdgiTrace / DdgiBlendIrradiance / DdgiBlendDistance 三条节点体
import ddgi_volume;    // DdgiVolumeDesc + ddgiCheckEnabled（蕴含关系判点）+ 尺寸/铺法常量
import ddgi_relocate;  // DDGI M3：runDdgiRelocation（启动期一次性，不在图内）
import compute_registry;  // 同上：ComputeRegistry（节点体的登记处）
import offgraph_sync;     // OffGraphSync（DDGI M3：启动期 relocation 那条边的发射账，本函数造、Renderer 用）
import rtgi_bake;         // 同上：RtgiBake::traceSlots（TLAS / 颜色表 / 天空表的槽位来源）
import gpu_cull;
import vk_indirect_commands;
import vk_renderer;
import vk_swapchain;
import render_graph;
import builtin_geometry;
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

}  // namespace

/** C2/C2b：模型/cube/灯 entity 注册 + 实例矩阵槽容量契约。 */
void registerSceneEntities(entt::registry& registry, const UploadedAssets& assets,
						   const SceneConfig& scene, Resources& resources, AssetTable& table,
						   ShaderRegistry& pipelines) {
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
	for (const auto& ent : scene.entities) {
		const std::optional<std::string> synthKey = modelDedupKeyOf(ent);
		if (ent.type != "model" && !synthKey)
			continue;
		auto& um = assets.models[assets.modelOf.at(synthKey ? *synthKey : ent.file)];
		// unitScale = 该模型 sidecar 的资产单位修正（债-161 批 B；无 sidecar = 1.0f = 逐位不变，
		// 恒等由 applyUnitScale 的早退保证，见 scene_config::rootTransformOf 头注释）
		registerScene(registry, *um.model, std::span<const uint32_t>(um.assetIds),
			std::span<const uint32_t>(um.textureIds.base), resources, table,
			rootTransformOf(ent, um.unitScale()));
	}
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

	// 内建 cube entity 注册（架构债务 1 方案 B：cube = 内建几何资产，与模型同路）：
	// 注册 entity（画不画 = 实体有无）+ 管线条目（按资产 slot 烘焙，cube 无纹理/无 scene
	// data）+ 下标写回（启动期一次，幂等）。cube 着色 = 每顶点色，MaterialRef 指向默认
	// 材质（baseColor 不被 cube 管线消费，见 registerBuiltinCube 注释）
	for (const auto& ent : scene.entities) {
		if (ent.type != "cube")
			continue;
		const uint32_t cubeMat = table.addMaterial(
			MaterialAsset{glm::vec4{1.0f}, kInvalidTextureId, false});
		registerBuiltinCube(registry, *assets.cubeAsset, cubeMat, rootTransformOf(ent));
		const uint32_t cubeEntry = pipelines.addCubeEntry(*assets.cubeAsset);
		pipelines.bindPipelineToAsset("cube", *assets.cubeAsset);
		if (auto logger = RLLogger::getInstance())
			logger->info("cube entity: 资产 {} / 材质 {} / 管线下标 {}",
				*assets.cubeAsset, cubeMat, table.get(*assets.cubeAsset).pipelineIndex);
		(void)cubeEntry;
	}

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
 * 图装饰判据已经保证图里有 gbuffer_normal（`applyRtaoChannel` 判据 ②），而那张附件只在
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
 * 判据取**图事实**（`rtaoTlasSlot` 有值 ⟺ `applyRtaoChannel` 落图）而不是配置意图：选了 rtao 档
 * 而装饰没落图时若照样建 rtao 条目 = 建了一条没有 pass 执行的条目，而真正的 AO pass 查不到
 * 条目 = Renderer 构造期 throw 点名 state（今天装饰器返回 false 会先拒启动，两者**暂时**等价；
 * 吃图形态 = 把"暂时等价"变成"结构上不可能不等价"）。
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
 * @param taaDecorated 批 12.6：TAA 已装饰落图（启动期 decorateTaaPass 结果）。true =
 *        追加 taa_out/taa_hist RT + taa 条目，且 tonemap 色槽烘 taa_out；false = 逐位不变
 * @param velocityDecorated 批 14.4：速度场已装饰落图。true = 追加 velocity RT + velocity
  * @param fsrEnabled      批 14.5：FSR upscaler 门（装配层已把
  *                        「velocity 真的进了图」并进本参数，见 main_impl）
 *        条目（**不改任何既有 binding**，与 taa 换 tonemap 色槽不同——速度场暂无下游）；
 *        false = 逐位不变
 * @param ssrDecorated    批 15.1 前半：SSR pass 已装饰落图（批 15.3B 起 = trace + apply
 *                        两个 pass）。true = 追加 ssr_trace / ssr_applied RT + 两条目，且
 *                        taa / ao_apply / tonemap 的色输入槽按优先级链
 *                        ao_applied > taa_out > ssr_applied > scene_hdr 跟着换（图上输入名
 *                        的改写由 decorateSsrPass 做，这里换的是**烘进管线条目的堆槽**——
 *                        两条通道漏一条 = 「图说采 A、描述符指向 B」= 采到从未转换布局的
 *                        图，VVL 报布局不符，教训原文见函数体内「色输入优先级」注释）
 * @param gbSlots         ssr 条目要烘的 G-buffer 5 槽（ensureDeferredGBufferSlots 产物；
 *                        ssrDecorated 为真时调用方必须给值——装饰器跳过条件保证彼时图里
 *                        必有 G-buffer 附件）
 * @param rtaoTlasSlot    `ao.mode = "rtao"` **且图事实 rtaoDecorated** 时有值 = 烘焙持有的那枚
 *                        TLAS 堆槽（`RtgiBake::traceSlots()->tlas`，来源唯一化见
 *                        `assembleBackEnd` 里的 `rtaoTlasSlotOrThrow`）。有值 ⟹ 建 **rtao 通道**
 *                        的条目（`addRtaoEntry`，条目名 = state = "rtao"，多绑 gbuffer_normal =
 *                        `gbSlots[1]` + TLAS = 本参数）；nullopt ⟹ 建 SSAO 条目，**逐位不变**。
 *                        🔴 判据取**图事实**而不是配置意图（同 `taaDecorated` 那条纪律）：图上那条
 *                        AO pass 的 state 没被改成 "rtao" 时本处若照样建 rtao 条目 = 建了一条
 *                        没有 pass 执行的条目，而真正的 pass 查不到条目 = 构造期 throw。
 */
void assembleHdrAoChain(Swapchain& swapchain, Resources& resources,
	SamplerLibrary& samplers, RenderTargetCache& rtCache, ShaderRegistry& pipelines,
	bool taaDecorated, bool velocityDecorated, bool fsrUsable = false,
	bool aoApplyDecorated = false, bool ssrDecorated = false,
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
	// 批 12.6 TAA（门默认关 = taaDecorated false = 本段整体跳过 = 槽/条目零变化）：
	// ① 两幅 TAA RT 在 addTaaEntry 之前领槽（同 scene_hdr 契约：槽号烘进 binding，
	//    resize 只重写描述符）；② **tonemap 的色输入槽换成 taa_out**——描述符绑定
	//    是启动期烘死的（binding → 固定 heap 槽），图上的输入名改写只管 barrier，
	//    真正把"tonemap 读哪张图"换掉的是这里换烘焙槽号（两条通道必须同时换，
	//    漏一条 = 读旧图或布局链错）。
	std::optional<std::array<uint32_t, 2>> taaSlots;
	if (taaDecorated) {
		taaSlots = orThrow(ensureTaaSlots(rtCache, swapchain), "TAA RT 创建失败");
	}
	// 批 15.1 前半：ssr 在图里时领 ssr_applied 槽（同 scene_hdr 契约：槽号一经烘进管线
	// binding 即终身有效，resize 只重写描述符内容）。门关 = 不领槽 = 堆槽布局零差异。
	// 批 15.3B：trace RT（半分辨率）同段领槽——两槽都在两个 addSsr*Entry 之前。
	std::optional<uint32_t> ssrSlot, ssrTraceSlot;
	if (ssrDecorated) {
		ssrTraceSlot = orThrow(ensureSsrTraceSlot(rtCache, swapchain), "ssr_trace RT 创建失败");
		ssrSlot = orThrow(ensureSsrAppliedSlot(rtCache, swapchain), "ssr_applied RT 创建失败");
	}
	// 批 14.5 第二批：色输入优先级 **FSR > TAA > scene_hdr**。FSR 在图里时它读
	// taa_out/scene_hdr、写自己那张私有图，这里把它的输出采样槽**烘进 tonemap 条目**——
	// 零拷贝（不新建图附件、不动图词表），先例 = EvssmShadow 的 momentsSampleSlot。
	// ⚠ 判据由调用方算好传进来（`fsrUsable`），本函数**不再自行判断**：槽号一旦烘进管线条目
	//   就必须有人写描述符，两处判据漂移 = 读到未初始化描述符（`Renderer::initFsr` 是另一处）。
	// 批 14.5 第三批：ao_apply 在图里时**图**已把 tonemap 的色输入换成 ao_applied
	//（decorateAoApplyPass 干的），所以烘进条目的堆槽必须跟着换——否则「图说采 A、描述符
	// 指向 B」= 采到没转布局的图（VVL 报布局不符）。
	// 批 15.1 前半：优先级 **ao_applied > taa_out > ssr_applied > scene_hdr**——ssr_applied
	//   档插在 scene_hdr 之上：SSR 与 taa / ao_apply 是**串联**（SSR 先合成、它们后处理），
	//   装饰器插入序保证 tonemap 在链尾看到的永远是链头产物。FSR 开时整条被 FSR 的
	//   **零拷贝输出槽**顶掉（批 14.5 第二批那条路），两者写同一个 binding、互斥。
	// 写法 = 顺序覆盖（低优先级先赋、高优先级后覆盖），与嵌套三目逐位等价；用三目会把
	// 本函数认知复杂度推过 15 的检查红线（每层嵌套 +2）。
	uint32_t graphColorSlot = hdrSlot;
	if (ssrSlot)
		graphColorSlot = *ssrSlot;
	if (taaSlots)
		graphColorSlot = (*taaSlots)[0];
	if (aoApplyDecorated) // ao_applied 槽只在真要建条目时领（门关 = 堆槽零变化）
		graphColorSlot = orThrow(ensureAoAppliedSlot(rtCache, swapchain), "ao_applied RT 创建失败");
	const uint32_t colorSlot = fsrUsable
		? orThrow(resources.ensureFsrSampleSlot(), "FSR 输出采样槽领取失败") : graphColorSlot;
	[[maybe_unused]] auto tonemapIdx = pipelines.addTonemapEntry(colorSlot, aoSlot,
		samplers.ensureShared());
	// 批 15.1 前半：SSR 专用 pass 的条目。批 15.3B 拆成 **trace + apply 两条目**（图上
	// 也是两个 pass）。色输入**恒为 scene_hdr**——decorateSsrPass 插在 velocity/taa/
	// ao_apply 之前，两 pass 读的本帧成片永远是 light 的产物（跳过条件保证它们不可能读到
	// 下游）。G-buffer normal/position/metalrough = 烘 5/6/7（镜像 light.frag 通道号）；
	// 深度复用 ao 那一份采样槽（不另领，先例同 velocity）。
	if (ssrDecorated) {
		// trace：G-buffer 通道号镜像 light.frag：[0]=albedo（binding 9，fresnel F0）/[1]=normal/
		// [2]=position/[3]=metalrough；emissive（[4]）SSR 不消费。sampler = 共享 LINEAR，
		// 只服务命中点那一次 Sample（逐像素自身量全 Load）。env 减法源（11/12）在条目内烘。
		[[maybe_unused]] auto ssrTraceIdx = pipelines.addSsrTraceEntry(hdrSlot, (*gbSlots)[1],
			(*gbSlots)[2], (*gbSlots)[3], depthSlot, (*gbSlots)[0], samplers.ensureShared());
		// apply：读 scene_hdr（直通基准 Load）+ ssr_trace（模糊 taps Sample）+ metalrough
		// （半径自变量）。env **不再需要**——减法留在 trace（裁决 → ssr_trace.frag 文件头）。
		[[maybe_unused]] auto ssrIdx = pipelines.addSsrApplyEntry(
			hdrSlot, *ssrTraceSlot, (*gbSlots)[3], samplers.ensureShared());
	}
	// 批 14.5 第三批：AO 施加专用 pass 的条目。色输入 = SSR 在图时 ssr_applied、否则
	// scene_hdr——本 pass 的跳过条件保证「taa 在图里就不插」，所以它读的是装饰器插入序
	// 上自己上游的那张成片（SSR 先插 ⟹ 上游 = ssr_applied），不可能需要读 taa_out。
	if (aoApplyDecorated) {
		// ⚠ 同下面 taa 那条：本行的 `ssrSlot ? *ssrSlot : hdrSlot` 也零测试覆盖（缺口 → phase15_plan §3.2）。
		[[maybe_unused]] auto aoApplyIdx = pipelines.addAoApplyEntry(
			ssrSlot ? *ssrSlot : hdrSlot, aoSlot, samplers.ensureShared());
	}
	if (taaDecorated) {
		// 色输入同 ao_apply 那条理由：SSR 在图时 taa 的上游 = ssr_applied（图上输入名已由
		// decorateSsrPass 改写，烘进条目的堆槽必须同步）。
		// ⚠ **本行当前零测试覆盖**：把它退回 `hdrSlot`（= 图说读 ssr_applied、描述符指
		//   scene_hdr）时单测 275 例全绿、`--ssr --aa taa --syncval` errors=0、出图正常
		//   ——两张图同在 eShaderReadOnlyOptimal，VVL 无从分辨（缺口论证 → phase15_plan §3.2）。
		//   改它之后要手测：`aa=taa` 档 SSR 开/关差分**必须不同**。
		[[maybe_unused]] auto taaIdx = pipelines.addTaaEntry(
			ssrSlot ? *ssrSlot : hdrSlot, (*taaSlots)[1], depthSlot, samplers.ensureShared(),
			samplers.ensurePointSampler(), aoSlot);
	}
	// 批 14.4 速度场（门默认关 = velocityDecorated false = 本段整体跳过 = 槽/条目零变化）：
	// 领 velocity RT 槽 + 建条目两件事，**不动任何既有 binding**——速度场目前没有消费者
	// （14.5 接 FSR 时才多一个下游），所以不像 taa 那样换 tonemap 的色槽。深度采样槽
	// **复用 ao 那一份**（上面已 ensureDepthSampleSlot），不另领：sampler/描述符堆槽
	// 自己算偏移是本项目的事故先例（vkresources.cppm:350）。
	if (velocityDecorated) {
		orThrow(ensureVelocitySlot(rtCache, swapchain), "velocity RT 创建失败");
		[[maybe_unused]] auto velIdx = pipelines.addVelocityEntry(depthSlot);
	}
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
	bool fsrEnabled, bool velocityDecorated, bool taaDecorated) {
	const bool inputsReady = graphFsrInputs(graph.attachments).complete();
	const bool usable = fsrEnabled && velocityDecorated && device.shader16Supported() && inputsReady;
	if (fsrEnabled && !usable) {
		if (auto* lg = RLLogger::getInstance())
			lg->warn("aa=\"fsr\" 开门但接不起来（velocityDecorated={} shader16={} 输入齐备={})"
				" ⟹ 不接 FSR，tonemap 色输入保持 {}",
				velocityDecorated, device.shader16Supported(), inputsReady,
				taaDecorated ? "taa_out" : "scene_hdr");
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
 * 实时链的**全部节点体**（trace / temporal / à-trous×3 / upsample）：构造并登记进 compute 注册表。
 * 五类节点体共用同一扇门（调用方给的 `rtgiBake != nullptr` = 图事实 `rtgiTraceDecorated`），
 * 少注册任何一条 = `Renderer` 构造期 throw 点名缺的 state。
 *
 * ## 为什么抽成函数
 *
 * `assembleBackEnd` 的认知复杂度已压线（`resolveFsrTemporal` 头注释记的"内联加两行即超 15
 * 被 source_checks 点名"就是这条线的实录），而本段有**三条各自独立**的失败判据 + 两条槽号来源
 * ——每多一个节点体只多一行注册（名单 = 图里的 pass 名，注册表按名查）。
 *
 * ## 三条失败判据（全部硬失败，无静默回落）
 *
 *  1. `rtgiBake == nullptr` 而图里有 `rtgi_trace` pass —— 装配错（调用方漏传），不是配置错。
 *     判它没意义？不：这条把「图与装配的判据分家」从"Renderer 构造期 throw 一条不点 rtgi 的名"
 *     变成"这里 throw 并点名"。判据 = 图事实（编译产物里有没有这条 pass），不是配置意图。
 *  2. `bake->traceSlots()` 无值 —— `rtgi.realtime=true` 而 `rtgi.enabled=false`，或烘焙跑了但
 *     失败。这是**蕴含关系**的判点（`rtgiRealtime` 声明处写了"门开但 enabled=false = 启动期硬
 *     失败"），回落 = 图看起来正常而 GI 来源不明。
 *  3. G-buffer normal 槽不在场（`gbSlots` 无值）—— 装饰器的 G-buffer 契约表判据已经保证图里有
 *     那些附件，而 `gbSlots` 是 `deferredMode || ssrDecorated` 才领的；rtgi_trace 的锚点是
 *     deferred 光照 pass ⟹ deferredMode 必真 ⟹ 本判据今天不可达。留着它是**防御性断言**
 *     （同 `resolveFsrTemporal` 那条），因为"今天不可达"依赖的是另一个函数的分支条件。
 *
 * ## 两条槽号来源（都不在本函数申请）
 *
 *  - depth 采样槽 = `Resources::ensureDepthSampleSlot()`，**与 ao / velocity / taa / ssr /
 *    temporal 复用同一枚**（自己算偏移是 `vkresources.cppm` 记过的事故先例；本函数再调一次是
 *    幂等取号，`assembleHdrAoChain` 已经调过）。
 *  - gbuffer_normal 采样槽 = `gbSlots[1]`（下标 = `kGBufferAttachments` 的 normal 条目，
 *    与 `addSsrTraceEntry` 那边同一个来源）。
 *
 * @throw std::runtime_error 上面三条之一，或两个节点体构造自身抛（RT ensure / makeMappedCompute）
 */
void assembleRtgiTrace(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, const std::optional<std::array<uint32_t, 5>>& gbSlots,
	RGL::RtgiBake* rtgiBake, bool rtgiHistoryFix, bool rtgiSkyNee) {
	// 门关：调用方传 nullptr。这里**不查图**——判"该不该装"的权力在调用方（它同时拿着
	// graphResult 与配置），本函数只负责"要装则必须装成"。判据 1 因此写成"给了指针才往下走"
	// 而不是"图里有 pass 却没指针"：后者要在这里重扫一遍编译图，而那份扫描的唯一主人是
	// 装饰器与 `graphHasPassState`（在本处再写一份 = 第三个判定点）。
	if (rtgiBake == nullptr)
		return;
	const auto slots = rtgiBake->traceSlots();
	if (!slots)
		throw std::runtime_error(
			"rtgi.realtime=true 但 RtgiBake 没给出 trace 槽（TLAS / 颜色表 / 天空表）——"
			"三种来源之一：rtgi.enabled=false（实时 trace 蕴含它，烘焙没跑）；RtgiBake::run 返回 "
			"Error（烘焙失败，看启动日志 rtgi 那几行）；buildSceneTlas 没跑（TLAS 地址为 0）。"
			"实时 trace 不另建第二份 TLAS/颜色表（那是第二个真相源），所以烘焙不在场就没法接");
	if (!gbSlots)
		throw std::runtime_error(
			"rtgi.realtime=true 但 G-buffer 槽表不在场（gbSlots 无值）——rtgi_trace 采 "
			"gbuffer_normal，而它只在 deferred 装配里领槽。装饰器的 G-buffer 契约表判据与这条"
			"对不上 = 装配接线被改过，查 gBufferSlotsAndLightEntry 的 deferredMode 分支");
	const auto depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"rtgi.realtime: 深度采样槽分配失败");
	// 🔴 六条 compute pass、五类节点体、**同一个门**（调用方给的 `rtgiBake != nullptr` = 图事实
	// rtgiTraceDecorated）。少注册一条 = `Renderer` 构造期 throw 点名缺的那条 state（那条核对
	// 是 compute pass 档第一刀立的），所以这里不存在"接了一半"的静默形态。
	// 顺序不敏感（注册表按 state 名查），但按图里的先后写，读起来不用回头查图。
	computeRegistry.add(std::make_unique<RtgiRealtime>(device, resources, rtCache, sceneData,
		*rtgiBake, depthSlot, (*gbSlots)[1], swapchain.getRenderExtent(), /*enabled=*/true),
		std::string{kRtgiTracePassName});
	// ── 天空亮格显式采样（门 `rtgi.sky_nee`）：一条 pass 一个条目，插在 trace 与 temporal 之间 ──
	// 🔴 注册条件 = **图事实**（装饰器按同一个 bool 插了这条 pass），不是配置意图。少注册 =
	// `Renderer` 构造期 throw 点名缺的 state（同下面那条核对）；多注册（门关时注册了）不会红，
	// 但那条节点体的 shader object 就白建了——所以本行吃的必须是 `rtgiSkyNee`，与装饰器同源。
	// 它也借烘焙的 TLAS ⟹ 同一条「必须先于 RtgiBake 析构」红线（保证方式逐字同 trace）。
	if (rtgiSkyNee)
		computeRegistry.add(std::make_unique<RtgiSkyNee>(device, resources, rtCache, sceneData,
			*rtgiBake, depthSlot, (*gbSlots)[1], swapchain.getRenderExtent(), /*enabled=*/true),
			std::string{kRtgiSkyNeePassName});
	// temporal 不碰烘焙的 TLAS / 颜色表 / 天空表（那是 trace 的活），只要 depth + scene data
	// 的两枚子范围槽 + RT 缓存的图 ⟹ 构造参数比 trace 少两枚，也少一条"必须先于 RtgiBake
	// 析构"的红线（它不引用烘焙）。
	// 🔴 末尾那个 `rtgiSkyNee` 与上面装饰器插的输入边**同一个变量**：它决定 temporal 的 g_signal
	// 绑 `rtgi_signal` 还是 `rtgi_signal_nee`，两处不同源 = 描述符指一张图而 barrier 按另一张转。
	computeRegistry.add(std::make_unique<RtgiTemporal>(device, resources, rtCache, sceneData,
		depthSlot, swapchain.getRenderExtent(), /*enabled=*/true, rtgiSkyNee),
		std::string{kRtgiTemporalPassName});
	// ── 探针先验（§6 刀 6 后半）：读 temporal 的 accum/accum2 + 探针场，写 fixed/fixed2。
	// 不引用 RtgiBake（探针场槽走 `Resources::ensureRtgiGridSlots`，与成片 GI 同一批）。
	computeRegistry.add(std::make_unique<RtgiHistoryFix>(device, resources, rtCache, sceneData,
		depthSlot, (*gbSlots)[1], swapchain.getRenderExtent(), /*enabled=*/true, rtgiHistoryFix),
		std::string{kRtgiHistoryFixPassName});
	// ── 去噪：à-trous 多轮（同一个类多个实例，round = 表的行号）──
	// 🔴 轮数与每轮的 state 名/接线全部来自 `render_graph.cppm` 的 `kRtgiAtrousStages`——本处
	// **不再抄第二份名字数组或 3 这个数**（加一轮只改表 + 词表；漏词表 = 编译期 static_assert 红）。
	// 注册序不敏感（注册表按 state 名查），按表序写。少注册任何一条 = `Renderer` 构造期 throw
	// 点名缺的那条 state（同上面两条的核对，不存在"接了一半"）。
	for (uint32_t round = 0u; round < kRtgiAtrousStages.size(); ++round)
		computeRegistry.add(std::make_unique<RtgiAtrous>(device, resources, rtCache,
			depthSlot, (*gbSlots)[1], swapchain.getRenderExtent(), round, /*enabled=*/true),
			std::string{kRtgiAtrousStages[round].passName});
	// ── 全分辨率联合双边上采样（§6 刀 7）：一条 pass，消费者 binding 52 指它写的
	// `rtgi_diffuse_full`。少注册 = `Renderer` 构造期 throw 点名缺的 state（同上一条核对）。
	computeRegistry.add(std::make_unique<RtgiUpsample>(device, resources, rtCache,
		depthSlot, (*gbSlots)[1], swapchain.getRenderExtent(), /*enabled=*/true),
		std::string{kRtgiUpsamplePassName});
}

/**
 * DDGI（M1-B）三条 compute pass 的**节点体**：构造并登记进 compute 注册表；登记之前先跑一次
 * 启动期 probe relocation（M3，图外，见 `ddgi_relocate.cppm`）。
 *
 * ## 为什么与 `assembleRtgiTrace` 是两个函数（而不是往那个函数里加三段）
 *
 * 那个函数的三条失败判据全部关于**屏幕空间**链（G-buffer 槽、depth 采样槽、烘焙 trace 槽），
 * 本函数一条都不读——DDGI 三条 pass 一条 G-buffer 输入都没有（探针摆在哪由 `rtgi.grid` 决定）。
 * 合在一起会让「装配 rtgi 时为什么要求 gbSlots」这类注释要同时解释两条链，而它们唯一的共同点
 * 是都借烘焙那三枚槽。拆的判据 = 哪条链，与 `ddgi_passes.cppm` 头注释那条同源。
 *
 * ## 三条失败判据（全部硬失败，无静默回落）
 *
 *  1. `rtgiBake == nullptr` 而 `ddgiDecorated` 为真 —— 这条**可达**（M1-B 接线实测后改准）：
 *     调用方按 `rtgi.enabled` 给指针，而 `ddgiDecorated` 只要求图里有那三条 pass，
 *     两者之间没有蕴含 ⟹ `rtgi.enabled=false` + `gi_source="ddgi"` 走到这里就是 nullptr。
 *     它不由本判据单独报错，而是由下面第 2 条（`ddgiCheckEnabled` 的 `rtgi.enabled` 那一条）
 *     报出**点名配置键**的消息 —— 这才是"拒启动且说清缺什么"的形态。
 *     ⚠ 本函数**不许**改回吃实时链那个指针：那个的门是 `rtgi.realtime`，
 *     读错门 = `rtgi.realtime=false` 时把"烘焙在场"误报成"rtgi.enabled=false"（实测踩过）。
 *  2. `ddgiCheckEnabled` 拒绝 —— `gi_source = "ddgi"` 而 `rtgi.enabled=false`，或烘焙没跑成。
 *     这是任务书点名的**蕴含关系判点**（M1-A 那条「本刀不存在」的账在这里收）：回落 = 图看起来
 *     正常而 GI 来源不明。实机验收 = `just smoke --set gi_source='"ddgi"' --set rtgi.enabled=false`
 *     非零退出且日志点名。
 *  3. 消费者三枚槽不在场（`ddgiSlots.allocated()` 为假）—— `wireDdgiConsume` 没跑或跑在本函数
 *     之后。图集 storage 槽取不到 = 规格漂了（`checkSpec` 那条红线的成因）。
 *  4. `RenderOrigin` / `RtgiGridTuning` 有一枚不在 registry ctx 里 —— 启动期 relocation 的
 *     `centerRt` 要吃这一对原点，缺省按 0 算的失败形态与债-187 同形（静默偏一整枚原点），
 *     所以当场拒。
 *
 * @throw std::runtime_error 上面四条之一，或三个节点体构造自身抛（RT ensure / makeMappedCompute），
 *        或启动期 relocation 提交失败（`runDdgiRelocation`）
 */
void assembleDdgiPasses(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	RGL::RtgiBake* rtgiBake, const DdgiConsumerSlots& ddgiSlots,
	const DdgiVolumeDesc& volume, entt::registry& registry, OffGraphSync& sync,
	bool ddgiDecorated) {
	// 门关：调用方传 ddgiDecorated = false。这里**不查图**——判「该不该装」的权力在调用方
	// （它同时拿着 graphResult 与配置），本函数只负责「要装则必须装成」。逐字同上那个函数。
	if (!ddgiDecorated)
		return;
	if (const auto check = ddgiCheckEnabled(/*giSourceIsDdgi=*/true, rtgiBake != nullptr,
			rtgiBake != nullptr && rtgiBake->traceSlots().has_value()); !check.enabled)
		throw std::runtime_error(std::string{"rtgi.gi_source = \"ddgi\" 装配被拒："} + check.refusal);
	if (!ddgiSlots.allocated())
		throw std::runtime_error(
			"ddgi 消费者三枚堆槽不在场（binding 53/54/55）——wireDdgiConsume 必须早于管线条目烘焙，"
			"而本函数用的必须是它与本函数共用的那一份；对不上 = 装配接线被改过");

	// 五张图的槽：三张可写图（ray_data / irradiance / distance）走与执行器逐帧装配**同一个**
	// ensure（规格唯一落点 = render_graph:rtslot，两处各写一份 = checkSpec 项数对账报漂移）；
	// 两张历史走 sampled 档（写者是帧末 commit blit，不是 compute）。
	const vk::Extent2D rayExtent{static_cast<uint32_t>(ddgiRayDataTexels(volume).x),
		static_cast<uint32_t>(ddgiRayDataTexels(volume).y)};
	const vk::Extent2D irrExtent{static_cast<uint32_t>(volume.irradianceAtlas.x),
		static_cast<uint32_t>(volume.irradianceAtlas.y)};
	const vk::Extent2D distExtent{static_cast<uint32_t>(volume.distanceAtlas.x),
		static_cast<uint32_t>(volume.distanceAtlas.y)};
	const uint32_t probeSlot = ddgiSlots.probeData;
	const uint32_t raySampled = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiRayDataName,
		kDdgiRayDataName, rayExtent, kDdgiRayDataFormat, /*enabled=*/true),
		"ddgi_ray_data RT 创建失败").sampled;
	const uint32_t rayStorage = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiRayDataName,
		kDdgiRayDataName, rayExtent, kDdgiRayDataFormat, /*enabled=*/true),
		"ddgi_ray_data RT 创建失败").storage;
	const uint32_t irrStorage = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiIrradianceName,
		kDdgiIrradianceFallbackName, irrExtent, kDdgiIrradianceFormat, /*enabled=*/true),
		"ddgi_irradiance RT 创建失败").storage;
	const uint32_t distStorage = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiDistanceName,
		kDdgiDistanceFallbackName, distExtent, kDdgiDistanceFormat, /*enabled=*/true),
		"ddgi_distance RT 创建失败").storage;
	const auto irrHist = orThrow(ensureDdgiHistorySlot(rtCache, kDdgiIrradianceHistName,
		irrExtent, kDdgiIrradianceFormat), "ddgi_irradiance_hist RT 创建失败");
	const auto distHist = orThrow(ensureDdgiHistorySlot(rtCache, kDdgiDistanceHistName,
		distExtent, kDdgiDistanceFormat), "ddgi_distance_hist RT 创建失败");

	// 🔴 **启动期 probe relocation**（M3）。跑在三条 pass 注册之前：它写的那张探针表是三条 pass
	// 与采样面的共同输入，而它自己是一次性同步提交（内部 submit + waitIdle，返回即已完成）。
	//
	// centerRt = 体积中心（渲染相对）+ (渲染原点 − RT 原点)，与每帧 scene data 的 `ddgiShift`
	// **逐字同源**（`render_list_scene_tail.cppm` 那条）。两枚原点用 `find` 取而**不是**缺省按 0：
	// 按 0 算 = 探针整体偏一整枚原点去追射线，症状与债-187 那次 `ddgiShift` 退化完全同形
	// （实测偏 0.15 单位 ≈ 4.5 m 才发现），所以这里当场拒启动，不留一个编译器与 VVL 都不出声的错。
	const auto slots = rtgiBake->traceSlots();
	const auto* renderOrigin = registry.ctx().find<RenderOrigin>();
	const auto* tuning = registry.ctx().find<RtgiGridTuning>();
	if (renderOrigin == nullptr || tuning == nullptr)
		throw std::runtime_error("ddgi: 启动期 relocation 缺原点——RenderOrigin / RtgiGridTuning"
			" 有一枚不在 registry ctx 里（前者由坐标重定基接线写、后者由 buildSceneTlas 写）。"
			"缺省按 0 算会让探针整体偏一整枚原点去追射线，症状与债-187 的 ddgiShift 退化同形，"
			"故拒启动而不是静默继续");
	const auto relocated = orThrow(runDdgiRelocation(device, resources, volume,
		volume.origin + (renderOrigin->position - tuning->rtOrigin), slots->tlas, probeSlot, sync),
		"ddgi: 启动期 probe relocation 失败");
	if (auto* logger = RLLogger::getInstance())
		// 这行是「relocation 到底动了没有」的唯一直接读数：moved 恒 0 = 偏移没生效或椭球上限
		// 把所有移动都拒了；inactive 异常大 = 原点接错（探针全在几何体外打空）。
		logger->info("ddgi: relocation 探针 {} / 偏移非零 {} / INACTIVE {}",
			relocated.probeCount, relocated.movedCount, relocated.inactiveCount);

	// 顺序不敏感（注册表按 state 名查），按图里的先后写，读起来不用回头查图。少注册任何一条 =
	// `Renderer` 构造期 throw 点名缺的那条 state（compute pass 档第一刀立的那条核对）。
	computeRegistry.add(std::make_unique<DdgiTrace>(device, resources, *rtgiBake, rtCache,
		sceneData, rayStorage, probeSlot, irrHist, distHist, volume, /*enabled=*/true),
		std::string{kDdgiTracePassName});
	computeRegistry.add(std::make_unique<DdgiBlendIrradiance>(device, resources, rtCache,
		sceneData, raySampled, probeSlot, irrStorage, irrHist, volume, /*enabled=*/true),
		std::string{kDdgiBlendIrradiancePassName});
	computeRegistry.add(std::make_unique<DdgiBlendDistance>(device, resources, rtCache,
		sceneData, raySampled, probeSlot, distStorage, distHist, volume, /*enabled=*/true),
		std::string{kDdgiBlendDistancePassName});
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
			if (mat.alphaModeBlend)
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
							  RGL::RtgiBake* rtgiBake, uint32_t rtgiAccumSlot,
							  bool rtgiHistoryFix, bool rtgiSkyNee,
							  std::optional<uint32_t> rtaoTlasSlot,
							  RGL::RtgiBake* ddgiBake,
							  const DdgiConsumerSlots& ddgiSlots,
							  const DdgiVolumeDesc& ddgiVolume, bool ddgiDecorated,
							  ContactShadowMode contactShadow,
							  std::optional<uint32_t> contactTlasSlot) {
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
	const ContactShadowMode contactMode =
		contactShadowDecorated ? contactShadow : ContactShadowMode::off;
	// 批 13.6：AO 施加点标志 = **实际图形态**（`decorateTaaPass` 结果），**不是**配置推导值
	// （`aaWantsTaa()`）。true ⟹ AO 已在 tonemap **之前**施加过，tonemap 跳过；false ⟹ 没有更早的
	// 施加点（S3-C 起装饰失败即拒启动，false 只剩「aa 不要 taa」一种来源），AO 留在 tonemap 施加。
	// 取错源 = AO 双施或零施。消费者 = scene data @723600.z → fillTaaData / tonemap.frag。
	// 批 14.5 第三批：来源从「只有 taa」变成**两个**——`taaDecorated`（AO 乘在 taa.frag 里，
	// 批 13.6）或 `aoApplyDecorated`（AO 乘在专用 ao_apply pass 里，与"谁做时域"解耦）。
	// 两者**互斥**：decorateAoApplyPass 的第一条跳过条件就是「taa 在图里」。
	// 🔴 2026-11-06：原来还有第三个来源 `|| SceneEnv::aoInLighting`，随那枚键一起删。今天 AO
	// **恒**在 light/transparent 施加（两条通道都是，只是施加点不同），tonemap 那一侧的判据
	// 直接吃 `readAoMode()`（scene.slang），不再需要本标志替它记「light 有没有乘过」。
	registry.ctx().get<SceneEnv>().aoAppliedPreTemporal = taaDecorated || aoApplyDecorated;
	// C3：GPU culling 候选表（本体见 `buildCullCandidates`——拆出去的判据是职责：那一段是
	// 「从 registry 抽数据」，本函数是「按依赖序装配对象」，两者失效形态不同轴）。
	const std::vector<CullEntry> cullEntries = buildCullCandidates(assets, registry);
	// 静态 shader DGC 路选路（spike，docs/archive/radv_static_dgc_spike.md）：IES 路缺席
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
	// （2026-10-18 图变体收敛刀②.2，docs/archive/图变体收敛_plan.md §6.2：deferred 的天穹对应物
	//  = env.intensity 总闸）。

	// Phase 7 D1：deferred 资源。装配序——env/models 已分配，此处才分配
	// G-buffer RT 堆槽（运行时段）+ 建 light 管线，再构造
	// Renderer（其构造期校验 drawLight pass 有 light 条目）。图无 deferred 光照 pass 时全跳过
	// （批 15.1 前半：领槽条件放宽到 ssr 也要槽，本体见 gBufferSlotsAndLightEntry）。
	// 债-178 接触阴影的可见度槽（light 条目 binding 17）：门关 = **1×1 白纹理**（纹理段首槽，
	// 契约在 `texture_pool`，`AssetTable::getTexture(0)` 按调用序契约 = 白纹理）⟹ shader 恒采到
	// 1.0 ⟹ `shadowFactor × 1.0` 是 IEEE 精确旁路。门开 = 换成那张 R8 附件的采样槽
	//（🔴 必须先于 `addLightEntry` / `addContactShadowEntry`：槽号一经烘进 binding 即终身有效）。
	// 判据是**合取后的档位**而不是图事实布尔：两档共用这张附件、共用这个槽（附件名恒
	// `contact_shadow`，与两条 AO 通道共用 `ao` 附件名同一条理由）。
	uint32_t contactShadowSlot = assets.getTexture(0).heapSlot;
	if (contactMode != ContactShadowMode::off)
		contactShadowSlot = orThrow(ensureContactShadowSlot(rtCache, swapchain),
			"contact_shadow RT 创建失败");
	const auto gbSlots = gBufferSlotsAndLightEntry(resources, samplers, rtCache, swapchain,
		pipelines, deferredMode, ssrDecorated, rtgiAccumSlot, ddgiSlots,
		contactMode, contactShadowSlot, contactTlasSlot);
	// 批 14.5 第二批：FSR 生效判据在装配层一次算完（判据本体见 computeFsrUsable）。
	const bool fsrUsable = computeFsrUsable(device, graphResult.graph, fsrEnabled,
		velocityDecorated, taaDecorated);
	// 能力观测批 2：FSR **申报侧**两枚进 SceneEnv（`/state` fsr 段的 gateOpen /
	// temporalConfig 唯一来源；生效侧由 Renderer 访问器现取，不记第二份）。
	registry.ctx().get<SceneEnv>().fsrGateOpen = fsrEnabled;
	registry.ctx().get<SceneEnv>().fsrTemporalConfig = fsrTemporal;
	// 批 14.5 第四批：抖动解耦（判据与"为什么在装配层算相位数"见 wireFsrJitter）
	wireFsrJitter(registry, swapchain, fsrUsable, fsrJitter);
	assembleHdrAoChain(swapchain, resources, samplers, rtCache, pipelines, taaDecorated,
		velocityDecorated, fsrUsable, aoApplyDecorated, ssrDecorated, gbSlots, rtaoTlasSlot);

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
	// 实时链 compute pass 档第三刀：门开（= 调用方给了非空 rtgiBake）就构造 `rtgi_trace` 的节点体
	// 并登记。抽成 helper 而不是内联：本函数的认知复杂度已压线（`resolveFsrTemporal` 的头注释
	// 记的就是"内联版加两行即超 15 被点名"），而这段有三条独立失败判据。
	// 🔴 门关 = rtgiBake 恒 nullptr = 整段不进 = computeRegistry **恒空表** = 出厂图无 compute pass
	// ⟹ 执行器构造期那条「图里有 compute pass 而表里无条目即 throw」的核对循环空转，
	// 四枚截图锚逐位不变。
	assembleRtgiTrace(*computeRegistryRaw, device, resources, rtCache, sceneData, swapchain,
		gbSlots, rtgiBake, rtgiHistoryFix, rtgiSkyNee);
	// DDGI（M1-B）三条 compute pass 的节点体。与上面那条同一条纪律：门关 = 整段不进 =
	// 注册表里三条 ddgi 条目缺席，而图里也没有那三条 pass（装饰器同吃图事实）⟹ 执行器构造期
	// 那条「图里有 compute pass 而表里无条目即 throw」的核对不会误红，出厂锚逐位不变。
	// 🔴 这里传的是 **`ddgiBake` 而不是 `rtgiBake`**：上面那个指针同时兼任实时链的门
	// （`assembleRtgiTrace` 把 nullptr 读成"门关早退"），它的门是 `rtgi.realtime`；而 DDGI 要的是
	// **烘焙那枚 TLAS**，蕴含它的是 `rtgi.enabled`。两者混用会让 `rtgi.realtime=false` +
	// `gi_source="ddgi"` 报成"rtgi.enabled=false"（实测：装配层拒启动，消息指错门）。
	// 拆成两个入参 = 让每个消费者读自己那条蕴含（调用点 `main_impl` 按 `rtgiEnabled` 给）。
	// DDGI M3：图外同步发射账的所有权在这里（不在 Renderer）。判据 = **发射点的时序**：
	// 启动期 relocation 那条申报的边必须在三条 pass 注册之前发出去，而 `Renderer` 要到下面
	// 聚合初始化才存在 ⟹ 值成员在那个时刻还没被构造。堆分配 + 裸指针捕获与上面
	// `computeRegistry` 同一条理由（聚合返回时局部对象析构会悬空，堆地址跨 move 稳定）。
	auto sync = std::make_unique<OffGraphSync>();
	auto* syncRaw = sync.get();
	assembleDdgiPasses(*computeRegistryRaw, device, resources, rtCache, sceneData, ddgiBake,
		ddgiSlots, ddgiVolume, registry, *syncRaw, ddgiDecorated);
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
			fsrUsable, temporal, std::move(graphResult.highlightPlan))};
}

}  // namespace RGL
