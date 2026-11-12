module;
#include <fmt/format.h>
#include <vulkan/vulkan.h>

module rtgi_nrd_external:impl;

import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import scene_data;
import render_target_cache;
import render_graph;
import compute_registry;
import shader;
import nrd_backend;
import compute_push_types_generated;
import rtgi_nrd_external;

namespace RGL {

namespace {

/** NRD 外部尾统一抛错前缀。 */
[[noreturn]] void refuseNrdExternal(const std::string& message) {
	throw std::runtime_error("rtgi nrd_external: " + message);
}

/** 按名取 RT 的默认 view；缺 RT/view = 装配错，当场抛。 */
vk::ImageView findView(RenderTargetCache& rtCache, std::string_view name) {
	auto* rt = rtCache.find(std::string{name});
	if (rt == nullptr || !rt->view)
		refuseNrdExternal(fmt::format("{} RT/view 不在场", name));
	return **rt->view;
}

/** 外部尾大多数 aux 图走 signal 档（RGBA16F）。 */
std::string_view signalFormat() { return kRtgiSignalFormat; }

}  // namespace

RtgiNrdAdapter::RtgiNrdAdapter(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	uint32_t specularSlot, vk::Extent2D renderExtent, bool enabled) {
	if (!enabled)
		return;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	const auto radiance = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdRadianceName);
	const auto guides0 = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdGuides0Name);
	const auto guides1 = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdGuides1Name);
	const auto viewZ = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdViewZName);
	const auto ycocg = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdYCoCgName);
	const auto specYcocg = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdSpecularYCoCgName);
	const auto normalRough = ensureRtgiNrdAuxSlot(rtCache, renderExtent,
		kRtgiNrdNormalRoughnessName, kRtgiNrdNormalRoughnessFormat);
	for (const auto* target : {&radiance, &guides0, &guides1, &viewZ, &ycocg, &specYcocg,
			&normalRough}) {
		if (!*target)
			refuseNrdExternal(fmt::format("RT ensure 失败：{}", target->error().describe()));
	}
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_radiance", HeapSlot{radiance->sampled}},
		{"g_guides0", HeapSlot{guides0->sampled}},
		{"g_guides1", HeapSlot{guides1->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_outViewZ", HeapSlot{viewZ->storage}},
		{"g_outNormalRoughness", HeapSlot{normalRough->storage}},
		{"g_outDiffuseYCoCg", HeapSlot{ycocg->storage}},
		{"g_specular", HeapSlot{specularSlot}},
		{"g_outSpecularYCoCg", HeapSlot{specYcocg->storage}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_nrd_adapter.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: nrd_external adapter half-res {}x{}（resolve 两路 demod → NRD ABI）",
			halfExtent.width, halfExtent.height);
}

void RtgiNrdAdapter::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent, vk::Extent2D renderExtent) {
	halfExtent = sizeExtent;
	const RtgiNrdAdapterPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

RtgiNrdExternal::RtgiNrdExternal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, vk::Extent2D renderExtent,
	bool enabled)
	: device(device), resources(resources), rtCache(rtCache), sceneData(sceneData) {
	if (!enabled)
		return;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	// 四张 ABI 图 + motion 都先 ensure：external 节点在构造期就要拿到 view，而 view 的
	// 生命周期由 RT 缓存管（resize 重建时 view 对象换新；record 每帧重新 find）。
	const auto viewZ = ensureRtgiNrdAuxSlot(rtCache, renderExtent, kRtgiNrdViewZName, signalFormat());
	const auto normalRough = ensureRtgiNrdAuxSlot(rtCache, renderExtent,
		kRtgiNrdNormalRoughnessName, kRtgiNrdNormalRoughnessFormat);
	const auto ycocg = ensureRtgiNrdAuxSlot(rtCache, renderExtent, kRtgiNrdYCoCgName, signalFormat());
	const auto out = ensureRtgiNrdAuxSlot(rtCache, renderExtent, kRtgiNrdExternalOutName, signalFormat());
	const auto specYcocg = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdSpecularYCoCgName);
	const auto specOut = ensureRtgiNrdAuxSlot(rtCache, renderExtent, kRtgiNrdSpecularOutName,
		signalFormat());
	const auto motion = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdMotionName);
	for (const auto* target : {&viewZ, &normalRough, &ycocg, &out, &specYcocg, &specOut, &motion}) {
		if (!*target)
			refuseNrdExternal(fmt::format("RT ensure 失败：{}", target->error().describe()));
	}
	backend = std::make_unique<NrdBackend>(device.getDevice(), device.getPhysicalDevice(),
		resources.getAllocator(), halfExtent);
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: nrd_external REBLUR_DIFFUSE_SPECULAR backend {}x{}（descriptor-set vendor）",
			halfExtent.width, halfExtent.height);
}

RtgiNrdExternal::~RtgiNrdExternal() = default;

