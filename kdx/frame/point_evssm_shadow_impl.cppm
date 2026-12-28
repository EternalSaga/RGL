module;
#include <vulkan/vulkan.h>  // VK_STRUCTURE_TYPE_* / VK_QUEUE_FAMILY_IGNORED（kdxvk 不含宏）
#include <fmt/format.h>    // 失败消息
module point_evssm_shadow:impl;

/**
 * point_evssm_shadow 的实现分区：共享工厂规格转换 / 启动期 ensure / 每帧命令流。
 *
 * 命令流顺序由图与节点体共同承担：图产 face 的 depth barrier/beginRendering 目标、
 * depth→SRO 与 moments General→SRO 的 barrier；两枚节点体各录自己那一半：
 *  - face（graphics）：唯一一个整幅 dynamic rendering 实例（depth clear）+ 逐 tile 动态态 + face draws；
 *  - 矩链（compute）：scene data copy→compute barrier + mip0 矩派生 + 逐级降采样
 *    （级间边 point_evssm_moments_chain，应发 mipLevels−1）。
 * 模块不再做一次性 layout 转移、不再手发深度布局链、不再发 compute→读者的全局 barrier。
 * 无选中灯时整段一条命令都不发（采样端回退 RT）。
 */

import point_evssm_shadow;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import offgraph_sync;      // RgSyncEdgeId::pointEvssmMomentsChain
import compute_push_types_generated;  // PointEvssmMomentsPush / EvssmDownPush（反射产物）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import scene_data;  // SceneDataService::getBuffer（scene data 拷贝→本 compute 读的依赖）
import shader;          // makeMappedCompute / applyDynamicState
import shader_registry;
import state_kit;
import frame_draw_list;
import point_evssm_layout;
import shadow_config;   // kPointShadowEvssmMaxLights / kPointShadowEvssmFaceCount（契约常量）
import pass_vocabulary;  // kPointEvssm* 名字常量（图附件名 = RT 缓存 key，单一来源）
import render_graph;    // 图附件共享工厂 + compiledAttachmentFromDesc
import graph_rt_spec;   // rtSpecFor（图附件 → RT 缓存规格的唯一转换器）
import graphics_registry;  // GraphicsDepthTarget（face 目标由图解析后传入）
import profiler;       // profilerAddCommands / profilerAddDraws（vkcmd.count 口径）

