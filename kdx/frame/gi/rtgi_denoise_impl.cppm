module;
module rtgi_denoise:impl;
import kdxfmt;

/**
 * `RtgiDenoisePack` / `RtgiDenoiseTemporal` / `RtgiDenoiseUnpack` 的实现分区（接口 unit 因此不含 raii 成员
 * 之外的装配细节；先例逐字 = `rtgi_realtime:impl` / `rtgi_restir:impl`）。
 *
 * 拆成接口 + 实现两个 unit 的实际收益 = 编译并行度与 BMI 体积：接口 unit 被 `main:gi` import，
 * 把 `makeMappedCompute` 的装配体（要拉进 `shader` 的全套 RenderPipeline 声明）留在实现 unit 里，
 * 接口侧只看见三个类声明。
 */
import rtgi_denoise;
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import scene_data;
import history_events;  // B2：historyGenerationAdvanced / invalidatesTemporalHistory（单一判据实现）
import render_target_cache;
import render_graph;  // kRtgiDenoise* / kRtgiFixedName / kRtgiDiffuseName + resolvedRtExtent
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
                      // + ensureRtgiFixedSlot / ensureRtgiDiffuseSlot / ensureRtgiAtrousSlot
                      // + ensureRtgiHistoryTarget / resolveRgFormat
import compute_registry;
import shader;
import compute_push_types_generated;  // RtgiDenoise*Push（反射生成物）

