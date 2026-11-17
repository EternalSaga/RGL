module;
#include <fmt/format.h>  // 抛错消息与启动行（rtgi_nrd 的接口 unit 不碰 fmt，这里带）
module rtgi_nrd:impl;

/**
 * `RtgiNrdPack` / `RtgiNrdTemporal` / `RtgiNrdUnpack` 的实现分区（接口 unit 因此不含 raii 成员
 * 之外的装配细节；先例逐字 = `rtgi_realtime:impl` / `rtgi_restir:impl`）。
 *
 * 拆成接口 + 实现两个 unit 的实际收益 = 编译并行度与 BMI 体积：接口 unit 被 `main:gi` import，
 * 把 `makeMappedCompute` 的装配体（要拉进 `shader` 的全套 RenderPipeline 声明）留在实现 unit 里，
 * 接口侧只看见三个类声明。
 */
import rtgi_nrd;
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import scene_data;
import render_target_cache;
import render_graph;  // kRtgiNrd* / kRtgiFixedName / kRtgiDiffuseName + resolvedRtExtent
                      // + ensureRtgiFixedSlot / ensureRtgiDiffuseSlot / ensureRtgiAtrousSlot
                      // + ensureRtgiHistoryTarget / resolveRgFormat
import compute_registry;
import shader;
import compute_push_types_generated;  // RtgiNrd*Push（反射生成物）

