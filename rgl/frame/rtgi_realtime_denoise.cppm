module;
// GMF 归属判据（逐字照 `:impl`）：本分区要 `fmt::format` 拼可归因的装配失败消息，
// 接口 unit 侧一个 fmt 都不碰。
#include <fmt/format.h>
module rtgi_realtime:denoise;

/**
 * 实时 RTGI 链**去噪尾两条节点体**（`RtgiAtrous` ×3 实例 + `RtgiUpsample`）的实现分区。
 * 2026-11-10 第三刀自 `rtgi_realtime:impl` 拆出。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 三条边界叠在这里，任一条单独都够：
 *  ① **数据流方向 / 生命周期阶段**：留在 `:impl` 的是**生产段**四类（trace / skynee /
 *     temporal / history_fix），它们的产物是 `rtgi_fixed` / `rtgi_fixed2`；本分区是**去噪尾**
 *     两类，消费那两个附件、产出 `rtgi_diffuse_full` 给 light/transparent。方向相反，
 *     中间隔着一条**已经定稿的契约**（「m1 是 L、m2 是它的二阶矩」）。
 *  ② **失效形态不同轴**：生产段的错是「采样/方差/先验/NEE/历史判据错」（GI 能量偏、噪、
 *     去遮挡处糊）；本分区的错是「核半径 / 半→全坐标映射 / **输入图选错**」（边缘糊、GI 平移
 *     半像素、描述符指 A 而图边指 B）。两类没有一条重合。
 *  ③ **本刀改的正是这条边界**：第三刀把 à-trous 的 `g_m2` 从 `rtgi_fixed2` 换成 temporal 的
 *     `rtgi_nrd_accum2`，即"去噪尾读生产段哪张图"这件事第二次被改（第一次是第二刀的 m1）。
 *     而生产段四类一个字没动。
 * ⚠ 触发拆分的实测读数：`rtgi_realtime_impl.cppm` 拆前 **484/500** 代码行（本刀加 m2 选槽
 *     与两个 helper 之前是 457），再混住即超线。上限不是要绕的，是要找缝的（先例 =
 *     `:decorate_rtgi` / `:decorate_rtgi_nrd` 那两次按"链段"拆，与本分区是同一条边界在
 *     图侧与节点体侧的各一半）。
 *
 * ## 为什么是**实现分区**（`module`）而不是接口分区
 *
 * 逐字照 `rtgi_realtime:impl`：六个类的**声明**全住主接口 `rtgi_realtime.cppm`（外部消费者 =
 * `main:gi`），本分区只带它们的**定义**；`refuseRtgiRealtime` 从 `:detail` 拿（两个兄弟分区
 * 共用，先例 = `render_graph:decorate_helpers`）。公开面一个名字都没多。
 *
 * 🔴 **拆区那一步是纯搬移**：本文件 511..778 行逐字搬自 `:impl`，函数体、注释、判据一字未改
 *   （非注释行多重集差 0，证明见第三刀的任务报告）。⚠ 那句"一字未改"只描述**拆区那一步**，
 *   不是描述本文件的现状——第四刀在下面动过（见下）。
 *
 * ## 第四刀（2026-11-10，只改格式，本分区跟着简化）
 *
 * `rtgi_nrd_accum2` / `rtgi_nrd_hist2` 从 rgba16f 改回 `kRtgiMomentFormat`（rgba32_sfloat，
 * 与源 `rtgi_fixed2` 同精度；fp16 上限 65504 装不下天空 L~400 的 L²≈1.6e5）。本分区的连带
 * 变化是**减法**：à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` / 门开 `rtgi_nrd_accum2`）从此
 * **同格式** ⟹ `ensureAtrousInputSlots` 的 `m2IsMomentFormat` 分叉参数删除、三枚输入收成
 * 「signal 档两枚按名走 `ensureRtgiAtrousSlot` + moment 档一枚走 `ensureRtgiNrdMomentSlot`」。
 * 「两档只差名字」这件事从此由格式常量相同**保证**，不再靠注释——**判据少了一个自由度**。
 */
import rtgi_realtime;
import :detail;   // refuseRtgiRealtime（与 :impl 共用，2026-11-10 拆区）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kRtgi* / kRtgiNrd* + resolvedRtExtent + kRtgiAtrousStages
                     // + ensureRtgiAtrousSlot / ensureRtgiFixedSlot / ensureRtgiNrdMomentSlot
                     // + ensureRtgiDiffuseFullSlot
import scene_data;
import shader;
import compute_registry;
import compute_push_types_generated;  // RtgiAtrousPush / RtgiUpsamplePush（反射生成物）

