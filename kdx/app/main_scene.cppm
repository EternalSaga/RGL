module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:scene;）——**渲染后端装配**：
// 按图形态装后处理链条目（assembleHdrAoChain）、候选表 + GpuCull + DGC + Renderer
// （assembleBackEnd）。实体注册（C2/C2b）已拆到 main:scene_entities。接口瘦身惯例不变：
// main.cppm 只有声明 + 轻量 struct，函数体在本叶子单元；main() 在姊妹分区 main:impl
// （main_impl.cppm），经主接口声明可见本单元定义（同模块，无需互 import）。
//
// 【2026-10-26 拆分区】本文件原顶在「单文件代码行 ≤ 500」上限（实测 500/500），**资产上传与
// 管线条目烘焙**那一族（uploadModelAssets / uploadEnvironment / validateBlendSupport /
// bakePipelineEntries / addDiagnosticCloneEntries / loadMeshletForModel /
// gBufferSlotsAndLightEntry + 两个幂等发号 helper）已搬进姊妹分区 main:assets
// （main_assets.cppm），拆法与判据写在那份文件头。启动流里两族的先后顺序由 main() 的调用点
// 承载，未改。
module main:scene;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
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
import graphics_registry;  // 下一批收口第 2 刀：GraphicsRegistry（graphics 节点体的登记处）
import izb_service;        // 同上：IZB 数据层生命周期（节点体与 Renderer 共享）
import izb_pass_bodies;    // 同上：IZB 的 create（compute）/ mask（graphics）两个节点体
import point_evssm_shadow;  // 下一批收口第 3 刀：点光 EVSSM 数据层（两个节点体共享）
import point_evssm_bodies;  // 同上：point EVSSM 的 face（graphics）/ 矩链（compute）节点体
import meshlet_cull_body;  // S4b-3b：图首 meshlet_cull 的 bodyOwned 节点体
import evssm_moments_body;  // 下一批收口第 1 刀：方向光 EVSSM 矩链的 bodyOwned 节点体
import water_pass;         // 水面 v0：屏幕空间 compute 节点体（门 water.enabled）
import bloom_pass;         // HDR bloom：四段 compute 节点体（门 bloom.enabled）
import transmission_pass;  // P2b：透射背景色副本 compute 节点体（图事实 transmissionDecorated）
import :vfx;               // VFX 装配（运行时 + 池 + 节点体 + 帧槽；门 vfx.enabled 的图事实形态）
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
import kdxlogger;

namespace Knodax {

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
	if (auto* lg = KDXLogger::getInstance())
		lg->info("fsr_jitter: 抖动已接入投影并申报给 FSR（相位 {} = 渲染 {} / 上屏 {}）",
			env.fsrJitterPeriod, swapchain.getRenderExtent().width,
			swapchain.getExtent().width);
}

/**
 * 降噪尾与运动自适应窗的**活值载体**：唯一实例在这里创建、emplace 进 ctx，再把同一个
 * shared_ptr 交给两条尾的节点体（热载回调只拿得到 registry，所以载体必须住 ctx）。
 *
 * 抽成 helper 的判据 = 生命周期阶段：这两枚是「每次后端装配一份、随场景存亡、运行期可被
 * 热载改写」的状态，与 assembleBackEnd 的装配顺序不同轴（改它不碰任何 pass/槽的接线）。
 * 默认值来源不因此多一处：本 helper 只转发调用点给的配置值，并派生运动档上限。
 * ⚠ 门关（`rtgi.realtime=false`）时两枚载体照样在场：à-trous 不在实时链的门内，
 *   帧循环也无条件写运动窗；门关判据是「载体在不在 ctx / 节点体在不在注册表」，不是本 helper。
 * @param registry 场景注册表（ctx = 载体的唯一存放处）
 * @param rtgiDenoise 降噪调参（配置活值的初值）
 * @param rtgiRestirHistory 静止档历史窗长（运动档 = min(它, kRestirWindowMotion)）
 * @return {denoiseLive, restirWindowLive}（交给节点体的同一批 shared_ptr）
 */
std::pair<std::shared_ptr<RtgiDenoiseLive>, std::shared_ptr<RestirHistoryLive>>
makeLiveTuningCarriers(entt::registry& registry, RtgiDenoiseTuning rtgiDenoise,
	uint32_t rtgiRestirHistory) {
	auto denoiseLive = std::make_shared<RtgiDenoiseLive>(RtgiDenoiseLive{.value = rtgiDenoise});
	registry.ctx().emplace<std::shared_ptr<RtgiDenoiseLive>>(denoiseLive);
	RestirWindowTuning restirWindowTuning;
	restirWindowTuning.staticWindow = rtgiRestirHistory;
	restirWindowTuning.motionWindow = rtgiRestirHistory < kRestirWindowMotion
		? rtgiRestirHistory : kRestirWindowMotion;
	auto restirWindowLive = std::make_shared<RestirHistoryLive>(
		RestirHistoryLive{.tuning = restirWindowTuning});
	registry.ctx().emplace<std::shared_ptr<RestirHistoryLive>>(restirWindowLive);
	return {std::move(denoiseLive), std::move(restirWindowLive)};
}

