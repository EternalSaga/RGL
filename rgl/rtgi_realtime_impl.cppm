module;
#include <fmt/format.h>  // 抛错消息与启动行（rtgi_realtime 的接口 unit 不碰 fmt，这里带）
#include <glm/glm.hpp>   // glm::vec3（天空亮格的 direction/radiance 逐分量进 push；接口 unit 侧
                         // 这些名字只以 `RtgiSkyNeeSelection` 的字段出现，本 unit 才真的读分量。
                         // GMF 归属判据的同一先例 = procedural_model_impl「接口侧零算术、实现侧要
                         // GMF 进 glm」）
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
import compute_push_types_generated;  // RtgiTracePush / RtgiTemporalPush / RtgiAtrousPush /
                                      // RtgiUpsamplePush（反射生成物，布局有出处）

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

	// ── ① 输出 RT `rtgi_signal` ──
	// 🔴 ensure 与规格**不在这里**：走 `ensureRtgiSignalSlot` —— 与装配层取**采样**槽同一个
	// 函数（单帧消费这一刀起，同一张图有了第二个 ensure 方）。那份规格 = aspect eColor +
	// storageImage=true + 描述符清单里**一个全图 SAMPLED_IMAGE 项**，STORAGE_IMAGE 项由
	// `RenderTargetCache::ensure` 的规格归一化追加在**末尾**（见 withStorageDescriptor），与
	// 执行器 `ensureOffscreenAttachments` 逐帧装配的那份逐项一致。两份规格只要项数或顺序不同，
	// `checkSpec` 的项数对账就当场报漂移（首建 2 项、后续 1 项）——那是**要的**响亮失败，别去
	// 绕它；而把它收成一处是**结构上**不给它漂的机会（AGENTS 哲学第 1 条：访问路径消费同一来源）。
	auto signalTarget = ensureRtgiSignalSlot(rtCache, renderExtent);
	if (!signalTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiSignalName,
			signalTarget.error().describe()));
	// 输出槽 = 句柄里的 **storage**（eGeneral 写）；采样槽本类不读，temporal 走同一条 ensure 拿。
	outSlot = signalTarget->storage;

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
	// 🔴 `g_skyCells` 绑哪张表 = 烘焙那**一次**划分判据（`skyNee.enabled`）单点决定：
	//  · 门开且确有集中亮源 → 绑 **B-only 表**（A 格的 meanRGB 已被零掉）——trace 的余弦采样因此
	//    只覆盖 B 组，A 组交给 `rtgi_skynee` 那根确定性射线补回（两边相加对任意 A 的选择都无偏）；
	//  · 门关 / 无集中亮源 → 绑**原表**，trace 的行为与出厂逐位相同。
	// 判据不在本模块算，也不在这里再读一次配置（第二个判定点 = 可以与 NEE pass 那侧判得不一样，
	// 那正是「trace 少算了 A 而 NEE 没补回」的漏计形态）。`g_skyBase` 恒绑原表：两级查表第一级
	// 要能定位到 A 格（副本的三边平面逐字保留），只是查出来的辐亮度是 0。
	const uint32_t skyCellsSlot = slots->skyNee.enabled ? slots->skyCellsNoSun : slots->skyCells;
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slots->tlas}},
		{"g_colors", HeapSlot{slots->colors}},
		{"g_skyCells", HeapSlot{skyCellsSlot}},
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
		// ⚠ 行里的射线数是**抄来的**（唯一真相源 = rtgi_trace.comp.slang 的 kRaysPerPixel，
		// C++ 侧没有消费它的通道：push 的 8 个槽全占满）。改那个常量必须同步这句，否则日志
		// 会在一行字上撒谎——而"读日志判断这版跑的是几 spp"正是排查噪声时的第一步。
		logger->info("rtgi: realtime trace half-res {}x{} / workgroup 8x8 / output slot {}"
			"（8 ray/pixel，链内部信号：只有 temporal 读它，消费者采链尾的 rtgi_diffuse_full；"
			"天空表 = {}；门关 = 本行不出现）",
			halfExtent.width, halfExtent.height, outSlot,
			slots->skyNee.enabled
				? fmt::format("B-only（A 格 {} 已零掉，交给 rtgi_skynee）", slots->skyNee.cell.index)
				: "原表")
			;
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

