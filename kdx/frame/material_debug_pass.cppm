/**
 * material_debug_pass —— A3d-1 材质标定 debug 视图的 compute 节点体（kdxframe；门 =
 * `diagnostics.material_debug != "off"`，图事实 `materialDebugDecorated`）。
 *
 * ## 它做什么
 *
 * 绑定 `material_debug.comp.spv` 的 shader object + 六条描述符（gbuffer_albedo /
 * gbuffer_metalrough / gbuffer_position / depth / material_debug storage / 材质扩展表 binding 54），
 * 每帧填 `MaterialDebugPush`（尺寸 + 视图编码）并发 dispatch。图侧负责 pass 位置、附件、
 * 布局转换与 dispatch 组数；本模块只录自己的 dispatch。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false` 时一个 Vulkan 调用都不发：不 ensure material_debug RT、不取槽、不建
 * shader object。图里也没有这条 pass（`planMaterialDebug` 只在特性生效时插），所以默认
 * 双基线逐位不变是构造性的。
 *
 * ## 与图侧的契约
 *
 *  · pass state = `kMaterialDebugState`（ComputeRegistry 条目名）；
 *  · 输出 `material_debug` 的 storageImageWrite（图侧附件与 `ensureMaterialDebugSlot` 同规格）；
 *  · 输入 = gbuffer_albedo / gbuffer_metalrough / gbuffer_position / depth 的 sampleRead；
 *  · dispatch = imageExtent，`sizeFrom = material_debug`，workgroup = 8×8×1（shader 同值）。
 */

export module material_debug_pass;

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 + compute access log + 深度采样槽）
import scene_data;            // SceneDataService（objectMaterialExtSlot）
import render_target_cache;   // RenderTargetCache（material_debug 双槽）
import render_graph;          // kMaterialDebugAttachmentName / RgPassPlan
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // MaterialDebugPush
import kdxlogger;              // 启动读数：pass 登记

namespace Knodax {

/**
 * 材质标定 debug 视图的 compute 节点体。
 *
 * 资源全部借自既有缓存/服务：G-buffer 采样槽（装配层 `ensureDeferredGBufferSlots` 产物）、
 * depth 采样槽（Resources）、`material_debug` 的 storage 槽（装配层 `ensureMaterialDebugSlot`
 * 领）、材质扩展表（SceneDataService 的 binding 54 子区槽）。析构只毁自己的 shader object。
 */
export class MaterialDebugPass final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 / access log / 深度采样槽）
	 * @param rtCache      RT 缓存（material_debug storage 槽）
	 * @param sceneData    scene data 服务（binding 54 材质扩展表）
	 * @param albedoSlot   gbuffer_albedo 的 SAMPLED_IMAGE 堆槽
	 * @param metalroughSlot gbuffer_metalrough 的 SAMPLED_IMAGE 堆槽
	 * @param positionSlot gbuffer_position 的 SAMPLED_IMAGE 堆槽
	 * @param renderExtent 全分辨率渲染网格（material_debug 与 push 的尺寸来源）
	 * @param viewCode     标定视图编码（0=off；1..4 = diffuse_base/spec_f0/transmission/roughness）
	 * @param enabled      门位（= 图事实 materialDebugDecorated）。false = 首行早退，零设备调用
	 * @throw std::runtime_error 门开时：depth 槽失败 / material_debug storage 槽缺失 /
	 *                           makeMappedCompute 的构造期抛
	 */
	MaterialDebugPass(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, vk::Extent2D renderExtent, uint32_t viewCode, bool enabled);

	/**
	 * 录一次 dispatch。线程/相位 = 图 pass 循环内、图属附件 barrier 之后、任何 render pass 之外。
	 * @param cmd         本帧命令缓冲
	 * @param pass        编译 pass 计划（本实现不读）
	 * @param groups      逐轴组数（执行器按 sizeFrom = material_debug 的 extent 与 8×8×1 算好）
	 * @param sizeExtent  本帧 material_debug 的 extent（越界守卫）
	 * @param renderExtent 本帧渲染网格（与 sizeExtent 同值，保留参数名与接口一致）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** material_debug.comp 的 compute shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 全分辨率输出尺寸（构造期定；resize 由执行器重新构造本类）。 */
	vk::Extent2D extent{};
	/** 标定视图编码（push.view）。 */
	uint32_t viewCode = 0;
};

namespace {

/** 装配失败统一出口（消息前缀点名本 pass）。 */
[[noreturn]] void refuseMaterialDebug(std::string message) {
	throw std::runtime_error("material_debug: " + std::move(message));
}

}  // namespace

MaterialDebugPass::MaterialDebugPass(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t albedoSlot,
	uint32_t metalroughSlot, uint32_t positionSlot, vk::Extent2D renderExtent,
	uint32_t viewCode, bool enabled) {
	if (!enabled)
		return;
	extent = renderExtent;
	this->viewCode = viewCode;
	auto depthSlot = resources.ensureDepthSampleSlot();
	if (!depthSlot)
		refuseMaterialDebug("深度采样槽分配失败：" + depthSlot.error().describe());
	auto storageSlot = rtCache.storageSlot(std::string{kMaterialDebugAttachmentName});
	if (!storageSlot)
		refuseMaterialDebug(
			"material_debug 没有 STORAGE_IMAGE 槽（ensureMaterialDebugSlot 必须先于本类构造）");

	// binding 变量名 → 堆槽：号查 compute_bindings_generated，不手抄。
	const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_depth", HeapSlot{*depthSlot}},
		{"g_materialDebug", HeapSlot{*storageSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(), "generated_shaders/material_debug.comp.spv",
		bindings, resources.getDescriptorHeap().getDescriptorSize(),
		&resources.computeAccessLog()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("material_debug: compute pass 已登记（view={}，{}x{}，storage slot {}）",
			viewCode, extent.width, extent.height, *storageSlot);
}

void MaterialDebugPass::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	if (!shader)
		return;
	const MaterialDebugPush push{
		.width = sizeExtent.width,
		.height = sizeExtent.height,
		.view = viewCode,
		.pad = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace Knodax