/**
 * D 批（债-35 ②）速度历史 buffer 的按需分配：门 `velocity.object_motion`（默认 false =
 * 出厂逐位不变）开才领槽/分配（393344B + 两枚描述符），门关 = 零分配零槽零命令。
 * 判据源 = 装配前 `wireStartupContexts` 已 emplace 的 `SceneAnimation`（与 animationSystem
 * 同一枚位）。抽成一行调用 = assembleBackEnd 的函数体长度红线（判据与说明不挪）。
 * @param registry  场景注册表
 * @param resources 资源层
 * @return 门位（Renderer 构造参数同值）
 */
bool ensureVelocityHistory(entt::registry& registry, Resources& resources) {
	const bool velocityObjectMotion = registry.ctx().get<SceneAnimation>().velocityObjectMotion;
	if (velocityObjectMotion)
		orThrow(resources.ensureVelocityHistorySlots(), "velocity 历史 buffer 槽分配失败");
	return velocityObjectMotion;
}

}  // namespace

/**
 * rtao 通道的 gbuffer_normal 堆槽（`assembleHdrAoChain` 的 RTAO 分支，抽函数降认知复杂度；
 * 抽的判据 = 这段是**一条蕴含关系的对账**，与「领 HDR/AO/阴影槽」那条主干不同轴）。
 *
 * nullopt（图里没有 AO pass）= 不建 rtao 条目。有值 = 建 `rtao` 条目要烘的那枚法向槽。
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
			"RTAO 落图但 G-buffer 槽表不在场（gbSlots 无值）——RTAO 采 gbuffer_normal，"
			"而它只在 deferred 装配里领槽。装饰器的 gbuffer_normal 判据与这条对不上 = 装配接线"
			"被改过，查 gBufferSlotsAndLightEntry 的 deferredMode 分支");
	return (*gbSlots)[1];
}

/**
 * AO 通道条目装配：「砍旧退化链」之后 AO 只有 RTAO 一条通道（旧 SSAO 条目已删）。
 *
 * 抽函数的判据 = 「建哪条管线条目」与「图上那条 AO pass 的 state 叫什么」必须**同门**，
 * 而这件事与 `assembleHdrAoChain` 的主干（领 HDR / AO / 深度 / 阴影槽 + 色输入优先级链）不同轴。
 * 顺手把 `assembleHdrAoChain` 的认知复杂度压回红线内（分支只有一处，早返回）。
 *
 * 判据取**图事实**（`rtaoTlasSlot` 有值 ⟺ `ao.rtao` plan 落图）而不是配置意图：装饰没落图时
 * 若照样建 rtao 条目 = 建了一条没有 pass 执行的条目，而真正的 AO pass 查不到条目 = Renderer
 * 构造期 throw 点名 state（`ao.rtao` plan 的结构化拒绝会先拒启动；吃图形态 = 把"暂时等价"
 * 变成"结构上不可能不等价"）。自定义图里根本没有 AO pass 时 `rtaoTlasSlot` 为空 ⟹ 不建条目。
 */
void addAoChannelEntry(ShaderRegistry& pipelines, uint32_t depthSlot, uint32_t samplerSlot,
	std::optional<uint32_t> rtaoTlasSlot,
	const std::optional<std::array<uint32_t, 5>>& gbSlots) {
	const auto normalSlot = rtaoNormalSlotOrThrow(rtaoTlasSlot, gbSlots);
	if (!normalSlot)
		return;  // 图里没有 AO pass（自定义图）⟹ 没有条目要建
	[[maybe_unused]] auto rtaoIdx = pipelines.addRtaoEntry(depthSlot, *normalSlot,
		*rtaoTlasSlot, samplerSlot);
}

/** `assembleHdrAoChain` 的产物：两个后处理链尾节点体要烘的槽（各只在对应门开时有值）。 */
struct HdrChainSlots {
	uint32_t waterInput = 0;               ///< 水面 pass 的色输入（water 覆盖前的链头）
	std::optional<BloomPassInputs> bloom;  ///< bloom 落图时四段节点体的输入
};

/**
 * bloom 链的槽与条目（G1）：ensure 四张 RT → 烘 `tonemap_bloom` 变体条目 → 把链头推到
 * bloom_out。抽函数降 `assembleHdrAoChain` 的认知复杂度（判据同 `addAoChannelEntry`：
 * 这一段是「一条链尾接进来」，与主干「领基础 HDR/AO/阴影槽」不同轴）。
 * @param graphColorSlot 进 = bloom 的色输入（water 之后的链头）；出 = bloom_out 的 sampled 槽
 * @param renderExtent   全分辨率渲染网格（1/4 档在 ensureBloomSlots 内按 kBloomScale 算）
 * @param bloomDecorated 图事实：bloom 是否落图（false = 不 ensure、不改链、返回 nullopt）
 * @return bloom 四段节点体的输入；门关 = nullopt
 */