// ── rtgi_skynee 的节点体（天空亮格显式采样，门 `rtgi.sky_nee`）─────────────────────────

RtgiSkyNee::RtgiSkyNee(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
	SceneDataService& sceneData, RtgiBake& bake, uint32_t depthSlot, uint32_t normalSlot,
	vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块其余类逐字同一条构造性保证。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 半分辨率口径 = 与执行器逐帧装配同一个函数（输出 `rtgi_signal_nee` 与输入 `rtgi_signal` 必须
	// 同 extent，否则 temporal 逐 texel 对应地读它时会整体偏一格）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输入 `rtgi_signal`（trace 本帧刚写的）：取**采样**槽 ──
	// 走 `ensureRtgiSignalSlot`（与 trace 节点体、装配层同一个函数、同一份规格），规格漂移的机会
	// 在结构上就不存在。本类要的是 sampled（读），trace 要的是 storage（写），同一次 ensure 的两个面。
	auto signalTarget = ensureRtgiSignalSlot(rtCache, renderExtent);
	if (!signalTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiSignalName,
			signalTarget.error().describe()));

	// ── ② 输出 `rtgi_signal_nee`：storage 槽给 g_out，采样槽留给 temporal ──
	auto neeTarget = ensureRtgiSignalNeeSlot(rtCache, renderExtent);
	if (!neeTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiSignalNeeName,
			neeTarget.error().describe()));

	// ── ③ 借来的 TLAS 槽 + 启动期亮格判据 ──
	// nullopt = 门关 / 从未 run / 烘焙失败。装配层已先查过一次并抛，这里是第二道（本构造函数的契约
	// 是"门开就必须成功，否则抛"，不许拿 0 号槽去烘 shader object）。
	const auto slots = bake.traceSlots();
	if (!slots)
		refuseRtgiRealtime(
			"traceSlots() 无值——烘焙没跑或失败。rtgi_skynee 的阴影射线追的是烘焙持有的那枚 TLAS，"
			"且 A 格的方向/辐亮度/立体角只来自烘焙的那一次天空表扫描（不另建第二份表，也不在这里"
			"重算一遍——重算就是第二个真相源，与烘焙判出不同的格 = trace 少算的那格和这里补的不是"
			"同一格 = 静默的能量偏差）");
	skyNee = slots->skyNee;
	// 🔴 远界与 trace 的 push.tMax **同一个常量**（同一个匿名 namespace 里的 `kRtgiTraceTMax`）。
	// 两个数不同 = 「trace 认为远处没东西而 NEE 打到了」这类不一致会**静默改能量**：
	// 阴影射线在 trace 打不到的距离上判成遮挡，A 格那一项凭空消失，画面偏暗且没有任何读数会响。
	tMax = kRtgiTraceTMaxPlaceholder;

	// ── ④ shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真引用的 6 条（g_tlas / g_signal / g_depth / g_normal / g_out / sceneHeader）。
	// `import scene` 还声明了 27/28/29/30/31/32/35 等 ConstantBuffer，未被引用即被死代码消除
	// ⟹ 不给它们烘 mapping（逐字同 `RtgiRealtime` 那段，理由与实测口径在那边）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slots->tlas}},
		{"g_signal", HeapSlot{signalTarget->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_out", HeapSlot{neeTarget->storage}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_skynee.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime skynee half-res {}x{} / workgroup 8x8 / 1 shadow ray/pixel"
			"（signal slot {} → signal_nee storage slot {} / TLAS slot {} / A 格 {} "
			"Ω {:.6f} sr flux {:.1f}% / sunEnabled {}；{}）",  // 百分数自己乘 100：{fmt} 无 `%` 型
			halfExtent.width, halfExtent.height, signalTarget->sampled, neeTarget->storage,
			slots->tlas, skyNee.cell.index, skyNee.cell.solidAngle,
			static_cast<double>(skyNee.cell.fluxFraction) * 100.0,
			skyNee.enabled ? 1u : 0u,
			skyNee.enabled ? "trace 已换绑 B-only 表"
				: "无集中亮源：本 pass 退化成 signal 的逐字节拷贝，能量与门关逐位同");
}