namespace Knodax {

namespace {

/** 装配失败统一构造（消息前缀点名本门，与同链其余模块各带自己那条前缀同一条纪律）。 */
[[noreturn]] void refuseRtgiDenoise(std::string message) {
	throw std::runtime_error(fmt::format("rtgi denoise_shape: {}", std::move(message)));
}

/**
 * 把一个**格式名**解析成 `vk::Format`（`kRtgiSignalFormat` / `kRtgiMomentFormat` → 枚举）。
 *
 * 只有四张历史附件需要现成的 `vk::Format`（`ensureRtgiHistoryTarget` 收枚举，而其余九张走
 * `ensureRtgiAtrousSlot` / `ensureRtgiDenoiseMomentSlot`，格式解析在 rtslot 内部）。这里不另写
 * 一份格式名——解析的入口仍是 `resolveRgFormat`，名字仍是那两个 `kRtgi*Format` 常量
 * （逐字同 `rtgi_restir_impl` 的 `ensureRestirHistories`，差别只在 restir 那六张恒为 moment、
 * 本尾三张**分属两个格式族**，所以收参数而不是写死）。
 */
vk::Format denoiseFormat(std::string_view formatName) {
	return resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
}

/**
 * 去噪尾**三**张跨帧历史的 **(名字, 格式)** 对。
 *
 * 🔴 **必须与图侧 `kRtgiDenoiseAttachmentRows` 的三条 history 行逐字同**，而这条一致性**没有
 * 运行期机器判据**：`RenderTargetCache::ensure` 对同名附件的 format 失配是**重建**
 * （waitIdle + generation+1），不是报错。两侧一旦漂了，现场是每帧执行器按 A 格式建、
 * 本模块按 B 格式重建 ⟹ generation 每帧变 ⟹ `RtgiDenoiseTemporal::record` 的换代判据
 * **恒** historyValid=0 ⟹ 时域累积静默关闭，而画面"能动"、compile 照过、VVL 照静默。
 *
 * 所以名字与格式**成对写在一行**（先例 = `kRtgiDenoiseCommits` 的三元组：把"错位不会崩、不会
 * 报错"的接线做成一个元素，错位这件事在类型上就表达不出来），并由下面那条 static_assert
 * 钉住「本表的名字与换代判据读的 `kRtgiDenoiseHistNames` 同序同数」。
 * ⚠ 格式本身的对错由 `tests/test_render_graph.cppm` 的 denoise 用例钉**图侧**、由本表的注释
 *   约束**节点体侧**——写不出跨 TU 的编译期判据（图侧的表住在 `render_graph` 的分区里，
 *   外部模块 import 不到），这是一条已知的、靠测试两侧各自钉住的软约束。
 * ⚠ 第六刀新增的第三张（`rtgi_denoise_hist_len`）走 **signal**（rgba16f）而不是 moment：它存的是
 *   1..12 的整数计数（M2 把帽子从 10 放到 32，M2b 实测收回 12），fp16 精确表示 2048 以内的全部整数
 *   ⟹ 与 moment 档逐位同而省一半带宽。
 *   「len 与 hist_len 同格式」这件事由上面那条**跨 TU 源文本对账**（`tests/test_restir_gi.cppm`
 *   的 ⑤″）与图侧那条「每条 commit 源/目的同格式」的 static_assert 一起钉。
 * ⚠ M1（递归历史，2026-11-15）**没有**动这张表：三张历史的**名字/格式/顺序**一字未改，
 *   变的只有"第一张由哪条 blit 写"（源 `rtgi_denoise_accum` → à-trous 第 0 轮的输出）。
 *   格式不跟着变是因为数据本身没变档：那张图仍是半分辨率 rgba16f 的 L，只是"L 滤过一轮"。
 *   反过来说，如果哪天要给颜色历史加精度（例如把 viewZ 之外再多塞一个量），**这里就是那张表**，
 *   而它一旦漂，失效形态就是上面那条"每帧重建 ⟹ 换代判据恒失效"，不是报错。
 * ⚠ M2（双速历史，同日第二刀）**给这张表加了一行**（`rtgi_denoise_hist_fast`）。它是"新增一条跨帧
 *   状态"在本文件的**唯一**落点：generation 判据、采样槽、bindings 全都按这张表长，所以下面
 *   `record` 里那条循环与构造末尾的日志都不需要各写一个字面量 4。
 */
struct DenoiseHistSpec {
	std::string_view name;
	std::string_view format;  ///< 与图侧附件表的 history 行同值
};

constexpr std::array<DenoiseHistSpec, 5> kRtgiDenoiseHistSpecs{{
	{kRtgiDenoiseHistName, kRtgiSignalFormat},
	{kRtgiDenoiseHist2Name, kRtgiMomentFormat},
	{kRtgiDenoiseHistLenName, kRtgiSignalFormat},
	// M2（双速历史）的第四张：快历史。**signal 档**，两条理由都在 `kRtgiDenoiseFastName` 声明处
	// （`.rgb` 存的是 L 本身、`.a` 是 1..6 的整数帧数 ⟹ 与 moment 档逐位同而省一半带宽）。
	{kRtgiDenoiseHistFastName, kRtgiSignalFormat},
	// 债-215 第五张：上一帧 guides1 法向快照。signal 档（与它的源 guides1 同档），
	// 写者 = 帧末第五 blit，读者 = temporal 的历史侧法向判据（g_historyNormals）。
	{kRtgiDenoiseGuides1HistName, kRtgiSignalFormat}}};

/** 四张历史的 (名字, 格式) 表（债-204 起只有 diffuse 一路）。 */
constexpr auto denoiseHistSpecs() -> std::span<const DenoiseHistSpec> {
	return std::span<const DenoiseHistSpec>{kRtgiDenoiseHistSpecs};
}

/**
 * 节点体侧某张规格表的**名字**是否与图侧那张历史名单**同序**（数量由调用它那条 static_assert
 * 先比，`&&` 短路 ⟹ 数量不同时不会越界读）。只用于编译期，不参与运行期。
 *
 * 🔴 判据写成 constexpr 循环而不是 `[0]==…[1]==…[2]==…` 的逐条硬编码：第六刀把两张涨到三张，
 *    硬编码每加一张就要跟着改，而**忘了改**的那次断言仍然绿（它只是少比了一张）。
 * 🔴 P2b 起**两条路各判一次**（本函数收两张表当参数）：只判 diffuse 那一对 = 新增的 spec 那
 *    一族完全在判据之外，而它恰好是最容易漏登记、且漏了不响的那一半。
 */
template <size_t kSpecs, size_t kNames>
constexpr bool denoiseHistSpecsMatchNames(const std::array<DenoiseHistSpec, kSpecs>& specs,
	const std::array<std::string_view, kNames>& names) {
	for (size_t i = 0; i < specs.size(); ++i)
		if (specs[i].name != names[i])
			return false;
	return true;
}

static_assert(kRtgiDenoiseHistSpecs.size() == kRtgiDenoiseHistNames.size()
		&& denoiseHistSpecsMatchNames(kRtgiDenoiseHistSpecs, kRtgiDenoiseHistNames),
	"kRtgiDenoiseHistSpecs 的名字必须与 kRtgiDenoiseHistNames 同序同数（换代判据按那张表读 generation，"
	"两边漂了就是把某一张历史的失效记到了另一张头上）");
/** 慢历史帽的置信度加成（债-204 起只有 diffuse 一路：`confidence_extra`）。 */
constexpr float denoiseConfidenceExtra(const RtgiDenoiseTuning& tuning) {
	return tuning.confidenceExtra;
}

/**
 * `RtgiDenoiseTemporal` 那枚「只在分通道档存在」的线性视深描述符（P3，2026-11-18）。
 *
 * ## 为什么这是一条缝（判据 = 职责边界，不是"构造太长了"）
 *
 * 与 `ensurePackViewZHistorySlots` 同一条分界：构造体是**线性**资源装配（领输入 → 领输出 →
 * 烘 mapping），而"这一枚在哪个档领真槽、在哪个档别名"是**另一条判据**，它有自己独立的失效
 * 形态（别名指错 = 分通道档的深度判据拿别张图的 `.a` 当视深，接受率静默漂）与自己的失败出口。
 * 混在构造体里时构造体的认知复杂度当场超线（实测 19 > 15，2026-11-18 本刀）。
 * 先例逐字 = `ensurePackSpecSlots` / `ensureResolveAuxSlot`。
 * @param guides0Alias 门关/外部档的**别名**目标（本 pass 已有的 `g_guides0` 采样槽，同规格：
 *        半分辨率 signal 档 RGBA16F；那一档的 SPV 仍声明 binding 13，mapping 必须覆盖它）
 * @throw std::runtime_error 分通道档 ensure 失败（消息点名是哪一张图）
 */
uint32_t resolveTemporalViewZSlot(RenderTargetCache& rtCache, vk::Extent2D renderExtent,
	bool splitTail, uint32_t guides0Alias) {
	if (!splitTail)
		return guides0Alias;  // 门关/外部 = 别名 + 一次都不读（push 位 splitTail 恒 0 兜住）
	auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiDenoiseViewZName);
	if (!target)
		refuseRtgiDenoise(fmt::format("{} RT 采样槽失败（temporal 的线性视深输入）：{}",
			kRtgiDenoiseViewZName, target.error().describe()));
	return target->sampled;
}

/**
 * `RtgiDenoiseTemporal` 那**四张**跨帧历史的取值结果（P2b 的名单，2026-11-18 本刀从构造体里拆出来）。
 *
 * 三样**必须成对交出去**（采样槽 / 构造期 generation / 名字），这正是本类型的设计：
 *  - `record()` 每帧按**名字**读当前 generation 与构造期那份比（任一枚变 = 图被重建 = 本帧历史
 *    不可用），所以 generation 与名字**同序同源**；
 *  - 采样槽按同一个下标烘进 binding 4/7/9/11，槽与名字错位 = 换代判据比错对象（不响）。
 * 三样放在一个结构体里返回 ⟹ "忘了同时更新另一样"在代码形态上就表达不出来。
 */
struct TemporalHistTargets {
	std::array<uint32_t, kRtgiDenoiseHistNames.size()> sampled{};       ///< binding 4/7/9/11 的采样槽
	std::array<uint64_t, kRtgiDenoiseHistNames.size()> generations{};   ///< 换代判据的构造期基准
	std::array<std::string_view, kRtgiDenoiseHistNames.size()> names{};  ///< `record` 每帧比的就是这四个
};

/**
 * 四张跨帧历史的 (采样槽, generation, 名字)。规格唯一来源 = `denoiseHistSpecs()`
 * （那张表头注释写着"与图侧附件表漂了会怎样"：格式失配**不报错**，而是每帧重建 ⟹ generation
 * 每帧变 ⟹ 换代判据恒失效 ⟹ 时域累积静默关闭）。
 *
 * ## 为什么这是一条缝（判据 = 职责边界，不是"构造太长了"）
 *
 * 构造体的其余部分是**线性**资源装配（领输入 → 领矩源 → 领输出 → 烘 mapping → 打日志），
 * 每段的失败出口都只说"这张图没领到"；而"四张历史"这一段做的是**另一件事**：它要把一份
 * **跨帧簿记的基准**记进三个成员数组，且这三样从此必须逐下标对齐（`record` 的换代判据、
 * binding 的烘槽次序、日志的按路打印三处都读它）。这件事有自己的失效形态（比错对象、
 * 少记一枚、名字与槽错位）与自己的规格表，与"领一张本帧图"不同轴。
 * 混在构造体里时构造体的认知复杂度超线（实测 16 > 15，2026-11-18 本刀）——那正是
 * "两件事挤在一个函数里"的机器读数。先例逐字 = 同文件的 `ensurePackSpecSlots` /
 * `ensureResolveAuxSlot`。
 *
 * 🔴 四张**必须全领到**（逐字同 pack 那条）：少一张 = 那条 binding 指 0 号槽（恰好是别的图），
 * 画面照动、VVL 照静默，而换代判据会去比一张没人写过的图。四张同 extent、同生同死
 * ⟹ 一个循环 + 一个失败出口，不是四段独立判空。
 * @param halfExtent 与 `RtgiDenoiseTemporal` 的输出尺寸**同一个值**（构造体已经算过一次
 *        `resolvedRtExtent`；这里再算一份 floor = 每帧重建那条 ping-pong）
 * @throw std::runtime_error 任一张 ensure 失败（消息点名是哪一张历史）
 */
TemporalHistTargets ensureTemporalHistories(RenderTargetCache& rtCache, vk::Extent2D halfExtent) {
	TemporalHistTargets out{};
	const auto histSpecs = denoiseHistSpecs();
	for (size_t i = 0; i < histSpecs.size(); ++i) {
		auto target = ensureRtgiHistoryTarget(rtCache, histSpecs[i].name, halfExtent,
			denoiseFormat(histSpecs[i].format));
		if (!target)
			refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", histSpecs[i].name,
				target.error().describe()));
		out.sampled[i] = target->sampled;
		out.generations[i] = target->generation;
		out.names[i] = histSpecs[i].name;
	}
	return out;
}

/**
 * P3（2026-11-18）新增的两枚 pack 描述符：**线性视深的出口** + **上一帧历史的入口**。
 *
 * 为什么与上面那对**分开**写（而不是并进 `PackSpecSlots`）：两对的**别名对象不同**，而别名对象
 * 就是它们各自的失效形态所在 —— `g_outViewZ` 若别名错（比如错到 specular 那枚存储槽），门关档
 * 写进去的是 radiance 而没人发现；`g_history` 在外部臂里**根本没有那张附件**（`rtgi_denoise_hist`
 * 属于自研尾那 14 张），所以它的别名只能指向本 pass 已有的采样槽，领槽代码在外部臂一跑就抛。
 * 两对的判点虽然是同一个 bool，**读法**不同：并成一张表 = 四个字段两两同型（全是 uint32_t），
 * 填错一格编得过、VVL 不响，正是本文件反复点名的那一类。
 */
struct PackViewZHistorySlots {
	uint32_t viewZStorage = 0;   ///< `g_outViewZ`（门关/外部 = radianceAlias）
	uint32_t historySampled = 0; ///< `g_history`（门关/外部 = fixedAlias，一次都不读）
};