std::optional<BloomPassInputs> wireBloomChain(RenderTargetCache& rtCache,
	ShaderRegistry& pipelines, SamplerLibrary& samplers, uint32_t& graphColorSlot,
	uint32_t aoSlot, vk::Extent2D renderExtent, bool bloomDecorated) {
	if (!bloomDecorated)
		return std::nullopt;
	BloomSlots slots = orThrow(ensureBloomSlots(rtCache, renderExtent), "bloom RT 创建失败");
	[[maybe_unused]] auto tonemapBloomIdx = pipelines.addTonemapEntry(slots.out.sampled, aoSlot,
		samplers.ensureShared(), "tonemap_bloom");
	BloomPassInputs inputs{.colorSlot = graphColorSlot, .slots = std::move(slots)};
	graphColorSlot = inputs.slots.out.sampled;
	return inputs;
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
 * @param waterDecorated   水面 v0 已落图：领 water_out 双槽、建 `tonemap_water` 变体
 * @param bloomDecorated   HDR bloom 已落图（G1）：领四张 bloom RT 双槽、建 `tonemap_bloom`
 *                        变体，并把链头再推到 bloom_out
 * @param gbSlots         SSR 条目要烘的 G-buffer 5 槽（ensureDeferredGBufferSlots 产物；
 *                        nullopt = 自定义图无 G-buffer，SSR 条目不建）
 * @param rtaoTlasSlot    图事实 rtaoDecorated 时有值 = 烘焙持有的那枚 TLAS 堆槽
 *                        （`RtgiBake::traceSlots()->tlas`，来源唯一化见 `assembleBackEnd` 里的
 *                        `rtaoTlasSlotOrThrow`）。有值 ⟹ 建 **rtao 条目**（`addRtaoEntry`，
 *                        条目名 = state = "rtao"，多绑 gbuffer_normal = `gbSlots[1]` + TLAS =
 *                        本参数）；nullopt（图里没有 AO pass）⟹ 不建 AO 条目。
 *                        🔴 判据取**图事实**而不是配置意图（同 `taaDecorated` 那条纪律）：图上那条
 *                        AO pass 的 state 没被改成 "rtao" 时本处若照样建 rtao 条目 = 建了一条
 *                        没有 pass 执行的条目，而真正的 pass 查不到条目 = 构造期 throw。
 * @return 水面 pass 的色输入采样槽（P1-E1）= tonemap 在 water 之前那一档的色链终点
 *         （scene_hdr / ssr_applied / taa_out / ao_applied），以及 bloom 落图时四段 bloom
 *         节点体的槽集合（色输入 = water 之后的链头 + 四张 RT 双槽）。调用方只在对应
 *         `*Decorated` 时把它们交给 WaterPass / BloomPass（binding 0 必须与图上那条 pass
 *         的输入名同源）。
 */
HdrChainSlots assembleHdrAoChain(Swapchain& swapchain, Resources& resources,
	SamplerLibrary& samplers, RenderTargetCache& rtCache, ShaderRegistry& pipelines,
	bool taaDecorated, [[maybe_unused]] bool velocityDecorated, bool fsrUsable = false,
	bool aoApplyDecorated = false, bool ssrDecorated = false, bool waterDecorated = false,
	bool bloomDecorated = false, bool vfxDecorated = false,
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
	// VFX（P1）：粒子画进 vfx_out；接线（ensure RT + 烘 tonemap_vfx 条目）在 main:vfx 的
	// `wireVfxChain`（职责边界同 wireBloomChain）。链序 = water 之后、bloom 之前。
	wireVfxChain(rtCache, pipelines, samplers, graphColorSlot, aoSlot,
		swapchain.getRenderExtent(), vfxDecorated);
	// HDR bloom（G1）：读 water 之后的链头（= tonemap 当前色输入），四张 RT 在 wireBloomChain
	// 里一次 ensure（`tonemap_bloom` 条目要先把 bloom_out 的 sampled 槽烘进去）；bloom_out
	// 随后覆盖成新的链头。
	const std::optional<BloomPassInputs> bloomInputs = wireBloomChain(rtCache, pipelines,
		samplers, graphColorSlot, aoSlot, swapchain.getRenderExtent(), bloomDecorated);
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
	// `tonemap_bloom` 条目已在 wireBloomChain 内烘好（它也要先 ensure bloom_out 的 sampled 槽）。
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
		// （半径 / 材质启发式）+ normal/position（n·v 朝向门）；env **不再需要**——减法留在
		// trace（裁决 → ssr_trace.frag 文件头）。
		[[maybe_unused]] auto ssrIdx = pipelines.addSsrApplyEntry(hdrSlot, *ssrTraceSlot,
			(*gbSlots)[3], (*gbSlots)[1], (*gbSlots)[2], samplers.ensureShared());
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
	return HdrChainSlots{.waterInput = waterInputSlot, .bloom = std::move(bloomInputs)};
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
		if (auto* lg = KDXLogger::getInstance())
			lg->warn("aa=\"fsr\" 开门但接不起来（velocityDecorated={} shader16={} 输入齐备={})"
				" ⟹ 不接 FSR，tonemap 色输入保持图内色链终点（后处理链尾在场时 = 它的输出，"
				"water_out / bloom_out）",
				velocityDecorated, device.shader16Supported(), inputsReady);
	}
	return usable;
}