void RtgiSkyNee::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同 `RtgiRealtime::record`（构造期缓存在 resize 后就是两个真相源
	// ——守卫按旧尺寸放行越界写，或新像素被早退成未初始化 texel）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const glm::vec3& dir = skyNee.cell.direction;
	const glm::vec3& rgb = skyNee.cell.radiance;
	const RtgiSkyNeePush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		.tMax = tMax,
		.sunDirX = dir.x, .sunDirY = dir.y, .sunDirZ = dir.z,
		.sunR = rgb.x, .sunG = rgb.y, .sunB = rgb.z,
		.sunSolidAngle = skyNee.cell.solidAngle,
		// 0 = 判据说「无集中亮源」：shader 侧整段不进，输出 = signal 的逐字节拷贝。
		.sunEnabled = skyNee.enabled ? 1u : 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom = `rtgi_signal_nee` 的 extent 与申报的 workgroup 现算）——
	// 本模块不再算第二遍（口径红线逐字同链上其余节点体）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

// ── rtgi_temporal 的节点体（时域累积那一刀）─────────────────────────────────────────

RtgiTemporal::RtgiTemporal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	vk::Extent2D renderExtent, bool enabled, bool skyNee) : rtCache(rtCache) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与 `RtgiRealtime` 同一条构造性
	// 保证。注意**成员初始化列表里的 `rtCache(rtCache)` 已经发生**——那是绑一个引用，
	// 不发任何 Vulkan 调用，"零设备调用"这条判据不受影响。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 半分辨率口径 = 与执行器逐帧装配同一个函数（三张图共用同一个缩放常量 kRtgiSignalScale，
	// 否则 commit blit 的两端尺寸不同 = 缩放拷贝，语义就不是"提交历史"）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输入 `rtgi_signal`（trace 本帧写的）：取**采样**槽 ──
	// 规格不在这里：走 `ensureRtgiSignalSlot` / `ensureRtgiSignalNeeSlot`（与装配层/trace
	// 节点体同一个函数、两份规格共用 `rtgiStorageSpec`，理由在那边）。
	// 一次调用拿号，**不**调两次：函数本身幂等，但"调两次拿同一个号"读起来像在问两件不同的事，
	// 而它的错误分支已经在下面那次判空里覆盖了失败形态。
	// 🔴 读哪张图 = 构造参数 `skyNee` 单点决定，与图侧 `decorateRtgiTracePass` 给 temporal 挂的那条
	// 输入边**同源**（装配层用同一个变量传两边，不在这里读配置第二次）。绑错的形态不是格式/缩放不符
	// （`checkSpec` 的项数对账会当场响），而是**内容**差一项：门开却读了没加 A 格的那张 ⟹ 症状是
	// 「NEE 白付了一根射线而画面纹丝不动」，恰好是这条 pass 存在理由的反面。
	const auto signalTarget = skyNee
		? ensureRtgiSignalNeeSlot(this->rtCache, renderExtent)
		: ensureRtgiSignalSlot(this->rtCache, renderExtent);
	const auto signalName = skyNee ? kRtgiSignalNeeName : kRtgiSignalName;
	if (!signalTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", signalName,
			signalTarget.error().describe()));
	const uint32_t signalSlot = signalTarget->sampled;

	// ── ② 输入 `rtgi_hist`（上一帧的 accum）：**默认 sampled 规格**，不给 storage ──
	// 🔴 规格必须与执行器 `ensureOffscreenAttachments` 给「history=true 而 storageImage=false」
	// 的附件装配的那份**逐项一致** = 老四参入口（aspect eColor + 一个全图 SAMPLED_IMAGE 项）。
	// 这里多给一个 storageImage=true 就是多一枚描述符，`checkSpec` 的项数对账当场报漂移
	// （那是**要的**响亮失败，但本附件根本不需要它：写者是帧末 blit，不是 compute）。
	// 句柄 = 采样槽 + 当前 generation（构造期先把 generation 记下来：首帧的 historyValid 由
	// `frameIndex > 0` 挡，不靠这里，但"记一个初值"比"记一个可选值"少一个状态）。
	const vk::Format histFormat = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	auto histTarget = ensureRtgiHistoryTarget(this->rtCache, kRtgiHistName, halfExtent, histFormat);
	if (!histTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiHistName,
			histTarget.error().describe()));
	histGeneration = histTarget->generation;
	const uint32_t histSlot = histTarget->sampled;

	// ── ③ 输出 `rtgi_accum`：storage 槽给 g_accum，采样槽本类不用（à-trous 与 blit 用）──
	auto accumTarget = ensureRtgiAccumSlot(this->rtCache, renderExtent);
	if (!accumTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiAccumName,
			accumTarget.error().describe()));
	accumSlot = accumTarget->storage;

	// ── ④ 输出 `rtgi_accum2`（去噪第一刀的二阶矩，rgba32_sfloat）：同 accum 的取法 ──
	// 规格唯一落点 = ensureRtgiAccum2Slot（与执行器逐帧装配对账的那份同源，理由在那边）。
	auto accum2Target = ensureRtgiAccum2Slot(this->rtCache, renderExtent);
	if (!accum2Target)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiAccum2Name,
			accum2Target.error().describe()));
	const uint32_t accum2Slot = accum2Target->storage;

	// ── ⑤ 输入 `rtgi_hist2`（上一帧的 accum2）：**默认 sampled 规格**，不给 storage ──
	// 逐字照上面 ② 的 hist（同一条 checkSpec 纪律：写者是帧末 commit2 blit，不是 compute）。
	const vk::Format hist2Format = resolveRgFormat(
		std::string{kRtgiMomentFormat}, vk::Format::eUndefined);
	auto hist2Target = ensureRtgiHistoryTarget(
		this->rtCache, kRtgiHist2Name, halfExtent, hist2Format);
	if (!hist2Target)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiHist2Name,
			hist2Target.error().describe()));
	hist2Generation = hist2Target->generation;
	const uint32_t hist2Slot = hist2Target->sampled;

	// ── ⑥ shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 8 条。`import scene` 还声明了 24/27/28/29/31/32/35 等 ConstantBuffer，
	// 未被引用即被死代码消除 ⟹ 不给它们烘 mapping（逐字同 `RtgiRealtime` 那段，差别只在
	// 本 shader 真引用了 30 = TAA 区，因为重投影要上一帧的 proj·view）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_signal", HeapSlot{signalSlot}},
		{"g_hist", HeapSlot{histSlot}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_accum", HeapSlot{accumSlot}},
		{"g_accum2", HeapSlot{accum2Slot}},
		{"g_hist2", HeapSlot{hist2Slot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_temporal.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime temporal half-res {}x{} / workgroup 8x8 / accum storage slot {}"
			"（signal slot {} / hist slot {} / accum2 storage slot {} / hist2 slot {}；一阶+二阶矩"
			"同 α 递推，历史 = 帧末 rtgi_commit / rtgi_commit2 提交）",
			halfExtent.width, halfExtent.height, accumSlot, signalSlot, histSlot,
			accum2Slot, hist2Slot);
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime temporal 的 g_signal = {}（rtgi.sky_nee {}）",
			signalName, skyNee ? "开：读 rtgi_skynee 加过天空亮格的那张" : "关：读 trace 的原始 signal");
}