/**
 * 上面那条契约的取值处（门关/外部 = 原样返回两枚别名；分通道档 = 按名领 `rtgi_denoise_viewz` 的
 * 存储槽与 `rtgi_denoise_hist` 的采样槽）。逐条理由见上面那个注释块。
 * @param rtCache       RT 缓存（两次 ensure 都走既有薄壳，规格不住在本函数）
 * @param renderExtent  渲染网格（半分辨率由 `resolvedRtExtent` 现算）
 * @param halfExtent    历史那张的 extent（与 `RtgiDenoiseTemporal` 领它时**同一个值**：那里传的是
 *                      `resolvedRtExtent(...)` 的结果，两处各算一份 floor = 每帧重建）
 * @param splitTail     装配层折好的分通道档合取（**唯一**判点，本函数不再读配置）
 * @throw std::runtime_error 分通道档任一枚 ensure 失败（消息点名是哪一张图）
 */
PackViewZHistorySlots ensurePackViewZHistorySlots(RenderTargetCache& rtCache,
	vk::Extent2D renderExtent, vk::Extent2D halfExtent, bool splitTail, uint32_t radianceAlias,
	uint32_t fixedAlias) {
	PackViewZHistorySlots out{radianceAlias, fixedAlias};
	if (!splitTail)
		return out;  // 门关 = 两枚别名 + 一次都不读写（push 位 splitTail 恒 0 兜住）
	// 视深那张与 pack 其余输出**同规格**（signal 档 + 半分辨率 + storage+sampled 双 view），
	// 所以走同一条 `ensureRtgiAtrousSlot`（历史注：已删除的 vendor 外部臂曾用另一个入口
	// 领同名附件，两档当年互斥）。
	auto viewZTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiDenoiseViewZName);
	if (!viewZTarget)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败（pack 的线性视深输出）：{}",
			kRtgiDenoiseViewZName, viewZTarget.error().describe()));
	out.viewZStorage = viewZTarget->storage;
	// 🔴 历史那张**必须**走 `ensureRtgiHistoryTarget`（与 `RtgiDenoiseTemporal` 领它时同一个薄壳、
	//   同一份 (名字, extent, format)）：本尾四张历史的规格漂了不报错，而是每帧重建 ⟹
	//   generation 每帧变 ⟹ temporal 的换代判据恒失效 ⟹ 时域累积静默关闭。pack 在这里是
	//   **第二个**读者，所以它也必须走同一个入口（先例 = `RtgiDenoiseTemporal` ③ 那段）。
	auto histTarget = ensureRtgiHistoryTarget(rtCache, kRtgiDenoiseHistName, halfExtent,
		denoiseFormat(kRtgiSignalFormat));
	if (!histTarget)
		refuseRtgiDenoise(fmt::format("{} RT 采样槽失败（pack 算 confidence 读的 prevZ）：{}",
			kRtgiDenoiseHistName, histTarget.error().describe()));
	out.historySampled = histTarget->sampled;
	return out;
}

}  // namespace

RtgiDenoisePack::RtgiDenoisePack(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	uint32_t normalSlot, uint32_t metalroughSlot, uint32_t velocitySlot,
	vk::Extent2D renderExtent, std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool enabled,
	bool splitTail)
		: denoise(std::move(denoiseLive)), splitTail(splitTail) {
	// 🔴 活值载体的空指针判点**在早退之前**（逐字同 `RtgiDenoiseTemporal` 那条：nullptr 与门开门关
	// 都是装配接线错，早退拦不住它；本检查只读一个指针、不发任何 Vulkan 调用 ⟹「门关 = 零设备
	// 调用」这条构造性保证不变。那一条还记着同名形参遮蔽导致的实测 SIGSEGV，本类的形参因此
	// 叫 `denoiseLive` 而不是 `denoise`。
	if (!denoise)
		refuseRtgiDenoise("RtgiDenoiseLive 活值载体为空——装配层没把 registry.ctx() 里那一份传给"
			" RtgiDenoisePack（本类每帧要读 hitdistMeterScale 填 push，空指针 = 第一帧录制期解引用）");
	// 🔴 门关 = 首行早退（**零分配、零 shader object、零日志**）。出厂四枚截图锚逐位不变由这条
	// 构造性保证，与同链其余节点体逐字同一条纪律（不是"建了但每帧不录"）。
	if (!enabled)
		return;
	// 半分辨率口径 = **与执行器逐帧装配同一个函数**（resolvedRtExtent），且与 temporal / à-trous /
	// upsample 吃**同一对** halfW/halfH：两端不同口径的话，尾部一列/一行会静默留在上一帧的值里
	// （storage image 不逐帧清），而那种错不会让本门的锚红——它只会让锚红在错误的位置。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输入 `rtgi_fixed`（生产段本帧刚写的）：取**采样**槽 ──
	// 走 `ensureRtgiFixedSlot`（与 history_fix / restir_resolve / à-trous 同一个函数、同一份规格），
	// 规格漂移的机会在结构上就不存在。
	auto fixedSlot = ensureRtgiFixedSlot(rtCache, renderExtent);
	if (!fixedSlot)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", kRtgiFixedName,
			fixedSlot.error().describe()));
	// ⚠ 四张全分辨率输入（depth / normal / metalrough / velocity）**不在这里 ensure**：前三张是
	// deferred 装配那批（`gBufferSlotsAndLightEntry` 领的 `gbSlots`），velocity 由
	// `assembleHdrAoChain` 领 —— 槽号都由装配层传进来（与 à-trous / restir 那几条 pass 同一手法）。
	// 在这里再 ensure 一次 = 第二份规格，`checkSpec` 的项数对账当场报漂移（那是**要的**响亮失败，
	// 但代价是一次启动）。

	// ── ② 四张输出：storage 槽给 g_out*，采样槽给 temporal ──
	// 与 à-trous 三张图**同一条规格**（rgba16_sfloat + 半分辨率 + storage+sampled 双 view），
	// 所以直接复用 `ensureRtgiAtrousSlot` 按名参数化——新开一个 ensure 函数 = 第二份规格。
	// 🔴 四张**必须全领到**：少一张 = 节点体拿 0 号槽烘 shader object，而「0 号槽恰好是别的图」
	//   时 VVL 不响、画面只是某个通道错（先例 = `ensureRestirStorages` 那条）。四张同规格、
	//   同生同死 ⟹ 一个循环 + 一个失败出口，不是四段独立判空。
	std::array<uint32_t, kRtgiDenoisePackOutputNames.size()> outSlots{};
	for (size_t i = 0; i < kRtgiDenoisePackOutputNames.size(); ++i) {
		auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiDenoisePackOutputNames[i]);
		if (!target)
			refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", kRtgiDenoisePackOutputNames[i],
				target.error().describe()));
		outSlots[i] = target->storage;
	}

	// ── ②d P3（2026-11-18）：线性视深的**输出** + 上一帧历史的**输入**（门关/外部 = 别名）──
	// 判点同上（装配层折好的那一个 bool）。两枚的读法与失效形态与 ②b 那一对不同，所以各一条
	// helper（理由 → `ensurePackViewZHistorySlots` 的注释块）。
	const auto p3Slots = ensurePackViewZHistorySlots(rtCache, renderExtent, halfExtent, splitTail,
		outSlots[0], fixedSlot->sampled);

	// ── ②c P1 真 hitDist 的**采样**槽（`rtgi_hitdist`，resolve 本帧刚写的原始米制距离）──
	// 🔴 本 pass **不需要判门**：`RtgiDenoisePack` 的注册条件与 `rtgi_hitdist` 的申报条件是同一个合取
	//   `restir && denoiseShape`（装配层 `main_gi.cppm` 的注册处 + `appendRtgiAttachments`），所以
	//   「pack 在图里」与「那张图存在」同真同假 —— 与上面四张 pack 输出同一位处的性质。
	//   判点写在代码里反而是第二个真相源（那里若与合取漂开，症状是 pack 读一张没人写的图）。
	// 与四张输出**同规格**（signal 档 + 半分辨率 + 双 view），所以同一条 `ensureRtgiAtrousSlot`，
	// 取的是 `sampled`（本 pass 只读）。
	auto hitTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiHitDistName);
	if (!hitTarget)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", kRtgiHitDistName,
			hitTarget.error().describe()));

	// ── ③ shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 10 条（0..8 + sceneHeader(22)）。`import scene` 把 8 段全写进接口表，
	// 本 pass 只真吃 22 那一段（`worldFromDepth` 的 skyInvVP）——声明了但没映射的段不报错
	// （`resolveComputeBindings` 只咬「映射了表里没有的名字」），逐字同 rtgi_atrous / upsample。
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_fixed", HeapSlot{fixedSlot->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_velocity", HeapSlot{velocitySlot}},
		// P1：命中距离（binding 9，图侧那条输入边见 `rtgiDenoisePackPassDesc`）。按**变量名**烘 mapping，
		// 位序不承重；承重的是这条 mapping 与那条读边**同生同死**。
		{"g_hitdist", HeapSlot{hitTarget->sampled}},
		{"g_outRadiance", HeapSlot{outSlots[0]}},
		{"g_outGuides0", HeapSlot{outSlots[1]}},
		{"g_outGuides1", HeapSlot{outSlots[2]}},
		{"g_outMotion", HeapSlot{outSlots[3]}},
		// P3（2026-11-18）：线性视深的输出 + 上一帧历史（confidence 的 prevZ）。门关/外部档这两枚
		// 是上面两枚已有槽的**别名**（见 ②d），门位 0 保证零读零写。
		{"g_outViewZ", HeapSlot{p3Slots.viewZStorage}},
		{"g_history", HeapSlot{p3Slots.historySampled}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		// 🔴 P3 起本 pass **真的**读 TAA 区（`readTaaPrevViewProj` = mvZ 的来源），所以这枚 mapping
		// 承重：少了它，SPV 里声明的 binding 30 没有描述符 —— 而 `resolveComputeBindings` **只咬**
		// "映射了表里没有的名字"，反向（声明了没映射）不响，画面上 mvZ 会变成"别的图的内容"。
		// 判据 = `tests/test_restir_gi.cppm` 的「P3 真 mvZ 与历史置信度源树契约」③。
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_denoise_pack.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: denoise_shape pack half-res {}x{} / workgroup 8x8"
			"（fixed sampled slot {} + depth {} / normal {} / metalrough {} / velocity {} → "
			"radiance/guides0/guides1/motion storage slot {}/{}/{}/{}；radiance .rgb 恒等、"
			".w = **真** hitDist（`rtgi_hitdist` sampled slot {} 的 `.x` 米制 → denoiseNormHitDist，"
			"米刻度 hitdist_meter_scale={} ← 活值，与 resolve 那一路同一个数），"
			"guides0 .z = **真** confidence（几何量，不读辐射）、motion .xy = 真 MV、"
			".z = **真** mvZ。门关 = 本行不出现。"
			"P3：分通道档另写 `rtgi_denoise_viewz`（storage slot {}，本帧**线性**视深）"
			"并读 `rtgi_denoise_hist`（sampled slot {}）的 `.a` 当 prevZ；门关档这两枚是别名。"
			"债-204：spec 链整条摘除，出口档={}。",
			halfExtent.width, halfExtent.height, fixedSlot->sampled, depthSlot, normalSlot,
			metalroughSlot, velocitySlot, outSlots[0], outSlots[1], outSlots[2], outSlots[3],
			hitTarget->sampled, denoise->value.hitdistMeterScale,
			p3Slots.viewZStorage, p3Slots.historySampled, splitTail ? 1 : 0);
}