namespace Knodax {

namespace {

/** warn-once 日志（face 克隆缺失时用；flag = 调用方 static）。 */
void pointEvssmWarnOnce(bool& flag, const char* msg) {
	if (flag)
		return;
	flag = true;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("{}", msg);
}

}  // namespace

PointEvssmShadow::PointEvssmShadow(Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
	Knodax::RenderTargetCache& rtCache, Knodax::SceneDataService& sceneData_, uint32_t maxLights_,
	uint32_t faceResolution, float exponent_, uint32_t momentsSampleSlot, OffGraphSync& sync_)
	: sync(sync_), deviceCtx(&vkDevice), resources(&vkResources), sceneData(&sceneData_),
	  maxLights(std::min(maxLights_, kPointShadowEvssmMaxLights)), faceRes(faceResolution),
	  exponent(exponent_), sampleSlot(momentsSampleSlot) {
	const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(maxLights, faceRes);
	cols = layout.cols;
	const RgAttachmentDesc depthDesc = pointEvssmDepthAttachmentDesc(maxLights, faceRes);
	const RgAttachmentDesc momentsDesc
		= pointEvssmMomentsAttachmentDesc(maxLights, faceRes);
	atlasSize = momentsDesc.extent[0];
	mipLevels = momentsDesc.mipLevels;
	if (atlasSize == 0 || mipLevels == 0)
		throw std::runtime_error(fmt::format(
			"PointEvssmShadow: 退化布局（maxLights={} faceRes={} → atlas={} mips={}）"
			"——配置层应已拒绝，走到这里说明调用点没读策略",
			maxLights, faceRes, atlasSize, mipLevels));
	// 级间 barrier 每帧恰发 `mipLevels − 1` 次（recordMomentsChain 的循环圈数）。**构造期**申报
	// 这个事实，帧末对账才独立（录制期申报 = 自己出题自己答）。
	sync.expectCount(RgSyncEdgeId::pointEvssmMomentsChain, mipLevels - 1u);

	auto& dev = vkDevice.getDevice();
	const uint32_t descSize
		= static_cast<uint32_t>(vkResources.getDescriptorHeap().getDescriptorSize());

	// ── 深度图集：图属 depthOffscreen（D32 单 mip，默认 sampled SRO）──
	const RtAttachmentSpec depthSpec
		= rtSpecFor(compiledAttachmentFromDesc(depthDesc));
	auto depth = rtCache.ensure(std::string{kPointEvssmDepthAttachment},
		vk::Extent2D{atlasSize, atlasSize}, vk::Format::eD32Sfloat, depthSpec);
	if (!depth)
		throw std::runtime_error(
			fmt::format("PointEvssmShadow: 深度图集 ensure 失败: {}", depth.error().describe()));
	RtAttachment* depthRt = *depth;
	if (depthRt->descriptors.size() != 1u
		|| depthRt->descriptors[0].type != vk::DescriptorType::eSampledImage)
		throw std::runtime_error(
			"PointEvssmShadow: 深度图集描述符不是恰好一枚 SAMPLED_IMAGE（缓存没照规格发号）");
	depthSampleSlot = depthRt->descriptors[0].heapSlot;

	// ── 矩图：图属 RGBA16F 多 mip（每 mip storage + 全 mip 预发号采样）──
	const RtAttachmentSpec momentsSpec
		= rtSpecFor(compiledAttachmentFromDesc(momentsDesc), momentsSampleSlot);
	auto moments = rtCache.ensure(std::string{kPointEvssmMomentsAttachment},
		vk::Extent2D{atlasSize, atlasSize}, vk::Format::eR16G16B16A16Sfloat, momentsSpec);
	if (!moments)
		throw std::runtime_error(
			fmt::format("PointEvssmShadow: 矩图 ensure 失败: {}", moments.error().describe()));
	RtAttachment& rt = **moments;
	if (rt.descriptors.size() != momentsSpec.descriptors.size())
		throw std::runtime_error(fmt::format(
			"PointEvssmShadow: 矩图描述符数 {} ≠ 规格 {}（缓存没照规格发号）",
			rt.descriptors.size(), momentsSpec.descriptors.size()));
	const auto mipSlot = [&](uint32_t level) {
		const auto& d = rt.descriptors[level];
		if (d.type != vk::DescriptorType::eStorageImage)
			throw std::runtime_error(fmt::format(
				"PointEvssmShadow: 矩图第 {} 个描述符不是 STORAGE_IMAGE", level));
		return d.heapSlot;
	};

	// 布局链（首帧 Undefined → face depth DSAO → moments sample SRO；moments General →
	// point_shadow SRO）由图的 pass barriers 产生；本模块构造期不再做一次性 layout 转移。

	// ── compute shader objects（binding→槽一对一；键 = shader 里的变量名）──
	momentsShader = makeMappedCompute(dev, "generated_shaders/point_evssm_moments.comp.spv",
		std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
			{"pointEvssmDepth", HeapSlot{depthSampleSlot}},
			{"pointEvssmMomentsMip0", HeapSlot{mipSlot(0)}},
			{"pointShadowFaces", HeapSlot{sceneData->pointShadowFaceSlot()}}},
		descSize, &resources->computeAccessLog());
	downShaders.reserve(mipLevels - 1);
	for (uint32_t level = 1; level < mipLevels; ++level)
		downShaders.push_back(makeMappedCompute(dev, "generated_shaders/evssm_downsample.comp.spv",
			std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
				{"mipSrc", HeapSlot{mipSlot(level - 1)}},
				{"mipDst", HeapSlot{mipSlot(level)}}},
			descSize, &resources->computeAccessLog()));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("PointEvssmShadow: {}x{} D32 图集 + {}x{} RGBA16F x{} mip（图属 RT，图产布局链）| "
			"{} 灯预算 | 矩指数 c={:.3f} | 矩从透视深度派生",
			atlasSize, atlasSize, atlasSize, atlasSize, mipLevels, maxLights, exponent);
}

