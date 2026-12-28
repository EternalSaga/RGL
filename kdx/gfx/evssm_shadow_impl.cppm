module;
#include <fmt/format.h>
module evssm_shadow:impl;

import evssm_shadow;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import offgraph_sync;  // 批次 B1b：RgSyncEdgeId / emit（import 不传递，接口里的不算）
import compute_push_types_generated;  // EvssmMomentsPush / EvssmDownPush（反射产物，布局有出处）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;  // 矩图托管：RtAttachmentSpec / RenderTargetCache::ensure
import shader;  // loadShaderSpv（evssm_moments/evssm_downsample.comp.slang）

namespace Knodax {

namespace {

// 两个 push 布局（EvssmMomentsPush / EvssmDownPush）**不在本文件**——由 compute-push 反射管线
// 生成（generated/compute_push_types_generated.cppm，import 见文件头）。
//
// 🔴 这里原来是一对 `struct MomentsPush { … }` + `static_assert(sizeof/offsetof …)`。删掉它们的
// 理由不是"清理冗余"，而是**那几条 assert 是关于 C++ 侧的同义反复**：量的是手抄进 C++ 的 struct，
// 不是 shader。shader 把 `mapSize` 与 `cols` 换序而 C++ 没跟着动时三条 assert 全过，C++ 写
// mapSize@0 而 shader 读 mapSize@4 —— 静默。布局现在由反射派生，生成物自带 sizeof/offsetof assert
// （那份 assert 量的才是编译器实查的 shader 布局）；在这里再留一份手抄数值 = 造第二个真相源。
// "期望值 = 去 shader 逐字段手算"这条独立判据没有丢，它挪进了 tests/test_compute_push_layout.cppm
// ——红在测试里，而不是静默在渲染里。

}  // namespace

EvssmShadow::EvssmShadow(Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
	Knodax::RenderTargetCache& rtCache, uint32_t mapSize_, uint32_t cols_, float exponent_,
	uint32_t shadowMapSlot_, uint32_t momentsSampleSlot_, const RtAttachmentSpec& momentsSpec,
	OffGraphSync& sync_)
	: sync(sync_), deviceCtx(&vkDevice), resources(&vkResources), mapSize(mapSize_), cols(cols_),
	  mipLevels(momentsSpec.mipLevels), exponent(exponent_), shadowMapSlot(shadowMapSlot_),
	  sampleSlot(momentsSampleSlot_) {
	if (mipLevels == 0u)
		throw std::runtime_error("EvssmShadow: momentsSpec.mipLevels 必须 >= 1");
	// 批次 B1b：级间 barrier 每帧恰发 `mipLevels − 1` 次（② 那个循环的圈数）。**构造期**申报
	// 这个事实，帧末对账才独立——录制期申报等于自己出题自己答，那条判据就自证了。
	sync.expectCount(RgSyncEdgeId::evssmMomentsChain, mipLevels - 1u);
	auto& dev = vkDevice.getDevice();
	const uint32_t descSize = static_cast<uint32_t>(resources->getDescriptorHeap().getDescriptorSize());

	// ── 矩图：向 RT 缓存按节点体传入的图规格 ensure（幂等；本模块零私有资源）──
	auto moments = rtCache.ensure(std::string{kEvssmMomentsName},
		vk::Extent2D{mapSize, mapSize}, vk::Format::eR16G16B16A16Sfloat, momentsSpec);
	if (!moments)
		throw std::runtime_error(fmt::format("EvssmShadow: 矩图 ensure 失败: {}",
			moments.error().describe()));
	RtAttachment& rt = **moments;
	// 到手描述符必须与规格逐项同号同类（下面按**规格顺序**取 storage 槽，序即契约：
	// 前 mipLevels 项 = 每 mip 一个 storage，末项 = 全 mip sampled）
	if (rt.descriptors.size() != momentsSpec.descriptors.size())
		throw std::runtime_error(fmt::format(
			"EvssmShadow: 矩图描述符数 {} ≠ 规格 {}（缓存没照规格发号）",
			rt.descriptors.size(), momentsSpec.descriptors.size()));
	const auto mipSlot = [&](uint32_t level) {
		const auto& d = rt.descriptors[level];
		if (d.type != vk::DescriptorType::eStorageImage)
			throw std::runtime_error(fmt::format(
				"EvssmShadow: 矩图第 {} 个描述符不是 STORAGE_IMAGE", level));
		return d.heapSlot;
	};

	// 布局链（初始 Undefined → 每帧 compute General → light sample SRO）由渲染图的 pass
	// barriers 产生；本模块构造期不再做一次性 layout 转移。

	// ── compute shader objects（binding→槽一对一，常量偏移映射）──
	// 键 = shader 里的 binding **变量名**（号由构建期接口表查得）：以前这里手抄 `{0, …}`，
	// shader 把 `[[vk::binding(0)]]` 改成别的号时 C++ 一声不响地往错堆槽读数据。
	momentsShader = makeMappedCompute(dev, "generated_shaders/evssm_moments.comp.spv",
		std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
			{"shadowDepth", HeapSlot{shadowMapSlot}}, {"moments", HeapSlot{mipSlot(0)}}}, descSize,
		&resources->computeAccessLog());
	downShaders.reserve(mipLevels - 1);
	for (uint32_t level = 1; level < mipLevels; ++level)
		// 逐级各建一个 shader object：同一份 SPV，mipSrc/mipDst 烘不同槽（级间换视图）
		downShaders.push_back(makeMappedCompute(dev, "generated_shaders/evssm_downsample.comp.spv",
			std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
				{"mipSrc", HeapSlot{mipSlot(level - 1)}},
				{"mipDst", HeapSlot{mipSlot(level)}}}, descSize,
			&resources->computeAccessLog()));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("EvssmShadow: {}x{} RGBA16F x{} mip（图属 RT，图产布局链）| {} 描述符项 | 矩从 D32 派生（C 方案）",
			mapSize, mapSize, mipLevels, momentsSpec.descriptors.size());
}