namespace RGL {

// ── rtgi_atrous0/1/2 的节点体（去噪第一刀）──────────────────────────────────────────

namespace {

/**
 * à-trous 第 `round` 轮的**三枚输入读哪三张图**（纯决定，不发 Vulkan 调用）。
 *
 * ## 为什么这是一条缝（抽函数的判据 = 职责，不是"构造函数太长了"）
 *
 * 构造函数的工作是「烘 shader object + 填 push + 发 dispatch」；而「这一轮到底读哪三张图」是
 * **另一个问题**，它有自己的一条不变式与一种独立的失效形态：
 *  ① 不变式 = 三枚**同进同退**（门开就三枚一起换到 nrd 尾的图上，门关就三枚一起留在旧图上）。
 *     第三刀之前这条不变式是**断的**（m1 换、m2 不换），症状不是崩溃而是白墙逐像素 p99
 *     0.789→1.598——à-trous 算 `var = max(0, m2 − m1²)`，两条矩来自不同口径。摊在构造函数里
 *     的三个分元算子**表达不了**"必须一起"，收成一个函数的三个返回值才表达得了。
 *  ② 失效形态 = 绑错图。不响亮：描述符指 A 而图边指 B，画面照动、compile 照过、VVL 照静默。
 *     （第四刀起"绑错规格档"这一类**结构性消失**了，见下面 m2 那一条。）
 *
 * ## 三枚各自的口径
 *
 *  - `m1`：门关 = `rtgi_fixed`（生产段一阶矩，rgba16f）；门开 = `rtgi_nrd_accum`（temporal 的
 *    一阶矩输出）。⚠ 不是 pack 的 radiance——空间滤波要吃**已经过时域复用**的那一份（与
 *    `restir_spatial` 读 temporal 输出而非 init 输出同一条判据方向）。
 *  - `m2`：门关 = `rtgi_fixed2`；门开 = `rtgi_nrd_accum2`（temporal 的二阶矩输出，第三刀起）。
 *    为什么必须与 m1 一起换：à-trous 算 `var = max(0, m2 − m1²)`，两条矩来自不同口径就是第三刀
 *    要修的病（门开白墙逐像素 p99 0.789→1.598）。
 *    🔴 **两档同格式**（都是 `kRtgiMomentFormat` = rgba32_sfloat）：本图存的是 **L²+var**，
 *    天空 L~400 时 L² ≈ 1.6e5 超过 fp16 上限 65504，所以 accum2 必须与它的源 fixed2 同档
 *    （第四刀，理由全文见 `kRtgiNrdAccum2Name` 声明处）。这条同格式的**推论**是：领槽只需一个
 *    `ensureRtgiNrdMomentSlot` 按名参数化，第三刀那个 `m2IsMomentFormat` 分叉参数整个删除
 *    ——**"两档只差名字"这件事由格式常量相同保证，而不是由注释保证**。
 *  - `prev`：round 1/2 恒是上一轮输出（接线表给的）。round 0 门关 = `rtgi_fixed`、门开 =
 *    `rtgi_nrd_accum`（**与 m1 同图**）：shader 用 m1 算中心亮度 `lumaC`、用 prev 取中心/邻居
 *    颜色 `cQ`，中心 tap 的亮度项是 `exp(-(luma(cQ)-lumaC)²/2σ²)`；只换 m1 不换 prev 会让中心
 *    tap 被一个本不该存在的亮度差压掉 ⟹ 整图变暗（实测 p50 58.5→33.4）。
 */
struct AtrousInputNames {
	std::string_view m1;
	std::string_view m2;
	std::string_view prev;
};

/** 上面三条口径的**唯一实现点**（纯映射、可 constexpr；门关三枚全指旧尾，门开全指 nrd 尾）。 */
constexpr AtrousInputNames atrousInputNames(std::string_view stagePrevName, bool nrdShape) {
	if (!nrdShape)
		return {kRtgiFixedName, kRtgiFixed2Name, stagePrevName};
	return {kRtgiNrdAccumName, kRtgiNrdAccum2Name,
		stagePrevName == kRtgiFixedName ? kRtgiNrdAccumName : stagePrevName};
}

/**
 * 上面那三枚名字各自的 **SAMPLED_IMAGE 堆槽**（领槽，不做任何选择）。
 *
 * 🔴 与 `atrousInputNames` 拆成两个函数的判据 = **决定 vs 资源**：前者是纯映射（可 constexpr、
 * 可单测、不发调用），后者是三次 ensure + 三条失败出口。混在一起时这个函数认知复杂度 16 超线
 * ——那正是"两件事挤在一个函数里"的机器读数，不是要绕的门槛。
 *
 * 两档规格：`m1` / `prev` 恒为 signal 档（rgba16f 半分辨率），`m2` 恒为 moment 档
 * （rgba32f 半分辨率）——**两枚 ensure 各自按名参数化，门开门关走的是同一枚**，
 * 因为第四刀把 accum2 改回 rgba32f 之后 m2 的两档只差名字、不差规格（见 `atrousInputNames`
 * 的 m2 那一条）。这不是省事：格式失配在 `RenderTargetCache` 那一侧是**重建**而不是报错
 * （每帧 ping-pong + generation 每帧变），所以「m2 两档同规格」是被图侧附件表与
 * `tests/test_render_graph.cppm` 的格式断言两侧各自钉住的**事实**，不是本地约定。
 * @throw std::runtime_error 任一枚 ensure 失败（消息点名是哪一张图、哪一枚 binding）
 */
struct AtrousInputSlots {
	std::array<uint32_t, 3> sampled{};  ///< {g_m1, g_m2, g_prev}
};

/** 按 `atrousInputNames` 给的三张图领 SAMPLED_IMAGE 堆槽（不做任何选择，选择全在上面那个函数）。 */
AtrousInputSlots ensureAtrousInputSlots(RenderTargetCache& rtCache, vk::Extent2D renderExtent,
		const AtrousInputNames& names) {
	AtrousInputSlots out;
	// m1 与 prev 恒为 signal 档（rgba16f 半分辨率），按名走同一个 ensure。
	for (const auto [i, name] : {std::pair{0u, names.m1}, {2u, names.prev}}) {
		auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, name);
		if (!target)
			refuseRtgiRealtime(fmt::format("{} RT 采样槽失败（à-trous 的 {}）：{}", name,
				i == 0u ? "g_m1" : "g_prev", target.error().describe()));
		out.sampled[i] = target->sampled;
	}
	// m2 恒为 moment 档：门关 `rtgi_fixed2` 与门开 `rtgi_nrd_accum2` 走**同一个**按名 ensure
	// （`ensureRtgiFixed2Slot` 本来就是 `ensureRtgiMomentSlot` 的具名薄壳，二者规格逐字同）。
	auto m2Target = ensureRtgiNrdMomentSlot(rtCache, renderExtent, names.m2);
	if (!m2Target)
		refuseRtgiRealtime(fmt::format("{} RT 采样槽失败（à-trous 的 g_m2）：{}", names.m2,
			m2Target.error().describe()));
	out.sampled[1] = m2Target->sampled;
	return out;
}

}  // namespace

