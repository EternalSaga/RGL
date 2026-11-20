module;
#include <fmt/format.h>  // 抛错消息与启动行（接口 unit 不碰 fmt，这里带）
module rtgi_wet_spec_filter:impl;

/**
 * `RtgiWetSpecFilter` 的实现分区（接口 unit 因此不含 raii 成员之外的装配细节；
 * 先例逐字 = `rtgi_nrd:impl` / `rtgi_nrd_external:impl` / `rtgi_realtime:denoise`）。
 *
 * 拆成接口 + 实现两个 unit 的实际收益与它们同一条：接口 unit 被 `main:gi` import，把
 * `makeMappedCompute` 的装配体（要拉进 shader 工厂的全套声明）留在实现 unit 里。
 */
import rtgi_wet_spec_filter;
import rlstd;
import rlvk;
import rllogger;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;
import compute_registry;
import shader;
import compute_push_types_generated;  // RtgiWetSpecFilterPush（反射生成物）

namespace RGL {

namespace {

/** 装配失败统一构造（前缀点名本门，理由 → 接口 unit 头注释那条 🔴）。 */
[[noreturn]] void refuseWetSpecFilter(std::string message) {
	throw std::runtime_error(fmt::format("rtgi wet_spec_filter: {}", std::move(message)));
}

}  // namespace

RtgiWetSpecFilter::RtgiWetSpecFilter(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
	vk::Extent2D renderExtent, uint32_t step, bool firefly, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），逐字同链上其余节点体
	// （"出厂逐位不变"的构造性保证，不是"建了但旁路"）。
	if (!enabled)
		return;
	// 步长在**这里**只落地、不解释：值域（≥ 1 的整数）在解析期点名拒绝
	// （`runtime_config_failfast.cppm::readRtgiDenoiseBlock`），本层再夹一次就是第二份判点，
	// 而且会把"配置写着 0 而实际跑 1"这种错吞掉（扫参表里那一列记的就不再是请求的档）。
	this->step = step;
	// 火点门位同样**只落地、不解释**：蕴含（`wet_spec_firefly` 需要 `wet_spec_filter`）在解析后的
	// 装配前置里点名拒（`main_graph.cppm::requireWetSpecFilterRelations`），阈值与窗口住 shader。
	// 本类不判"能不能跑"——它被构造出来就已经在图里了。
	this->firefly = firefly;
	// 半分辨率口径 = **与执行器逐帧装配同一个函数**（`resolvedRtExtent`），且与 pack / temporal /
	// à-trous / unpack **同一对** halfW/halfH：不同口径的话，尾部一列/一行会静默留在上一帧的值里
	// （storage image 不逐帧清），而那条"非湿面逐位不变"的反向判据会红在错误的位置。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 两张输入（spec 三轮的输出 + pack 写的权重）：取**采样**槽 ──
	// 🔴 两枚都**必须按名领**（不是"顺手用同一枚"）：权重那张的写者是 pack、spec 那张的写者是
	//   à-trous 末轮，指错任一 = 把 radiance 当权重乘进交付，画面照动而 lerp 系数是别的图的内容。
	auto specTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiDiffuseSpecName);
	if (!specTarget)
		refuseWetSpecFilter(fmt::format("{} RT 创建失败（本 pass 的中心格与邻居来源）：{}",
			kRtgiDiffuseSpecName, specTarget.error().describe()));
	auto wetTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiWetWeightName);
	if (!wetTarget)
		refuseWetSpecFilter(fmt::format("{} RT 创建失败（pack 写的湿面权重，本 pass 的 lerp 系数）：{}",
			kRtgiWetWeightName, wetTarget.error().describe()));

	// ── ② 输出：storage 槽给 g_out，采样槽留给 unpack ──
	// 🔴 名字**必须**走 `rtgiNrdSpecFilteredName(true)`，与图侧那条输入边、与
	//   `RtgiNrdUnpack` 领的那枚采样槽是**同一个返回值**（选择函数只有 `render_graph.cppm` 那一处）。
	//   在这里写第二遍 `kRtgiDiffuseSpecWetName` 编得过，但两侧任一处换名就是"图边指 A 而描述符
	//   指 B"——本仓登记过的静默错，而这次错在**交付路径**上（spec 直接进画面）。
	const auto outName = rtgiNrdSpecFilteredName(/*wetSpecFilter=*/true);
	auto outTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, outName);
	if (!outTarget)
		refuseWetSpecFilter(fmt::format("{} RT 创建失败（本 pass 的输出、unpack 的 specular 输入）：{}",
			outName, outTarget.error().describe()));

	// ── ③ shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 6 条（P4d 之后第五是 `g_out`，2026-11-19 噪点批多第六 = `g_metalrough`）。
	// `import scene` 只用了 octDecode（纯函数），sceneHeader 等
	// ConstantBuffer 未被引用即被死代码消除 ⟹ 不给它们烘 mapping（逐字同 `RtgiAtrous` 的理由；
	// `resolveComputeBindings` 只咬"映射了表里没有的名字"，反向不响，所以多写才是危险的那一侧）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_spec", HeapSlot{specTarget->sampled}},
		{"g_wet", HeapSlot{wetTarget->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_out", HeapSlot{outTarget->storage}},
		// 中心格粗糙度（法向门 σ_eff = σ_n + r⁴，2026-11-19 噪点批）。SPV 无条件声明了 binding 5
		// ⟹ mapping 必须覆盖它（少一条 = 采样一枚从未写入的描述符，VVL 当场红）。本 pass 只在
		// 交付臂存在，所以这一枚**不需要**按门别名，也没有第二枚 push 位（理由 → 接口 unit 那条
		// 构造参数注释）。
		{"g_metalrough", HeapSlot{metalroughSlot}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_wet_spec_filter.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: wet_spec_filter half-res {}x{} / workgroup 8x8 / step {}"
			"（spec sampled slot {} + wet sampled {} + depth {} / normal {} + metalrough {}"
			" → out {} storage slot {}；"
			"邻居权重 = `rtgi_atrous_kernel.slang::rtgiAtrousEdgeWeight`（🔴 与 à-trous **同一个函数**，"
			"不是同一份式子）；权重 0 的格子**原样搬输入**四格全带、不进任何乘式 ⟹ 非湿面/天空逐位"
			"不变这条反向判据的落点就在 shader 那个早退分支；权重 = pack 写的 `.x`"
			"（阈值 = `rtgi_nrd_shape.slang::nrdWetSpecWeight`，Bistro 标定，换资产要重测）；"
			"step={} 来自配置 `rtgi.denoise.wet_spec_step`（结构档，不热载；与 à-trous 的逐轮 step "
			"无关）；本 pass 无跨帧状态 ⟹ 同输入跑两遍逐位同。"
			"P4b（2026-11-19）火点抑制档={}（配置 `rtgi.denoise.wet_spec_firefly`；开 = shader 读 "
			"`rtgi_wet_weight.y`（= 只含 roughness 因子、**不**乘距离门）做全距离 5×5 luma 中值 clamp "
			"中心 + 近/中改截尾均值（丢 luma 最大/最小各 3 个）；关 = 与 P4a 逐位同，`.y` 一次都不读。"
			"⚠ 本档**不改图形态**（附件/pass/绑定一条都不多），所以它只在 shader 里生效",
			halfExtent.width, halfExtent.height, this->step, specTarget->sampled,
			wetTarget->sampled, depthSlot, normalSlot, metalroughSlot, outName,
			outTarget->storage, this->step,
			firefly ? 1 : 0);
}

void RtgiWetSpecFilter::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent, vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同 `RtgiNrdUnpack::record`（构造期缓存在 resize 后就是两个
	// 真相源：守卫按旧尺寸放行越界写，或新像素被早退成未初始化 texel）。
	halfExtent = sizeExtent;
	const RtgiWetSpecFilterPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		// 🔴 与构造期领的那三枚槽同一个值（装配层折一次，本类不再读配置第二次）。
		.step = step,
		// 🔴 P4b 第 6 格：0 = shader 里 `roughWet` 恒 0 ⟹ 中值/截尾两条分支一次都不进
		//   （= P4a 的逐位行为）。它与 `step` 同源于装配层折好的那**一个** gate。
		.firefly = firefly ? 1u : 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace RGL