void RtgiDenoisePack::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同 `RtgiRealtime::record`（构造期缓存在 resize 后就是两个
	// 真相源：守卫按旧尺寸放行越界写，或新像素被早退成未初始化 texel）。
	// 🔴 `half = floor(full / kRtgiSignalScale)`（`scaleRtExtent`）⟹「full == downscale·half」只在
	//   **偶数**渲染网格下精确，而 shader 侧的格↔全换算一律取 `rtgi_signal_grid.slang` 的那个**整数**
	//   倍数（`rtgiSignalFullPix`，与 CPU 的 `kRtgiSignalDownscale` 由测试对账）。
	//   奇数档要真按 full 归一，得把 fullW/fullH 传进本 pass 的 push（temporal 今天只有 halfW/halfH）。
	halfExtent = sizeExtent;
	// fullW/fullH = 执行器给的**本帧渲染网格**，与 `rtgi_restir_impl.cppm` 的 `fullExtent` 同一个
	// 来源、同一个口径（半→全纹素换算、uv 归一化、motion 的分辨率归一都吃它）；同样**不缓存**
	// （上面那条红线的同一句）。
	const RtgiDenoisePackPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		// 🔴 **逐帧现取活值**（`rtgi.denoise.hitdist_meter_scale`，两帧之间可被热载改掉）；
		// 抄一份进成员 = 热载改不到，而这枚键的存在理由就是"扫档不重启"（本块其余七枚同一条纪律）。
		.hitDistMeterScale = denoise->value.hitdistMeterScale,
		// 🔴 与构造期"领不领 viewz/history 两枚描述符"、与图侧"挂不挂那两条边"同源。
		.splitTail = splitTail ? 1u : 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom = `rtgi_denoise_radiance` 的 extent 与申报的 workgroup 现算）——
	// 本模块不再算第二遍（口径红线逐字同链上其余节点体）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

