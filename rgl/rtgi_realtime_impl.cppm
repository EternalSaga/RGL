module;
#include <fmt/format.h>  // 抛错消息与启动行（rtgi_realtime 的接口 unit 不碰 fmt，这里带）
module rtgi_realtime:impl;

/**
 * `RtgiRealtime` 的实现分区（接口 unit 因此不含 raii 成员之外的任何装配细节；先例
 * `rtgi_bake:impl` / `rtgi_probe:impl` 的 pImpl 形态，本类成员太少不值得再套一层 Impl）。
 *
 * 拆成接口 + 实现两个 unit 的实际收益 = 编译并行度与 BMI 体积：接口 unit 被 `main:scene`
 * import，把 `makeMappedCompute` 的装配体（要拉进 `shader` 的全套 RenderPipeline 声明）
 * 留在实现 unit 里，接口侧只看见一个类声明。
 */
import rtgi_realtime;
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kRtgiSignal* / kRtgiTracePassName + resolvedRtExtent + resolveRgFormat
import scene_data;
import rtgi_bake;
import env_sh;   // kSkyTableBaseFaces / kSkyTableCellsPerBase
import shader;
import compute_registry;
import compute_push_types_generated;  // RtgiTracePush

namespace RGL {

namespace {

/**
 * `rtgi_trace` 的射线远界**占位值**（米）。
 *
 * 🔴 这不是一个调定值，是一个待还的债：正确来源是场景包围半径（`SceneBounds.radius` —— SSR 的
 * `maxDistance` 就是它导出的，见 `scene_data.cppm` 的 kSceneDataSsrParams 区）或配置键。
 * 写死一个"足够大"的数在本刀无害（远界只影响追空射线的遍历深度；bistro 的 87% miss 是"朝天"
 * 而不是"穿场景"），但它有两个已知后果，接消费者之前必须处理：
 *  ① 大场景里 tMax < 真实可见距离时漏掉近处几何（GI 偏暗且无声）；
 *  ② 小场景里白遍历（本场景 scale=0.01，1000 米意味着几乎所有 miss 射线都遍历完整条 BVH）。
 * 第 ② 条**会污染本刀的读数**（毫秒数偏高），所以报告里必须带上它——宁可读数偏保守，
 * 不要拿一个"看起来更快"的数去定预算。
 */
constexpr float kRtgiTraceTMaxPlaceholder = 1000.0f;

/** 装配失败统一构造。 */
[[noreturn]] void refuseRtgiRealtime(std::string message) {
	throw std::runtime_error(fmt::format("rtgi realtime: {}", std::move(message)));
}

}  // namespace

RtgiRealtime::RtgiRealtime(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, RtgiBake& bake,
	uint32_t depthSlot, uint32_t normalSlot, vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（**零分配、零 shader object、零日志**）。出厂四枚截图锚逐位不变由这条
	// 构造性保证，不是靠"建了但每帧不录"——后者仍会领堆槽、仍会 ensure RT，那已经改了设备形态。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 半分辨率口径 = **与执行器逐帧装配同一个函数**（resolvedRtExtent：独立 extent 优先，
	// 否则 scaleRtExtent(base, scale)）。两处各写一份 floor = 每帧 RT 重建（尺寸永远对不上缓存），
	// 那条教训原文在 scaleRtExtent 的头注释里。传 {0,0} = 走跟随档。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输出 RT：必须与执行器 `ensureOffscreenAttachments` 的规格**逐项一致** ──
	// 那份规格 = aspect eColor + storageImage=true + 描述符清单里**一个全图 SAMPLED_IMAGE 项**，
	// STORAGE_IMAGE 项由 `RenderTargetCache::ensure` 的规格归一化追加在**末尾**（见
	// withStorageDescriptor）。启动期与逐帧两份规格只要项数或顺序不同，`checkSpec` 的项数对账
	// 就当场报漂移（首建 2 项、后续 1 项）——那是**要的**响亮失败，别去绕它。
	const std::string outName{std::string{kRtgiSignalName}.c_str()};
	const vk::Format outFormat
		= resolveRgFormat(std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	RtAttachmentSpec spec{};
	spec.aspect = vk::ImageAspectFlagBits::eColor;
	spec.storageImage = true;
	spec.descriptors.push_back(RtDescriptorSpec{
		.range = vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
		.heapSlot = std::nullopt,
	});
	if (auto rt = rtCache.ensure(outName, halfExtent, outFormat, spec); !rt)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiSignalName, rt.error().describe()));
	// 输出槽 = **STORAGE_IMAGE** 那枚（不是采样槽！eGeneral 布局）。nullopt = 规格里没 storage 项
	// = 上面那份 spec.storageImage 被改了，或缓存里存着一条同名不同规格的老条目。
	auto outSlotOpt = rtCache.storageSlot(outName);
	if (!outSlotOpt)
		refuseRtgiRealtime(fmt::format(
			"{} RT 没有 STORAGE_IMAGE 槽（RtAttachmentSpec::storageImage 没生效？）",
			kRtgiSignalName));
	outSlot = *outSlotOpt;