/**
 * FSR 的装配侧接线（判据 + 申报 + 抖动）：算 `fsrUsable`、把申报侧两枚写进 SceneEnv、
 * 按需开抖动。抽函数的判据 = 这一段是「FSR 这一路」的完整装配，与 `assembleBackEnd` 的
 * 主干「按依赖序造对象」不同轴（同 `wireFsrJitter` 的拆法）。
 * @return fsrUsable（后续 HDR 链 / tonemap 条目都吃它）
 */
bool wireFsrAssembly(DeviceContext& device, Swapchain& swapchain, entt::registry& registry,
	const CompiledRenderGraph& graph, bool fsrEnabled, bool fsrTemporal, bool fsrJitter,
	bool velocityDecorated) {
	const bool fsrUsable = computeFsrUsable(device, graph, fsrEnabled, velocityDecorated);
	// 能力观测批 2：FSR **申报侧**两枚进 SceneEnv（`/state` fsr 段的 gateOpen /
	// temporalConfig 唯一来源；生效侧由 Renderer 访问器现取，不记第二份）。
	registry.ctx().get<SceneEnv>().fsrGateOpen = fsrEnabled;
	registry.ctx().get<SceneEnv>().fsrTemporalConfig = fsrTemporal;
	// 批 14.5 第四批：抖动解耦（判据与"为什么在装配层算相位数"见 wireFsrJitter）
	wireFsrJitter(registry, swapchain, fsrUsable, fsrJitter);
	return fsrUsable;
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
		if (auto* lg = KDXLogger::getInstance())
			lg->info("fsr temporal: {}（配置键 fsr_temporal = {}，TAA 在图 = {}）",
				effective ? "开 = vendor 累积历史" : "关 = 纯空间 EASU+RCAS",
				fsrTemporal ? "true" : "false", taaDecorated ? "true" : "false");
	};
	if (!fsrUsable || !fsrTemporal || !taaDecorated) {
		logState(fsrTemporal);
		return fsrTemporal;
	}
	if (auto* lg = KDXLogger::getInstance())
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
			if (auto* logger = KDXLogger::getInstance())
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
			if (auto* logger = KDXLogger::getInstance())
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
	if (auto* logger = KDXLogger::getInstance()) {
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

/**
 * bloom 四段节点体的登记（G1）：每段一个 BloomPass 实例，state 名 = pass 名 = 注册表条目名。
 * 抽函数的判据 = 这是「一条后处理链的节点体」，与 `assembleBackEnd` 主干「装配设备对象」
 * 不同轴（同 `assembleDgcPaths` 的拆法）；顺带把它的函数体长度压回红线内。
 * @param bloomInputs assembleHdrAoChain 的产物（nullopt = bloom 没落图 = 整段跳过）
 * @param tuning      BloomTuning（节点体构造期持有）
 * @param renderExtent 全分辨率渲染网格
 */
void registerBloomChain(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	SceneDataService& sceneData, const std::optional<BloomPassInputs>& bloomInputs,
	const BloomTuning& tuning, vk::Extent2D renderExtent) {
	if (!bloomInputs)
		return;
	const auto add = [&](BloomStage stage, std::string_view state) {
		registry.add(std::make_unique<BloomPass>(device, resources, sceneData, stage, tuning,
			*bloomInputs, renderExtent, true), std::string{state});
	};
	add(BloomStage::prefilter, kBloomPrefilterState);
	add(BloomStage::blurH, kBloomBlurHState);
	add(BloomStage::blurV, kBloomBlurVState);
	add(BloomStage::apply, kBloomApplyState);
}

/**
 * 水面 v0 节点体的登记（装配层图事实 `graphResult.waterDecorated` 为真时调用）。
 * 抽函数的判据与 `registerBloomChain` 同：这是一条后处理链的节点体登记，与 `assembleBackEnd`
 * 主干「按依赖序装配设备对象」不同轴，并让主干函数体留在 100 行红线内（不压行数）。
 * @param registry       compute 条注册表（条目名 = kWaterState）
 * @param hdrSlots       assembleHdrAoChain 的产物（色输入 = water 覆盖前的链头槽）
 * @param taaDecorated   图事实：色输入是否 TAA 基空间（传入 WaterPass 做 c_t 对齐/静水历史）
 * @param renderExtent   全分辨率渲染网格
 */
void registerWaterPass(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	Environment& env, RenderTargetCache& rtCache, SceneDataService& sceneData,
	const HdrChainSlots& hdrSlots, bool taaDecorated, vk::Extent2D renderExtent) {
	registry.add(std::make_unique<WaterPass>(device, resources, env, rtCache, sceneData,
		hdrSlots.waterInput, taaDecorated, renderExtent, true), std::string{kWaterState});
}

/**
 * EVSSM 矩链节点体的登记（下一批渲染图收口第 1 刀）。
 *
 * 判据 = **图事实**「终图里有 `evssm_moments` compute pass」（与 Renderer 帧末同步门同一个
 * 表达式），不是配置意图：plan 只在 `shadow.evssm` 生效时插它，两者今天等价，但吃图形态把
 * 「暂时等价」变成结构上不可能不等价（同 `waterDecorated` 那条纪律）。
 * 门关 = 不构造节点体 ⟹ 不构造 EvssmShadow ⟹ 零分配零命令，逐位红线不变。
 * @param registry      compute 条注册表（条目名 = kEvssmMomentsState）
 * @param graph         终图编译产物（pass 是判据）
 */
void registerEvssmMoments(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, OffGraphSync& sync, const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kEvssmMomentsState))
		return;
	// 两枚槽都是启动期资源：阴影图槽由 C1 无条件 ensure（这里幂等重取），矩图采样槽由
	// Resources 预发号（binding 15 已烘同号）。取不到 = 装配错，当场抛。
	const uint32_t shadowSlot = orThrow(
		ensureShadowMapSlot(rtCache, kShadowMapSize), "EVSSM 阴影图槽领取失败");
	const uint32_t momentsSlot = orThrow(
		resources.ensureEvssmSampleSlot(), "EVSSM 矩图采样槽发号失败");
	registry.add(std::make_unique<EvssmMomentsBody>(device, resources, rtCache, sync,
		shadowAtlasColumns(kActiveShadowCascades), kEvssmExponent, shadowSlot, momentsSlot),
		std::string{kEvssmMomentsState});
}

