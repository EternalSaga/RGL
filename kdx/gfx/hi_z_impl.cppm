module;
module hi_z:impl;
import kdxfmt;

import hi_z;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import offgraph_sync;  // 批次 B1b：RgSyncEdgeId / emit（import 不传递，接口里的不算）
import compute_push_types_generated;  // HiZInitPush / HiZDownPush（反射产物，布局有出处）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;  // 金字塔托管：RtAttachmentSpec / RenderTargetCache::ensure
import shader;  // makeMappedCompute（hi_z_init / hi_z_downsample.comp.slang）
import hi_z_math;  // kHiZMipLevels / hiZMipExtent（唯一尺寸口径）

namespace Knodax {

HiZBuilder::HiZBuilder(Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
	Knodax::RenderTargetCache& rtCache, uint32_t depthSlot, const RtAttachmentSpec& hiZSpec,
	OffGraphSync& sync_, vk::Extent2D initialExtent, std::string_view attachmentName)
	: sync(sync_) {
	// 批次 B1b：级间边每帧恰发 `kHiZMipLevels − 1` 次（降采样循环的圈数）。**构造期**申报
	// 这个事实，帧末对账才独立（录制期申报等于自己出题自己答，那条判据就自证了）。
	sync.expectCount(RgSyncEdgeId::hiZChain, kHiZMipLevels - 1u);
	if (hiZSpec.descriptors.size() != kHiZMipLevels + 1u)
		throw std::runtime_error(fmt::format(
			"HiZBuilder: 金字塔规格描述符数 {} ≠ {}（前 kHiZMipLevels 项 per-mip storage + "
			"末项全 mip sampled）", hiZSpec.descriptors.size(), kHiZMipLevels + 1u));

	auto& dev = vkDevice.getDevice();
	const uint32_t descSize
		= static_cast<uint32_t>(vkResources.getDescriptorHeap().getDescriptorSize());

	// ── 金字塔：向 RT 缓存按节点体传入的图规格 ensure（幂等；本模块零私有资源）──
	auto rtResult = rtCache.ensure(std::string{attachmentName}, initialExtent,
		vk::Format::eR32G32Sfloat, hiZSpec);
	if (!rtResult)
		throw std::runtime_error(fmt::format("HiZBuilder: 金字塔 ensure 失败: {}",
			rtResult.error().describe()));
	RtAttachment& rt = **rtResult;
	// 到手描述符必须与规格逐项同号同类（下面按**规格顺序**取 storage 槽，序即契约：
	// 前 kHiZMipLevels 项 = 每 mip 一个 storage，末项 = 全 mip sampled）
	if (rt.descriptors.size() != hiZSpec.descriptors.size())
		throw std::runtime_error(fmt::format(
			"HiZBuilder: 金字塔描述符数 {} ≠ 规格 {}（缓存没照规格发号）",
			rt.descriptors.size(), hiZSpec.descriptors.size()));
	for (uint32_t level = 0; level < kHiZMipLevels; ++level) {
		const auto& d = rt.descriptors[level];
		if (d.type != vk::DescriptorType::eStorageImage)
			throw std::runtime_error(fmt::format(
				"HiZBuilder: 金字塔第 {} 个描述符不是 STORAGE_IMAGE", level));
		mipSlots[level] = d.heapSlot;
	}
	const auto& sampled = rt.descriptors[kHiZMipLevels];
	if (sampled.type != vk::DescriptorType::eSampledImage)
		throw std::runtime_error(fmt::format(
			"HiZBuilder: 金字塔末项描述符不是 SAMPLED_IMAGE（实为 type={}）",
			static_cast<int>(sampled.type)));
	sampleSlot = sampled.heapSlot;

	// 布局链（初始 Undefined → 每帧 compute General → 消费者 sample SRO）由渲染图的 pass
	// barriers 产生；本模块构造期不再做一次性 layout 转移。

	// ── compute shader objects（binding→槽一对一，常量偏移映射）──
	// 键 = shader 里的 binding **变量名**（号由构建期接口表查得）。
	initShader = makeMappedCompute(dev, "generated_shaders/hi_z_init.comp.spv",
		std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
			{"g_depth", HeapSlot{depthSlot}}, {"g_hiZMip0", HeapSlot{mipSlots[0]}}}, descSize,
		&vkResources.computeAccessLog());
	downShaders.reserve(kHiZMipLevels - 1u);
	for (uint32_t level = 1; level < kHiZMipLevels; ++level)
		// 逐级各建一个 shader object：同一份 SPV，g_mipSrc/g_mipDst 烘不同槽（级间换 mip 视图）
		downShaders.push_back(makeMappedCompute(dev,
			"generated_shaders/hi_z_downsample.comp.spv",
			std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
				{"g_mipSrc", HeapSlot{mipSlots[level - 1]}},
				{"g_mipDst", HeapSlot{mipSlots[level]}}}, descSize,
			&vkResources.computeAccessLog()));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("HiZBuilder: {}x{} rg32_sfloat x{} mip（图属 RT，图产布局链）| {} 描述符项",
			initialExtent.width, initialExtent.height, kHiZMipLevels,
			hiZSpec.descriptors.size());
}

void HiZBuilder::recordFrame(vk::raii::CommandBuffer& cmd, vk::Extent2D renderExtent) {
	// 主深度 depth-write → 本 pass compute 读的布局/barrier 已由图的 pass barriers 在节点体
	// 之前发出；金字塔 Undefined/上帧残留 → General 也由图的 storageImageWrite 输出 barrier 发出。

	// ① mip0 初始化（主深度 → (min,max) 恒等 1×1 区间）
	{
		std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		std::array<vk::ShaderEXT, 1> handles = {*initShader};
		cmd.bindShadersEXT(stages, handles);
		// 指定初始化器 = 让"shader 里改字段名/换序"在本调用点编译期红（债-118 纪律）
		const HiZInitPush push{.extent = {renderExtent.width, renderExtent.height}};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch((renderExtent.width + 7u) / 8u, (renderExtent.height + 7u) / 8u, 1);
	}

	// ② 逐级 NPOT 保守降采样（级间 compute→compute barrier）
	for (uint32_t level = 1; level < kHiZMipLevels; ++level) {
		// 级间边（`hi_z_chain`）：本循环圈数 = 构造期申报的应发次数（kHiZMipLevels−1）
		sync.emit(cmd, RgSyncEdgeId::hiZChain);
		const auto src = hiZMipExtent(renderExtent.width, renderExtent.height, level - 1);
		const auto dst = hiZMipExtent(renderExtent.width, renderExtent.height, level);
		std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		std::array<vk::ShaderEXT, 1> handles = {downShaders[level - 1]};
		cmd.bindShadersEXT(stages, handles);
		// 指定初始化器 = 同上（字段名以生成物为准：srcExtent / dstExtent）
		const HiZDownPush push{.srcExtent = {src[0], src[1]}, .dstExtent = {dst[0], dst[1]}};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch((dst[0] + 7u) / 8u, (dst[1] + 7u) / 8u, 1);
	}
}

}  // namespace Knodax
