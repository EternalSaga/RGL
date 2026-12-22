module;
#include <vulkan/vulkan.h>  // VK_STRUCTURE_TYPE_* / VK_QUEUE_FAMILY_IGNORED（rlvk 不含宏）
#include <fmt/format.h>    // 失败消息
module point_evssm_shadow:impl;

/**
 * point_evssm_shadow 的实现分区：资源规格 / 一次性布局转移 / 每帧命令流。
 *
 * 命令流顺序是契约（E3 的采样端与帧末同步对账都依赖它）。下一批收口第 3 刀起两半各是
 * 一枚图内 pass 的节点体（图只拥有位置与附件依赖）：face（graphics，①-④）与矩链
 * （compute，⑤-⑦）：
 *  ① 深度图 layout → DEPTH_ATTACHMENT（首帧 UNDEFINED，之后 SRO）
 *  ② 整幅 clear（loadOp clear，无 draw）
 *  ③ 每个选中灯 × 6 面：beginRendering(tileRect, clear) + shadow 动态态 + face draws + end
 *  ④ 深度 → SRO（矩派生以 Texture2D 读它）
 *  ⑤ 矩派生 dispatch（mip0）
 *  ⑥ 逐级降采样（级间边 point_evssm_moments_chain，应发 mipLevels−1）
 *  ⑦ compute 写 → 图读者（graphics + compute）读
 * 无选中灯时整段一条命令都不发（采样端回退 RT）。
 */

import point_evssm_shadow;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import offgraph_sync;      // RgSyncEdgeId::pointEvssmMomentsChain
import compute_push_types_generated;  // PointEvssmMomentsPush / EvssmDownPush（反射产物）
import rlstd;
import rlvk;
import rllogger;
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
import profiler;       // profilerAddCommands / profilerAddDraws（vkcmd.count 口径）

namespace RGL {

namespace {

/**
 * 一次性 layout 转移 CB（与 EvssmShadow 的同名 helper 同机制：局部 raii cmd/fence，
 * 提交图形队列 + fence 等待）。本模块的调用点是构造期（矩图 UNDEFINED → GENERAL），
 * 失败 = 启动期 fail-fast，直接抛。
 */
void runOnce(vk::raii::Device& dev, const vk::raii::CommandPool& pool, VkQueue queue,
	const std::function<void(vk::raii::CommandBuffer&)>& body) {
	vk::CommandBufferAllocateInfo ai{*pool, vk::CommandBufferLevel::ePrimary, 1};
	auto buffers = dev.allocateCommandBuffers(ai);
	auto& cmd = buffers[0];
	cmd.begin({});
	body(cmd);
	cmd.end();
	vk::raii::Fence fence(dev, vk::FenceCreateInfo{});
	const VkCommandBuffer raw = *cmd;
	VkSubmitInfo si{};
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	si.commandBufferCount = 1;
	si.pCommandBuffers = &raw;
	if (::vkQueueSubmit(queue, 1, &si, *fence) != VK_SUCCESS)
		throw std::runtime_error("PointEvssmShadow: 一次性提交失败");
	if (dev.waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX) != vk::Result::eSuccess)
		throw std::runtime_error("PointEvssmShadow: 一次性 fence 超时");
}

/** 深度图集的规格申报（单 mip，depth attachment + sampled；一枚全图采样描述符）。 */
RtAttachmentSpec depthSpec() {
	RtAttachmentSpec spec{};
	spec.aspect = vk::ImageAspectFlagBits::eDepth;
	spec.mipLevels = 1;
	spec.usage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled;
	spec.dedicatedMemory = true;
	spec.allocationName = "point_evssm_shadow/depth";
	spec.descriptors.push_back(RtDescriptorSpec{
		.range = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1},
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
		.heapSlot = std::nullopt,  // 由缓存在 Runtime 段领号
	});
	return spec;
}