/**
 * IZB 两个图内节点体的登记（下一批收口第 2 刀）。
 *
 * 判据 = **图事实**（终图里有 `izb_create` / `izb_mask` pass），与 Renderer 帧首门同一个
 * 表达式：plan 只在 `shadow.izb` 生效时插它们，但吃图形态把「暂时等价」变成结构上不可能
 * 不等价。门关 = 不登记节点体 ⟹ 不构造任何东西（IzbShadow 仍由帧首懒构造）。
 * @param computeRegistry  compute 条注册表（条目名 = kIzbCreateState）
 * @param graphicsRegistry graphics 条注册表（条目名 = kIzbMaskState）
 * @param izbService       IZB 数据层生命周期（两个节点体共享）
 * @param pipelines        管线表（mask 重放按 vertex slot 反查条目）
 * @param graph            终图编译产物（pass 是判据）
 */
void registerIzbPasses(ComputeRegistry& computeRegistry, GraphicsRegistry& graphicsRegistry,
	IzbService& izbService, ShaderRegistry& pipelines, const CompiledRenderGraph& graph) {
	if (graphHasPassState(graph.passes, RgPassKind::compute, kIzbCreateState))
		computeRegistry.add(std::make_unique<IzbCreateBody>(izbService),
			std::string{kIzbCreateState});
	if (graphHasPassState(graph.passes, RgPassKind::graphics, kIzbMaskState))
		graphicsRegistry.add(std::make_unique<IzbMaskBody>(izbService, pipelines),
			std::string{kIzbMaskState});
}

/**
 * 点光 EVSSM 两枚节点体的登记（下一批收口第 3 刀）。
 *
 * 判据 = **图事实**（终图里同时有 `point_evssm_face` graphics pass 与
 * `point_evssm_moments` compute pass），与帧末同步门同一个表达式。两个节点体共享同一个
 * `PointEvssmShadow`（shared_ptr：随最后一个节点体析构，注册表先于设备/资源/RT 缓存/同步账
 * 销毁）。门关/rt/rt_ssp 档 = 图里没有这两条 pass = 不构造 = 零分配零命令（逐位红线）。
 * @param computeRegistry  compute 条注册表（条目名 = kPointEvssmMomentsState）
 * @param graphicsRegistry graphics 条注册表（条目名 = kPointEvssmFaceState）
 * @param sceneData        scene data 服务（binding 74 的子范围槽）
 * @param pipelines        管线表（face 重放映射）
 * @param graph            终图编译产物（pass 是判据）
 */
void registerPointEvssmPasses(ComputeRegistry& computeRegistry,
	GraphicsRegistry& graphicsRegistry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, OffGraphSync& sync,
	ShaderRegistry& pipelines, const CompiledRenderGraph& graph) {
	const bool faceInGraph
		= graphHasPassState(graph.passes, RgPassKind::graphics, kPointEvssmFaceState);
	const bool momentsInGraph
		= graphHasPassState(graph.passes, RgPassKind::compute, kPointEvssmMomentsState);
	if (!faceInGraph && !momentsInGraph)
		return;
	// plan 原子落两枚节点：半截图 = 装配错（不猜缺的那一半，也不静默只建一个）。
	if (faceInGraph != momentsInGraph)
		throw std::runtime_error(
			"point EVSSM: 终图只有 face/moments 之一（plan 应当原子落两枚）——装配错");
	const uint32_t momentsSlot = orThrow(resources.ensurePointEvssmSampleSlot(),
		"点光 EVSSM 矩图槽发号失败");
	const PointShadowPolicy& policy = shadowConfig().pointShadowPolicy;
	// 两枚节点体共享同一数据层：深度图集 + 矩图 + shader objects 只建一次，
	// `expectCount` 也只申报一次（构造期，不是录制期）。
	auto shadow = std::make_shared<PointEvssmShadow>(device, resources, rtCache, sceneData,
		policy.evssmMaxLights, policy.evssmFaceResolution,
		static_cast<float>(policy.evssmExponent), momentsSlot, sync);
	graphicsRegistry.add(std::make_unique<PointEvssmFaceBody>(shadow, pipelines),
		std::string{kPointEvssmFaceState});
	computeRegistry.add(std::make_unique<PointEvssmMomentsBody>(std::move(shadow)),
		std::string{kPointEvssmMomentsState});
}