void EvssmShadow::recordFrame(vk::raii::CommandBuffer& cmd) {
	// 阴影图 depth-write → 本 pass compute 读的布局/barrier 已由图的 pass barriers 在节点体
	// 之前发出（planShadowEvssm 的 shadow_map sampleRead 输入）；矩图 Undefined/上帧残留
	// → General 也由图的 storageImageWrite 输出 barrier 发出。

	// ① 矩派生（全幅同 tile 布局恒等映射）
	{
		std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		std::array<vk::ShaderEXT, 1> handles = {*momentsShader};
		cmd.bindShadersEXT(stages, handles);
		// 指定初始化器 = 让"shader 里改字段名/换序"在本调用点编译期红（理由同 mip_gen_impl，
		// 一句话版：位置聚合初始化与字段名无关；C++20 要求指定初始化按声明序 ⟹ 换序也红）
		const EvssmMomentsPush push{.mapSize = mapSize, .cols = cols, .exponent = exponent};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(mapSize / 8u, mapSize / 8u, 1);
	}

	// ② 逐级 box 降采样（dispatch z = tile；级间 compute→compute barrier）
	const uint32_t baseTile = mapSize / cols;
	for (uint32_t level = 1; level < mipLevels; ++level) {
		// 级间边（`evssm_moments_chain`）：本循环圈数 = 构造期申报的应发次数
		sync.emit(cmd, RgSyncEdgeId::evssmMomentsChain);
		std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		std::array<vk::ShaderEXT, 1> handles = {downShaders[level - 1]};
		cmd.bindShadersEXT(stages, handles);
		// 指定初始化器 = 同上（字段名以生成物为准：baseTileTexels，本地短名 baseTile）
		const EvssmDownPush push{.level = level, .cols = cols, .baseTileTexels = baseTile};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		const uint32_t dstTile = baseTile >> level;
		cmd.dispatch((dstTile + 7u) / 8u, (dstTile + 7u) / 8u, cols * cols);
	}

	// 收尾的矩图 General → ShaderReadOnly 布局转换与 compute→light 依赖由图在 light pass
	// 之前发出（light 的 evssm_moments sampleRead 输入）；本模块不再发跨 pass 边。
}

}  // namespace Knodax
