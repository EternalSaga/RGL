/**
 * water_pass —— 水面 v0 的 compute 节点体（kdxframe，门 `water.enabled`）。
 *
 * ## 它做什么
 *
 * 绑定 `water.comp.spv` 的 shader object + 色输入 / depth / water_out storage / water_hist
 * 历史 + scene data 子区（header / SSR / TAA / water）+ 灯数组 + 环境 cubemap（resource heap）
 * 与 sky sampler（sampler heap），每帧填 `WaterPush`（尺寸 + 确定性波纹时间 + 静水历史门）
 * 并发 dispatch。
 * 图侧负责 pass 位置、附件、布局转换与 dispatch 组数；本模块只录自己的 dispatch。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false`（出厂默认）时构造函数一个 Vulkan 调用都不发：不 ensure water_out RT、
 * 不取槽、不建 shader object。图里也没有这条 pass（`planWater` 只在 water 特性生效时插），
 * 所以出厂图逐位不变是构造性的，不是"建了但每帧不录"。
 *
 * ## 与图侧的契约
 *
 *  · pass state = `kWaterState`（`ComputeRegistry` 条目名）；
 *  · 输出 `water_out` 的 `storageImageWrite`（图侧附件与 `ensureWaterOutSlot` 同一份规格）；
 *  · 输入 = tonemap 的**当前色输入**（后处理链链头产物：scene_hdr / ssr_applied / taa_out /
 *    ao_applied，由装配层按同一个图事实解析后把堆槽传进来）+ `depth` 的 `sampleRead` +
 *    `water_hist` 历史 `sampleRead`（帧末 `water_commit` blit 从 water_out 写回）；
 *  · dispatch = imageExtent，`sizeFrom = water_out`，workgroup = 8×8×1（shader 同值）。
 *
 * ⚠ 色输入槽是**创建期烘死**的（binding → 固定 heap 槽）。运行期在图编辑器里改后处理链
 * 不会重建本节点体 ⟹ 槽号可能与图上新的输入名脱钩（与 `ao_apply` 基础条目同一类边界；
 * P1-E1 不扩 compute 条目变体）。启动期配置矩阵是这条契约的验证面。
 *
 * ## 时间
 *
 * 波纹时间 = 引擎帧号 / 60 秒（`push.time`，E3 起接上）：同一 `--start-frame` 跨进程逐位
 * 可复现（不读墙钟），交互时随帧号连续推进。帧号由 `setFrameContext` 从 FrameDrawList 取。
 */

export module water_pass;

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 + compute access log + 深度采样槽）
import scene_data;            // SceneDataService（headerSlot / waterSlot / ssrSlot / taaSlot）
import environment;           // Environment（env cubemap 槽 + sky sampler 槽）
import frame_draw_list;       // FrameDrawList（逐帧帧号 → 确定性波纹时间）
import render_target_cache;   // RenderTargetCache（water_out 双槽）
import render_graph;          // kWaterOutName / ensureWaterOutSlot / ensureWaterHistorySlot / RgPassPlan
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // WaterPush

namespace Knodax {

/**
 * 水面 v0 的 compute 节点体。
 *
 * 资源全部借自既有缓存/服务：色输入采样槽（调用方解析，= tonemap 当前色输入）、depth 采样槽
 * （Resources）、`water_out` 的 sampled+storage 双槽（装配层 ensure）、`water_hist` 历史
 * 采样槽（本类构造期 ensure）、scene data 的 header/SSR/TAA/water 子范围槽。析构只毁自己的
 * shader object。
 */
export class WaterPass final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 / access log / 深度采样槽 / 灯数组槽）
	 * @param env          环境服务（预滤波 cubemap 槽 + sky sampler 槽；未上传时回落槽 0）
	 * @param rtCache      RT 缓存（water_out 双槽 / water_hist 历史槽）
	 * @param sceneData    scene data 服务（binding 22 头区 + 31 SSR + 53 水面参数 + 30 TAA 参数）
	 * @param colorSlot    色输入的 SAMPLED_IMAGE 堆槽 = 图里 water pass 读的那张附件
	 *                     （tonemap 的当前色输入；由装配层按与 tonemap 条目同一个图事实解析）
	 * @param taaBaseSpace 色输入是否 TAA 基空间（图事实 taaDecorated；决定 c_t 对齐与静水历史累积）
	 * @param renderExtent 全分辨率渲染网格（water_out 与 push 的尺寸来源）
	 * @param enabled      门位（= WaterTuning.enabled 的创建期值）。false = 首行早退，零设备调用
	 * @throw std::runtime_error 门开时：depth 槽失败 / water_out 槽缺失 / water_hist ensure 失败 /
	 *                           makeMappedCompute 的构造期抛
	 */
	WaterPass(DeviceContext& device, Resources& resources, Environment& env,
		RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t colorSlot,
		bool taaBaseSpace, vk::Extent2D renderExtent, bool enabled);