RtgiAtrous::RtgiAtrous(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot,
	vk::Extent2D renderExtent, uint32_t round, bool enabled, bool nrdShape) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块另两个类逐字同一条
	// 构造性保证（出厂四枚截图锚的前提，不是"建了但旁路"）。
	if (!enabled)
		return;
	// 接线表 = `render_graph.cppm` 的 `kRtgiAtrousStages`（**唯一真相源**，装饰器 / 本节 /
	// 装配层三处消费同一份）。越界 = 装配层与表不同步，硬失败并点名。
	if (round >= kRtgiAtrousStages.size())
		refuseRtgiRealtime(fmt::format(
			"à-trous round={} 越界（接线表只有 {} 轮，加轮次改 kRtgiAtrousStages + 词表 + 装配层的表循环即可）",
			round, kRtgiAtrousStages.size()));
	this->round = round;
	fullExtent = renderExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	const RtgiAtrousStage& stage = kRtgiAtrousStages[round];

	// ── 输入：一阶矩 / 二阶矩 / 上一轮（三枚**一个决定**，见 `ensureAtrousInputSlots`）──
	// 🔴 绑错的形态是**内容**差一项：门开却读了 fixed ⟹ 整条 NRD 尾白跑，画面与门关逐位相同、
	//   没有任何一条断言会红。（⚠ 别说"格式不符会被 `checkSpec` 咬住"——`checkSpec` 只比
	//   **描述符项数**，格式失配在 RT 缓存那一侧是**重建**：每帧 ping-pong + generation 每帧变。
	//   第四刀把 m2 两档统一到 moment 档之后，本函数内部**只剩名字**这一个自由度，
	//   格式这个自由度已经不存在了，这正是那一改在节点体侧的连带收益。）
	// 与图侧 `rtgiAtrousPassDesc` 挂的那三条输入边**同源**（装配层把同一个 bool 传两边，
	//   不在这里读配置第二次）。
	// 三枚输入：先做**决定**（读哪三张图），再**领槽**。两个函数拆开的理由见各自注释。
	const auto names = atrousInputNames(stage.prevName, nrdShape);
	const auto inputs = ensureAtrousInputSlots(rtCache, renderExtent, names);
	const uint32_t m1Slot = inputs.sampled[0];
	const uint32_t m2Slot = inputs.sampled[1];
	const uint32_t prevSlot = inputs.sampled[2];

	// ── 输出：本轮中间图 / diffuse（storage 槽给 g_out，采样槽留给下一轮/消费者）──
	// ensure 走与执行器逐帧装配同规格的共享函数（rtgiStorageSpec 那一条纪律），storage 槽
	// 取不到 = 规格里没 storage 项 = 规格漂了（同 temporal 那条对照，不重述）。
	auto outTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, stage.outName);
	if (!outTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", stage.outName,
			outTarget.error().describe()));
	const uint32_t outSlot = outTarget->storage;

	// ── shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 6 条。`import scene` 只用了 octDecode（纯函数），sceneHeader 等
	// ConstantBuffer 未被引用即被死代码消除 ⟹ 不给它们烘 mapping（逐字同另两个类的理由）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_m1", HeapSlot{m1Slot}},
		{"g_m2", HeapSlot{m2Slot}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_prev", HeapSlot{prevSlot}},
		{"g_out", HeapSlot{outSlot}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_atrous.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime atrous{} half-res {}x{} / workgroup 8x8 / step {}"
			"（m1 {} / m2 {} / prev {} → out {} storage slot {}；方差引导边缘停止，"
			"本 pass 自身纯逐帧无历史——历史在 rtgi_nrd_temporal 那一环）",
			round, halfExtent.width, halfExtent.height, stage.step,
			names.m1, names.m2, names.prev,
			stage.outName, outSlot);
}