/**
 * 图内节点体的共享件（下一批收口第 2 刀）：graphics 注册表 + IZB 生命周期。
 * 堆分配 + 裸指针捕获与 computeRegistry 同一条理由（聚合返回时跨 move 地址稳定）；
 * 声明在 RenderBackEnd 里、先于 Renderer ⟹ 逆序析构时节点体与 Renderer 的引用不悬空。
 */
struct NodeBodies {
	std::unique_ptr<GraphicsRegistry> graphicsRegistry;
	std::unique_ptr<IzbService> izbService;
	GraphicsRegistry* graphicsRegistryRaw = nullptr;
	IzbService* izbServiceRaw = nullptr;
};

/**
 * 造图内节点体的共享件（构造零 GPU 资源：IzbShadow 仍由帧首懒构造）。
 * @param device 设备层 @param resources 资源层 @param renderExtent 渲染网格
 * @param sync 图外同步发射账（IZB 的 buffer 边由它发）
 * @return 两个堆对象 + 稳定裸指针
 */
NodeBodies makeNodeBodies(DeviceContext& device, Resources& resources,
	vk::Extent2D renderExtent, OffGraphSync& sync) {
	NodeBodies bodies;
	bodies.graphicsRegistry = std::make_unique<GraphicsRegistry>();
	bodies.graphicsRegistryRaw = bodies.graphicsRegistry.get();
	bodies.izbService = std::make_unique<IzbService>(device, resources, renderExtent, sync);
	bodies.izbServiceRaw = bodies.izbService.get();
	return bodies;
}

/**
 * shadow 族的图内节点体一次登记（EVSSM 矩链 + IZB create/mask）。
 *
 * 两族都是「图事实成立才构造」：判据在各自 register 函数里（pass 在终图里）。
 * 抽成一步 = 同一处装配时序与同一份注册表引用，避免调用点各传一长串同型参数。
 */
void registerShadowGraphBodies(ComputeRegistry& computeRegistry,
	GraphicsRegistry& graphicsRegistry, IzbService& izbService, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	OffGraphSync& sync, ShaderRegistry& pipelines, const CompiledRenderGraph& graph) {
	registerEvssmMoments(computeRegistry, device, resources, rtCache, sync, graph);
	registerIzbPasses(computeRegistry, graphicsRegistry, izbService, pipelines, graph);
	registerPointEvssmPasses(computeRegistry, graphicsRegistry, device, resources, rtCache,
		sceneData, sync, pipelines, graph);
}