/** 矩图的规格申报（多 mip：每 mip 一枚 storage + 全 mip 一枚预发号采样；形态同 EvssmShadow）。 */
RtAttachmentSpec momentsSpec(uint32_t mipLevels, uint32_t momentsSampleSlot) {
	RtAttachmentSpec spec{};
	spec.aspect = vk::ImageAspectFlagBits::eColor;
	spec.mipLevels = mipLevels;
	spec.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	spec.dedicatedMemory = true;
	spec.allocationName = "point_evssm_shadow/moments";
	spec.descriptors.reserve(mipLevels + 1);
	for (uint32_t i = 0; i < mipLevels; ++i)
		spec.descriptors.push_back(RtDescriptorSpec{
			.range = {vk::ImageAspectFlagBits::eColor, i, 1, 0, 1},
			.type = vk::DescriptorType::eStorageImage,
			.layout = vk::ImageLayout::eGeneral,
			.heapSlot = std::nullopt,
		});
	spec.descriptors.push_back(RtDescriptorSpec{
		.range = {vk::ImageAspectFlagBits::eColor, 0, mipLevels, 0, 1},
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eGeneral,
		// 预发号：调用点（装配期 `registerPointEvssmPasses`，槽由 main:assets 更早 ensure）在
		// 构造前发号。未来采样条目若在装配期就烘
		// 这个槽号，发号必须提前到启动期（先例 evssmMomentsSlotOf），否则烘的是未领号。
		.heapSlot = momentsSampleSlot,
	});
	return spec;
}

/** warn-once 日志（face 克隆缺失时用；flag = 调用方 static）。 */
void pointEvssmWarnOnce(bool& flag, const char* msg) {
	if (flag)
		return;
	flag = true;
	if (auto* logger = RLLogger::getInstance())
		logger->warn("{}", msg);
}

/** depth-only 附件的渲染信息（clear 1.0 / store；整幅 clear 与逐面 tile 共用同一份值）。 */
vk::RenderingAttachmentInfo depthAttachmentInfo(const RtAttachment& rt) {
	vk::RenderingAttachmentInfo info{};
	info.imageView = **rt.view;
	info.imageLayout = vk::ImageLayout::eDepthAttachmentOptimal;
	info.loadOp = vk::AttachmentLoadOp::eClear;
	info.storeOp = vk::AttachmentStoreOp::eStore;
	info.clearValue = vk::ClearValue{vk::ClearDepthStencilValue{1.0f, 0u}};
	return info;
}

}  // namespace