void RtgiAtrous::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同另两个类（构造期缓存在 resize 后就是两个真相源）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RtgiAtrousPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// step 来自接线表（单一真相源；三轮共用一份 SPV 的全部差别就是这个数 + 接哪两张图）。
		.step = kRtgiAtrousStages[round].step,
		.pad0 = 0u,
		.pad1 = 0u,
		.pad2 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

// ── rtgi_upsample 的节点体（全分辨率联合双边上采样，§6 刀 7）────────────────────────

RtgiUpsample::RtgiUpsample(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot,
	vk::Extent2D renderExtent, bool enabled, bool nrdShape) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块另三个类逐字同一条
	// 构造性保证（出厂四枚截图锚的前提，不是"建了但旁路"）。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 输入图的实际尺寸 = 与执行器逐帧装配同一个函数（resolvedRtExtent），不在这里写第二遍 floor。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── 输入：半分辨率 `rtgi_diffuse`（第 3 轮 à-trous 输出）──
	// 🔴 读哪张 = 构造参数 `nrdShape` 单点决定（开 = unpack 刚抄出来的 `rtgi_nrd_diffuse`），
	// 与图侧 `appendRtgiDenoiseTail` 给本 pass 挂的那条输入边**同源**（理由逐字同 `RtgiAtrous`
	// 那条：图边与描述符是两条独立的路，各写一份迟早漂）。
	const auto diffuseSlot = nrdShape
		? ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdDiffuseName)
		: ensureRtgiDiffuseSlot(rtCache, renderExtent);
	if (!diffuseSlot)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}",
			nrdShape ? kRtgiNrdDiffuseName : kRtgiDiffuseName,
			diffuseSlot.error().describe()));

	// ── 输出：全分辨率 `rtgi_diffuse_full`（采样槽留给消费者，storage 槽给 g_out）──
	auto outTarget = ensureRtgiDiffuseFullSlot(rtCache, renderExtent, /*enabled=*/true);
	if (!outTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiDiffuseFullName,
			outTarget.error().describe()));
	const uint32_t outSlot = outTarget->storage;

	// ── shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 4 条。`import scene` 只用了 octDecode（纯函数），sceneHeader / sceneTaa
	// 未被引用即被死代码消除 ⟹ 不给它们烘 mapping（逐字同另三个类的理由）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_diffuse", HeapSlot{diffuseSlot->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_out", HeapSlot{outSlot}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_upsample.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime upsample full-res {}x{} (half {}x{}) / workgroup 8x8"
			"（输入 {} / depth-normal 引导的联合双边，输出 rtgi_diffuse_full storage slot {}；"
			"消费者 binding 52 从本刀起指它）",
			fullExtent.width, fullExtent.height, halfExtent.width, halfExtent.height,
			nrdShape ? kRtgiNrdDiffuseName : kRtgiDiffuseName, outSlot);
}

void RtgiUpsample::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的（理由逐字同另三个类）。输出 = 全分辨率 ⟹ sizeExtent 就是 fullExtent；
	// 半分辨率输入的尺寸按同一个 resolvedRtExtent 口径从本帧渲染网格现算。
	fullExtent = sizeExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	const RtgiUpsamplePush push{
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		// 半 texel i 的样本位于全像素 i*downscale（trace 的 gpix = tid*2）。从单一常量现算，
		// 不在这里写第二个 2。
		.downscale = kRtgiSignalDownscale,
		.pad0 = 0u,
		.pad1 = 0u,
		.pad2 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace RGL