RtgiDenoiseTemporal::RtgiDenoiseTemporal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, vk::Extent2D renderExtent,
	std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool enabled, bool splitTail)
	: rtCache(rtCache), sceneData(sceneData), denoise(std::move(denoiseLive)),
	  splitTail(splitTail) {
	// 🔴 **活值载体不许为空**（2026-11-17 热载这一刀）：本类每帧 `record()` 要解引用它，空指针的
	// 现场是"第一帧录制期崩"——离真正的错误（装配层没把 ctx 里那份传下来）隔了一整段启动。
	// 判点读的是**成员**（初始化列表里刚移进来的那份）。形参因此**改名** `denoiseLive`：
	// 与成员同名 = 函数体内每次写 `denoise` 都吃的是形参（遮蔽），而它已经被移空 ⟹ 本类构造体
	// 末尾那条启动日志会拿 `denoise->value.*` 去取一个**空 shared_ptr 的字段地址**（实测
	// SIGSEGV：`movss (%rax)`，rax=0）。判点写在早退之前：nullptr 与门开门关都是装配接线错，
	// 早退拦不住它（且本检查只读一个指针，不发任何 Vulkan 调用 ⟹「门关 = 零设备调用」不变）。
	if (!denoise)
		refuseRtgiDenoise("RtgiDenoiseLive 活值载体为空——装配层没把 registry.ctx() 里那一份传给"
			"节点体（本类每帧要读它填 push，空指针 = 第一帧录制期解引用）");
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），逐字同上。
	// ⚠ 引用成员 `rtCache` 在**早退之前**就已绑好——那只是绑引用，不发 Vulkan 调用。
	if (!enabled)
		return;
	// 与 pack 同一条口径：本 pass 的输出尺寸 = pack 的输出尺寸 = 同一个 resolvedRtExtent
	// （两处各写一份 floor = 每帧 RT 重建）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	// 🔴 **六张图的名字**唯一来源 = `rtgiDenoiseSignalNames()`（图侧 `rtgiDenoiseTemporalPassDesc` 挂边时
	//   吃的是**同一个**返回值）。下面凡是图名的地方一律从这份取，不许再出现第二处映射。
	const auto names = rtgiDenoiseSignalNames();

	// ── ① 输入四张（pack 本帧刚写的）：取**采样**槽 ──
	// 🔴 四张**必须全领到**（逐字同 pack 那条）：少一张 = 那条通道指到别的图的 storage 槽，
	//   画面照动、compile 照过、VVL 照静默，只有 guides 的一个字段是错的。
	// 🔴 同一份 `kRtgiDenoisePackOutputNames`：pack 写它的顺序、temporal 读它的顺序、图侧挂边的顺序
	//   三方同源（temporal 的 SPV 里 binding 0..3 就按这个序声明）。
	// 🔴 六张图的名字取自 `rtgiDenoiseSignalNames()`，与图侧 `rtgiDenoiseTemporalPassDesc` 挂的那条边是
	//   **同一个返回值**（债-204 起只有 diffuse 一路）。
	std::array<uint32_t, kRtgiDenoisePackOutputNames.size()> inSlots{};
	std::array<std::string_view, kRtgiDenoisePackOutputNames.size()> inputNames
		= kRtgiDenoisePackOutputNames;
	// 🔴 只覆盖**第 0 枚**（radiance）：guides0 / guides1 / motion 三枚两路**共用同一张图**。
	//   从 `kRtgiDenoisePackOutputNames` 拷出来再改一格，而不是手写四枚名字 —— 后者等于给"哪三枚
	//   共享"开第二份真相（漏抄一枚就把共享的 guides 换成另一张图，而 SPV 那边照读不误）。
	inputNames[0] = names.radiance;
	for (size_t i = 0; i < inputNames.size(); ++i) {
		auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, inputNames[i]);
		if (!target)
			refuseRtgiDenoise(fmt::format("{} RT 采样槽失败（temporal 的输入）：{}",
				inputNames[i], target.error().describe()));
		inSlots[i] = target->sampled;
	}

	// ── ② 本帧二阶矩 `rtgi_fixed2`（生产段刚写的）：取**采样**槽 ──
	// 走 `ensureRtgiFixed2Slot`（与 à-trous 三轮同一个函数、同一份规格 = `kRtgiMomentFormat` +
	// 半分辨率）。第四刀起本 pass 的**两条矩输出各自与自己的源同格式**：accum 是 rgba16f 的 L、
	// accum2 是 rgba32f 的 L²+var（= 源 fixed2 的格式）。原来那个"输入比输出高一档精度"的落差
	// 已随格式改回消失 —— 保留 rgba16f 会让 L²（天空 L~400 ⟹ 1.6e5）超过 fp16 上限 65504。
	// ⚠ 第六刀的第三条输出 `rtgi_denoise_len` **没有源图**（它是本 pass 自己算出来的整数计数），
	//   所以"跟着源走"那条判据对它不适用，格式由量本身决定 = signal（见 `kRtgiDenoiseLenName`）。
	// 🔴 P2a 第 2 步：本帧矩源**按名领**，名字只有一个来源 = `rtgiDenoiseMomentsName(splitTail)`
	//   （图侧那条输入边吃的是**同一个函数**的返回值；图边指一张、描述符指另一张 = 本仓那条
	//   静默错，而且这次连数值口径一起错：把方差当二阶矩减下去，σ_l 会塌成 eps）。
	//   门关档拿到的还是 `rtgi_fixed2`，且 `ensureRtgiDenoiseMomentSlot` 与
	//   `ensureRtgiFixed2Slot` 在 rtslot 里是**同一个内部 ensure** 的两个薄壳（同格式同缩放）
	//   ⟹ 本行对门关档不是"换成另一份规格"，而是同一个规格的第二个入口。
	//   债-204 起只剩门关（`rtgi_fixed2`）与分通道档（`rtgi_fixed_variance`）两枚取值。
	const auto momentsName = rtgiDenoiseMomentsName(splitTail);
	auto momentsSlot = ensureRtgiDenoiseMomentSlot(rtCache, renderExtent, momentsName);
	if (!momentsSlot)
		refuseRtgiDenoise(fmt::format("{} RT 采样槽失败（temporal 的矩输入）：{}",
			momentsName, momentsSlot.error().describe()));

	// ── ②b P3（2026-11-18）：本帧**线性视深**（confidence/深度判据的 mvZ 一侧）──
	// 判点 = 构造期那一个 bool（与图侧那条输入边同源：`rtgiDenoiseTemporalPassDesc` 的 `splitTail`
	// 决定挂不挂，本格决定领不领，push 位 `splitTail` 决定 shader 读不读 —— 三处同一个值）。
	// 领槽 + 别名的全部理由住在 `resolveTemporalViewZSlot`：那条契约有自己的失效形态（别名指错 =
	// 分通道档的深度判据拿别张图的 `.a` 当视深，接受率静默漂）与独立失败出口，混在构造体里时
	// 构造体认知复杂度当场超线（实测 19 > 15，2026-11-18）——拆的判据是职责边界，不是行数。
	const uint32_t viewZSampled = resolveTemporalViewZSlot(rtCache, renderExtent, splitTail,
		inSlots[1]);  // 别名目标 = 上面四张输入里的 g_guides0

	// ── ③ **四**张跨帧历史（`rtgi_denoise_hist*`）：采样槽 + 构造期 generation + 把名字留成成员 ──
	// 取值本体住在 `ensureTemporalHistories`（四张历史的领槽/generation/名字**三样成对**交出来，
	// 是"跨帧簿记的基准"这条独立判据，与线性领图不同轴；拆的判据与逐条理由在那条注释里）。
	// 🔴 规格走 `ensureRtgiHistoryTarget`（与对照臂 `rtgi_hist` / restir 那六张同一个函数）：
	//   这里多给一个 storageImage=true 就是多一枚描述符，`checkSpec` 的项数对账当场报漂移
	//   （写者是帧末 `rtgi_denoise_commit*` 那**八**条 blit 里属于本路的四条，不是 compute）。
	// 🔴 构造期记下的**四**枚 generation 是换代判据的**基准**：`record` 每帧读当前值与它们比，
	//   **任一枚**变了 = 那张图被重建（resize 的 extent 漂移路径，⚠ 也包括格式失配那条），
	//   新图内容未定义 ⟹ 本帧历史不可用。为什么必须四枚一起判：shader 里两条矩与两条帧数计数
	//   共用同一个 `if` 块（同一个 prevPx、同一组判据），任何一张新而其余旧 = 让 m1 / m2 / A_s /
	//   A_f 来自不同帧 —— 正是本尾要消掉的那个病的反向版本。M2 那第四枚不是"顺手多记一个"：
	//   快历史换代而慢历史不换新时，界会来自一块未定义内容的格子（`.a` 随机非零 ⟹ 被当成有历史）。
	// 🔴 名字**同时留成成员**（`histNames`）：`record` 每帧要比的就是这四个，而不是全局那张
	//   diffuse 名单 —— P2b 起两条链各有四张，读错一族 = 比错对象（不响）。
	const auto histTargets = ensureTemporalHistories(rtCache, halfExtent);
	const std::array<uint32_t, kRtgiDenoiseHistNames.size()>& histSlots = histTargets.sampled;
	histEpoch = historyGenerationEpoch(histTargets.generations);
	histNames = histTargets.names;

	// ── ④ **四**张输出：storage 槽给 g_out / g_out2 / g_outLen / g_outFast，采样槽给 à-trous 三轮
	//   与帧末四条 commit ──
	// 🔴 四张**必须全领到**（逐字同 pack 那条）：少领一张，那条 mapping 就指到 0 号槽（恰好是别的
	//   图），画面照动、VVL 照静默，而本刀的全部意义就在少领的那张上。
	// 🔴 四张**各走自己的 ensure**，因为格式不同（accum / len / fast = signal，accum2 = moment）；
	//   四枚 ensure 内部都是「半分辨率 + 采样项 + storage 项」，只差 `resolveRgFormat` 吃的那
	//   个格式名。写成四行而不是一个循环 + 一个 bool，是为了让「哪张图什么格式」在代码里
	//   一眼可见——这个配对错了不报错（见 ③ 那条重建 ping-pong），所以不给它可参数化的余地。
	auto accumTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, names.accum);
	if (!accumTarget)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", names.accum,
			accumTarget.error().describe()));
	auto accum2Target = ensureRtgiDenoiseMomentSlot(rtCache, renderExtent, names.accum2);
	if (!accum2Target)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", names.accum2,
			accum2Target.error().describe()));
	// 第六刀：慢历史的帧数那张走 **signal**（与 accum 同一条 `ensureRtgiAtrousSlot`，按名领槽）——
	// 它存 1..12 的整数（M2b），fp16 逐个精确，不需要 moment 档（判据见 `kRtgiDenoiseLenName` 声明处）。
	auto lenTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, names.len);
	if (!lenTarget)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", names.len,
			lenTarget.error().describe()));
	// M2：快历史那张也走 **signal**（同一条 ensure、同样按名领槽）：`.rgb` 存 L、`.a` 存 1..6 的
	// 帧数，两半共用一档没有折衷（判据见 `kRtgiDenoiseFastName` 声明处）。
	// ⚠ 它**不喂** à-trous、也**不喂** unpack：那张图唯一的读者是下一帧的 temporal 自己。这里领
	//   采样槽的意义只有一条 = 给帧末 `rtgi_denoise_commit_fast` 那条 blit 当目的端（与 len 同形态）。
	auto fastTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, names.fast);
	if (!fastTarget)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", names.fast,
			fastTarget.error().describe()));
	// 🔴 四条按 `kRtgiDenoiseTemporalOutputNames` 的**位置**对齐 shader 的 binding 序（accum / accum2 /
	//   len / fast = 5 / 8 / 10 / 12）。这张聚合初始化少一项会把它默认成 0 号槽（= radiance），
	//   而 0 号槽是个合法描述符 ⟹ 不抛、不红，只是那条支线悄悄没了。机器判据 =
	//   `test_compute_bindings` 那张 12 键的 temporal 绑定表。
	// 🔴 P2a 第 2 步：四张**按名**领（名字 = `names`，两路各一份），格式档仍是"accum / len / fast
	//   走 signal、accum2 走 moment"那一条 —— 两路**同规格**是同一个 SPV 能跑两遍的前提。
	std::array<uint32_t, kRtgiDenoiseTemporalOutputNames.size()> outSlots{
		accumTarget->storage, accum2Target->storage, lenTarget->storage, fastTarget->storage};

	// ── ⑤ shader object：binding **变量名** → 堆槽 ──
	// 🔴 本 shader **不 import scene**（viewZ 由 pack 算好交过来、重投影吃的是 pack 已换算成 UV
	//   的位移）⟹ SPV 里没有 sceneHeader(22)，mapping 表就少一条。**多映射一条没声明的描述符 =
	//   VVL 报布局不符**（先例 = restir_spatial 那条「少见的两条」），所以这里不能照 pack 抄。
	// ⚠ 本类构造参数里的 `sceneData` **不在这张表里**：它只在 `record` 里被读一个 CPU 侧 bool
	//   （相机跳切位）。判据 = `tests/test_compute_bindings.cppm` 那条「temporal 不该 import scene」，
	//   所以"接了相机跳切"与"给 temporal 绑 sceneHeader"是两件事，后者会让这条当场红。
	// 历史**排在最后**（与图侧那条输入边的顺序同源：跨帧读排在最新写之后，barrier 链才成立）。
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_radiance", HeapSlot{inSlots[0]}},
		{"g_guides0", HeapSlot{inSlots[1]}},
		{"g_guides1", HeapSlot{inSlots[2]}},
		{"g_motion", HeapSlot{inSlots[3]}},
		{"g_history", HeapSlot{histSlots[0]}},
		{"g_out", HeapSlot{outSlots[0]}},
		// ── 第三刀新增：二阶矩那一条（6/7/8，与 0/4/5 一一对应）──
		// 🔴 顺序就是 shader 里的 binding 号序（号查构建期接口表，不手抄），而 `g_moments` 指
		//   `rtgi_fixed2` 的采样槽、`g_history2` 指 `rtgi_denoise_hist2`、`g_out2` 指 accum2 的存储槽。
		//   三条里错任何一条 = 描述符指一张图而图边按另一张转（VVL 未必响，画面只是"糊得不对"）。
		{"g_moments", HeapSlot{momentsSlot->sampled}},
		{"g_history2", HeapSlot{histSlots[1]}},
		{"g_out2", HeapSlot{outSlots[1]}},
		// ── 第六刀新增：history length 那一条（9/10）──
		// 🔴 与上面两条同构：读的是 hist_len 的**采样**槽、写的是 len 的**存储**槽。这两条指错
		//   （比如 g_historyLen 指到 hist、g_outLen 指到 accum 的存储槽）**不会**启动期抛——
		//   名字都在接口表里、号也查得到，只是权重吃了一个与帧数无关的数（画面"收敛得不太对"）。
		{"g_historyLen", HeapSlot{histSlots[2]}},
		{"g_outLen", HeapSlot{outSlots[2]}},
		// ── M2 新增：快历史那一条（11/12）──
		// 🔴 与上面两条同构（读历史用**采样**槽、写输出用**存储**槽），但这两条指错的后果比第六刀
		//   那两条更隐蔽：`g_historyFast` 若指到 `hist_len` 的槽 ⟹ `.rgb` 读到一个整数、`.a` 读到 0
		//   ⟹ 3×3 统计恒空 ⟹ `denoiseChanStatsClip` 原样返回 ⟹ **clamp-to-fast 静默退化成"没接"**，
		//   而 alpha（1/帽子）照旧生效 ⟹ 只剩"帽子加长"那一半的坏处（滞后变差），且没有任何一条
		//   运行期断言会红。这正是本文件上面反复说的那类"画面照动"的错，判据只能在绑定表。
		{"g_historyFast", HeapSlot{histSlots[3]}},
		{"g_outFast", HeapSlot{outSlots[3]}},
		// ── P3 新增（13）：本帧线性视深（分通道档专用；门关/外部 = guides0 的别名）──
		// 🔴 指错不响：若这一枚被烘到 `g_guides0` 之外的另一张 signal 图（radiance / accum），
		//   分通道档的深度判据会拿**颜色**的 `.a`（= 那一格的 viewZ 或 0/1）当视深用，接受率静默
		//   漂，而图边与描述符都在场 —— 判据 = `tests/test_compute_bindings.cppm` 的 14 键表 +
		//   「P3 真 mvZ 与历史置信度源树契约」①b（按名 mapping 恰一条）。
		{"g_viewZ", HeapSlot{viewZSampled}},
		// ── 债-215（14）：上一帧法向快照，历史侧去遮挡判据读它（与 g_history 同格同口径）──
		// 🔴 指错不响（名字在接口表里、号也查得到）：若烘到本帧 guides1 的采样槽，就等于没修，
		//   推拉时的贴地亮环照旧；判据 = tests/test_compute_bindings 的 15 键表 + 裁图读数。
		{"g_historyNormals", HeapSlot{histSlots[4]}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_denoise_temporal.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: denoise_shape temporal half-res {}x{} / workgroup 8x8"
			"（radiance/guides0/guides1/motion sampled {}/{}/{}/{} + {} sampled {} + 四张历史 {}/{}/{}/{}"
			" sampled {}/{}/{}/{} → 四张输出 {}/{}/{}/{} storage slot {}/{}/{}/{}；"
			"**双速历史**：慢历史 A≤{} 与快历史 A_f≤{} 吃同一次重投影与同一组判据，"
			"alpha = 1/帧数（线性累积 ⟹ 稳态 1/A 与 1/A_f；confidence **不乘进** alpha）；"
			"慢历史混入前按**快历史 3×3 的 μ±{}σ**（YCoCg 逐通道）裁剪；二阶矩与慢历史同一个 alpha、"
			"**不**吃钳位；门关 = 本行不出现）"
			// 🔴 上面这行末尾**没有逗号**：这句"🔴 回声的是配置生效值"必须是**格式串的一部分**。
			// 逗号曾放在上一行行末 ⟹ 这句变成 `info()` 的**第一枚实参**（27 个 `{}` 吃 28 枚实参），
			// 于是全行数值**错位一格**（half-res 那两格印成了这句中文注记，末位 float 没人吃），
			// 且这条"多一枚实参"的形态在本文件被踩成**启动期 SIGSEGV**（2026-11-17：给这句加一行
			// 注释文字之后当场炸在 spdlog::logger::log_，同一条调用在 HEAD 上参数个数就已不匹配）。
			// 加注释要挑对位置：往格式串里加字是安全的，往实参表里加字 = 又多一枚实参。
			"🔴 上面那三个数**回声的是配置生效值**（`rtgi.denoise.slow_history` / "
			"`fast_history` / `clip_gamma` → push），不是文件里的常数：扫档时先核这一行，"
			"它和请求的档不一致 = 键没落到 push（配置名拼错 / 注入没生效 / 构造体填错格）。"
			"⚠ 本行只在**启动期**打一次 = 回声的是起跑那一刻的档；热载改值后的生效值看 "
			"`hot_reload: runtime.lua` 那一行（2026-11-17 起这三枚可不重启换档）。"
			// ── P3（2026-11-18）追加的三格**全部排在格式串末尾**（同上那条纪律：中间插字安全，
			//    中间插 `{}` 会让后面所有实参错位）。枚数与实参**一一对应**：viewZ sampled /
			//    置信度加成 / 出口档。 ──
			"P3：`rtgi_denoise_viewz` sampled {}（分通道档的深度判据吃它 + pack 的真 mvZ；"
			"门关/外部档那一枚是 guides0 的**别名**且一次都不读）；慢历史帽 = slow_history + "
			"confidence_extra · conf，本实例那一枚 confidence_extra={}"
			"（0 = 帽逐位等于 slow_history）；出口档={}",
			halfExtent.width, halfExtent.height, inSlots[0], inSlots[1], inSlots[2], inSlots[3],
			momentsName, momentsSlot->sampled,
			// 🔴 P2b：四张历史的名字**按路打**（原来是常量 `kRtgiDenoiseHistNames` ⟹ spec 那一路的
			//   启动行会说"我读 rtgi_denoise_hist"，而它读的是 `_spec` 那一族 —— 日志在此处就成了
			//   第二份（错的）真相，与本文件上面那条"日志回声的是槽号而不是解释方式"同一个病）。
			histNames[0], histNames[1], histNames[2], histNames[3],
			histSlots[0], histSlots[1], histSlots[2], histSlots[3],
			// 🔴 四张输出的**名字**也必须按档打（原来打的是 `kRtgiDenoiseTemporalOutputNames` 那枚常量
			//   ⟹ specular 那一路的启动行会说"我写 rtgi_denoise_accum"，而槽号是另一张图的：正是本文件
			//   反复写的"日志回声的是槽号而不是解释方式"那类错，日志在此处就成了第二份（错的）真相）。
			names.accum, names.accum2, names.len, names.fast,
			outSlots[0], outSlots[1], outSlots[2], outSlots[3],
			denoise->value.slowHistory, denoise->value.fastHistory, denoise->value.clipGamma,
			viewZSampled, denoiseConfidenceExtra(denoise->value),
			this->splitTail ? 1 : 0);
}

