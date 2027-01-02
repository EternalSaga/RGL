module;

// 入口模块 main 的分区实现单元（module main:ao;）——**GTAO 半分辨率 trace 的节点体登记**
// （`ao` 单生产者槽的屏幕空间实现，docs/ssgi_gtao_plan.md 阶段 2）。
//
// 缝 = 职责边界（与 main_material_debug / main_vfx 同一条拆法）：本单元回答「GTAO trace 的
// 图事实怎么变成 `GtaoTraceBody` 登记」，输入是终图（图里有 `gtao_trace` pass）与启动期已
// 领的 hi_z / gbuffer_normal / gtao_raw 堆槽，失效形态是「图上有 compute pass、注册表没有
// 条目」；`main:scene` 的 `assembleHdrAoChain` / `assembleBackEnd` 回答「按依赖序装配后处理
// 链与执行器」，失效形态是悬空引用与构造期 throw。把 GTAO trace 节点体登记拆走，
// `main:scene` 只留一行调用（与 `main:material_debug` 的 `registerMaterialDebugPass` 同形）。
// 触发条件 = 批 2B 接入 GTAO 后 `main_scene.cppm` 实测 506 > 500 代码行，按项目硬规矩找
// 职责缝拆出（不压行数）。
module main:ao;

import :contract_common;
import :contract_pass_registration;

import kdxstd;
import render_graph;        // kHiZName / kGBufferNormalName / kGtaoRawName / graphHasPassState
import pass_vocabulary;     // kGtaoTraceState
import compute_registry;    // ComputeRegistry（登记 GtaoTraceBody）
import scene_data;          // SceneDataService（sceneHeader / sceneSsr 子区）
import vk_device;           // DeviceContext
import vk_resources;        // Resources
import render_target_cache; // RenderTargetCache（heapSlot / storageSlot）
import gtao_body;           // GtaoTraceBody

namespace Knodax {

/**
 * RTAO 通道的 gbuffer_normal 堆槽（`addAoChannelEntry` 的 RTAO 分支）。
 *
 * nullopt（图里没有 RTAO pass）= 不建 rtao 条目。有值 = 建 `rtao` 条目要烘的那枚法向槽。
 * 🔴 法向槽取 `gbSlots[1]`（= `kGBufferAttachments` 的 normal 条目，与 addSsrTraceEntry /
 * RtgiRealtime 同一个来源），而 gbSlots 只在 `deferredMode || ssrDecorated` 才领——rtao 通道的
 * 图侧判据已经保证图里有 gbuffer_normal（`planRtao` 的 `missingRole`），而那张附件只在
 * deferred 图里存在 ⟹ deferredMode 必真 ⟹ 本处必有值。写成硬失败而不是三目兜底。
 * 纯搬移自 `main:scene`（该文件加 SSGI 接线后顶到 500 行红线；按 AO 单生产者的职责缝
 * 归位到本分区，本分区闭包不因它增加）。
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
 * GTAO 半分辨率 trace 节点体的登记（批 2B，docs/ssgi_gtao_plan.md 阶段 2）。
 *
 * 判据 = **图事实**「终图里有 `gtao_trace` compute pass」，不是配置意图。必须在
 * `registerHiZBody` **之后**调用：GTAO trace 的 `g_hiZ` 绑的是共享 Hi-Z 金字塔的全 mip
 * sampled 槽，而该 RT 由 `HiZBuilder` 构造期 ensure（`rtCache.heapSlot(kHiZName)`）。
 * `g_aoOut` 绑 `gtao_raw` 的 storage 槽（`assembleHdrAoChain` 已 ensure sampled/storage 双槽）。
 * 门关 = 图里没有这条 pass = 不构造节点体 = 零分配零命令（逐位红线不变）。
 * @param registry      compute 条注册表（条目名 = kGtaoTraceState）
 * @param graph         终图编译产物（pass 是判据）
 */
void registerGtaoTraceBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kGtaoTraceState))
		return;
	const uint32_t depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"GTAO 深度采样槽分配失败");
	const auto hiZSlot = rtCache.heapSlot(std::string{kHiZName});
	if (!hiZSlot)
		throw std::runtime_error(
			"GTAO trace 落图但 hi_z 全 mip sampled 槽不在场——registerHiZBody 必须先于 "
			"registerGtaoTraceBody（GTAO 的层次深度步进读 g_hiZ）");
	const auto normalSlot = rtCache.heapSlot(std::string{kGBufferNormalName});
	if (!normalSlot)
		throw std::runtime_error(
			"GTAO trace 落图但 gbuffer_normal 采样槽不在场——GTAO 的 g_normal 在 "
			"gBufferSlotsAndLightEntry 之后");
	const auto gtaoRawStorageSlot = rtCache.storageSlot(std::string{kGtaoRawName});
	if (!gtaoRawStorageSlot)
		throw std::runtime_error(
			"GTAO trace 落图但 gtao_raw 没有 STORAGE_IMAGE 槽——ensureGtaoRawSlot 必须先于本节点体");
	registry.add(std::make_unique<GtaoTraceBody>(device, resources, sceneData, depthSlot,
		*hiZSlot, *normalSlot, *gtaoRawStorageSlot), std::string{kGtaoTraceState});
}

/**
 * ao.gtao 的 GTAO trace 节点体静态登记包装（阶段 3b；声明见 contract_pass_registration；
 * 表项在 main:subsystems，排在 hi_z 之后）。
 * @param ctx 装配期窄服务上下文
 */
void registerGtaoTraceFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerGtaoTraceBody(ctx.compute, ctx.device, ctx.resources, ctx.rtCache, ctx.sceneData,
		ctx.graph);
}

}  // namespace Knodax