namespace RGL {

namespace {

/** 装配失败统一构造（消息前缀点名本门，与同链其余模块各带自己那条前缀同一条纪律）。 */
[[noreturn]] void refuseRtgiNrd(std::string message) {
	throw std::runtime_error(fmt::format("rtgi nrd_shape: {}", std::move(message)));
}

/**
 * 把一个**格式名**解析成 `vk::Format`（`kRtgiSignalFormat` / `kRtgiMomentFormat` → 枚举）。
 *
 * 只有四张历史附件需要现成的 `vk::Format`（`ensureRtgiHistoryTarget` 收枚举，而其余九张走
 * `ensureRtgiAtrousSlot` / `ensureRtgiNrdMomentSlot`，格式解析在 rtslot 内部）。这里不另写
 * 一份格式名——解析的入口仍是 `resolveRgFormat`，名字仍是那两个 `kRtgi*Format` 常量
 * （逐字同 `rtgi_restir_impl` 的 `ensureRestirHistories`，差别只在 restir 那六张恒为 moment、
 * 本尾三张**分属两个格式族**，所以收参数而不是写死）。
 */
vk::Format nrdFormat(std::string_view formatName) {
	return resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
}

/**
 * NRD 尾**三**张跨帧历史的 **(名字, 格式)** 对。
 *
 * 🔴 **必须与图侧 `kRtgiNrdAttachmentRows` 的三条 history 行逐字同**，而这条一致性**没有
 * 运行期机器判据**：`RenderTargetCache::ensure` 对同名附件的 format 失配是**重建**
 * （waitIdle + generation+1），不是报错。两侧一旦漂了，现场是每帧执行器按 A 格式建、
 * 本模块按 B 格式重建 ⟹ generation 每帧变 ⟹ `RtgiNrdTemporal::record` 的换代判据
 * **恒** historyValid=0 ⟹ 时域累积静默关闭，而画面"能动"、compile 照过、VVL 照静默。
 *
 * 所以名字与格式**成对写在一行**（先例 = `kRtgiNrdCommits` 的三元组：把"错位不会崩、不会
 * 报错"的接线做成一个元素，错位这件事在类型上就表达不出来），并由下面那条 static_assert
 * 钉住「本表的名字与换代判据读的 `kRtgiNrdHistNames` 同序同数」。
 * ⚠ 格式本身的对错由 `tests/test_render_graph.cppm` 的 nrd 用例钉**图侧**、由本表的注释
 *   约束**节点体侧**——写不出跨 TU 的编译期判据（图侧的表住在 `render_graph` 的分区里，
 *   外部模块 import 不到），这是一条已知的、靠测试两侧各自钉住的软约束。
 * ⚠ 第六刀新增的第三张（`rtgi_nrd_hist_len`）走 **signal**（rgba16f）而不是 moment：它存的是
 *   1..12 的整数计数（M2 把帽子从 10 放到 32，M2b 实测收回 12），fp16 精确表示 2048 以内的全部整数
 *   ⟹ 与 moment 档逐位同而省一半带宽。
 *   「len 与 hist_len 同格式」这件事由上面那条**跨 TU 源文本对账**（`tests/test_restir_gi.cppm`
 *   的 ⑤″）与图侧那条「每条 commit 源/目的同格式」的 static_assert 一起钉。
 * ⚠ M1（递归历史，2026-11-15）**没有**动这张表：三张历史的**名字/格式/顺序**一字未改，
 *   变的只有"第一张由哪条 blit 写"（源 `rtgi_nrd_accum` → à-trous 第 0 轮的输出）。
 *   格式不跟着变是因为数据本身没变档：那张图仍是半分辨率 rgba16f 的 L，只是"L 滤过一轮"。
 *   反过来说，如果哪天要给颜色历史加精度（例如把 viewZ 之外再多塞一个量），**这里就是那张表**，
 *   而它一旦漂，失效形态就是上面那条"每帧重建 ⟹ 换代判据恒失效"，不是报错。
 * ⚠ M2（双速历史，同日第二刀）**给这张表加了一行**（`rtgi_nrd_hist_fast`）。它是"新增一条跨帧
 *   状态"在本文件的**唯一**落点：generation 判据、采样槽、bindings 全都按这张表长，所以下面
 *   `record` 里那条循环与构造末尾的日志都不需要各写一个字面量 4。
 */
struct NrdHistSpec {
	std::string_view name;
	std::string_view format;  ///< 与图侧附件表的 history 行同值
};

constexpr std::array<NrdHistSpec, 4> kRtgiNrdHistSpecs{{
	{kRtgiNrdHistName, kRtgiSignalFormat},
	{kRtgiNrdHist2Name, kRtgiMomentFormat},
	{kRtgiNrdHistLenName, kRtgiSignalFormat},
	// M2（双速历史）的第四张：快历史。**signal 档**，两条理由都在 `kRtgiNrdFastName` 声明处
	// （`.rgb` 存的是 L 本身、`.a` 是 1..6 的整数帧数 ⟹ 与 moment 档逐位同而省一半带宽）。
	{kRtgiNrdHistFastName, kRtgiSignalFormat}}};

/**
 * 节点体侧 `kRtgiNrdHistSpecs` 的名字是否与图侧共用的 `kRtgiNrdHistNames` **同序**（数量由调用它
 * 那条 static_assert 先比，`&&` 短路 ⟹ 数量不同时不会越界读）。只用于编译期，不参与运行期。
 *
 * 🔴 判据写成 constexpr 循环而不是 `[0]==…[1]==…[2]==…` 的逐条硬编码：第六刀把两张涨到三张，
 *    硬编码每加一张就要跟着改，而**忘了改**的那次断言仍然绿（它只是少比了一张）。
 */
constexpr bool nrdHistSpecsMatchNames() {
	for (size_t i = 0; i < kRtgiNrdHistSpecs.size(); ++i)
		if (kRtgiNrdHistSpecs[i].name != kRtgiNrdHistNames[i])
			return false;
	return true;
}

static_assert(kRtgiNrdHistSpecs.size() == kRtgiNrdHistNames.size() && nrdHistSpecsMatchNames(),
	"kRtgiNrdHistSpecs 的名字必须与 kRtgiNrdHistNames 同序同数（换代判据按那张表读 generation，"
	"两边漂了就是把某一张历史的失效记到了另一张头上）");

}  // namespace

RtgiNrdPack::RtgiNrdPack(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	uint32_t normalSlot, uint32_t metalroughSlot, uint32_t velocitySlot,
	vk::Extent2D renderExtent, std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool enabled)
		: denoise(std::move(denoiseLive)) {
	// 🔴 活值载体的空指针判点**在早退之前**（逐字同 `RtgiNrdTemporal` 那条：nullptr 与门开门关
	// 都是装配接线错，早退拦不住它；本检查只读一个指针、不发任何 Vulkan 调用 ⟹「门关 = 零设备
	// 调用」这条构造性保证不变。那一条还记着同名形参遮蔽导致的实测 SIGSEGV，本类的形参因此
	// 叫 `denoiseLive` 而不是 `denoise`。
	if (!denoise)
		refuseRtgiNrd("RtgiDenoiseLive 活值载体为空——装配层没把 registry.ctx() 里那一份传给"
			" RtgiNrdPack（本类每帧要读 hitdistMeterScale 填 push，空指针 = 第一帧录制期解引用）");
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
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiFixedName,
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
	std::array<uint32_t, kRtgiNrdPackOutputNames.size()> outSlots{};
	for (size_t i = 0; i < kRtgiNrdPackOutputNames.size(); ++i) {
		auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdPackOutputNames[i]);
		if (!target)
			refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdPackOutputNames[i],
				target.error().describe()));
		outSlots[i] = target->storage;
	}

	// ── ②b P1 真 hitDist 的**采样**槽（`rtgi_hitdist`，resolve 本帧刚写的原始米制距离）──
	// 🔴 本 pass **不需要判门**：`RtgiNrdPack` 的注册条件与 `rtgi_hitdist` 的申报条件是同一个合取
	//   `restir && nrdShape`（装配层 `main_gi.cppm` 的注册处 + `appendRtgiAttachments`），所以
	//   「pack 在图里」与「那张图存在」同真同假 —— 与上面四张 pack 输出同一位处的性质。
	//   判点写在代码里反而是第二个真相源（那里若与合取漂开，症状是 pack 读一张没人写的图）。
	// 与四张输出**同规格**（signal 档 + 半分辨率 + 双 view），所以同一条 `ensureRtgiAtrousSlot`，
	// 取的是 `sampled`（本 pass 只读）。
	auto hitTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiHitDistName);
	if (!hitTarget)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiHitDistName,
			hitTarget.error().describe()));

	// ── ③ shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真声明的 10 条（0..8 + sceneHeader(22)）。`import scene` 把 8 段全写进接口表，
	// 本 pass 只真吃 22 那一段（`worldFromDepth` 的 skyInvVP）——声明了但没映射的段不报错
	// （`resolveComputeBindings` 只咬「映射了表里没有的名字」），逐字同 rtgi_atrous / upsample。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_fixed", HeapSlot{fixedSlot->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_velocity", HeapSlot{velocitySlot}},
		// P1：命中距离（binding 9，图侧那条输入边见 `rtgiNrdPackPassDesc`）。按**变量名**烘 mapping，
		// 位序不承重；承重的是这条 mapping 与那条读边**同生同死**。
		{"g_hitdist", HeapSlot{hitTarget->sampled}},
		{"g_outRadiance", HeapSlot{outSlots[0]}},
		{"g_outGuides0", HeapSlot{outSlots[1]}},
		{"g_outGuides1", HeapSlot{outSlots[2]}},
		{"g_outMotion", HeapSlot{outSlots[3]}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_nrd_pack.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: nrd_shape pack half-res {}x{} / workgroup 8x8"
			"（fixed sampled slot {} + depth {} / normal {} / metalrough {} / velocity {} → "
			"radiance/guides0/guides1/motion storage slot {}/{}/{}/{}；radiance .rgb 恒等、"
			".w = **真** hitDist（`rtgi_hitdist` sampled slot {} 的 `.x` 米制 → nrdNormHitDist，"
			"米刻度 hitdist_meter_scale={} ← 活值，与 resolve 那一路同一个数），"
			"guides0 .z = 假 confidence 1.0，motion .xy = 真 MV（相机运动，"
			"无逐物体运动）、.z = 假 mvZ 0——不是 NRD 的 ABI；门关 = 本行不出现）",
			halfExtent.width, halfExtent.height, fixedSlot->sampled, depthSlot, normalSlot,
			metalroughSlot, velocitySlot, outSlots[0], outSlots[1], outSlots[2], outSlots[3],
			hitTarget->sampled, denoise->value.hitdistMeterScale);
}