void RtgiTemporal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同 `RtgiRealtime::record`（构造期缓存在 resize 后就是
	// 两个真相源）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;

	// ── 历史换代判据（类头那条 ②，去噪第一刀起同时覆盖 hist 与 hist2）──
	// generation 变了 = 图被重建（resize 的 extent 漂移路径），新图内容未定义
	// ⟹ 本帧历史不可用。**只看这一帧相对上一帧的变化**，所以读完就把读数更新掉。
	// 🔴 为什么不用"帧号 > 0 且没 resize 过"这种累计判据：`requestRetireOnDrift` 的退役→重建
	//    路径不止 resize 一条（能力观测、动态图重装饰都可能触发），而 generation 是那条路径
	//    **唯一**的公共后果（`Renderer::rtGenerations` 的布局重置吃的就是它，同一条事实）。
	// ⚠ 两枚 generation **任一代变都算换代**（一阶/二阶矩必须同新旧，否则 m2 − m1² 混帧偏负）。
	//    两图同缩放同格式、同一条退役路径 ⟹ 今天不可分叉；判据写成两条独立读数是为了
	//    "分叉了会响"，而不是信任"它们不会分叉"。
	const auto* hist = rtCache.find(std::string{std::string{kRtgiHistName}.c_str()});
	const uint64_t generation = hist == nullptr ? 0u : hist->generation;
	const auto* hist2 = rtCache.find(std::string{std::string{kRtgiHist2Name}.c_str()});
	const uint64_t generation2 = hist2 == nullptr ? 0u : hist2->generation;
	const bool histSameImage = generation == histGeneration && generation2 == hist2Generation;
	histGeneration = generation;
	hist2Generation = generation2;

	const RtgiTemporalPush push{
		.frameIndex = frameIndex,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// 首帧（frameIndex 0）没有上一帧；换代帧的新图没内容。两者都让 shader 走 α = 1 的
		// "完全取当前帧"分支 = 与不累积逐位相同（这就是为什么 shader 侧不需要第三态）。
		.historyValid = (frameIndex > 0u && histSameImage) ? 1u : 0u,
		.pad0 = 0u,
		.pad1 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

// ── rtgi_history_fix 的节点体（探针先验，§6 刀 6 后半）─────────────────────────────

namespace {

/// 先验完全退出的历史长度（写进 push 的 trustLen）。4 = 新露出后约 3 帧内被实时样本替换；
/// 与 shader 的 `conf = saturate((len−1)/(trustLen−1))` 配套（len=1 → 全先验）。
constexpr float kRtgiHistoryTrustLen = 4.0f;

}  // namespace

RtgiHistoryFix::RtgiHistoryFix(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	uint32_t normalSlot, vk::Extent2D renderExtent, bool enabled, bool enablePrior) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块其余类逐字同一条
	// 构造性保证（出厂四枚截图锚的前提，不是"建了但旁路"）。
	if (!enabled)
		return;
	this->enablePrior = enablePrior;
	fullExtent = renderExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── 输入：temporal 本帧刚写的 accum / accum2（采样槽）──
	auto m1Target = ensureRtgiAccumSlot(rtCache, renderExtent);
	if (!m1Target)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiAccumName,
			m1Target.error().describe()));
	auto m2Target = ensureRtgiAccum2Slot(rtCache, renderExtent);
	if (!m2Target)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiAccum2Name,
			m2Target.error().describe()));

	// ── 输出：fixed / fixed2（storage 槽给 g_out/g_out2；采样槽留给 à-trous 与 commit）──
	auto fixedTarget = ensureRtgiFixedSlot(rtCache, renderExtent);
	if (!fixedTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiFixedName,
			fixedTarget.error().describe()));
	auto fixed2Target = ensureRtgiFixed2Slot(rtCache, renderExtent);
	if (!fixed2Target)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiFixed2Name,
			fixed2Target.error().describe()));

	// ── 探针场：9 张 SH9 3D 图的采样槽（与成片 GI 共用同一批；门关时是 1×1×1 占位，
	//    shader 的 `rtgiVolumeFieldReady()` 会按 grid.x 早退）──
	auto gridSlots = resources.ensureRtgiGridSlots();
	if (!gridSlots)
		refuseRtgiRealtime(fmt::format("探针场 9 枚槽领取失败：{}",
			gridSlots.error().describe()));

	// ── shader object：binding **变量名** → 堆槽 ──
	// 🔴 `rtgiGridSampler`（binding 45）**不映射**：本 shader 用手动三线性，不调
	// `rtgiVolumeFieldIrradiance`，sampler 被死代码消除（compute shader object 的
	// `makeMappedCompute` 只映射 resource heap）。见 shader 文件头的绑定面。
	std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_m1", HeapSlot{m1Target->sampled}},
		{"g_m2", HeapSlot{m2Target->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_out", HeapSlot{fixedTarget->storage}},
		{"g_out2", HeapSlot{fixed2Target->storage}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	static constexpr std::array<std::string_view, 9> kGridNames{
		"rtgiGrid0", "rtgiGrid1", "rtgiGrid2", "rtgiGrid3", "rtgiGrid4",
		"rtgiGrid5", "rtgiGrid6", "rtgiGrid7", "rtgiGrid8"};
	for (uint32_t i = 0; i < kGridNames.size(); ++i)
		bindings.emplace_back(kGridNames[i], HeapSlot{(*gridSlots)[i]});
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_history_fix.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime history_fix half-res {}x{} / workgroup 8x8 / trustLen {} / prior {}"
			"（fixed storage slot {} / fixed2 storage slot {}；探针场 E→L 先验，"
			"静态收敛态 conf=1 ⟹ 逐字节拷贝）",
			halfExtent.width, halfExtent.height, kRtgiHistoryTrustLen,
			enablePrior ? "on" : "off", fixedTarget->storage, fixed2Target->storage);
}

void RtgiHistoryFix::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RtgiHistoryFixPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		.trustLen = kRtgiHistoryTrustLen,
		.enablePrior = enablePrior ? 1u : 0u,
		.pad1 = 0u,
		.pad2 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

// ── rtgi_atrous0/1/2 的节点体（去噪第一刀）──────────────────────────────────────────

RtgiAtrous::RtgiAtrous(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot,
	vk::Extent2D renderExtent, uint32_t round, bool enabled) {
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

	// ── 输入：一阶矩 / 二阶矩 / 上一轮（round 0 的 prev = fixed 本身，g_m1 与 g_prev 同槽，
	// 见 shader 文件头那条 🔴）。探针先验那一刀起，矩的源从 accum/accum2 换成 fixed/fixed2
	// （先验只在低置信度像素上改值，静态收敛态逐字节相同）。──
	auto m1Slot = ensureRtgiFixedSlot(rtCache, renderExtent);
	if (!m1Slot)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiFixedName,
			m1Slot.error().describe()));
	auto m2Slot = ensureRtgiFixed2Slot(rtCache, renderExtent);
	if (!m2Slot)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiFixed2Name,
			m2Slot.error().describe()));
	// 三张 à-trous 图（accum / A / B / diffuse）都是同一条 storage+sampled 规格，`ensureRtgiAtrousSlot`
	// 按名参数化即可——不再对 accum / diffuse 各开一个特判（它们本来就只差日志文案）。
	auto prevSlot = ensureRtgiAtrousSlot(rtCache, renderExtent, stage.prevName);
	if (!prevSlot)
		refuseRtgiRealtime(fmt::format("{} RT 采样槽失败（round {} 的 g_prev）：{}",
			stage.prevName, round, prevSlot.error().describe()));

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
		{"g_m1", HeapSlot{m1Slot->sampled}},
		{"g_m2", HeapSlot{m2Slot->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_prev", HeapSlot{prevSlot->sampled}},
		{"g_out", HeapSlot{outSlot}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_atrous.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime atrous{} half-res {}x{} / workgroup 8x8 / step {}"
			"（prev {} → out {} storage slot {}；方差引导边缘停止，纯逐帧无历史）",
			round, halfExtent.width, halfExtent.height, stage.step,
			stage.prevName, stage.outName, outSlot);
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
	vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块另三个类逐字同一条
	// 构造性保证（出厂四枚截图锚的前提，不是"建了但旁路"）。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 输入图的实际尺寸 = 与执行器逐帧装配同一个函数（resolvedRtExtent），不在这里写第二遍 floor。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── 输入：半分辨率 `rtgi_diffuse`（第 3 轮 à-trous 输出）──
	auto diffuseSlot = ensureRtgiDiffuseSlot(rtCache, renderExtent);
	if (!diffuseSlot)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiDiffuseName,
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
			"（depth/normal 引导的联合双边，输出 rtgi_diffuse_full storage slot {}；"
			"消费者 binding 52 从本刀起指它）",
			fullExtent.width, fullExtent.height, halfExtent.width, halfExtent.height, outSlot);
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