PointEvssmShadow::PointEvssmShadow(RGL::DeviceContext& vkDevice, RGL::Resources& vkResources,
	RGL::RenderTargetCache& rtCache, RGL::SceneDataService& sceneData_, uint32_t maxLights_,
	uint32_t faceResolution, float exponent_, uint32_t momentsSampleSlot, OffGraphSync& sync_)
	: sync(sync_), deviceCtx(&vkDevice), resources(&vkResources), sceneData(&sceneData_),
	  maxLights(std::min(maxLights_, kPointShadowEvssmMaxLights)), faceRes(faceResolution),
	  exponent(exponent_), sampleSlot(momentsSampleSlot) {
	const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(maxLights, faceRes);
	cols = layout.cols;
	atlasSize = layout.atlasSize;
	mipLevels = layout.mipLevels;
	if (atlasSize == 0 || mipLevels == 0)
		throw std::runtime_error(fmt::format(
			"PointEvssmShadow: 退化布局（maxLights={} faceRes={} → atlas={} mips={}）"
			"——配置层应已拒绝，走到这里说明调用点没读策略",
			maxLights, faceRes, atlasSize, mipLevels));
	// 级间 barrier 每帧恰发 `mipLevels − 1` 次（recordMomentsChain ⑥ 的循环圈数）。**构造期**申报
	// 这个事实，帧末对账才独立（录制期申报 = 自己出题自己答）。
	sync.expectCount(RgSyncEdgeId::pointEvssmMomentsChain, mipLevels - 1u);

	auto& dev = vkDevice.getDevice();
	const uint32_t descSize
		= static_cast<uint32_t>(vkResources.getDescriptorHeap().getDescriptorSize());

	// ── 深度图集：D32 单 mip ──
	auto depth = rtCache.ensure(std::string{kPointEvssmDepthAttachment},
		vk::Extent2D{atlasSize, atlasSize}, vk::Format::eD32Sfloat, depthSpec());
	if (!depth)
		throw std::runtime_error(
			fmt::format("PointEvssmShadow: 深度图集 ensure 失败: {}", depth.error().describe()));
	depthRt = *depth;
	if (depthRt->descriptors.size() != 1u
		|| depthRt->descriptors[0].type != vk::DescriptorType::eSampledImage)
		throw std::runtime_error(
			"PointEvssmShadow: 深度图集描述符不是恰好一枚 SAMPLED_IMAGE（缓存没照规格发号）");
	depthSampleSlot = depthRt->descriptors[0].heapSlot;

	// ── 矩图：RGBA16F 多 mip（每 mip storage + 全 mip 预发号采样）──
	auto moments = rtCache.ensure(std::string{kPointEvssmMomentsAttachment},
		vk::Extent2D{atlasSize, atlasSize}, vk::Format::eR16G16B16A16Sfloat,
		momentsSpec(mipLevels, momentsSampleSlot));
	if (!moments)
		throw std::runtime_error(
			fmt::format("PointEvssmShadow: 矩图 ensure 失败: {}", moments.error().describe()));
	RtAttachment& rt = **moments;
	if (rt.descriptors.size() != mipLevels + 1u)
		throw std::runtime_error(fmt::format(
			"PointEvssmShadow: 矩图描述符数 {} ≠ 规格 {}（缓存没照规格发号）",
			rt.descriptors.size(), mipLevels + 1u));
	const auto mipSlot = [&](uint32_t level) {
		const auto& d = rt.descriptors[level];
		if (d.type != vk::DescriptorType::eStorageImage)
			throw std::runtime_error(fmt::format(
				"PointEvssmShadow: 矩图第 {} 个描述符不是 STORAGE_IMAGE", level));
		return d.heapSlot;
	};

	// 初始 UNDEFINED → GENERAL（一次性 CB；此后矩图全程 GENERAL、帧内零布局转移）。
	runOnce(dev, vkDevice.getGraphicsCommandPool(), vkDevice.getGraphicsQueue(),
		[&](vk::raii::CommandBuffer& cmd) {
			vk::ImageMemoryBarrier2 b{};
			b.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
			b.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
			b.dstAccessMask = vk::AccessFlagBits2::eShaderWrite;
			b.oldLayout = vk::ImageLayout::eUndefined;
			b.newLayout = vk::ImageLayout::eGeneral;
			b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.image = rt.image.image;
			b.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, mipLevels, 0, 1};
			vk::DependencyInfo dep{};
			dep.setImageMemoryBarriers(b);
			cmd.pipelineBarrier2(dep);
		});

	// ── compute shader objects（binding→槽一对一；键 = shader 里的变量名）──
	momentsShader = makeMappedCompute(dev, "generated_shaders/point_evssm_moments.comp.spv",
		std::vector<std::pair<std::string_view, RGL::HeapSlot>>{
			{"pointEvssmDepth", HeapSlot{depthSampleSlot}},
			{"pointEvssmMomentsMip0", HeapSlot{mipSlot(0)}},
			{"pointShadowFaces", HeapSlot{sceneData->pointShadowFaceSlot()}}},
		descSize, &resources->computeAccessLog());
	downShaders.reserve(mipLevels - 1);
	for (uint32_t level = 1; level < mipLevels; ++level)
		downShaders.push_back(makeMappedCompute(dev, "generated_shaders/evssm_downsample.comp.spv",
			std::vector<std::pair<std::string_view, RGL::HeapSlot>>{
				{"mipSrc", HeapSlot{mipSlot(level - 1)}},
				{"mipDst", HeapSlot{mipSlot(level)}}},
			descSize, &resources->computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("PointEvssmShadow: {}x{} D32 图集 + {}x{} RGBA16F x{} mip（GENERAL）| "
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

void PointEvssmShadow::recordFaceDepth(vk::raii::CommandBuffer& cmd,
	const FrameDrawList& list, ShaderRegistry& registry, const StateKit& stateKit) {
	if (!hasSelectedLights(list))
		return;  // 无灯入图集 = 零命令；采样端（E3）见 selected=0 回退 RT
	// ① 深度图 layout → DEPTH_ATTACHMENT。首帧 UNDEFINED；之后恒 SRO（④ 的收尾）。
	//    旧读者 = 上一帧的矩派生 compute（E3 之后还会有 frag 采样）⟹ 源侧取宽档
	//    （AllGraphics|ComputeShader / ShaderRead），与"上一帧最后访问点取决于后续门"的
	//    保守口径一致。
	{
		const auto written = vk::ImageLayout::eDepthAttachmentOptimal;
		vk::ImageMemoryBarrier2 b{};
		if (depthLayout == vk::ImageLayout::eUndefined) {
			b.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
			b.srcAccessMask = vk::AccessFlagBits2::eNone;
		} else {
			b.srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics
				| vk::PipelineStageFlagBits2::eComputeShader;
			b.srcAccessMask = vk::AccessFlagBits2::eShaderRead;
		}
		b.dstStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests
			| vk::PipelineStageFlagBits2::eLateFragmentTests;
		b.dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
		b.oldLayout = depthLayout;
		b.newLayout = written;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = depthRt->image.image;
		b.subresourceRange = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1};
		vk::DependencyInfo dep{};
		dep.setImageMemoryBarriers(b);
		cmd.pipelineBarrier2(dep);
		depthLayout = written;
		profilerAddCommands(1);
	}

	// ② 整幅 clear：未选中的 tile 也必须是 far(1.0)，矩派生才由"depth=1 → t=1"天然得最大矩。
	const vk::RenderingAttachmentInfo depthInfo = depthAttachmentInfo(*depthRt);
	{
		vk::RenderingInfo ri{};
		ri.renderArea = vk::Rect2D{{0, 0}, {atlasSize, atlasSize}};
		ri.layerCount = 1;
		ri.setPDepthAttachment(&depthInfo);
		cmd.beginRendering(ri);
		cmd.endRendering();
		profilerAddCommands(2);
	}

	// ②.5 整幅 clear → 逐面渲染：两条**动态**渲染实例之间没有隐式依赖（与旧式 render pass
	//    的 subpass 依赖不同），而面 draw 对同一张图做深度测试（读）与写，与 clear 的写构
	//    成 WAW/RAW。布局不变 ⟹ 纯执行/内存依赖的一条深度写 → 读写屏障。
	{
		vk::ImageMemoryBarrier2 b{};
		b.srcStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests
			| vk::PipelineStageFlagBits2::eLateFragmentTests;
		b.srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
		b.dstStageMask = b.srcStageMask;
		b.dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead
			| vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
		b.oldLayout = depthLayout;
		b.newLayout = depthLayout;  // 只排序，不转布局（两者必须是同一个变量，见 transitionAndTrack 的理由）
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = depthRt->image.image;
		b.subresourceRange = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1};
		vk::DependencyInfo dep{};
		dep.setImageMemoryBarriers(b);
		cmd.pipelineBarrier2(dep);
		profilerAddCommands(1);
	}

	recordFaceTiles(cmd, list, registry, stateKit);

	// ④ 深度 → SRO（矩派生以 Texture2D 读；src = 写深度的那两档 late/early tests）。
	{
		const auto written = vk::ImageLayout::eShaderReadOnlyOptimal;
		vk::ImageMemoryBarrier2 b{};
		b.srcStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests
			| vk::PipelineStageFlagBits2::eLateFragmentTests;
		b.srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
		b.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
		b.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
		b.oldLayout = depthLayout;
		b.newLayout = written;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = depthRt->image.image;
		b.subresourceRange = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1};
		vk::DependencyInfo dep{};
		dep.setImageMemoryBarriers(b);
		cmd.pipelineBarrier2(dep);
		depthLayout = written;
		profilerAddCommands(1);
	}
}

