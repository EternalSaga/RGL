/**
 * transmission_pass —— 标准透射背景色副本的 compute 节点体（kdxframe，特性
 * `material.transmission` 落图时构造）。
 *
 * ## 它做什么
 *
 * 绑定 `transmission_copy.comp.spv` 的 shader object + 两条描述符（scene_hdr 采样 /
 * transmission_color storage），每帧填 `TransmissionCopyPush`（尺寸）并发 dispatch。
 * 图侧负责 pass 位置、附件、布局转换与 dispatch 组数；本模块只录自己的 dispatch。
 *
 * ## 没透射 = 构造首行早退
 *
 * `enabled = false` 时构造函数一个 Vulkan 调用都不发：不 ensure transmission_color RT、
 * 不取槽、不建 shader object。图里也没有这条 pass（`planMaterialTransmission` 只在
 * `material.transmission` 生效时插），所以默认场景逐位不变是构造性的。
 *
 * ## 与图侧的契约
 *
 *  · pass state = `kTransmissionCopyState`（ComputeRegistry 条目名）；
 *  · 输出 `transmission_color` 的 `storageImageWrite`（图侧附件与
 *    `ensureTransmissionColorSlot` 同一份规格）；
 *  · 输入 `scene_hdr` 的 `sampleRead`；
 *  · dispatch = imageExtent，`sizeFrom = transmission_color`，workgroup = 8×8×1（shader 同值）。
 */

export module transmission_pass;

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 + compute access log）
import render_target_cache;   // RenderTargetCache（scene_hdr / transmission_color 双槽）
import render_graph;          // kSceneHdrName / kTransmissionColorName / RgPassPlan
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // TransmissionCopyPush
import kdxlogger;              // 启动读数：pass 登记（验收日志要能确认 transmission_copy 在场）

namespace Knodax {

/**
 * 透射背景色副本的 compute 节点体。
 *
 * 资源全部借自既有缓存：`scene_hdr` 采样槽（assembleHdrAoChain 已领）、`transmission_color`
 * 的 storage 槽（装配层在 C1 前经 ensureTransmissionColorSlot 领，sampled 槽烘进材质条目）。
 * 析构只毁自己的 shader object。
 */
export class TransmissionCopyPass final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 / access log）
	 * @param rtCache      RT 缓存（scene_hdr 采样槽 + transmission_color 双槽）
	 * @param renderExtent 全分辨率渲染网格（transmission_color 与 push 的尺寸来源）
	 * @param enabled      门位（= 图事实 transmissionDecorated）。false = 首行早退，零设备调用
	 * @throw std::runtime_error 门开时：scene_hdr 采样槽缺失 / transmission_color storage 槽缺失 /
	 *                           makeMappedCompute 的构造期抛
	 */
	TransmissionCopyPass(DeviceContext& device, Resources& resources,
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled);

	/**
	 * 录一次 dispatch。线程/相位 = 图 pass 循环内、图属附件 barrier 之后、任何 render pass 之外。
	 * @param cmd         本帧命令缓冲
	 * @param pass        编译 pass 计划（本实现不读）
	 * @param groups      逐轴组数（执行器按 sizeFrom = transmission_color 的 extent 与 8×8×1 算好）
	 * @param sizeExtent  本帧 transmission_color 的 extent（= 全分辨率；越界守卫）
	 * @param renderExtent 本帧渲染网格（v1 与 sizeExtent 同值，保留参数名与接口一致）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** transmission_copy.comp 的 compute shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 全分辨率输出尺寸（构造期定；resize 由执行器重新构造本类）。 */
	vk::Extent2D extent{};
};

namespace {

/** 装配失败统一出口（消息前缀点名本 pass，与同层节点体各带自己前缀同一条纪律）。 */
[[noreturn]] void refuseTransmissionCopy(std::string message) {
	throw std::runtime_error("transmission_copy: " + std::move(message));
}

}  // namespace

TransmissionCopyPass::TransmissionCopyPass(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零设备调用）。没透射的场景逐位不变由这条
	// 构造性保证：图里也没有 transmission_copy pass（plan 只在特性生效时插）。
	if (!enabled)
		return;
	extent = renderExtent;

	// scene_hdr 采样槽：assembleHdrAoChain 已 ensure；缺失 = 装配时序错。
	auto colorSlot = rtCache.heapSlot(std::string{kSceneHdrName});
	if (!colorSlot)
		refuseTransmissionCopy(
			"scene_hdr 没有 SAMPLED_IMAGE 堆槽（assembleHdrAoChain 必须先于本类构造）");
	// transmission_color storage 槽：装配层在 C1 之前 ensure（sampled 槽烘进材质条目 55，
	// 本类只取 storage 槽）。重复 ensure = 把「谁负责建 RT」变成两处。
	auto storageSlot = rtCache.storageSlot(std::string{kTransmissionColorName});
	if (!storageSlot)
		refuseTransmissionCopy(
			"transmission_color 没有 STORAGE_IMAGE 槽（ensureTransmissionColorSlot 必须先于本类构造）");

	// binding 变量名 → 堆槽：号查 compute_bindings_generated，不手抄。
	const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
		{"g_sceneColor", HeapSlot{*colorSlot}},
		{"g_transmissionColor", HeapSlot{*storageSlot}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/transmission_copy.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("transmission_copy: compute pass 已登记（scene_hdr slot {} → transmission_color "
			"storage slot {}，{}x{}）", *colorSlot, *storageSlot, extent.width, extent.height);
}

void TransmissionCopyPass::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	if (!shader)
		return;  // 门关兜底（正常路径构造函数已早退，图里也没有这条 pass）
	const TransmissionCopyPush push{
		.width = sizeExtent.width,
		.height = sizeExtent.height,
		.pad0 = 0u,
		.pad1 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace Knodax