	/**
	 * 取本帧帧号（确定性波纹时间 = frameId / 60 秒；固定 --start-frame 可复现）并判定
	 * 水面时域累积门：相机静止 + 历史有效 + 静水档（波速或法线强度为 0）才与上一帧
	 * `water_hist` 混合；首次进入累积档只写本帧（不混旧历史），下一帧起才混。
	 */
	void setFrameContext(const FrameDrawList& list) override {
		frameId = list.frameId;
		const auto& wv = list.sceneData.waterView;
		const bool staticWaves = wv.z == 0.0f || wv.w == 0.0f;
		const bool canAccumulate = taaBaseSpace && list.cameraStatic
			&& list.temporalHistoryValid && staticWaves;
		blendHistory = canAccumulate && prevAccumulating;
		prevAccumulating = canAccumulate;
	}

	/**
	 * 录一次 dispatch。线程/相位 = 图 pass 循环内、图属附件 barrier 之后、任何 render pass 之外。
	 * @param cmd         本帧命令缓冲
	 * @param pass        编译 pass 计划（本实现不读）
	 * @param groups      逐轴组数（执行器按 sizeFrom = water_out 的 extent 与 8×8×1 算好）
	 * @param sizeExtent  本帧 water_out 的 extent（= 全分辨率；越界守卫/uv 归一化）
	 * @param renderExtent 本帧渲染网格（v0 与 sizeExtent 同值，保留参数名与接口一致）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** water.comp 的 compute shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 全分辨率输出尺寸（构造期定；resize 由执行器重新构造本类）。 */
	vk::Extent2D extent{};
	/** 本帧引擎帧号（setFrameContext 注入；只用于确定性波纹时间）。 */
	uint32_t frameId = 0;
	/** 色输入是否为 TAA 基空间（图事实 taaDecorated）：是则深度重建/反射采样按 c_t 对齐到基网格。 */
	bool taaBaseSpace = false;
	/** 本帧是否把当前输出与上一帧 water_hist 混合（静止相机 + 静水档 + 历史有效）。 */
	bool blendHistory = false;
	/** 上一帧是否处于可累积档：首次进入只写本帧，防止把旧历史拖进来。 */
	bool prevAccumulating = false;
};

namespace {

/** 静水档历史混合权重：0.98 ⇒ 时间常数 ≈50 帧（0.83s），16 相位抖动残差压到 1/20 以下。 */
inline constexpr float kHistoryWeight = 0.98f;

/** 装配失败统一出口（消息前缀点名本门，与同层节点体各带自己前缀同一条纪律）。 */
[[noreturn]] void refuseWater(std::string message) {
	throw std::runtime_error("water: " + std::move(message));
}

}  // namespace