void PointEvssmShadow::recordFaceTiles(vk::raii::CommandBuffer& cmd,
	const FrameDrawList& list, ShaderRegistry& registry, const StateKit& stateKit) {
	const PointShadowFaceBlock& block = list.sceneData.pointShadowFaces;
	// ③ 逐灯逐面：tile 网格与选灯端同一份算术（tile = slot×6+face）。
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
			vk::RenderingAttachmentInfo tileDepth = depthAttachmentInfo(*depthRt);
			vk::RenderingInfo ri{};
			ri.renderArea = tileRect;
			ri.layerCount = 1;
			ri.setPDepthAttachment(&tileDepth);
			cmd.beginRendering(ri);
			// 深度-only ⟹ colorAttachmentCount = 0（applyDynamicState 的色态整段跳过）。
			// 状态名 "shadow" 与图内阴影 pass 同源（同一份 RenderState：depth-only、双面、
			// 斜率偏置），viewport/scissor 就是本 tile。
			RGL::applyDynamicState(cmd, tileRect, stateKit.stateFor(kPointEvssmFaceState),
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
			cmd.endRendering();
			profilerAddCommands(2);
		}
	}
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

	// ⑦ compute 写 → 图读者（point_shadow 的 frag 与后续 rtgi_di_final 的 compute）读。
	//    全局 MemoryBarrier2：矩图常驻 GENERAL，缺的只是执行/可见性顺序（无布局可转）。
	{
		vk::MemoryBarrier2 mb{};
		mb.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
		mb.srcAccessMask = vk::AccessFlagBits2::eShaderWrite;
		mb.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics
			| vk::PipelineStageFlagBits2::eComputeShader;
		mb.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
		vk::DependencyInfo dep{};
		dep.setMemoryBarriers(mb);
		cmd.pipelineBarrier2(dep);
		profilerAddCommands(1);
	}
}

}  // namespace RGL