void RtgiDenoiseTemporal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	// 尺寸逐帧取执行器给的，理由逐字同 pack。
	halfExtent = sizeExtent;

	// ── 历史换代判据（逐字照 `RtgiRestirTemporal::record`，差别只在枚数：那边六张、这边四张）──
	// generation 变了 = 图被重建（resize 的 extent 漂移路径），新图内容未定义 ⟹ 本帧历史不可用。
	// 🔴 判据读的是 `find` 而不是构造期那四枚值：`ensure` 每帧由执行器再走一遍，resize 之后
	//   generation 就地变了，而本类构造只发生一次。
	// 🔴 **四枚任一变都算换代**（第三刀起两张历史、第六刀起第三张 = 慢历史帧数、M2 起第四张 =
	//   快历史）。理由不是"这几张图恰好一起重建所以可以只看一枚"，而是 shader 里两条矩与两条
	//   帧数计数共用同一个 `if` 块 ⟹ 少判一枚，那一帧就会把同帧的 m1/m2 与来自已作废旧图的
	//   A_s/A_f 混进同一个 alpha（A 大了 alpha 就小了 = 该重信本帧的地方反而更信历史 = 拖影）。
	//   M2 之后这一条的分量还重了一层：`A_f` 与快历史 `.rgb` 同时是**界的来源**，界吃垃圾的时候
	//   被钳的是整段慢历史。判据写成逐枚独立读数是为了"分叉了会响"，不信任"它们不会分叉"。
	// ⚠ 循环体按 `histNames` 长（构造期由 `denoiseHistSpecs(specPath)` 填的本路四张），所以新增一张
	//   历史**不需要**改这里（改的是构造期那张规格表 + 上面 bindings 的两条）。
	std::array<uint64_t, kRtgiDenoiseHistNames.size()> currentGenerations{};
	for (size_t i = 0; i < histNames.size(); ++i) {
		const auto* rt = rtCache.find(std::string{histNames[i]}.c_str());
		currentGenerations[i] = rt == nullptr ? 0u : rt->generation;
	}
	// 任一代变都算换代；基准在 helper 里同刻推进（精确比较，不是哈希）。
	const bool histChanged = historyGenerationAdvanced(histEpoch, currentGenerations);

	// ── 相机跳切 / 瞬移（CPU 侧位集，**不占描述符**）──
	// 厂商去噪器那条路一直有它（`resetHistory = firstFrame || !cam.historyValid`），本尾此前只判
	// 换代与首帧 ⟹ 跳切那一帧把**另一个视图**当成"同一视图的上一帧"混进来（能量叠加 / 拖影）：
	// temporal 的重投影只吃 pack 的 velocity，而 velocity 里从来没有这个跳切位移量。
	// 来源含首帧 / resize / 跳切三种失效形态（B2 起 = `HistoryEvents` 单一来源，
	// `invalidatesTemporalHistory` 是唯一策略点；aa 开关不参与，静止机位下除首帧外恒 true）。
	const bool cameraOk = !invalidatesTemporalHistory(sceneData.historyEvents());
	// 材质换代通知位（`HistoryEvent::MaterialEpoch`）的消费点：不失效历史（见
	// `history_events.cppm` 策略），只经 `SceneDataService` 快照观测本次脉冲并出声供诊断。
	if (auto* logger = KDXLogger::getInstance();
		logger && sceneData.historyEventSnapshot().materialEpochThisFrame && frameIndex > 0u)
		logger->info("rtgi: denoise_shape temporal 收到材质换代通知 frame={}（不失效历史；由逐像素材质判据处理）",
			frameIndex);
	// 🔵 **诊断行**（不是产品日志）：只在「事件位集说历史不可用，而 generation 与帧号都说可用」时
	//   出声。正常静止档**一次都不该出现**；出现到刷屏 = 这一位的来源错了（历史被整条关掉，
	//   现场正是格式失配那条"换代判据恒失效"的同形病）。resize 那一帧会合法地出一行。
	if (auto* logger = KDXLogger::getInstance(); logger && !cameraOk && frameIndex > 0u)
		logger->info("rtgi: denoise_shape temporal 历史作废 frame={} histChanged={} "
			"cameraHistoryValid={}（换代与首帧之外的作废只能来自相机跳切；静止长跑里这行不该反复出现）",
			frameIndex, histChanged, cameraOk);

	const RtgiDenoiseTemporalPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		// 首帧（frameIndex 0）没有上一帧；换代帧的新图没内容；相机跳切帧的上一帧是**另一个视图**。
		// 三条任一成立都让 shader 走「只用本帧」那条分支（这就是 shader 侧不需要第三态的原因）。
		// 🔴 三条必须**同时**在：少了 `cameraOk` 就是本刀修的病；少了 `!histChanged` 会在 resize
		//   后把未定义内容当历史。机器判据 = `tests/test_restir_gi.cppm` 的「denoise 自研尾历史判据」
		//   那条源树锚（删掉任一个操作数即红，实测）。
		// 🔴 P2b（2026-11-18）：这里**不再有**第四枚 `withHistory`。P2a 那一档它是必需的（spec 那
		//   一路没有 `_spec` 历史附件，四张历史描述符是从 diffuse 那四张**借**来的，必须有一位保证
		//   shader 一次都不读）。现在两条链各有自己的四张 ⟹ 两路都该有历史 ⟹ 那枚 bool 恒真，
		//   留着 = 给一个不可达状态写静默语义（本仓对"多一档不可能的开关"的一贯处置：删）。
		//   "本路读的是哪四张"从此由 `histNames` 承重（构造期由 `denoiseHistSpecs(specPath)` 定死），
		//   不再由 push 位承重 —— 换错一族仍然会让两条链互混历史，而那条判据在绑定表与 static_assert。
		// ⚠ 与 restir 那边不同，本枚 push 里**没有** frameIndex：temporal 的 shader 里没有随机数、
		//   没有邻域起点，帧号不进任何数值路径（它只在这里当一次"是不是第 0 帧"）。
		.historyValid = (frameIndex > 0u && !histChanged && cameraOk) ? 1u : 0u,
		// ── 三条**数值**字段：逐字抄自**活值**（`rtgi.denoise`，两帧之间可被热载改掉）──
		// 🔴 用**指定初始化**（`.slowHistory = …`）而不是位置聚合：债-118 记着「调用点用位置聚合
		//   初始化时生成物重新失去保护」，而本枚 push 的 @12/@16/@20 三格**同型相邻**（全是 float），
		//   顺序抄错一格 = 拿 γ 当帽子用（画面照动、VVL 照静默、启动日志那三格回声还会"看着对"）。
		//   按名填 ⟹ 生成物改名/换序时本处编不过，这条保护才是真的。
		// ⚠ 填值处**不校验、不夹取、不写默认数**（判点在解析期，热载那条写入路径也经它，
		//   理由 → `RtgiDenoiseTuning` 声明处）。
		.slowHistory = denoise->value.slowHistory,
		.fastHistory = denoise->value.fastHistory,
		.clipGamma = denoise->value.clipGamma,
		// 🔴 与上面 `momentsSlot` 同源于构造期那一个 bool（`rtgiDenoiseMomentsName(splitTail)`）：
		//   位说"这是方差"而槽里是二阶矩（或反之）= 拼出来的 m2 差一个 `m1²`，σ_l 当场失真，
		//   而启动日志那行还会照常打（它回声的是槽号，不是解释方式）。
		.splitTail = splitTail ? 1u : 0u,
		// ── P3 第七格：慢历史帽加成（`confidence_extra`，逐帧从活值现取）──
		.confidenceExtra = denoiseConfidenceExtra(denoise->value),
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom = `rtgi_denoise_accum` 的 extent 与申报的 workgroup 现算）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
	// 帧号自持递增（本类唯一读者就是上面那条 `frameIndex > 0`，与同链其余节点的计数无关）。
	++frameIndex;
}