bool pointShadowHasSelectedLights(const FrameDrawList& list, uint32_t maxLights) {
	const PointShadowFaceBlock& block = list.sceneData.pointShadowFaces;
	for (uint32_t slot = 0; slot < maxLights; ++slot)
		if (block.lightParams[slot].w > 0.5f)
			return true;
	return false;
}

bool PointEvssmShadow::hasSelectedLights(const FrameDrawList& list) const {
	return pointShadowHasSelectedLights(list, maxLights);
}

bool pointEvssmSyncActive(std::span<const RgPassPlan> passes, const FrameDrawList& list,
	uint32_t maxLights) {
	return graphHasPassState(passes, RgPassKind::compute, kPointEvssmMomentsState)
		&& pointShadowHasSelectedLights(list, maxLights);
}

void PointEvssmShadow::recordFaceTiles(vk::raii::CommandBuffer& cmd,
	const FrameDrawList& list, ShaderRegistry& registry, const StateKit& stateKit,
	const GraphicsDepthTarget& depthTarget) {
	if (!hasSelectedLights(list))
		return;  // 无灯入图集 = 零命令；采样端（E3）见 selected=0 回退 RT

	// 单一整幅 dynamic rendering 实例：depth loadOp clear 清整幅；图已把深度转到
	// depthTarget.layout（DepthAttachmentOptimal）并建立了 face 写前依赖。
	vk::RenderingAttachmentInfo depthInfo{};
	depthInfo.imageView = depthTarget.view;
	depthInfo.imageLayout = depthTarget.layout;
	depthInfo.loadOp = depthTarget.loadOp;
	depthInfo.storeOp = depthTarget.storeOp;
	depthInfo.clearValue = vk::ClearValue{depthTarget.clear};
	vk::RenderingInfo ri{};
	ri.renderArea = vk::Rect2D{{0, 0}, {atlasSize, atlasSize}};
	ri.layerCount = 1;
	ri.setPDepthAttachment(&depthInfo);
	cmd.beginRendering(ri);
	profilerAddCommands(1);

	const PointShadowFaceBlock& block = list.sceneData.pointShadowFaces;
	uint32_t faceDraws = 0;
	for (uint32_t slot = 0; slot < maxLights; ++slot) {
		if (block.lightParams[slot].w <= 0.5f)
			continue;
		for (uint32_t face = 0; face < kPointShadowEvssmFaceCount; ++face) {
			const uint32_t faceSlot = slot * kPointShadowEvssmFaceCount + face;
			const vk::Rect2D tileRect{
				{static_cast<int32_t>((faceSlot % cols) * faceRes),
					static_cast<int32_t>((faceSlot / cols) * faceRes)},
				{faceRes, faceRes}};
			// 动态状态逐 tile 设置（同一 render pass 实例内）：viewport/scissor 指到本面 tile，
			// depth-only ⟹ colorAttachmentCount = 0（applyDynamicState 的色态整段跳过）。
			Knodax::applyDynamicState(cmd, tileRect, stateKit.stateFor(kPointEvssmFaceState),
				stateKit.depthClipDynamicEnabled(), 0);
			for (const DrawCall& call : list.pointShadowSegment(faceSlot)) {
				const auto faceEntry = registry.pointFaceEntryFor(call.pipeline);
				if (!faceEntry) {
					// 原位条目没有 face 克隆 = 它不认识 binding 74/faceSlot 语义；拿原位管线画
					// 会把 faceSlot 当级联号读越界的 shadowViewProj（静默错影）。跳过并出声一次。
					static bool warnedNoFaceEntry = false;
					pointEvssmWarnOnce(warnedNoFaceEntry,
						"PointEvssmShadow: 点光 face 段有 draw 的管线没有 face 克隆 → 跳过"
						"（非静默；检查 ShaderRegistry::addPointFaceShadowClone 的覆盖）");
					continue;
				}
				const auto& entry = registry.entry(*faceEntry);
				cmd.pushDataEXT(vk::PushDataInfoEXT(entry.pushDataSet,
					vk::HostAddressRangeConstEXT(call.pushData.data(), call.pushData.size())));
				entry.pipeline.bindShaders(cmd);
				cmd.drawMeshTasksEXT(call.groupCount, 1, 1);
				++faceDraws;
			}
		}
	}
	cmd.endRendering();
	profilerAddCommands(1);
	profilerAddDraws(faceDraws);
}