void RtgiNrdPack::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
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
	const RtgiNrdPackPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		// 🔴 **逐帧现取活值**（`rtgi.denoise.hitdist_meter_scale`，两帧之间可被热载改掉）；
		// 抄一份进成员 = 热载改不到，而这枚键的存在理由就是"扫档不重启"（另四枚同一条纪律）。
		.hitDistMeterScale = denoise->value.hitdistMeterScale,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom = `rtgi_nrd_radiance` 的 extent 与申报的 workgroup 现算）——
	// 本模块不再算第二遍（口径红线逐字同链上其余节点体）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

RtgiNrdTemporal::RtgiNrdTemporal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, vk::Extent2D renderExtent,
	std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool enabled)
	: rtCache(rtCache), sceneData(sceneData), denoise(std::move(denoiseLive)) {
	// 🔴 **活值载体不许为空**（2026-11-17 热载这一刀）：本类每帧 `record()` 要解引用它，空指针的
	// 现场是"第一帧录制期崩"——离真正的错误（装配层没把 ctx 里那份传下来）隔了一整段启动。
	// 判点读的是**成员**（初始化列表里刚移进来的那份）。形参因此**改名** `denoiseLive`：
	// 与成员同名 = 函数体内每次写 `denoise` 都吃的是形参（遮蔽），而它已经被移空 ⟹ 本类构造体
	// 末尾那条启动日志会拿 `denoise->value.*` 去取一个**空 shared_ptr 的字段地址**（实测
	// SIGSEGV：`movss (%rax)`，rax=0）。判点写在早退之前：nullptr 与门开门关都是装配接线错，
	// 早退拦不住它（且本检查只读一个指针，不发任何 Vulkan 调用 ⟹「门关 = 零设备调用」不变）。
	if (!denoise)
		refuseRtgiNrd("RtgiDenoiseLive 活值载体为空——装配层没把 registry.ctx() 里那一份传给"
			"节点体（本类每帧要读它填 push，空指针 = 第一帧录制期解引用）");
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），逐字同上。
	// ⚠ 引用成员 `rtCache` 在**早退之前**就已绑好——那只是绑引用，不发 Vulkan 调用。
	if (!enabled)
		return;
	// 与 pack 同一条口径：本 pass 的输出尺寸 = pack 的输出尺寸 = 同一个 resolvedRtExtent
	// （两处各写一份 floor = 每帧 RT 重建）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输入四张（pack 本帧刚写的）：取**采样**槽 ──
	// 🔴 四张**必须全领到**（逐字同 pack 那条）：少一张 = 那条通道指到别的图的 storage 槽，
	//   画面照动、compile 照过、VVL 照静默，只有 guides 的一个字段是错的。
	// 🔴 同一份 `kRtgiNrdPackOutputNames`：pack 写它的顺序、temporal 读它的顺序、图侧挂边的顺序
	//   三方同源（temporal 的 SPV 里 binding 0..3 就按这个序声明）。
	std::array<uint32_t, kRtgiNrdPackOutputNames.size()> inSlots{};
	for (size_t i = 0; i < kRtgiNrdPackOutputNames.size(); ++i) {
		auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdPackOutputNames[i]);
		if (!target)
			refuseRtgiNrd(fmt::format("{} RT 采样槽失败（temporal 的输入）：{}",
				kRtgiNrdPackOutputNames[i], target.error().describe()));
		inSlots[i] = target->sampled;
	}

	// ── ② 本帧二阶矩 `rtgi_fixed2`（生产段刚写的）：取**采样**槽 ──
	// 走 `ensureRtgiFixed2Slot`（与 à-trous 三轮同一个函数、同一份规格 = `kRtgiMomentFormat` +
	// 半分辨率）。第四刀起本 pass 的**两条矩输出各自与自己的源同格式**：accum 是 rgba16f 的 L、
	// accum2 是 rgba32f 的 L²+var（= 源 fixed2 的格式）。原来那个"输入比输出高一档精度"的落差
	// 已随格式改回消失 —— 保留 rgba16f 会让 L²（天空 L~400 ⟹ 1.6e5）超过 fp16 上限 65504。
	// ⚠ 第六刀的第三条输出 `rtgi_nrd_len` **没有源图**（它是本 pass 自己算出来的整数计数），
	//   所以"跟着源走"那条判据对它不适用，格式由量本身决定 = signal（见 `kRtgiNrdLenName`）。
	auto momentsSlot = ensureRtgiFixed2Slot(rtCache, renderExtent);
	if (!momentsSlot)
		refuseRtgiNrd(fmt::format("{} RT 采样槽失败（temporal 的二阶矩输入）：{}",
			kRtgiFixed2Name, momentsSlot.error().describe()));

	// ── ③ **四**张跨帧历史（`rtgi_nrd_hist` / `rtgi_nrd_hist2` / `rtgi_nrd_hist_len` /
	//   `rtgi_nrd_hist_fast`，最后一张是 M2）：采样槽 + 构造期 generation ──
	// 🔴 规格走 `ensureRtgiHistoryTarget`（与对照臂 `rtgi_hist` / restir 那六张同一个函数）：
	//   这里多给一个 storageImage=true 就是多一枚描述符，`checkSpec` 的项数对账当场报漂移
	//   （写者是帧末 `rtgi_nrd_commit` / `commit2` / `commit_len` / `commit_fast` 四条 blit，
	//   不是 compute）。
	// 🔴 四张的**格式分两档**（hist / hist_len / hist_fast = signal，hist2 = moment），配对住在文件
	//   顶部的 `kRtgiNrdHistSpecs`——那里写清了「与图侧附件表漂了会怎样」（格式失配不报错，
	//   而是每帧重建 ⟹ generation 每帧变 ⟹ 换代判据恒失效 ⟹ 时域累积静默关闭）。
	// 🔴 构造期记下的**四**枚 generation 是换代判据的**基准**：`record` 每帧读当前值与它们比，
	//   **任一枚**变了 = 那张图被重建（resize 的 extent 漂移路径，⚠ 也包括上面那条格式失配），
	//   新图内容未定义 ⟹ 本帧历史不可用。为什么必须四枚一起判：shader 里两条矩与两条帧数计数
	//   共用同一个 `if` 块（同一个 prevPx、同一组判据），任何一张新而其余旧 = 让 m1 / m2 / A_s /
	//   A_f 来自不同帧 —— 正是本尾要消掉的那个病的反向版本。M2 那第四枚不是"顺手多记一个"：
	//   快历史换代而慢历史不换新时，界会来自一块未定义内容的格子（`.a` 随机非零 ⟹ 被当成有历史）。
	std::array<uint32_t, kRtgiNrdHistNames.size()> histSlots{};
	for (size_t i = 0; i < kRtgiNrdHistSpecs.size(); ++i) {
		auto target = ensureRtgiHistoryTarget(rtCache, kRtgiNrdHistSpecs[i].name, halfExtent,
			nrdFormat(kRtgiNrdHistSpecs[i].format));
		if (!target)
			refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdHistSpecs[i].name,
				target.error().describe()));
		histSlots[i] = target->sampled;
		histGenerations[i] = target->generation;
	}

	// ── ④ **四**张输出：storage 槽给 g_out / g_out2 / g_outLen / g_outFast，采样槽给 à-trous 三轮
	//   与帧末四条 commit ──
	// 🔴 四张**必须全领到**（逐字同 pack 那条）：少领一张，那条 mapping 就指到 0 号槽（恰好是别的
	//   图），画面照动、VVL 照静默，而本刀的全部意义就在少领的那张上。
	// 🔴 四张**各走自己的 ensure**，因为格式不同（accum / len / fast = signal，accum2 = moment）；
	//   四枚 ensure 内部都是「半分辨率 + 采样项 + storage 项」，只差 `resolveRgFormat` 吃的那
	//   个格式名。写成四行而不是一个循环 + 一个 bool，是为了让「哪张图什么格式」在代码里
	//   一眼可见——这个配对错了不报错（见 ③ 那条重建 ping-pong），所以不给它可参数化的余地。
	auto accumTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdAccumName);
	if (!accumTarget)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdAccumName,
			accumTarget.error().describe()));
	auto accum2Target = ensureRtgiNrdMomentSlot(rtCache, renderExtent, kRtgiNrdAccum2Name);
	if (!accum2Target)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdAccum2Name,
			accum2Target.error().describe()));
	// 第六刀：慢历史的帧数那张走 **signal**（与 accum 同一条 `ensureRtgiAtrousSlot`，按名领槽）——
	// 它存 1..12 的整数（M2b），fp16 逐个精确，不需要 moment 档（判据见 `kRtgiNrdLenName` 声明处）。
	auto lenTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdLenName);
	if (!lenTarget)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdLenName,
			lenTarget.error().describe()));
	// M2：快历史那张也走 **signal**（同一条 ensure、同样按名领槽）：`.rgb` 存 L、`.a` 存 1..6 的
	// 帧数，两半共用一档没有折衷（判据见 `kRtgiNrdFastName` 声明处）。
	// ⚠ 它**不喂** à-trous、也**不喂** unpack：那张图唯一的读者是下一帧的 temporal 自己。这里领
	//   采样槽的意义只有一条 = 给帧末 `rtgi_nrd_commit_fast` 那条 blit 当目的端（与 len 同形态）。
	auto fastTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdFastName);
	if (!fastTarget)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdFastName,
			fastTarget.error().describe()));
	// 🔴 四条按 `kRtgiNrdTemporalOutputNames` 的**位置**对齐 shader 的 binding 序（accum / accum2 /
	//   len / fast = 5 / 8 / 10 / 12）。这张聚合初始化少一项会把它默认成 0 号槽（= radiance），
	//   而 0 号槽是个合法描述符 ⟹ 不抛、不红，只是那条支线悄悄没了。机器判据 =
	//   `test_compute_bindings` 那张 12 键的 temporal 绑定表。
	std::array<uint32_t, kRtgiNrdTemporalOutputNames.size()> outSlots{
		accumTarget->storage, accum2Target->storage, lenTarget->storage, fastTarget->storage};

	// ── ⑤ shader object：binding **变量名** → 堆槽 ──
	// 🔴 本 shader **不 import scene**（viewZ 由 pack 算好交过来、重投影吃的是 pack 已换算成 UV
	//   的位移）⟹ SPV 里没有 sceneHeader(22)，mapping 表就少一条。**多映射一条没声明的描述符 =
	//   VVL 报布局不符**（先例 = restir_spatial 那条「少见的两条」），所以这里不能照 pack 抄。
	// ⚠ 本类构造参数里的 `sceneData` **不在这张表里**：它只在 `record` 里被读一个 CPU 侧 bool
	//   （相机跳切位）。判据 = `tests/test_compute_bindings.cppm` 那条「temporal 不该 import scene」，
	//   所以"接了相机跳切"与"给 temporal 绑 sceneHeader"是两件事，后者会让这条当场红。
	// 历史**排在最后**（与图侧那条输入边的顺序同源：跨帧读排在最新写之后，barrier 链才成立）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_radiance", HeapSlot{inSlots[0]}},
		{"g_guides0", HeapSlot{inSlots[1]}},
		{"g_guides1", HeapSlot{inSlots[2]}},
		{"g_motion", HeapSlot{inSlots[3]}},
		{"g_history", HeapSlot{histSlots[0]}},
		{"g_out", HeapSlot{outSlots[0]}},
		// ── 第三刀新增：二阶矩那一条（6/7/8，与 0/4/5 一一对应）──
		// 🔴 顺序就是 shader 里的 binding 号序（号查构建期接口表，不手抄），而 `g_moments` 指
		//   `rtgi_fixed2` 的采样槽、`g_history2` 指 `rtgi_nrd_hist2`、`g_out2` 指 accum2 的存储槽。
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
		//   ⟹ 3×3 统计恒空 ⟹ `nrdChanStatsClip` 原样返回 ⟹ **clamp-to-fast 静默退化成"没接"**，
		//   而 alpha（1/帽子）照旧生效 ⟹ 只剩"帽子加长"那一半的坏处（滞后变差），且没有任何一条
		//   运行期断言会红。这正是本文件上面反复说的那类"画面照动"的错，判据只能在绑定表。
		{"g_historyFast", HeapSlot{histSlots[3]}},
		{"g_outFast", HeapSlot{outSlots[3]}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_nrd_temporal.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: nrd_shape temporal half-res {}x{} / workgroup 8x8"
			"（radiance/guides0/guides1/motion sampled {}/{}/{}/{} + {} sampled {} + 四张历史 {}/{}/{}/{}"
			" sampled {}/{}/{}/{} → 四张输出 {}/{}/{}/{} storage slot {}/{}/{}/{}；"
			"**双速历史**：慢历史 A≤{} 与快历史 A_f≤{} 吃同一次重投影与同一组判据，"
			"alpha = 1/帧数（线性累积 ⟹ 稳态 1/A 与 1/A_f；confidence 那格今天是假 1.0 且**无人读**）；"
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
			"`hot_reload: runtime.lua` 那一行（2026-11-17 起这三枚可不重启换档）。",
			halfExtent.width, halfExtent.height, inSlots[0], inSlots[1], inSlots[2], inSlots[3],
			kRtgiFixed2Name, momentsSlot->sampled,
			kRtgiNrdHistNames[0], kRtgiNrdHistNames[1], kRtgiNrdHistNames[2], kRtgiNrdHistNames[3],
			histSlots[0], histSlots[1], histSlots[2], histSlots[3],
			kRtgiNrdTemporalOutputNames[0], kRtgiNrdTemporalOutputNames[1],
			kRtgiNrdTemporalOutputNames[2], kRtgiNrdTemporalOutputNames[3],
			outSlots[0], outSlots[1], outSlots[2], outSlots[3],
			denoise->value.slowHistory, denoise->value.fastHistory, denoise->value.clipGamma);
}