RtgiDenoiseUnpack::RtgiDenoiseUnpack(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t albedoSlot, uint32_t metalroughSlot,
	vk::Extent2D renderExtent, bool enabled, bool splitTail) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），逐字同上。
	if (!enabled)
		return;
	// 🔴 形参 → 成员（P2a 第 2 步实测漏过一次）：`record()` 里填 push 位的是**成员**，
	//   而构造体里下面那几处（领槽、日志回显）读的是**形参**。漏这一行 = 日志与描述符都说
	//   "出口档=1"、而 push 位恒 0 ⟹ shader 走逐字节拷贝那一支，把 **diffuseDemod** 原样
	//   交给消费者（少乘一次 albedo·(1−metallic)）——画面整片发白，而启动行照打、一条断言
	//   都不红（实测 2026-11-18：W 湿面机位 mean_luma 对 N0 +89.8%）。
	//   同名形参遮蔽是这一类错的同一个来源，本文件头 `RtgiDenoisePack` 那条记过同型现场。
	// ⚠ 与下面 `bindings` 的 `splitTail ? albedoSlot : diffuseSlot->sampled` 同源：三处
	//   （槽 / 日志 / push 位）必须是**同一个** bool，故在首行之后一次落到成员上。
	this->splitTail = splitTail;
	// 与 pack 同一条口径：unpack 的输出尺寸 = 第 3 轮 à-trous 的输出尺寸 = 同一个
	// resolvedRtExtent（两处各写一份 floor = 每帧 RT 重建）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输入 `rtgi_diffuse`（第 3 轮 à-trous 刚写的）：取**采样**槽 ──
	auto diffuseSlot = ensureRtgiDiffuseSlot(rtCache, renderExtent);
	if (!diffuseSlot)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", kRtgiDiffuseName,
			diffuseSlot.error().describe()));

	// ── ② 输出 `rtgi_denoise_diffuse`：storage 槽给 g_out，采样槽给 upsample ──
	// 同 pack 那条理由：与 à-trous 三张图同一条契约的又一个实例，直接按名复用同一个 ensure。
	auto outTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiDenoiseDiffuseName);
	if (!outTarget)
		refuseRtgiDenoise(fmt::format("{} RT 创建失败：{}", kRtgiDenoiseDiffuseName,
			outTarget.error().describe()));

	// ── ④ shader object：binding **变量名** → 堆槽 ──
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_diffuse", HeapSlot{diffuseSlot->sampled}},
		{"g_out", HeapSlot{outTarget->storage}},
		// 全分辨率材质两路（门关档不读，见上面那条；槽由装配层按契约表序给，本类不 ensure）。
		{"g_albedo", HeapSlot{splitTail ? albedoSlot : diffuseSlot->sampled}},
		{"g_metalrough", HeapSlot{splitTail ? metalroughSlot : diffuseSlot->sampled}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_denoise_unpack.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: denoise_shape unpack half-res {}x{} / workgroup 8x8"
			"（diffuse sampled slot {} + albedo {} / metalrough {}"
			" → denoise_diffuse storage slot {}；出口档见末 —— 0 是逐字节拷贝四格全带，1 是"
			"「diffuse demod 按块左上材质重建出射」；债-204：spec 链整条摘除）。"
			"出口档={}",
			halfExtent.width, halfExtent.height, diffuseSlot->sampled,
			splitTail ? albedoSlot : diffuseSlot->sampled,
			splitTail ? metalroughSlot : diffuseSlot->sampled, outTarget->storage,
			splitTail ? 1 : 0);
}

void RtgiDenoiseUnpack::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同 pack。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	// P2a 第 2 步起本枚 push 的 @8/@12 从两枚保留格**升成** fullW/fullH（重建式要块左上材质，
	// 半→全纹素换算与夹边都需要全尺寸），@16 = 档位。与 `RtgiDenoisePackPush` 的前四格同形是巧合
	// 而不是约定（那边 @16 是米刻度），仍按**自己的**字段名填——逐字同上面那条「各按自己的钉法」。
	const RtgiDenoiseUnpackPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// 🔴 与构造期"领不领那三枚槽"、与图侧"挂不挂那三条输入边"同源于**同一个** bool。
		.splitTail = splitTail ? 1u : 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace Knodax