WaterPass::WaterPass(DeviceContext& device, Resources& resources, Environment& env,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t colorSlot,
	bool taaBaseSpace, vk::Extent2D renderExtent, bool enabled) : taaBaseSpace(taaBaseSpace) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零设备调用）。出厂图逐位不变由这条
	// 构造性保证：图里也没有 water pass（planWater 只在 water 特性生效时插）。
	if (!enabled)
		return;
	extent = renderExtent;

	// depth 采样槽：与 ao/velocity/taa/ssr 同一份 ensureDepthSampleSlot（幂等）。
	auto depthSlot = resources.ensureDepthSampleSlot();
	if (!depthSlot)
		refuseWater("深度采样槽分配失败：" + depthSlot.error().describe());
	// water_out：assembleHdrAoChain 已 ensure（它要先拿 sampled 槽烘 tonemap_water 条目），
	// 本类只取 storage 槽——重复 ensure 会多一条同样的启动日志，且把「谁负责建 RT」变成两处。
	auto waterStorage = rtCache.storageSlot(std::string{kWaterOutName});
	if (!waterStorage)
		refuseWater("water_out 没有 STORAGE_IMAGE 槽（assembleHdrAoChain 必须先于 WaterPass 构造）");
	auto waterHistSlot = ensureWaterHistorySlot(rtCache, renderExtent);
	if (!waterHistSlot)
		refuseWater("water_hist RT 创建失败：" + waterHistSlot.error().describe());

	// binding 变量名 → 堆槽：号查 compute_bindings_generated，不手抄。
	// 资源堆：输出/深度/色输入 + scene data 子区（头区 22 / SSR 31 / 水面 53）+ 灯数组 24
	// （pbr::shadeLight 高光读主方向光；SPV 声明即映射）+ 环境 cubemap（未上传回落槽 0）。
	// sampler 堆：sky sampler（binding 5，预滤波 mip 的唯一入口；未上传回落槽 0）。
	auto sceneField = resources.ensureSceneRadianceFieldSlots();
	if (!sceneField)
		refuseWater("场景辐亮度场槽分配失败：" + sceneField.error().describe());
	if (auto shadowSlots = resources.ensureStaticPointShadowFallback(); !shadowSlots)
		refuseWater("静态点光阴影占位槽分配失败：" + shadowSlots.error().describe());
	const uint32_t lightSlot = resources.forwardLightSlot();
	const auto* envAsset = env.get();
	const uint32_t envMapSlot = envAsset != nullptr ? envAsset->heapSlot : 0u;
	const uint32_t envSamplerSlot = envAsset != nullptr
		? env.ensureSkySampler(envAsset->mipLevels) : 0u;
	const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
		{"g_sceneColor", HeapSlot{colorSlot}},
		{"g_depth", HeapSlot{*depthSlot}},
		{"g_waterOut", HeapSlot{*waterStorage}},
		{"g_waterHist", HeapSlot{*waterHistSlot}},
		{"envMapL", HeapSlot{envMapSlot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"lightArray", HeapSlot{lightSlot}},
		{"sceneSsr", HeapSlot{sceneData.ssrSlot()}},
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
		{"sceneWater", HeapSlot{sceneData.waterSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
		// C3d：统一场景镜面场（binding 75..80；water 经 pbr/specular_field 声明）。
		{"sceneSpecularAtlas", HeapSlot{sceneField->atlas}},
		{"sceneFieldHeader", HeapSlot{sceneField->header}},
		{"sceneFieldProbes", HeapSlot{sceneField->probes}},
		{"sceneFieldFallback", HeapSlot{sceneField->fallback}},
		{"sceneSpecularAtlas1", HeapSlot{sceneField->atlas1}},
		// 静态点光阴影图集（pbr 经 static_point_shadow 声明；本 pass 用不到时仍须有 mapping）。
		{"staticPointShadowAtlas", HeapSlot{resources.staticPointShadowAtlasSlot()}},
		{"staticPointShadowMeta", HeapSlot{resources.staticPointShadowMetaSlot()}},
	};
	const std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplerBindings{
		{"envSamplerL", HeapSamplerSlot{envSamplerSlot}},
		{"sceneSpecularSampler", HeapSamplerSlot{sceneField->sampler}},
		{"staticPointShadowSampler", HeapSamplerSlot{resources.staticPointShadowSamplerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(), "generated_shaders/water.comp.spv",
		bindings, samplerBindings, resources.getDescriptorHeap().getDescriptorSize(),
		resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
}

void WaterPass::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	if (!shader)
		return;  // 门关兜底（正常路径构造函数已早退，图里也没有这条 pass）
	const WaterPush push{
		.width = sizeExtent.width,
		.height = sizeExtent.height,
		// 确定性波纹时间 = 引擎帧号 / 60（固定 60Hz 动画时钟，不读墙钟）：同一 --start-frame
		// 跨进程逐位复现，交互时随帧号连续演进。1/60 是动画时钟带宽常数，不是画质旋钮。
		.time = static_cast<float>(frameId) * (1.0f / 60.0f),
		// pad 作「色输入 = TAA 基空间」标志（1）：water shader 据此把深度重建和
		// 反射命中采样按 TAA 内容位移 c_t 对齐到基网格（TAA 关 / FSR 抖动档恒 0）。
		.pad = taaBaseSpace ? 1.0f : 0.0f,
		// flags bit0 = 本帧与 water_hist 混合（静止相机 + 静水档）；historyWeight = 历史权重。
		.flags = blendHistory ? 1u : 0u,
		.historyWeight = kHistoryWeight,
		.pad1 = 0.0f,
		.pad2 = 0.0f,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace Knodax
