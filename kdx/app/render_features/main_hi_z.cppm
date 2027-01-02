module;

// 入口模块 main 的分区实现单元（module main:hi_z;）——**共享 Hi-Z 深度金字塔的装配层接线**
// （`docs/ssgi_gtao_plan.md` 阶段 1 批 1D + `docs/raster_di_plan.md` 阶段 3 批 3B）。
//
// 缝 = 职责边界（与 main_ao / main_ssgi / main_di 同一条拆法）：本单元只回答「共享 `hi_z`
// 金字塔在装配层的两处接入」——
//   ① `ensureLightHiZSlot`：light 条目 binding 85 要先于 addLightEntry 拿到全 mip sampled 槽
//      （阶段 3 批 3B Top-2 点光屏幕空间近场接触阴影）；
//   ② `registerHiZBody`：终图有 `hi_z` compute pass 时登记 bodyOwned 节点体。
// 两者吃同一个共享规格工厂（`hiZAttachmentDesc` → `compiledAttachmentFromDesc` → `rtSpecFor`），
// 失效形态是「槽号与节点体 ensure 不同规格 = 描述符指错 mip」；与 main:scene 的「按依赖序
// 装配对象」不同轴。触发点 = 阶段 3 批 3B 接线后 main_scene.cppm 实测 508/500 代码行，
// 按职责拆出而非压行数（先例 = main_di / main_ssgi / main_ao）。
module main:hi_z;

import :contract_common;
import :contract_pass_registration;

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import render_target_cache;
import compute_registry;
import offgraph_sync;
import render_graph;      // kHiZName / kHiZFormat / hiZAttachmentDesc / compiledAttachmentFromDesc
import pass_vocabulary;   // kHiZState（compute 档 state / 节点体条目名）
import graph_rt_spec;     // rtSpecFor（图附件 → RT 缓存规格唯一转换点）
import hi_z_body;      // HiZBody（bodyOwned 节点体）

namespace Knodax {

/**
 * 阶段 3 批 3B：light 条目 binding 85 的共享 `hi_z` 采样槽。
 *
 * 图事实 `hiZDecorated` 为真 = 先按图附件共享工厂（`hiZAttachmentDesc` →
 * `compiledAttachmentFromDesc` → `rtSpecFor` 唯一转换点）把金字塔 RT ensure 出来并取全 mip
 * sampled 槽（槽号必须先于 addLightEntry 烘进 mapping）；随后 `registerHiZBody` 同名同规格
 * ensure 命中缓存同槽。未装饰 = nullopt ⟹ 调用方绑 1×1 fallback（shader 早退不读）。
 * 抽函数控 `assembleBackEnd` 函数体代码行红线（判据同 `registerHiZBody` 等接线 helper）。
 * @param rtCache        RT 缓存（共享 hi_z 金字塔持有者）
 * @param renderExtent   当前渲染网格（金字塔首建 extent）
 * @param hiZDecorated   图事实：终图里有 `hi_z` compute pass
 * @return 全 mip sampled 槽号；未装饰 = nullopt
 */
std::optional<uint32_t> ensureLightHiZSlot(RenderTargetCache& rtCache, vk::Extent2D renderExtent,
	bool hiZDecorated) {
	if (!hiZDecorated)
		return {};
	const RgCompiledAttachment compiled = compiledAttachmentFromDesc(hiZAttachmentDesc());
	const RtAttachmentSpec spec = rtSpecFor(compiled);
	const vk::Format format = resolveRgFormat(std::string{kHiZFormat}, vk::Format::eUndefined);
	orThrow(rtCache.ensure(std::string{kHiZName}, renderExtent, format, spec),
		"hi_z 金字塔 RT 创建失败（light binding 85 提前领槽）");
	const auto slot = rtCache.heapSlot(std::string{kHiZName});
	if (!slot)
		throw std::runtime_error("hi_z 落图但共享 Hi-Z 全 mip sampled 槽不在场");
	return slot;
}

/**
 * 共享 Hi-Z 深度金字塔节点体的登记（批 1D）。
 *
 * 判据 = **图事实**「终图里有 `hi_z` compute pass」（与 Renderer 帧末同步门同一个表达式），
 * 不是配置意图：门关 = 不构造节点体 ⟹ 不构造 HiZBuilder ⟹ 零分配零命令（逐位红线不变）。
 * 金字塔 RT 规格 = 共享工厂 `hiZAttachmentDesc` → `compiledAttachmentFromDesc` → `rtSpecFor`
 * （与执行器逐帧 `ensureOffscreenAttachments` 同一份转换，规格逐字段一致）。
 * @param registry      compute 条注册表（条目名 = kHiZState）
 * @param graph         终图编译产物（pass 是判据）
 * @param renderExtent  当前渲染网格（金字塔首建 extent；跟随主深度）
 */
void registerHiZBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, OffGraphSync& sync, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kHiZState))
		return;
	const uint32_t depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"Hi-Z 深度采样槽分配失败");
	const RgAttachmentDesc desc = hiZAttachmentDesc();
	const RgCompiledAttachment compiled = compiledAttachmentFromDesc(desc);
	const RtAttachmentSpec spec = rtSpecFor(compiled);
	registry.add(std::make_unique<HiZBody>(device, resources, rtCache, sync, depthSlot, spec,
		renderExtent), std::string{kHiZState});
}

/**
 * shared Hi-Z 节点体静态登记包装（阶段 3b；声明见 contract_pass_registration；表项在
 * main:subsystems，必须排在 di.raster / ao.gtao / gi.ssgi 之前——三者按名领 hi_z 全 mip 槽）。
 * @param ctx 装配期窄服务上下文
 */
void registerHiZFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerHiZBody(ctx.compute, ctx.device, ctx.resources, ctx.rtCache, ctx.sync, ctx.graph,
		ctx.renderExtent);
}

}  // namespace Knodax