void RtgiNrdTemporal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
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
	// ⚠ 循环体按 `kRtgiNrdHistNames` 长，所以新增一张历史**不需要**改这里（改的是构造期那张
	//   `kRtgiNrdHistSpecs` + 上面 bindings 的两条）。
	bool histSameImage = true;
	for (size_t i = 0; i < kRtgiNrdHistNames.size(); ++i) {
		const auto* rt = rtCache.find(std::string{kRtgiNrdHistNames[i]}.c_str());
		const uint64_t generation = rt == nullptr ? 0u : rt->generation;
		histSameImage = histSameImage && (generation == histGenerations[i]);
		histGenerations[i] = generation;
	}

	// ── 相机跳切 / 瞬移（CPU 侧一位，**不占描述符**）──
	// 真 NRD 那条路一直有它（`resetHistory = firstFrame || !cam.historyValid`），本尾此前只判
	// 换代与首帧 ⟹ 跳切那一帧把**另一个视图**当成"同一视图的上一帧"混进来（能量叠加 / 拖影）：
	// temporal 的重投影只吃 pack 的 velocity，而 velocity 里从来没有这个跳切位移量。
	// 这一位的来源含首帧 / resize / 跳切三种形态（判据本体 = `base/taa_jitter.cppm::
	// taaHistoryUsable`，`enabled` 写死 true ⟹ **不随 aa 开关**，静止机位下除首帧外恒 true）。
	const bool cameraOk = sceneData.nrdCamera().historyValid;
	// 🔵 **诊断行**（不是产品日志）：只在「相机位说历史不可用，而 generation 与帧号都说可用」时
	//   出声。正常静止档**一次都不该出现**；出现到刷屏 = 这一位的来源错了（历史被整条关掉，
	//   现场正是格式失配那条"换代判据恒失效"的同形病）。resize 那一帧会合法地出一行。
	if (auto* logger = RLLogger::getInstance(); logger && !cameraOk && frameIndex > 0u)
		logger->info("rtgi: nrd_shape temporal 历史作废 frame={} histSameImage={} "
			"cameraHistoryValid={}（换代与首帧之外的作废只能来自相机跳切；静止长跑里这行不该反复出现）",
			frameIndex, histSameImage, cameraOk);

	const RtgiNrdTemporalPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		// 首帧（frameIndex 0）没有上一帧；换代帧的新图没内容；相机跳切帧的上一帧是**另一个视图**。
		// 三条任一成立都让 shader 走「只用本帧」那条分支（这就是 shader 侧不需要第三态的原因）。
		// 🔴 三条必须**同时**在：少了 `cameraOk` 就是本刀修的病；少了 `histSameImage` 会在 resize
		//   后把未定义内容当历史。机器判据 = `tests/test_restir_gi.cppm` 的「nrd 自研尾历史判据」
		//   那条源树锚（删掉任一个操作数即红，实测）。
		// ⚠ 与 restir 那边不同，本枚 push 里**没有** frameIndex：temporal 的 shader 里没有随机数、
		//   没有邻域起点，帧号不进任何数值路径（它只在这里当一次"是不是第 0 帧"）。
		.historyValid = (frameIndex > 0u && histSameImage && cameraOk) ? 1u : 0u,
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
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom = `rtgi_nrd_accum` 的 extent 与申报的 workgroup 现算）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
	// 帧号自持递增（本类唯一读者就是上面那条 `frameIndex > 0`，与同链其余节点的计数无关）。
	++frameIndex;
}