void PointEvssmShadow::recordMomentsChain(vk::raii::CommandBuffer& cmd,
	const FrameDrawList& list) {
	if (!hasSelectedLights(list))
		return;  // 无灯入图集 = 矩链不跑（与 face 半边同一条输入事实）
	// ⓪ scene data 的拷贝写 → 本 compute 读（binding 74 的 UBO 子范围）。
	//    为什么不是重复同步：recordFixedDataPath 拷贝后的那条 barrier 的 dst 只有
	//    AllGraphics（图形读者）；scene data 是单份跨帧 buffer，compute 读者不在它的
	//    second scope 里。而"缺 barrier VVL 会报"对 shader 侧 buffer 访问实测不成立
	//    （docs/compute_调研.md §4）⟹ 本 dispatch 自己声明这条依赖。
	//    src 只给 TransferWrite：拷贝前那条写前依赖已挡上一帧的全部读者，
	//    这里要挡的只是**本帧这次拷贝**。
	{
		const auto& sceneBuffer = sceneData->getBuffer();
		if (sceneBuffer.buffer != VK_NULL_HANDLE) {
			vk::BufferMemoryBarrier2 b{};
			b.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
			b.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
			b.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
			b.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
			b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.buffer = sceneBuffer.buffer;
			b.offset = 0;
			b.size = VK_WHOLE_SIZE;
			vk::DependencyInfo dep{};
			dep.setBufferMemoryBarriers(b);
			cmd.pipelineBarrier2(dep);
			profilerAddCommands(1);
		}
	}

	// ⑤ 矩派生（mip0，全幅）
	{
		std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		std::array<vk::ShaderEXT, 1> handles = {*momentsShader};
		cmd.bindShadersEXT(stages, handles);
		// 指定初始化器：shader 字段改名/换序在本调用点编译期红（同 EvssmShadow 的理由）
		const PointEvssmMomentsPush push{.faceRes = faceRes, .cols = cols,
			.atlasSize = atlasSize, .tileCount = kPointShadowEvssmFaceCount * maxLights,
			.exponent = exponent, .pad0 = 0, .pad1 = 0, .pad2 = 0};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(atlasSize / 8u, atlasSize / 8u, 1);
		profilerAddCommands(1);
	}

	// ⑥ 逐级降采样（复用方向光的 evssm_downsample：tile = g.z、src/dst tile = base >> level）。
	// dispatch z = cols²（全图 tile）而不是 6·maxLights：矩派生把**整幅**图集都写了（超出
	// tileCount 的 tail tile 写 far 矩），只降有效 tile 会让 tail tile 的高 mip 停在未初始化值
	// ——采样端一旦按双线性 mip 读到那里就是 NaN 噪声。多算的至多 cols²−6·maxLights 个 tile。
	for (uint32_t level = 1; level < mipLevels; ++level) {
		sync.emit(cmd, RgSyncEdgeId::pointEvssmMomentsChain);
		profilerAddCommands(1);
		std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		std::array<vk::ShaderEXT, 1> handles = {downShaders[level - 1]};
		cmd.bindShadersEXT(stages, handles);
		const EvssmDownPush push{.level = level, .cols = cols, .baseTileTexels = faceRes};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		const uint32_t dstTile = faceRes >> level;
		cmd.dispatch((dstTile + 7u) / 8u, (dstTile + 7u) / 8u, cols * cols);
		profilerAddCommands(1);
	}

	// compute 写 → 图读者（point_shadow / 后续 rtgi_di_final）的布局/同步已归图：
	// point_shadow 的 point_evssm_moments sampleRead 输入在 pass 之前发 General→SRO barrier。
}

}  // namespace Knodax