/** C3 候选表 + GpuCull + deferred + HDR + DGC + Renderer（装配时序见接口注释）。 */
RenderBackEnd assembleBackEnd(DeviceContext& device, Swapchain& swapchain, Resources& resources,
	SceneDataService& sceneData, SamplerLibrary& samplers, Environment& env,
	RenderTargetCache& rtCache, AssetTable& assets,
							  ShaderRegistry& pipelines, CompiledGraphResult&& graphResult,
							  entt::registry& registry,
							  bool fsrEnabled, bool fsrTemporal, bool fsrJitter,
							  Knodax::RtgiBake* rtgiBake, Knodax::RtgiBake* diBake,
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
							  MeshletCullService* meshletCullService,
							  BloomTuning bloomTuning) {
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
	// 🔴 AO 只剩 RTAO 一条通道，恒在 light/transparent 施加（乘 GI 间接漫反射），所以
	// tonemap/taa/ao_apply 的整图后乘臂恒跳过。本标志仍记「时域之前有没有施加点」，
	// 吃它的地方不再需要替 light 记「有没有乘过」。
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
	// ReSTIR DI Stage 2：门开 = 领独立灯 buffer 的槽 + 分配（P2-I I1 起容量 = 场景灯数运行期给出）。
	// 门关 = **根本不调** ⟹ 零分配/零槽/零 descriptor 写（构造性保证）。shader 消费者 =
	// deferred `light` pass 的 binding 57（`rtgi.di_out`，点光源直出）；每帧写入在
	// Renderer::writeSceneStaging。
	if (diMode.di) {
		orThrow(resources.ensureDiLightSlot(resources.forwardLightCapacity()),
			"rtgi.di 灯 buffer 槽分配失败");
		// P3b-BUF：图只在计划里存 buffer 名字（`RgBufferBarrierPlan::buffer`），执行器到
		// 录制期才按名解析句柄 ⟹ 这里注册即可（后端装配期，早于任何 drawFrame）。句柄归
		// Resources；同名覆盖语义让运行期重建后重注册成为正常路径。门关 = 本行不进，
		// 也不会有任何计划引用这个名字。
		registerBufferHandle(kDiLightBufferResourceName, resources.diLightBufferHandle());
	}
	// D 批（债-35 ②）：上一帧历史 buffer，门 velocity.object_motion（默认 false = 出厂逐位不变）。
	// 门开才领槽/分配，门关 = 零分配零槽零命令（判据与说明 → ensureVelocityHistory）。
	const bool velocityObjectMotion = ensureVelocityHistory(registry, resources);
	// 批 14.5 第二批：FSR 生效判据在装配层一次算完（判据本体见 computeFsrUsable），
	// 申报侧两枚 + 抖动同一处接线（wireFsrAssembly）。
	const bool fsrUsable = wireFsrAssembly(device, swapchain, registry, graphResult.graph,
		fsrEnabled, fsrTemporal, fsrJitter, velocityDecorated);
	HdrChainSlots hdrSlots = assembleHdrAoChain(swapchain, resources, samplers, rtCache,
		pipelines, taaDecorated, velocityDecorated, fsrUsable, aoApplyDecorated, ssrDecorated,
		graphResult.waterDecorated, graphResult.bloomDecorated, graphResult.vfxDecorated,
		gbSlots, rtaoTlasSlot);

	// Phase 7b：DGC 命令生成（NVIDIA 路 / RADV 静态路 / CPU 读回重放）的选路与构造，
	// 含那条启动期选路日志。拆出去的判据 = 失效形态不同轴（选错路 vs 装配时序错），
	// 逐字见 `assembleDgcPaths` 的头注释。`dgcStaticEnabled` 与 `dgcStaticEntryCount`
	// 留在调用方算：前者要读候选表（本函数上面刚造完 cull），后者是**此刻**的管线表条目数
	// ——sky/light 等杂项条目在其后加入，那个 N 必须是加之前的快照（契约见 GpuCull 构造）。
	DgcPaths paths = assembleDgcPaths(device, pipelines, *cull, dgcStaticEnabled, dgcStaticEntryCount);
	std::unique_ptr<DgcCommands> dgc = std::move(paths.dgc);
	std::unique_ptr<DgcStaticCommands> dgcStatic = std::move(paths.dgcStatic);
	// Renderer 以 prvalue **直接初始化**进聚合并 move-init 的 RenderBackEnd 槽位——
	// 绝不 move Renderer：其成员 FrameCapturer::graph 是指向本对象 renderGraph 成员的
	// 引用，隐式 move 的成员拷贝保留旧绑定（= 本函数栈上旧对象），assembleBackEnd
	// 返回即悬空，G-buffer 直读路径 record()→slotOfName 解引用悬垂 vector → SIGSEGV
	// （2026-09-15 勘误）。raw 指针在 unique_ptr 移走前捕获（聚合元素按声明序求值：
	// cull/dgc/dgcStatic/sync/computeRegistry 先 move、Renderer 后构造，对象本体不换地址）。
	// struct 内析构逆序 renderer→computeRegistry→sync→dgcStatic→dgc→cull 不变，与拆分前 main 局部变量序一致。
	auto* cullRaw = cull.get();
	auto* dgcRaw = dgc.get();
	auto* dgcStaticRaw = dgcStatic.get();
	// compute pass 档第一刀：compute 条注册表（本刀恒空 = 出厂图无 compute pass，核对循环
	// 恒空转 ⟹ 逐位不变；构造序按成员声明纪律 = Renderer 之前、与 cull 同款堆分配 + 裸
	// 指针捕获，聚合元素按声明序求值：computeRegistry 先 move、Renderer 后构造）。
	// 图外同步发射账：所有权在本函数（不在 Renderer），堆分配 + 裸指针捕获与 computeRegistry
	// 同一条理由（跨 move 地址稳定）。它先于注册表构造：节点体（如 EVSSM 矩链）在构造期就要
	// 拿它申报应发次数。
	auto sync = std::make_unique<OffGraphSync>();
	auto* syncRaw = sync.get();
	auto computeRegistry = std::make_unique<ComputeRegistry>();
	auto* computeRegistryRaw = computeRegistry.get();
	// 图内节点体的共享件（下一批收口第 2 刀）：graphics 注册表 + IZB 生命周期。
	auto nodeBodies = makeNodeBodies(device, resources, swapchain.getRenderExtent(), *syncRaw);
	// VFX（P1/P2 实现层；门 = 终图里有 vfx_sim pass = runtime.vfx.enabled 的图事实形态）：
	// 门关 = assembleVfx 首行空装配 ⟹ 零 buffer/槽/条目/帧槽，默认场景逐位不变。
	VfxAssembly vfx = assembleVfx(device, resources, registry, *syncRaw,
		*computeRegistryRaw, *nodeBodies.graphicsRegistryRaw, graphResult.graph);
	// ── 降噪尾与运动自适应窗的**活值载体**：唯一实例在 makeLiveTuningCarriers 里创建并进
	// ctx（判据与默认值来源见该 helper）──
	auto [denoiseLive, restirWindowLive] = makeLiveTuningCarriers(registry, rtgiDenoise, rtgiRestirHistory);
	// 实时链 compute pass 档第三刀：门开（= 调用方给了非空 rtgiBake）就构造 `rtgi_trace` 的节点体
	// 并登记。抽成 helper 而不是内联：本函数的认知复杂度已压线（`resolveFsrTemporal` 的头注释
	// 记的就是"内联版加两行即超 15 被点名"），而这段有三条独立失败判据。
	// 🔴 门关 = rtgiBake 恒 nullptr = 整段不进 = computeRegistry **恒空表** = 出厂图无 compute pass
	// ⟹ 执行器构造期那条「图里有 compute pass 而表里无条目即 throw」的核对循环空转，
	// 四枚截图锚逐位不变。
	assembleRtgiTrace(*computeRegistryRaw, device, resources, rtCache, sceneData, swapchain,
		samplers.ensureShared(), gbSlots, rtgiBake, rtgiRestirCandidates,
		rtgiRestirSpatial, rtgiRestirSpatialSamples, rtgiRestirSpatialRadius,
		rtgiRestirHistory, rtgiDenoiseShape, rtgiDenoiseSplitTail,
		denoiseLive, restirWindowLive);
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
		swapchain, samplers, diBake, gbSlots, graphResult.rtgiDiDecorated, diMode.pairwise,
		diMode.raytraced);
	// 水面 v0（2026-12-09）：门 = WaterTuning.enabled（创建期）。门关 = 不注册 body、不领
	// water_out/water_hist RT、不建 shader object ⟹ 图里也没有 water pass（planWater 只在特性
	// 生效时落图）。门开时 body 构造期自己 ensure 双槽并烘 compute mapping；色输入槽 =
	// assembleHdrAoChain 返回的 hdrSlots.waterInput（图上 water pass 读的那张，同一图事实解析）。
	if (graphResult.waterDecorated)
		registerWaterPass(*computeRegistryRaw, device, resources, env, rtCache, sceneData,
			hdrSlots, taaDecorated, swapchain.getRenderExtent());
	// HDR bloom（G1）：四张 RT 已由 assembleHdrAoChain 一次 ensure，这里给四段登记节点体
	// （state 名 = pass 名 = 注册表条目名）。门关 = hdrSlots.bloom 为空 = 整段不进。
	registerBloomChain(*computeRegistryRaw, device, resources, sceneData, hdrSlots.bloom,
		bloomTuning, swapchain.getRenderExtent());
	// 标准透射（P2b）：图事实 transmissionDecorated = 图里有 transmission_copy pass。
	// 没透射的场景**完全不构造**（不插 pass、不领 RT、不建 shader object）⟹ 默认场景逐位不变。
	// 构造期取 transmission_color 的 storage 槽（sampled 槽已在 C1 前由 wirePreBakeConsumerSlots 领）。
	if (graphResult.transmissionDecorated)
		computeRegistryRaw->add(std::make_unique<TransmissionCopyPass>(device, resources, rtCache, swapchain.getRenderExtent(), true), std::string{kTransmissionCopyState});
	// A3d-1 材质标定 debug 视图：图事实 materialDebugDecorated = 图里有 material_debug pass。
	// 门关 = 不领 RT、不构造节点体（默认图逐位不变）；节点体装配住分区 main:material_debug。
	registerMaterialDebugPass(*computeRegistryRaw, device, resources, rtCache, sceneData, gbSlots, swapchain.getRenderExtent(), graphResult.materialDebugDecorated, materialDebugViewShaderCode(diagnostics().materialDebug));
	// 方向光 EVSSM 矩链（下一批收口第 1 刀）与 IZB（第 2 刀）：图事实判据，门关 = 不登记
	// 节点体 = 零分配零命令（逐位红线）。
	registerShadowGraphBodies(*computeRegistryRaw, *nodeBodies.graphicsRegistryRaw,
		*nodeBodies.izbServiceRaw, device, resources, rtCache, sceneData, *syncRaw, pipelines,
		graphResult.graph);
	// §P3a1/P3a2a：AS 资源名注册已上移到 main:impl 的 compileGraphOrThrow 之前（图编译先于本函数，
	// 而注册是它的拒绝面前提；注册表进程级、幂等）。本函数只消费已注册的名字。
	// 批 14.5 第七批：TAA 与 FSR 时域互斥（判据与理由见 `resolveFsrTemporal`）。
	const bool temporal = resolveFsrTemporal(fsrUsable, fsrTemporal, taaDecorated);
	return RenderBackEnd{std::move(cull), std::move(dgc), std::move(dgcStatic),
		std::move(sync), std::move(vfx.runtime), std::move(vfx.pool),
		std::move(computeRegistry),
		std::move(nodeBodies.graphicsRegistry), std::move(nodeBodies.izbService),
		Renderer(device, swapchain, resources, sceneData, env, rtCache, pipelines,
			*computeRegistryRaw, *nodeBodies.graphicsRegistryRaw,
			*nodeBodies.izbServiceRaw, *syncRaw,
			std::move(graphResult.graph), std::move(graphResult.desc), cullRaw, dgcRaw, dgcStaticRaw,
			// 批 14.5：FSR 生效判据 = 配置键 **且** velocity 真的进了图（FSR 的 motionVectors
			// 输入就是那张图；装饰失败时本键自动失效。取实际图形态的先例 = AO 施加点）。
			// B2-5：highlight 的装饰申报单（门开 = 登记成可撤回；门关 = 留作「从零插上它」的
			// 配方）。原值只在装饰前问得到，所以只能由编译期这条链带进来。
			fsrUsable, temporal, std::move(graphResult.highlightPlan),
			std::move(graphResult.offGraphWork), diMode.di, velocityObjectMotion)};
}

}  // namespace Knodax