void RtgiNrdExternal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& /*groups*/, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	if (sizeExtent != halfExtent) {
		// NRD 不支持 resize（README 明写）：半分辨率网格一变就重建整个后端。重建会丢历史，
		// 下一帧按 CLEAR_AND_RESTART 重开。
		halfExtent = sizeExtent;
		backend.reset();
		backend = std::make_unique<NrdBackend>(device.getDevice(), device.getPhysicalDevice(),
			resources.getAllocator(), halfExtent);
		firstFrame = true;
	}
	const auto& cam = sceneData.nrdCamera();
	NrdFrameParams frame{};
	frame.viewZ = findView(rtCache, kRtgiNrdViewZName);
	frame.normalRoughness = findView(rtCache, kRtgiNrdNormalRoughnessName);
	frame.motion = findView(rtCache, kRtgiNrdMotionName);
	frame.radianceHitDist = findView(rtCache, kRtgiNrdYCoCgName);
	frame.specularRadianceHitDist = findView(rtCache, kRtgiNrdSpecularYCoCgName);
	frame.outputRadianceHitDist = findView(rtCache, kRtgiNrdExternalOutName);
	frame.outputSpecularRadianceHitDist = findView(rtCache, kRtgiNrdSpecularOutName);
	std::memcpy(frame.viewToClip.data(), &cam.viewToClip[0][0], sizeof(float) * 16);
	std::memcpy(frame.viewToClipPrev.data(), &cam.viewToClipPrev[0][0], sizeof(float) * 16);
	std::memcpy(frame.worldToView.data(), &cam.worldToView[0][0], sizeof(float) * 16);
	std::memcpy(frame.worldToViewPrev.data(), &cam.worldToViewPrev[0][0], sizeof(float) * 16);
	frame.cameraJitter[0] = cam.jitter.x;
	frame.cameraJitter[1] = cam.jitter.y;
	frame.cameraJitterPrev[0] = cam.jitterPrev.x;
	frame.cameraJitterPrev[1] = cam.jitterPrev.y;
	frame.resetHistory = firstFrame || !cam.historyValid;
	// 场景尺度 < 1e3；远于 1e4 的像素一律视为天空（adapter 对无效 texel 写 65504）。
	frame.denoisingRange = 1.0e4f;
	backend->record(cmd, frame, frameSlot);
	frameSlot = 1u - frameSlot;
	firstFrame = false;
	// 🔴 恢复 descriptor-heap 模式：NRD 后端用经典 `vkCmdBindDescriptorSets`，而它之后的
	// adapter/unpack/图尾其余 pass 全部走 VK_EXT_descriptor_heap。Vulkan 的两种描述符模式
	// 在同一命令缓冲里互斥（VUID-vkCmdDispatch-None-11308，实测 VVL 连报 adapter/unpack 的
	// 全部 binding）——这里把主渲染路径的 heap 重新绑上，后面的 pass 才回到出厂模式。
	const auto& heap = resources.getDescriptorHeap();
	vk::DeviceAddressRangeEXT heapRange{heap.getGpuAddress(), heap.getHeapSize()};
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(
		heapRange, resources.getReservedRangeOffset(), resources.getReservedRangeSize()));
	const auto& samplerHeap = resources.getSamplerHeap();
	vk::DeviceAddressRangeEXT samplerRange{samplerHeap.getGpuAddress(), samplerHeap.getHeapSize()};
	cmd.bindSamplerHeapEXT(vk::BindHeapInfoEXT(
		samplerRange, 0, resources.getSamplerReservedRangeSize()));
}

RtgiNrdExternalUnpack::RtgiNrdExternalUnpack(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t albedoSlot, uint32_t metalroughSlot,
	vk::Extent2D renderExtent, bool enabled) {
	if (!enabled)
		return;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	const auto nrdOut = ensureRtgiNrdAuxSlot(rtCache, renderExtent, kRtgiNrdExternalOutName,
		kRtgiSignalFormat);
	const auto nrdSpecOut = ensureRtgiNrdAuxSlot(rtCache, renderExtent, kRtgiNrdSpecularOutName,
		kRtgiSignalFormat);
	const auto diffuse = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdDiffuseName);
	if (!nrdOut)
		refuseNrdExternal(fmt::format("{} RT ensure 失败：{}", kRtgiNrdExternalOutName,
			nrdOut.error().describe()));
	if (!nrdSpecOut)
		refuseNrdExternal(fmt::format("{} RT ensure 失败：{}", kRtgiNrdSpecularOutName,
			nrdSpecOut.error().describe()));
	if (!diffuse)
		refuseNrdExternal(fmt::format("{} RT ensure 失败：{}", kRtgiNrdDiffuseName,
			diffuse.error().describe()));
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_nrdDiffuse", HeapSlot{nrdOut->sampled}},
		{"g_nrdSpecular", HeapSlot{nrdSpecOut->sampled}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_out", HeapSlot{diffuse->storage}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_nrd_external_unpack.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: nrd_external unpack half-res {}x{}（双路 YCoCg → 线性 L；diff sampled {} / "
			"spec sampled {} / out storage {}）", halfExtent.width, halfExtent.height,
			nrdOut->sampled, nrdSpecOut->sampled, diffuse->storage);
}

void RtgiNrdExternalUnpack::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent, vk::Extent2D renderExtent) {
	halfExtent = sizeExtent;
	const RtgiNrdExternalUnpackPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace RGL