RtgiNrdUnpack::RtgiNrdUnpack(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），逐字同上。
	if (!enabled)
		return;
	// 与 pack 同一条口径：unpack 的输出尺寸 = 第 3 轮 à-trous 的输出尺寸 = 同一个
	// resolvedRtExtent（两处各写一份 floor = 每帧 RT 重建）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── ① 输入 `rtgi_diffuse`（第 3 轮 à-trous 刚写的）：取**采样**槽 ──
	auto diffuseSlot = ensureRtgiDiffuseSlot(rtCache, renderExtent);
	if (!diffuseSlot)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiDiffuseName,
			diffuseSlot.error().describe()));

	// ── ② 输出 `rtgi_nrd_diffuse`：storage 槽给 g_out，采样槽给 upsample ──
	// 同 pack 那条理由：与 à-trous 三张图同一条契约的又一个实例，直接按名复用同一个 ensure。
	auto outTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdDiffuseName);
	if (!outTarget)
		refuseRtgiNrd(fmt::format("{} RT 创建失败：{}", kRtgiNrdDiffuseName,
			outTarget.error().describe()));

	// ── ③ shader object：binding **变量名** → 堆槽 ──
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_diffuse", HeapSlot{diffuseSlot->sampled}},
		{"g_out", HeapSlot{outTarget->storage}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_nrd_unpack.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: nrd_shape unpack half-res {}x{} / workgroup 8x8"
			"（diffuse sampled slot {} → nrd_diffuse storage slot {}；逐字节拷贝，四格全带，"
			"任何换算都会让 demodulation 那一刀失去「起点是逐字节拷贝」这个前提）",
			halfExtent.width, halfExtent.height, diffuseSlot->sampled, outTarget->storage);
}

void RtgiNrdUnpack::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	// 尺寸逐帧取执行器给的，理由逐字同 pack。
	halfExtent = sizeExtent;
	// ⚠ 与 `RtgiNrdPackPush` **同尺寸**（同四格、同 16B）但**不同义**（那边 @8/@12 是真字段
	// fullW/fullH，这边是两枚保留格）：这里仍按**自己的**字段名填——互抄字段名会让
	// `tests/test_compute_push_layout.cppm` 那条「各按自己的钉法」失去意义（两枚 struct 的布局
	// 由各自的反射产物自带断言，不靠同形推）。
	const RtgiNrdUnpackPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.pad0 = 0u,  // 保留格（接 demodulation 时这里是第一格），本刀恒 0
		.pad1 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace RGL