	// ── ② 借来的输入槽：烘焙的 TLAS / 颜色表 / 天空两张表 ──
	// nullopt = 门关 / 从未 run / 烘焙失败。装配层已经先查过一次并抛，这里是第二道（本构造函数
	// 的契约是"门开就必须成功，否则抛"，不许拿 0 号槽去烘 shader object）。
	const auto slots = bake.traceSlots();
	if (!slots)
		refuseRtgiRealtime(
			"traceSlots() 无值——烘焙没跑或失败（rtgi.enabled=false？RtgiBake::run 返回 Error？"
			"实时 trace 复用烘焙持有的 TLAS/颜色表/天空表，烘焙不在场则本 pass 无从装配）");

	// ── ③ shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 8 条。`import scene` 还声明了 27/28/29/30/31/32/35 六枚 ConstantBuffer，
	// 但未被引用即被死代码消除（实测 spirv-dis 只有 0..6 + 22）⟹ 不给它们烘 mapping
	// （先例逐字 = gpu_cull_impl 的"scene.slang 随 import 带进来的其余声明未被引用、不进 SPV"）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slots->tlas}},
		{"g_colors", HeapSlot{slots->colors}},
		{"g_skyCells", HeapSlot{slots->skyCells}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_out", HeapSlot{outSlot}},
		{"g_skyBase", HeapSlot{slots->skyBase}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_trace.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime trace half-res {}x{} / workgroup 8x8 / output slot {}"
			"（1 ray/pixel，**不接消费者**；门关 = 本行不出现）",
			halfExtent.width, halfExtent.height, outSlot);
}

void RtgiRealtime::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 门关 = 本对象从未注册进 ComputeRegistry ⟹ 本函数不可能被调到（图里也没有这条 pass）。
	// 这里不解引用空 optional 的"防御性早退"不写：写了就把「注册了却没 shader」这个真 bug
	// 静默成「pass 跑了但什么都没发」= 假绿形态。
	//
	// 🔴 **尺寸逐帧取执行器给的，不许用构造期缓存**：窗口 resize 后半分辨率 RT 会重建，
	// 若 push 里还是启动期的 640×360/fullW，长大时新像素被越界守卫早退（未初始化 texel），
	// 缩小时守卫反而放行越界写。执行器算 dispatch 组数用的是本帧 extent，这里必须吃同一份
	// （两个真相源 = 组数按新尺寸、守卫按旧尺寸 —— 正是这类漂移最典型的形态）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RtgiTracePush push{
		.frameIndex = frameIndex,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		.tMax = kRtgiTraceTMaxPlaceholder,
		// 天空表形状由 CPU 传（着色器里不许有第二份几何常数，同烘焙那条纪律）——唯一真相源
		// = env_sh.cppm，改细分级数只改那一处，烘焙与实时同时跟着走。
		.skyBaseCount = kSkyTableBaseFaces,
		.skyCellsPerBase = kSkyTableCellsPerBase,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom 附件自己的 extent 与申报的 workgroup 现算）——本模块不再算
	// 第二遍，否则"半分辨率到底几组"就有两个真相源（computeDispatchGroups 的口径含 z 轴恒 1
	// 与"任何轴至少 1 组"两条，抄一遍就会少抄一条）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

}  // namespace RGL
