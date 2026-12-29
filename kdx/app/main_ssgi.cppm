module;

// 入口模块 main 的分区实现单元（module main:ssgi;）——**SSGI trace 节点体登记**
// （`gi` 单生产者槽的屏幕空间实现，docs/ssgi_gtao_plan.md 阶段 3 批 3B）。
//
// 缝 = 职责边界（与 main_ao / main_material_debug / main_vfx 同一条拆法）：本单元只回答
// 「`gi.ssgi` 落图后半分辨率 trace 的 `SsgiTraceBody` 怎么登记」（图事实判据 + 按名领槽），
// 失效形态是「图上有 ssgi_trace pass、注册表没有条目」与「槽不在场 = 描述符指错图」，与
// main:scene 的「按依赖序装配对象」不同轴。全屏 apply 条目与 `ssgi_raw` 双槽的装配留在
// main_scene.cppm（不引入 shader_registry，本新单元闭包 = 预算 60 上限；合进去会到 70）。
// 触发条件 = 批 3B 接线写进 main_scene.cppm 会把其推过 500 行红线（实测 483/500 加约 20
// 行），按项目硬规矩以职责缝拆出（不压行数）。
module main:ssgi;

import :contract_common;

import kdxstd;
import render_graph;        // kSsgiRawName / kHiZName / kSceneHdrName / kGBufferNormalName /
                            // ensureSsgiRawSlot / graphHasPassState
import pass_vocabulary;     // kSsgiTraceState
import compute_registry;    // ComputeRegistry（登记 SsgiTraceBody）
import scene_data;          // SceneDataService（sceneHeader / irradiance / ssr / rtgi 子区）
import vk_device;           // DeviceContext
import vk_resources;        // Resources（rtgiGrid / emissiveGrid 槽 + depth 采样槽）
import render_target_cache; // RenderTargetCache（heapSlot / storageSlot）
import ssgi_body;           // SsgiTraceBody

namespace Knodax {

/**
 * SSGI 半分辨率 trace 节点体的登记（docs/ssgi_gtao_plan.md 阶段 3 批 3B）。
 *
 * 判据 = **图事实**「终图里有 `ssgi_trace` compute pass」，不是配置意图。必须在
 * `registerHiZBody` **之后**调用：`g_hiZ` 绑共享 Hi-Z 金字塔的全 mip sampled 槽（HiZBuilder
 * 构造期 ensure）；`g_sceneHdr` 由 `assembleHdrAoChain` 的 `ensureSceneHdrSlot` 领；
 * `g_ssgiOut` 绑 `ssgi_raw` 的 storage 槽（`wireSsgiChain` 已 ensure）。门关 = 图里没有这条
 * pass = 不构造节点体 = 零分配零命令（逐位红线不变）。
 * @param registry          compute 条注册表（条目名 = kSsgiTraceState）
 * @param gridSamplerSlot   `rtgiGridSampler` 绑定 45 = 共享 LINEAR sampler 槽号
 *                          （调用方 `samplers.ensureShared()`；本单元不拉 sampler_library 闭包）
 * @param graph             终图编译产物（pass 是判据）
 */
void registerSsgiTraceBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t gridSamplerSlot,
	const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kSsgiTraceState))
		return;
	const uint32_t depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"SSGI 深度采样槽分配失败");
	const auto sceneHdrSlot = rtCache.heapSlot(std::string{kSceneHdrName});
	if (!sceneHdrSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 scene_hdr 采样槽不在场——assembleHdrAoChain 的 "
			"ensureSceneHdrSlot 必须先于 registerSsgiTraceBody");
	const auto hiZSlot = rtCache.heapSlot(std::string{kHiZName});
	if (!hiZSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 hi_z 全 mip sampled 槽不在场——registerHiZBody 必须先于 "
			"registerSsgiTraceBody（SSGI 的层次深度步进读 g_hiZ）");
	const auto normalSlot = rtCache.heapSlot(std::string{kGBufferNormalName});
	if (!normalSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 gbuffer_normal 采样槽不在场——SSGI 的 g_normal 在 "
			"gBufferSlotsAndLightEntry 之后");
	const auto ssgiRawStorageSlot = rtCache.storageSlot(std::string{kSsgiRawName});
	if (!ssgiRawStorageSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 ssgi_raw 没有 STORAGE_IMAGE 槽——wireSsgiChain 的 "
			"ensureSsgiRawSlot 必须先于本节点体");
	const auto gridSlots = resources.ensureRtgiGridSlots();
	if (!gridSlots)
		throw std::runtime_error(fmt::format(
			"SSGI trace: rtgiGrid0..8 槽领取失败（ensureRtgiGridSlots）：{}",
			gridSlots.error().describe()));
	const auto emissiveSlots = resources.ensureRtgiEmissiveGridSlots();
	if (!emissiveSlots)
		throw std::runtime_error(fmt::format(
			"SSGI trace: rtgiEmissiveGrid0..8 槽领取失败（ensureRtgiEmissiveGridSlots）：{}",
			emissiveSlots.error().describe()));
	registry.add(std::make_unique<SsgiTraceBody>(device, resources, sceneData, *sceneHdrSlot,
		depthSlot, *hiZSlot, *normalSlot, *ssgiRawStorageSlot, *gridSlots, *emissiveSlots,
		gridSamplerSlot), std::string{kSsgiTraceState});
}

}  // namespace Knodax
