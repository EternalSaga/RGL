module;
#include <fmt/format.h>  // 抛错消息与启动行（接口 unit 不碰 fmt，这里带）
#include <utility>       // std::move（活值载体交给成员）
module rtgi_restir:impl;

/**
 * `RtgiRestirInit` / `RtgiRestirResolve` 的实现分区（接口 unit 因此不含 raii 成员之外的装配
 * 细节；先例 `rtgi_realtime:impl` / `rtgi_bake:impl`）。
 *
 * 拆成接口 + 实现两个 unit 的实际收益与 `rtgi_realtime` 逐字同：编译并行度与 BMI 体积
 * （接口 unit 被 `main:scene` import，把 `makeMappedCompute` 的装配体留在实现 unit 里）。
 */
import rtgi_restir;
import restir_window;  // 债-215：selectRestirHistoryWindow（逐帧选窗的判据本体）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kRestir* / kRtgiFixed* + resolvedRtExtent + ensure*Slot 一族
import scene_data;
import history_events;  // B2：historyGenerationAdvanced / invalidatesTemporalHistory（单一判据实现）
import rtgi_bake;
import rtgi_restir_offsets;  // makeRestirNeighborOffsets / createRestirNeighborOffsetTable
import rtgi_realtime;      // kRtgiTraceTMaxPlaceholder（与 trace **同一个**射线远界，理由在那条常量）
import env_sh;             // kSkyTableBaseFaces / kSkyTableCellsPerBase（天空表形状唯一来源）
import shader;
import compute_registry;
import compute_push_types_generated;  // RestirInitPush / RestirResolvePush（反射生成物）

namespace RGL {

namespace {

/** 装配失败统一构造（消息前缀点名词，逐字同 `refuseRtgiRealtime` 的形态）。 */
[[noreturn]] void refuseRtgiRestir(std::string message) {
	throw std::runtime_error(fmt::format("rtgi restir: {}", std::move(message)));
}

/**
 * ReSTIR 初始候选数 K 的合法域上界。
 *
 * 🔴 它的值**必须**与 旧实时 trace（2026-12-08 退役）的每像素射线数 8 同值。
 * 理由：第 2 段的公平对照是「K=8 无复用 vs K=4 有复用」，"公平"的含义就是两边采样率相同。
 * 两边各写一份数字 = 改 trace 采样率时这条对照静默失效；而 shader 侧**刻意不写死上界**
 * （写进去就是第三个真相源，且 shader 拿什么跑什么才是对的）。
 */
constexpr uint32_t kRestirCandidatesMax = 8u;

/**
 * ReSTIR 时域窗长（M 上限）的**上界** = 20。判点在 `RtgiRestirTemporal` 构造函数。
 *
 * 为什么是 20：那是 `restir_temporal.comp.slang` 里原 `kMaxHistoryLength` 常量的取值，也是
 * 窗长扫描表（`build/rgl/restir_gi/pareto/pareto.md`）里跑过的最大档 —— 超过它没有实测读数，
 * 而"没有读数的档"不该被配置出来当选项。
 * 🔴 shader 侧**不写**这个上界（写进去就是第二个真相源；shader 拿什么跑什么才是对的）。
 */
constexpr uint32_t kRestirHistoryWindowMax = 20u;

/**
 * 一组「由 compute 写的」同规格图**一起** ensure，返回各张的 **storage** 槽。
 *
 * 🔴 为什么是一个函数返回一个数组而不是逐张独立判空：少领到一张的失效形态是「那条通道指到
 * 别的图的 storage 槽」（0 号槽恰好是别的图），画面照动、compile 照过、VVL 照静默，
 * 只有那一个字段是错的。循环 + 单一失败出口在结构上不给「漏判某一张」的机会。
 * @param names 名单（调用点给 `kRestirInitImageNames` / `kRestirTemporalImageNames` /
 *              `kRestirSurfaceImageNames`，🔴 **不在本函数里写死**：这三批图规格逐字相同，
 *              写三份循环就是三个真相源，加一张图时只会改其中一份）
 * @tparam N 由名单长度推出（`static_assert` 挡住"名单比返回值短"这种静默截断）
 * @throw 任一张失败（消息点名是哪一张）
 */
template <size_t N>
std::array<uint32_t, N> ensureRestirStorages(RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, std::span<const std::string_view> names) {
	static_assert(N <= 8, "名单长度超过 8 说明调用点把两批图混进一张表了（分派对的判据 = 生命周期）");
	std::array<uint32_t, N> storages{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRestirStorageSlot(rtCache, renderExtent, names[i]);
		if (!target)
			refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", names[i],
				target.error().describe()));
		storages[i] = target->storage;
	}
	return storages;
}

/**
 * 同一批图，返回各张的 **sampled** 槽（读侧）。
 *
 * 与 `ensureRestirStorages` 是**同一次 ensure 的两个面**（同一个 `ensureRestirStorageSlot`、
 * 同一份规格）⟹ 规格漂移的机会在结构上不存在，而 `checkSpec` 的项数对账也不会报漂移。
 */
template <size_t N>
std::array<uint32_t, N> ensureRestirSampled(RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, std::span<const std::string_view> names) {
	std::array<uint32_t, N> sampled{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRestirStorageSlot(rtCache, renderExtent, names[i]);
		if (!target)
			refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", names[i],
				target.error().describe()));
		sampled[i] = target->sampled;
	}
	return sampled;
}

/**
 * 一组**跨帧历史**图（`history = true` 而 `storageImage = false`）一起 ensure，
 * 返回各张的 sampled 槽 + 各张的 generation（换代判据的读数本体）。
 *
 * 🔴 规格走 `ensureRtgiHistoryTarget`（与对照臂 `rtgi_hist` 同一个函数、同一份规格）：
 * 这里多给一个 storageImage=true 就是多一枚描述符，`checkSpec` 的项数对账当场报漂移
 * （写者是帧末 `restir_commit*` blit，不是 compute）。
 * @param halfExtent 历史图自己的 extent（**不是** renderExtent：那条 helper 收现成尺寸）
 */
template <size_t N>
std::pair<std::array<uint32_t, N>, std::array<uint64_t, N>> ensureRestirHistories(
		RenderTargetCache& rtCache, vk::Extent2D halfExtent,
		std::span<const std::string_view> names) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiMomentFormat}, vk::Format::eUndefined);
	std::array<uint32_t, N> sampled{};
	std::array<uint64_t, N> generations{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRtgiHistoryTarget(rtCache, names[i], halfExtent, format);
		if (!target)
			refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", names[i],
				target.error().describe()));
		sampled[i] = target->sampled;
		generations[i] = target->generation;
	}
	return {sampled, generations};
}

/**
 * resolve 的**按名可选输出**领完之后的两枚读数（`ensureResolveAuxSlot` 的返回载体）。
 */
struct RtgiResolveAuxSlot {
	bool active;    ///< push 位（true = 图里有那张附件，本 pass 会写它）
	uint32_t storage; ///< `g_out*` 实际指向的 storage 槽（可能是别名的那张）
};

/**
 * resolve 那两条「按名可选输出」的领槽 / 门关别名，一次判完（P1 的 `rtgi_hitdist`
 * 与 P2a 的 `rtgi_fixed_variance` **同一条契约的两个实例**，所以抽成一个函数）。
 *
 * ## 为什么这是一条缝（判据 = 契约相同，不是"两处代码长得像"）
 *
 * 两处的失效形态、判据来源、别名手法逐字同一条：
 *  ① 附件**存不存在**由一个具名函数的返回值决定（`rtgiHitDistName` / `rtgiFixedVarianceName`），
 *     图侧那条输出边吃的是**同一个函数**的返回值。这里只把门合取换算成名字、不自己判门：
 *     两边各判一次就是本仓实测过的「图边指 A 而描述符指 B」（现场：spatial 每帧白跑、
 *     VVL 零错、交付面与"根本没有 spatial"逐位相同）。
 *  ② 名空 = **不许多领一张**（多申报附件 = 逐位锚当场红），而 SPV 无条件声明那条 binding
 *     ⟹ mapping 必须覆盖它 ⟹ 只能**别名**到本 pass 已有的某个 storage 槽，靠 push 位保证
 *     一次都不写。手法先例 = `RtgiAtrous` 的 `g_len` 门关档。
 *  ③ 别名目标都是**本 pass 自己的另一条输出**，所以"门判错"的现场是把 A 写进 B（画面当场
 *     炸 = 响亮），响亮但不是防线：判据只有 ① 那一个来源。
 * 三条都在同一个函数里讲一遍，两个调用点各自只留一行 + 各自那条输出特有的口径注释。
 *
 * @param name       存在判据的返回值（空串 = 本档不在）
 * @param fallback   名空时的**别名目标**槽（调用方本 pass 的另一条输出的 storage 槽）
 * @param ensure     实际领槽的函数（两个规格各一个：signal 档 `ensureRtgiAtrousSlot` /
 *                   moment 档 `ensureRtgiDenoiseMomentSlot`）；**不另立规格**是硬要求，
 *                   新开一个 ensure 函数 = 第二份规格（`checkSpec` 项数对账那条红线）
 * @throw std::runtime_error 名非空而 ensure 失败（消息与搬移前逐字同：点名附件名 + Error 原文）
 */
template <typename Ensure>
RtgiResolveAuxSlot ensureResolveAuxSlot(std::string_view name, uint32_t fallback,
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, Ensure&& ensure) {
	if (name.empty())
		return RtgiResolveAuxSlot{.active = false, .storage = fallback};
	auto target = ensure(rtCache, renderExtent, name);
	if (!target)
		refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", name, target.error().describe()));
	return RtgiResolveAuxSlot{.active = true, .storage = target->storage};
}

/// 七张跨帧历史图的名字（四张 reservoir + 三张 primary 接收面）。
/// 🔴 这张表**只服务换代判据**：那七张图必须同新旧，任一代变都算换代。
/// 领槽仍按上面两批分别 ensure（规格相同但语义不同：reservoir 历史与接收面历史
/// 的读者、字段契约都不一样），只有"读 generation"这件事是合在一起的。
constexpr std::array<std::string_view, 8> kRestirAllHistNames{
	kRestirHist0Name, kRestirHist1Name, kRestirHist2Name, kRestirHistMetaName,
	kRestirSurfaceHist0Name, kRestirSurfaceHist1Name, kRestirSurfaceHist2Name,
	kRestirSurfaceHist3Name};

/// `rtgi_volume_field.slang` 的 9 枚 SH9 系数 3D 纹理 binding 变量名（顺序 = SH 系数序，
/// 与 `Resources::ensureRtgiGridSlots` 返回的槽数组逐位对齐）。名字必须与 shader 声明逐字
/// 相同（`makeMappedCompute` 按名查表）；抽成常量是为了不漏第 i 枚、也便于源树判据对账。
constexpr std::array<std::string_view, Resources::kRtgiGridImageCount> kRtgiGridBindingNames{
	"rtgiGrid0", "rtgiGrid1", "rtgiGrid2", "rtgiGrid3", "rtgiGrid4",
	"rtgiGrid5", "rtgiGrid6", "rtgiGrid7", "rtgiGrid8"};

}  // namespace

RtgiRestirInit::RtgiRestirInit(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, const RtgiTraceSlots& slots,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t positionSlot, uint32_t gridSamplerSlot, vk::Extent2D renderExtent, bool enabled,
	uint32_t candidates) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同链其余类逐字同一条构造性保证
	// ——出厂四枚截图锚的逐位不变由这条保证，不是"建了但旁路"。
	if (!enabled)
		return;
	// ── 候选数 K 的合法域（**权威判点**，理由在接口注释的 @param candidates）──
	// 越界拒启动而**不钳制**：钳制 = 静默换档，比笔误更坏（逐字同 runtime_config_impl 里
	// SSR 调参那条"越界本身就是档"的判据方向 —— 但那边是消融档所以刻意不拦，这边 K 的
	// 合法域是**判据**（公平对照的采样率），必须拦）。
	if (candidates < 1u || candidates > kRestirCandidatesMax)
		refuseRtgiRestir(fmt::format(
			"rtgi.restir_candidates = {} 越界（合法域 1..{}）。{} 上界 {} = rtgi_trace 的 "
			"kRaysPerPixel，超过它第 2 段「K=8 无复用 vs K=4 有复用」就不是公平对照。"
			"拒启动而不钳制：钳制 = 静默换档，比笔误更坏",
			candidates, kRestirCandidatesMax,
			candidates < 1u
				? "K=0 会让候选循环一次不进、整幅写空 reservoir（GI 全黑但不报错）。"
				: "K 再大就超出对照臂的采样率。",
			kRestirCandidatesMax));
	this->candidates = candidates;
	fullExtent = renderExtent;
	// 半分辨率口径 = 与执行器逐帧装配同一个函数（三张 reservoir 与 fixed 必须同 extent，
	// 否则 resolve 逐 texel 对应地读它们时会整体偏一格）。
	halfExtent = resolvedRtExtent({0u, 0u}, kRestirScale, renderExtent);
	// 实例数：`rtgiHitNormal` 的越界护栏（= 颜色表长度 = 实例几何表长度，装配期对账）。
	// 🔴 随槽号一起从烘焙取，不在这里数 TLAS 实例数（那是第二个真相源）。
	instanceCount = slots.instanceCount;

	// ── 体场 9 枚 3D 纹理的堆槽（binding 36..44）──
	// 幂等取号（烘焙期 `installRtgiGridImages` 覆写同槽；未烘焙/设备不支持线性过滤时仍是
	// 1×1×1 零占位图，shader 按 `rtgiParams.grid.x <= 0.5` 走回落路径、一次都不采样）。
	// 🔴 失败必须响亮：少一枚描述符 = VVL/未映射或指到别的图，画面照动；这里拒绝构造。
	const auto gridSlots = resources.ensureRtgiGridSlots();
	if (!gridSlots)
		refuseRtgiRestir(fmt::format(
			"rtgiGrid0..8 槽领取失败（ensureRtgiGridSlots）：{}", gridSlots.error().describe()));

	// ── 输出：三张 reservoir 图 + 一张元数据图（storage 槽给 g_outReservoir0/1/2 + g_outVariance）──
	const auto reservoirStorages = ensureRestirStorages<4>(rtCache, renderExtent,
		kRestirInitImageNames);
	// ── 输出第 5/6/7 张：本帧 primary 接收面（第 2.5 段）──
	// 🔴 与 reservoir 那四张**分两批 ensure**（不是一张七元表）：两批的生命周期与读者不同
	// （reservoir 四张只被本帧的 temporal 读，接收面三张要被帧末 blit 提交成下一帧的历史），
	// 混进一张表会让"哪张图有历史"这件事失去结构表达。
	const auto surfaceStorages = ensureRestirStorages<4>(rtCache, renderExtent,
		kRestirSurfaceImageNames);

	// ── shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 只映射 SPV 真引用的 30 条（g_tlas..g_outSurfaceMat + sceneHeader + rtgiParams +
	// sceneIrradiance + lightArray + 体场 rtgiGrid0..8 + sampler rtgiGridSampler）。
	// 债-210：候选射线起点过 `sceneToRtSpace`、天空假点也在 RT 空间，35 真被引用。
	// `import scene` 还声明的 28/29/30/31/32 未被引用即被死代码消除 ⟹ 不给它们烘 mapping；
	// `import rtgi_volume_field` 还声明自发光场 64..72（本 pass 不调用），同样未引用即被
	// 死代码消除 ⟹ 不映射（逐字同 `RtgiRealtime` 那段，理由与实测口径在那边）。
	// ── 天空表绑哪一张：启动期划分判定（本臂是唯一消费者）──
	//  · `skyNee.enabled` = 门开**且**确有集中亮源 → 绑 **B-only 表**（A 格 meanRGB 已被零掉）
	//    ⟹ 本 pass 的 K 个余弦候选只覆盖 B，A 交给 `RtgiRestirResolve` 那根确定性阴影射线补回；
	//  · 门关 / 无集中亮源 → 绑**原表**，候选集与本刀之前逐位相同。
	// 🔴 判据不在本模块算、也不读配置：`slots.skyNee` 是烘焙启动期算好的那**一个** struct，
	// 而 resolve 那侧读的是同一个（两边不同源 = 双计或漏计，症状是整体偏亮/偏暗一个与内容
	// 成比例的常数）。`g_skyBase` 恒绑原表：两级查表第一级要能定位到 A 格（副本的三边平面
	// 逐字保留），只是查出来的辐亮度是 0。判据与 `RtgiRealtime` 那段同构、同一个来源。
	// ⚠ 这里只换输入 buffer（SPV 不变的是 skyNee 那一刀）；W-C3b 起本 pass import
	//   `rtgi_volume_field` 并读体场，SPV 已随「命中面环境读体场 + 回落」重编——旧"SPV 一字未改"
	//   干净性论证只属于 skyNee 那一刀，不再对当前产物成立。
	const uint32_t skyCellsSlot = slots.skyNee.enabled ? slots.skyCellsNoSun : slots.skyCells;
	std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slots.tlas}},
		{"g_colors", HeapSlot{slots.colors}},
		{"g_skyCells", HeapSlot{skyCellsSlot}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_skyBase", HeapSlot{slots.skyBase}},
		{"g_instances", HeapSlot{slots.instances}},
		{"g_outReservoir0", HeapSlot{reservoirStorages[0]}},
		{"g_outReservoir1", HeapSlot{reservoirStorages[1]}},
		{"g_outReservoir2", HeapSlot{reservoirStorages[2]}},
		{"g_outVariance", HeapSlot{reservoirStorages[3]}},
		{"g_outSurfacePos", HeapSlot{surfaceStorages[0]}},
		{"g_outSurfaceNrm", HeapSlot{surfaceStorages[1]}},
		{"g_outSurfaceMat", HeapSlot{surfaceStorages[2]}},
		{"g_outSurfaceMat2", HeapSlot{surfaceStorages[3]}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_masks", HeapSlot{slots.masks}},
		{"g_textures", HeapSlot{resources.segmentBegin(SlotSegment::Texture)}},
		// 标准 target 的两条材质输入（binding 13/14）。恒绑，不按门分叉（同 resolve 那两条的
		// 理由：附件/边按门有而描述符按门无 = 那条静默错）。
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
		// 命中面着色（`rtgi_hit_lighting.slang`）：环境辐照度与灯数组。
		// 🔴 辐照度绑的是 scene data 的辐照度区（与出厂 IBL 漫反射同一个值），不是另算一份 SH；
		// 灯数组与出厂前向是**同一份**运行期灯 storage buffer（binding 24；点光位置已相对渲染原点）。
		// 这两条只服务**回落路径**（体场未就绪时 `rtgiHitRadiance`）；体场就绪时 shader 不读它们，
		// 但仍恒绑定（SPV 无条件声明；图形态只有一种）。
		{"sceneIrradiance", HeapSlot{sceneData.irradianceSlot()}},
		{"lightArray", HeapSlot{resources.forwardLightSlot()}},
	};
	// 体场 F_k：9 枚 SH9 系数 3D 纹理（binding 36..44），与 `ensureRtgiGridSlots` 的返回逐位对齐。
	// 名字表 `kRtgiGridBindingNames` 与 `kRtgiGridImageCount` 同长（static_assert 防漏一枚）。
	static_assert(kRtgiGridBindingNames.size() == Resources::kRtgiGridImageCount,
		"rtgiGrid 名字表长度必须与 9 枚槽数组一致（漏一枚 = 某系数 3D 纹理永远读 0）");
	for (uint32_t i = 0; i < Resources::kRtgiGridImageCount; ++i)
		bindings.emplace_back(kRtgiGridBindingNames[i], HeapSlot{(*gridSlots)[i]});
	// sampler heap：共享 LINEAR sampler（`rtgiGridSampler`，binding 45）。与资源堆分开映射
	// （`makeMappedCompute` 混合重载；sampler 槽不能当 resource 槽乘错 descriptorSize）。
	const std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplerBindings{
		{"rtgiGridSampler", HeapSamplerSlot{gridSamplerSlot}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/restir_init.comp.spv", bindings, samplerBindings,
		resources.getDescriptorHeap().getDescriptorSize(),
		resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		// 🔴 第 5 刀：`g_skyCells` 绑的是**哪一张表**必须打进日志。它是划分契约那一半的
		// 现场证据（resolve 那行报的是它补的 A 格，这行报的是它少算的那一格）：两行的
		// 槽号/格号一对，就能看出"补了一份而没少算"或反之。静默绑 0 号槽不报错。
		logger->info("rtgi restir: init half-res {}x{} / workgroup 8x8 / 余弦候选 "
			"K={}（reservoir storage {} {} {} + variance {} + **surface** {} {} {} {} / "
			"TLAS slot {} / 实例 {} / g_skyCells slot {} = **{}** / "
			"**材质** albedo slot {} + metalrough slot {} = target 走标准 BRDF / "
			"**命中面环境** = 体场 SH9 rtgiGrid0..8 slot {}/{}/{}/{}/{}/{}/{}/{}/{} + sampler {}"
			"（rtgiVolumeFieldReady 门；未就绪回落 rtgiHitRadiance + 未遮挡 SH × envIntensity））",
			halfExtent.width, halfExtent.height, candidates,
			reservoirStorages[0], reservoirStorages[1], reservoirStorages[2],
			reservoirStorages[3], surfaceStorages[0], surfaceStorages[1], surfaceStorages[2],
			surfaceStorages[3],
			slots.tlas, instanceCount, skyCellsSlot,
			slots.skyNee.enabled ? "B-only（A 格已让给 resolve 的 NEE）" : "原表",
			albedoSlot, metalroughSlot,
			(*gridSlots)[0], (*gridSlots)[1], (*gridSlots)[2], (*gridSlots)[3], (*gridSlots)[4],
			(*gridSlots)[5], (*gridSlots)[6], (*gridSlots)[7], (*gridSlots)[8], gridSamplerSlot);
}

void RtgiRestirInit::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同 `RtgiRealtime::record`（构造期缓存在 resize 后就是两个
	// 真相源——守卫按旧尺寸放行越界写，或新像素被早退成未初始化 texel）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RestirInitPush push{
		.frameIndex = frameIndex,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// 🔴 与 trace 的 push.tMax **同一个常量**（`rtgi_realtime` 导出，理由在那条声明处）。
		.tMax = kRtgiTraceTMaxPlaceholder,
		.skyBaseCount = kSkyTableBaseFaces,
		.skyCellsPerBase = kSkyTableCellsPerBase,
		.instanceCount = instanceCount,
		.candidates = candidates,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（按 sizeFrom = `restir_reservoir0` 的 extent 与申报的 workgroup 现算）——
	// 本模块不再算第二遍（口径红线逐字同链上其余节点体）。
	cmd.dispatch(groups[0], groups[1], groups[2]);
	// 帧号自持递增（每帧恰一次 record ⟺ 一条图 pass 一帧一次）。它是 R2 序号与"选中哪个候选"
	// 的哈希的唯一时间输入 ⟹ 本段的确定性判据（同命令多进程逐位同）落在这三行上。
	++frameIndex;
}

// ── restir_resolve 的节点体（final shading，ReSTIR 侧与既有去噪链的唯一接缝）─────────────

RtgiRestirResolve::RtgiRestirResolve(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, const RtgiTraceSlots& slots,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t positionSlot, vk::Extent2D renderExtent, bool enabled, bool spatial,
	RtgiSkyNeeSelection skyNee, bool splitSpecular_, bool denoiseTail, bool splitTail_,
	std::shared_ptr<RtgiDenoiseLive> denoiseLive)
		: denoise(std::move(denoiseLive)) {
	// 🔴 活值载体的空指针判点**在早退之前**（nullptr 与门开门关一样都是装配接线错；只读一个指针、
	// 不发 Vulkan 调用 ⟹「门关 = 零设备调用」不变，理由逐字同本文件其余几家与 `RtgiDenoisePack`）。
	if (!denoise)
		refuseRtgiRestir("RtgiDenoiseLive 活值载体为空——装配层没把 registry.ctx() 里那一份传给"
			" RtgiRestirResolve（外部臂每帧要读 hitdistMeterScale 填 push，空指针 = 录制期解引用）");
	// 🔴 门关 = 首行早退，逐字同上面那条。
	if (!enabled)
		return;
	splitSpecular = splitSpecular_; fullExtent = renderExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRestirScale, renderExtent);

	// ── 输入：门 `rtgi.restir_spatial` 决定吃哪四张（temporal 或 spatial，都是本帧刚写的）──
	// 🔴 名单只有一个主人 = `restirResolveImageNames(spatial)`，图侧 resolve 的输入边吃**同一个
	// 函数**。为什么必须这样（本仓实测过的静默错，不是假想）：图边决定 barrier 与布局，本表
	// 决定描述符**实际指向**哪张图，两条路之间没有任何对账。只改图侧的现场是：spatial 每帧照跑
	// （profiler 里 mean 4.70 ms）、VVL 零错、图编译零报错，而交付面与"根本没有 spatial"
	// **逐位相同**（sha256 前缀一字不差）—— 症状是"没有症状"。
	// ⟹ 机器判据两条：`tests/test_render_graph.cppm` 判输入边（正反双向、两档门各一遍），
	//   `tests/test_restir_gi.cppm` 判本函数体确实**调那个函数**（而不是自己写一份三元）。
	const auto resolveSampled = ensureRestirSampled<4>(rtCache, renderExtent,
		restirResolveImageNames(spatial));
	// 标准 final MIS 的 initial sample reservoir：本帧 init 的四张（reservoir0/1/2 + variance/meta）。
	// 🔴 它与 resolve 的 temporal/spatial 输入同规格、同图；`ensureRestirSampled` 只取已存在的槽，
	// 不会另建第二份。图侧 resolve 的输入边也吃 `kRestirInitImageNames`（同一个名单）。
	const auto initialSampled = ensureRestirSampled<4>(rtCache, renderExtent,
		kRestirInitImageNames);

	// ── 输出：fixed / fixed2（与对照臂的 history_fix **同两个附件**）──
	// 🔴 这一条接缝是 à-trous 三轮与 upsample 零改动的全部依据：格式、缩放、"m1 是 L、
	// m2 是它的二阶矩"那条口径，本类一个字没改。
	auto fixedTarget = ensureRtgiFixedSlot(rtCache, renderExtent);
	if (!fixedTarget)
		refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", kRtgiFixedName,
			fixedTarget.error().describe()));
	auto fixed2Target = ensureRtgiFixed2Slot(rtCache, renderExtent);
	if (!fixed2Target)
		refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", kRtgiFixed2Name,
			fixed2Target.error().describe()));

	// ── P1 真 hitDist：`rtgi_hitdist` 的 storage 槽（resolve 的第三条输出，原始米制）──
	// 判据与别名契约 → `ensureResolveAuxSlot` 文件头（两条可选输出共用那三条）。规格 = signal 档
	// `ensureRtgiAtrousSlot`（rgba16f + 半分辨率 + storage/sampled 双 view），与 pack 那四张、
	// à-trous 那三张同一个实例。存的是**原始米制**而非归一化值的理由 → `rtgiHitDistName` 函数头。
	const auto hitAux = ensureResolveAuxSlot(rtgiHitDistName(denoiseTail), fixedTarget->storage,
		rtCache, renderExtent, &ensureRtgiAtrousSlot);
	outHitDist = hitAux.active; hitDistSlot = hitAux.storage;

 	// ── P2a 分通道档：`rtgi_fixed_variance` 的 storage 槽（resolve 的第四条输出 = 搬出来的矩）──
	// 同一条契约的第二个实例（判据函数 = `rtgiFixedVarianceName`）。规格 = moment 档
	// `ensureRtgiDenoiseMomentSlot`（与它顶掉的 `rtgi_fixed2` 同格式同缩放，第三个实例）。
	// ⚠ 别名目标 = 门关档的**矩**落点，所以门判错的现场不是"少一张图"，而是同一份矩被盖两遍
	//   （P2a 第 1 步无害）；第 2 步 `g_out2` 换成 specular 之后，同一个漏判会变成
	//   "矩顶掉 specular"（画面当场暗一个 specular 倍 = 响亮，但仍不是防线）。
	const auto momentsAux = ensureResolveAuxSlot(rtgiFixedVarianceName(splitTail_),
		fixed2Target->storage, rtCache, renderExtent, &ensureRtgiDenoiseMomentSlot);
	splitTail = momentsAux.active;
	momentsSlot = momentsAux.storage;

	// ── shader object ──
	// 只映射 SPV 真声明的 19 条（0..16 + sceneHeader(22) + rtgiParams(35)）。⚠ 旧注释这里说
	// "本 shader 没有 sceneHeader / 只有 7 条"是过期的：final 要重建 P、旋转相机时 final
	// visibility 与 A 格阴影射线的起点必须过 `sceneToRtSpace`（债-210）⟹ 22/35 都真被引用。
	// `import scene` 随带的 24/27/28/29/30/31/32 未被引用即被死代码消除，不烘 mapping。
	// A 格 → push 标量的**唯一**映射点（对照臂的 `RtgiSkyNee` 吃同一个函数）。
	sun = skyNeeSunPayload(skyNee);
	// 🔴 g_normal / g_tlas / sceneHeader **恒绑**，不按 `skyNee.enabled` 分叉。理由：
	//   「图侧输入边」与「节点体描述符」是两条独立的路（本文件上面 resolve 那段注释记过它
	//   只改一边的现场），如果附件/边按门有、描述符按门无（或反之），那对组合就是那条静默错。
	//   恒绑的代价 = 门关时多一条 gbuffer_normal 的 sampleRead barrier（à-trous/upsample 本来
	//   也读它，布局转换不额外发生）与两枚不占显存的描述符 —— 换来的是**只有一种图形态**。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_depth", HeapSlot{depthSlot}},
		{"g_reservoir0", HeapSlot{resolveSampled[0]}},
		{"g_reservoir1", HeapSlot{resolveSampled[1]}},
		{"g_reservoir2", HeapSlot{resolveSampled[2]}},
		{"g_out", HeapSlot{fixedTarget->storage}},
		{"g_out2", HeapSlot{fixed2Target->storage}},
		// P1：`g_outHitDist`（binding 15）。号由接口表按**变量名**解析（这张表里位置不承重，
		// 上面那条"号查构建期接口表，不手抄"就是它）；承重的是**它在不在表里**：SPV 声明了 binding 15
		// 而这里不给 mapping = `makeMappedCompute` 启动期 throw（响亮）。门关档它别名到 `g_out` 的
		// 槽（占位不写入），见上面那段。
		{"g_outHitDist", HeapSlot{hitDistSlot}},
		// P2a：`g_out3`（binding 16）。同上一条：位置不承重、**在不在表里**承重；门关档别名到
		// `g_out2` 的槽（占位不写入），见上面那段。
		{"g_out3", HeapSlot{momentsSlot}},
		{"g_variance", HeapSlot{resolveSampled[3]}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_tlas", HeapSlot{slots.tlas}},
		// 标准 final 的 BRDF 输入（binding 9/10）。恒绑，理由逐字同上面 g_normal/g_tlas 那条。
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		// 标准 final MIS 的 initial sample reservoir（binding 11..14）。
		{"g_initial0", HeapSlot{initialSampled[0]}},
		{"g_initial1", HeapSlot{initialSampled[1]}},
		{"g_initial2", HeapSlot{initialSampled[2]}},
		{"g_initialMeta", HeapSlot{initialSampled[3]}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/restir_resolve.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance()) {
		// 🔴 日志点名"吃的是哪四张"（temporal / spatial）+ 四枚堆槽号：这是"resolve 的输入到底
		// 接了谁"最便宜的现场证据（门开冒烟日志一眼核对，不必回读 GPU）。第 4 刀的门控修复
		// 有没有生效，看这一行就够了。
		// 🔴 2026-11-11：算式那半句从 `L = radiance·weightSum` 改成 `O = BRDF·radiance·weightSum`
		// ——它是"本 pass 输出哪个口径"的现场证据，留着旧字符串会让读日志的人以为消费者还要乘。
		logger->info("rtgi restir: resolve half-res {}x{} / workgroup 8x8 / **出射 radiance**"
			" O = BRDF·radiance·weightSum·vis（吃 **{}** 四张 sampled {} {} {} + meta {} → {}"
			" storage {} / {} storage {}；二阶矩 = O·O + 候选样本方差【L 域，近似】；"
			"材质 albedo slot {} + metalrough slot {} / hitdist out={} slot {} 米刻度={}"
			" / moments out={} slot {}）",
			halfExtent.width, halfExtent.height,
			spatial ? "spatial" : "temporal",
			resolveSampled[0], resolveSampled[1], resolveSampled[2], resolveSampled[3],
			kRtgiFixedName, fixedTarget->storage, kRtgiFixed2Name, fixed2Target->storage,
			albedoSlot, metalroughSlot,
			// 🔴 命中距离的现场证据：out=1 时 slot 必须是 `rtgi_hitdist` 自己的槽；out=0 时它是
			// `rtgi_fixed` 的槽（别名，永不写入）—— 与上面 `fixed storage` 那两个数字**相等**才对。
			// 门开冒烟日志核对这一眼，比回读 GPU 便宜（同 resolve 输入四张那条日志的用途）。
			// 米刻度回声 = **构造期取到的那一份活值**（每帧 push 现取，所以热载后这行不会跟着变；
			// 生效值的权威回声在 hot_reload 那一行，两处口径 → `RtgiDenoiseLive` 声明处）。
			outHitDist, hitDistSlot, denoise->value.hitdistMeterScale,
			// 🔴 P2a 同一条读法：out=1 时 slot 必须是 `rtgi_fixed_variance` 自己的槽；out=0 时它是
			// `rtgi_fixed2` 的槽（别名，永不写入）—— 与上面 `fixed2 storage` 那个数字**相等**才对。
			splitTail, momentsSlot);
		// 🔴 第 5 刀：NEE 项的现场证据单独一行（不塞进上面那条，那条已被判据当"输入接了谁"的
		// 读数用）。它报的是**判定结果**而不是配置值 —— 门开而判据说无集中亮源时这里必须说 0，
		// 否则"配了 sky_nee 而什么都没发生"与"配置没生效"在画面上长得一样。
		// ⚠ 上面那个 `if` **必须带花括号**：无花括号的 if 只管一条语句，第二条 logger->info
		//   会掉到函数体里（`logger` 出作用域 = 编译错，好在它响得响亮）。
		logger->info("rtgi restir: resolve 天空亮格 NEE sunEnabled={} / dir ({:.4f}, {:.4f}, {:.4f})"
			" / L ({:.4f}, {:.4f}, {:.4f}) / Ω {:.6f} sr / TLAS slot {} / normal slot {}"
			"（{}；A 格由 restir_init 的 B-only 表让出，两边同一次判定）",
			sun.enabled, sun.dirX, sun.dirY, sun.dirZ, sun.r, sun.g, sun.b, sun.solidAngle,
			slots.tlas, normalSlot,
			sun.enabled ? "本臂每像素一根确定性阴影射线"
				: "门关或判据说无集中亮源：整段不进，算术与本刀之前逐位相同");
	}
}

void RtgiRestirResolve::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的（同上）。本类**没有帧号**：final shading 是纯逐帧的，
	// 而"没有跨帧历史"正是第 1 段的定义。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RestirResolvePush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// 🔴 远界与 restir_init / 烘焙 trace 的 tMax **同一个常量**：两个数不同 =
		// "trace 认为远处没东西而 NEE 打到了"这类不一致会**静默改能量**。
		.tMax = kRtgiTraceTMaxPlaceholder,
		.sunDirX = sun.dirX, .sunDirY = sun.dirY, .sunDirZ = sun.dirZ,
		.sunR = sun.r, .sunG = sun.g, .sunB = sun.b,
		.sunSolidAngle = sun.solidAngle,
		.sunEnabled = sun.enabled,
		.splitSpecular = splitSpecular ? 1u : 0u,
		// P1：唯一决定点 = 构造期的 `hitDistName` 是否为空（= 图里有没有那张图）。
		// 🔴 它必须与 `hitDistSlot` 同真同假：位 1 而槽是别名 ⟹ 把距离写进 `rtgi_fixed`；
		//   位 0 而槽是真图 ⟹ pack 读到的是一张从没写过的图（里面是上一帧垃圾，静默）。
		.outHitDist = outHitDist ? 1u : 0u,
		// 🔴 **逐帧现取活值**（`rtgi.denoise.hitdist_meter_scale`）。与 `rtgi_denoise_pack` 的同名格
		// 是同一个对象的同一个字段 ⟹ 两条消费路天然同档（各按值拷一份的话，热载只改到一边）。
		.hitDistMeterScale = denoise->value.hitdistMeterScale,
		// P2a：唯一决定点 = 构造期的 `momentsName` 是否为空（= 图里有没有那张图），与
		// `momentsSlot` 同生同死。位 1 而槽是别名 ⟹ 把矩盖进 `rtgi_fixed2`（第 1 步是同一份值、
		// 第 2 步之后是顶掉 specular）；位 0 而槽是真图 ⟹ 那张图一帧都没被写过。
		.splitTail = splitTail ? 1u : 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

// ── restir_temporal 的节点体（第 2 段：标准 temporal resampling）──────────────────────────
//
// 本模块**唯一**持有跨帧状态的类（四枚 generation）。它的构造性保证与失效形态
// 逐字照 `RtgiRealtime` 的 temporal 那一段（同一条 history 机制、同一条换代判据），
// 差别只在：那里是「一阶矩 + 二阶矩」两对，这里是「一个 reservoir 的四张面」。

RtgiRestirTemporal::RtgiRestirTemporal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t positionSlot, vk::Extent2D renderExtent, bool enabled, uint32_t historyWindow,
	std::shared_ptr<RestirHistoryLive> restirWindowLive)
		: rtCache(rtCache), sceneData(sceneData),
		  restirWindowLive(std::move(restirWindowLive)) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），逐字同上面两条。
	// 初始化列表里的 `rtCache(rtCache)` 已经发生，但它只是绑引用、零设备调用（逐字同
	// `RtgiTemporal` 那条），所以"门关零分配"这条构造性保证仍然成立。
	if (!enabled)
		return;
	// ── 时域窗长的合法域 0..20（**权威判点**，理由在接口注释的 @param historyWindow）──
	// 越界拒启动而**不钳制**：钳制 = 静默换档，比笔误更坏。配置层刻意不校验（拦不住 RPC/直调）。
	if (historyWindow > kRestirHistoryWindowMax)
		refuseRtgiRestir(fmt::format(
			"rtgi.restir_history = {} 越界（合法域 0..{}）。上界 {} = 原 shader 常量 "
			"kMaxHistoryLength 的取值，也是窗长扫描跑过的最大档（超过它没有实测读数）。"
			"0 = 历史权重归零（k4n 透传），{} = Stage 2.5 那条标准 temporal。",
			historyWindow, kRestirHistoryWindowMax, kRestirHistoryWindowMax,
			kRestirHistoryWindowMax));
	this->historyWindow = historyWindow;
	// 运动档 = min(静止档, 2) 的派生值已在装配层填进载体；这里不重算第二份
	// （判据本体住 restir_window 的纯函数，装配层只填上限，节点体只读）。
	fullExtent = renderExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRestirScale, renderExtent);

	// ── 输入 ①：init 本帧刚写的四张图（storage 规格，取 sampled 面）──
	const auto initSampled = ensureRestirSampled<4>(rtCache, renderExtent,
		kRestirInitImageNames);
	// ── 输入 ②：四张跨帧历史 reservoir（上一帧 temporal 的输出，帧末 commit blit 写的）──
	const auto [histSampled, histGeneration] = ensureRestirHistories<4>(
		rtCache, halfExtent, kRestirHistImageNames);
	// ── 输入 ③（第 2.5 段）：三张跨帧历史 **primary 接收面**（上一帧 init 写的）──
	// 🔴 这三张就是本段存在的全部理由：表面匹配与 Jacobian 的旧接收面从这里读，
	// 不再拿当前 G-buffer 在重投影像素处近似；第三张（材质）还喂材质相似判据与 temporalP。
	// 规格与 ② 逐字相同（同一个 ensure 函数）。
	const auto [histSurfSampled, histSurfGeneration] = ensureRestirHistories<4>(
		rtCache, halfExtent, kRestirSurfaceHistImageNames);
	// 换代判据读八张图的 generation（四 reservoir + 四接收面），构造期快照即基准。
	std::array<uint64_t, 8> initialGenerations{};
	for (size_t i = 0; i < histGeneration.size(); ++i) initialGenerations[i] = histGeneration[i];
	for (size_t i = 0; i < histSurfGeneration.size(); ++i)
		initialGenerations[histGeneration.size() + i] = histSurfGeneration[i];
	histEpoch = historyGenerationEpoch(initialGenerations);
	// ── 输出：temporal 的四张图（storage 槽）──
	const auto temporalStorages = ensureRestirStorages<4>(rtCache, renderExtent,
		kRestirTemporalImageNames);

	// ── shader object ──
	// 只映射 SPV 真声明的 22 条（`spirv-dis restir_temporal.comp.spv` 的 Binding 清单）。
	// 🔴 2026-11-14 起这里**没有** `g_tlas`：Basic 档一根射线都不追，那枚 TLAS 在 SPV 里是
	//   纯死资源（shader 侧的声明也一起删了，见 `restir_temporal.comp.slang` 的绑定面注释）。
	// 🔴 本 shader **同时**吃 sceneHeader(22) 与 sceneTaa(30)：前者是 `worldFromDepth` 的
	// skyInvVP（重建当前/重投影处的世界点），后者是 `readTaaPrevViewProj`（重投影本体）。
	// 与 `RtgiRealtime` 的 temporal 是同一份 TAA 区 ⟹ 两条链吃的 prevViewProj 逐字相同，
	// A/B 差里不会混进「重投影矩阵换了」。
	// ⚠ `import scene` 还声明了 24/27/28/29/31/32 等 ConstantBuffer，未被引用即被死代码
	//   消除 ⟹ 不给它们烘 mapping（理由与实测口径逐字同 `RtgiRealtime` 那段）。
	// 🔴 35 号 rtgiParams 债-210 起真被引用（Jacobian / target 把渲染空间接收面搬进样本所在的
	//   RT 空间），必须映射；重投影仍吃 30 号 prevViewProj，两件事不混。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_cur0", HeapSlot{initSampled[0]}},
		{"g_cur1", HeapSlot{initSampled[1]}},
		{"g_cur2", HeapSlot{initSampled[2]}},
		{"g_curMeta", HeapSlot{initSampled[3]}},
		{"g_hist0", HeapSlot{histSampled[0]}},
		{"g_hist1", HeapSlot{histSampled[1]}},
		{"g_hist2", HeapSlot{histSampled[2]}},
		{"g_histMeta", HeapSlot{histSampled[3]}},
		{"g_histSurfPos", HeapSlot{histSurfSampled[0]}},
		{"g_histSurfNrm", HeapSlot{histSurfSampled[1]}},
		{"g_histSurfMat", HeapSlot{histSurfSampled[2]}},
		{"g_histSurfMat2", HeapSlot{histSurfSampled[3]}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_out0", HeapSlot{temporalStorages[0]}},
		{"g_out1", HeapSlot{temporalStorages[1]}},
		{"g_out2", HeapSlot{temporalStorages[2]}},
		{"g_outMeta", HeapSlot{temporalStorages[3]}},
		// 标准 target 的两条材质输入（binding 17/18）。恒绑，理由逐字同 init 那两条。
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/restir_temporal.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		// 🔴 第 6 刀：`historyWindow` 必须打进这行。它是"配置里那个默认值真的进了节点体"的
	// **唯一**现场证据 —— 布局用例钉的是偏移（第 8 格 @28），钉不了"传进去的是 20 还是 0"，
	// 而这两者差出来的画面差 4 倍（相邻帧 0.157 vs 0.652），症状只是"噪一点"，没有任何东西会红。
	// 🔴 债-215：这里打的是**静止档上限**；逐帧实际窗长由 restir_window 的位移判据选，
	//    帧诊断行 `restir window: ... sel=` 才是每帧的那个值（静止时 sel = 本值）。
	logger->info("rtgi restir: temporal half-res {}x{} / workgroup 8x8 / 中心 + 5 条圆盘候选 + 零运动位置（Basic 档不追射线）"
			" / **静止档窗长 M 上限 = {}**{}"
			"（init sampled {} {} {} + {} / hist sampled {} {} {} + {}"
			" + **histSurface** {} {} {} {} / temporal storage {} {} {} + {}"
			" / **材质** albedo slot {} + metalrough slot {}）",
			halfExtent.width, halfExtent.height, historyWindow,
			historyWindow == 0u ? "（= 0 ⟹ 历史权重归零，本臂退化成 **k4n**）"
				: "（8 = 出厂默认档；0 = 运动对照臂 k4n）",
			initSampled[0], initSampled[1], initSampled[2], initSampled[3],
			histSampled[0], histSampled[1], histSampled[2], histSampled[3],
			histSurfSampled[0], histSurfSampled[1], histSurfSampled[2], histSurfSampled[3],
			temporalStorages[0], temporalStorages[1], temporalStorages[2], temporalStorages[3],
			albedoSlot, metalroughSlot);
}

void RtgiRestirTemporal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的（理由逐字同 `RtgiRestirInit::record`）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;

	// ── 历史换代判据（逐字照 `RtgiRealtime::record` 的 hist 那段，差别只在枚数）──
	// generation 变了 = 图被重建（resize 的 extent 漂移路径），新图内容未定义 ⟹ 本帧历史不可用。
	// 🔴 **七枚任一代变都算换代**（四张 reservoir 历史 + 三张 primary 接收面历史，
	//   名单 = `kRestirAllHistNames`）。混帧的后果不是"某一通道旧一帧"这种可解释的错，而是
	//   **样本与它的旧接收面来自不同帧** ⟹ target / Jacobian 直接算在错面上，
	//   且错得看起来像"重投影偏了一点"。
	//   七图同缩放同格式、同一条退役路径 ⟹ 今天不可分叉；判据写成七条独立读数是为了
	//   "分叉了会响"，而不是信任"它们不会分叉"。
	std::array<uint64_t, kRestirAllHistNames.size()> currentGenerations{};
	for (size_t i = 0; i < kRestirAllHistNames.size(); ++i) {
		const auto* rt = rtCache.find(
			std::string{std::string{kRestirAllHistNames[i]}.c_str()});
		currentGenerations[i] = rt == nullptr ? 0u : rt->generation;
	}
	// 任一代变都算换代；基准在 helper 里同刻推进（不会出现「比了忘推进」= 只红一帧）。
	const bool histChanged = historyGenerationAdvanced(histEpoch, currentGenerations);
	// B2：首帧 / resize / 相机跳切与 TAA、去噪尾、FSR 同一份事件源（RT 换代是 resize 的
	// 第二条独立读数，两者任一成立都丢历史）。
	const bool eventsOk = !invalidatesTemporalHistory(sceneData.historyEvents());

	const RestirTemporalPush push{
		.frameIndex = frameIndex,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// 首帧（frameIndex 0）没有上一帧；换代帧的新图没内容。两者都让 shader 走
		// 「只用初始 reservoir」那条分支（这就是 shader 侧不需要第三态的原因）。
		// ⚠ 但那条分支的输出**不是**第 1 段的逐位同一串：本 pass 拿到的是 init **已 Finalize**
		//   的 reservoir，合并时 `risWeight = t̂·weightSum·M` 把它再归一化回去，同一个 Σ 多走了
		//   一次「除 t̂ 再乘 t̂」⟹ 实数域恒等、float32 域差一个舍入（相对 ~1e-7）。
		//   判据在 `tests/test_restir_gi.cppm`「历史不可用」那条（写的是相对容差，
		//   第一版按逐位写红了——红的是判据的强度，不是实现）。
		//   🔴 真正逐位不变的是**门关**：那条 pass 根本不在图里（构造性保证），与本条无关。
		.historyValid = (frameIndex > 0u && !histChanged && eventsOk) ? 1u : 0u,
		// 🔴 与 init 的 push.tMax **同一个常量**：天空样本的可见性射线远界必须与"当初生成
		// 那个假点"用的远界相同，否则天空样本的可见性射线会比它短（打不到本该打的东西是小事，
		// 关键是 Jacobian 里的距离也跟着错）。
		.tMax = kRtgiTraceTMaxPlaceholder,
		// 🔴 窗长的**唯一写入点**（构造期已校验静止档 0..20；shader 侧 `kMaxHistoryLength`
		// 常量已删）。债-215 起这里写的是**逐帧裁决值**而非构造期常量：帧循环每帧把
		// 重投影位移写进载体，判据在 restir_window 的纯函数里。静止机位位移恒 0 ⟹
		// 选回构造期那个静止档 ⟹ 本行与改前逐位相同（出厂锚的构造性保证）。
		.historyWindow = restirWindowLive
			? selectRestirHistoryWindow(restirWindowLive->reprojectionPx,
				restirWindowLive->tuning)
			: historyWindow,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（sizeFrom = `restir_temporal0`）——本模块不再算第二遍。
	cmd.dispatch(groups[0], groups[1], groups[2]);
	// 帧号自持递增。⚠ 它与 `RtgiRestirInit::frameIndex` 是**两个独立计数**，两者都由
	// `registerRestirProduction` 在同一处 new 出来、每帧各 record 一次 ⟹ 恒等。真分叉了
	// 的症状是"邻域起点与候选方向相关"（与撞同一条哈希流同一条失效），见 shader 里 salt 那条。
	++frameIndex;
}

// ── restir_spatial 的节点体（第 3 段：同帧空间重采样）─────────────────────────────────────
//
// 本模块**唯一没有跨帧状态**的新增类：不领 hist 槽、不读 generation、不管 commit blit。
// 存在理由与"为什么不并进 temporal"→ `RtgiRestirSpatial` 的类注释。

RtgiRestirSpatial::RtgiRestirSpatial(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, const RtgiTraceSlots& slots,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t positionSlot, vk::Extent2D renderExtent,
	bool enabled, uint32_t samples, float radius) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、**零偏移表**、零日志），逐字同其余三条。
	// 「门关不创建 buffer」这一条不是省 64 KiB：它是"门关路径逐位不变"的构造性保证的一部分
	// ——堆槽是全局资源，门关也去领一枚就会让 `tests/test_heap_slot_audit.cppm` 那类
	// 分配面判据在门开门关之间不一致。
	if (!enabled)
		return;
	// ── 邻居图案两枚参数的合法域（**权威判点**在 `checkRestirSpatialPatternOrThrow`）──
	// 本类只是它的**唯一调用点**（判据抽成纯函数的理由：构造函数要一整个 DeviceContext +
	// RT 缓存 + 烘焙，判据写在这里就永远测不到；逐字同本文件头那条拆模块的理由 ③）。
	checkRestirSpatialPatternOrThrow(samples, radius);
	this->samples = samples;
	this->radius = radius;
	fullExtent = renderExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRestirScale, renderExtent);

	// ── 输入：temporal 本帧刚写的四张图（storage 规格，取 sampled 面）──
	// 🔴 与 temporal 读 init 那四张**同一个 helper、同一份规格**（`ensureRestirSampled`），
	//   所以"两批图规格漂了"这件事在结构上不存在。
	const auto temporalSampled = ensureRestirSampled<4>(rtCache, renderExtent,
		kRestirTemporalImageNames);
	// ── 输出：spatial 的四张图（storage 槽）──
	const auto spatialStorages = ensureRestirStorages<4>(rtCache, renderExtent,
		kRestirSpatialImageNames);

	// ── 自有资源：邻居偏移表（🔴 **必须**在 shader.emplace 之前，见接口文件头那条生命周期红线）──
	// 描述符里存的是 BDA，不是描述符对象；buffer 若在 shader object 之后析构，那个地址就悬空
	// 而没有任何一层会报错。成员声明序（表在 shader 之前）已经把逆序析构钉住了，
	// 这里的构造序与它一致。buffer 与槽号装在**同一个** `RestirNeighborOffsetTable` 里
	// （两样同生同死是类型不变量，不是靠两个成员都别忘来保证）→ `rtgi_restir_offsets.cppm`。
	neighborOffsets = createRestirNeighborOffsetTable(device, resources);

	// ── shader object ──
	// 只映射 SPV 真声明的 16 条（`spirv-dis restir_spatial.comp.spv` 的 Binding 清单）。
	// 🔴 **没有 sceneTaa(30)**：本段不重投影（同帧邻居不需要上一帧矩阵），SPV 里只有
	//   sceneHeader(22) + rtgiParams(35)。35 债-210 起真被引用（Jacobian / target 把渲染空间
	//   接收面搬进样本所在的 RT 空间）。多映射一条没声明的描述符 = VVL 报布局不符
	//   （先例 = resolve 那段"只映射 SPV 真声明的 19 条"）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		// 标准 target 的 GGX 项（binding 12 = 此前那个空号，邻居表照旧占 13）。
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_src0", HeapSlot{temporalSampled[0]}},
		{"g_src1", HeapSlot{temporalSampled[1]}},
		{"g_src2", HeapSlot{temporalSampled[2]}},
		{"g_srcMeta", HeapSlot{temporalSampled[3]}},
		{"g_out0", HeapSlot{spatialStorages[0]}},
		{"g_out1", HeapSlot{spatialStorages[1]}},
		{"g_out2", HeapSlot{spatialStorages[2]}},
		{"g_outMeta", HeapSlot{spatialStorages[3]}},
		{"g_tlas", HeapSlot{slots.tlas}},
		{"g_neighborOffsets", HeapSlot{neighborOffsets.slot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/restir_spatial.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		// 🔴 `samples` / `radius` / 表槽号必须打进这行。理由逐字同 temporal 那行的 `historyWindow`：
		// 它是"配置里那两个默认值真的进了节点体"的**唯一**现场证据 —— 布局用例钉的是偏移，
		// 钉不了"传进去的是 2/32 还是 8/1"，而这两档差出来的画面差一个量级（半径 1 的邻居
		// 与本像素几乎同面），症状只是"糊了一点"，没有任何东西会红。
		logger->info("rtgi restir: spatial half-res {}x{} / workgroup 8x8 / **邻居 {} 样本 / 半径 {}**"
			"（标准默认 2 / 32；表是归一化单位圆盘，实际最大偏移 = floor(0.9999 × 半径)，"
			"即 32 → 31 个半分辨率像素）"
			" / 偏移表 slot {} = {} 项 × 8B"
			"（temporal sampled {} {} {} + {} / spatial storage {} {} {} + {} / TLAS slot {} / "
			"albedo slot {} / **metalrough slot {}**）",
			halfExtent.width, halfExtent.height, samples, radius, neighborOffsets.slot,
			kRestirNeighborOffsetCount,
			temporalSampled[0], temporalSampled[1], temporalSampled[2], temporalSampled[3],
			spatialStorages[0], spatialStorages[1], spatialStorages[2], spatialStorages[3],
			slots.tlas, albedoSlot, metalroughSlot);
}

void RtgiRestirSpatial::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的（理由逐字同其余三条）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RestirSpatialPush push{
		.frameIndex = frameIndex,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// 🔴 与 init / temporal 的 push.tMax **同一个常量**（天空样本可见性射线的远界必须
		//   与"当初生成那个假点"用的远界相同）。三条同源，判据在 tests/。
		.tMax = kRtgiTraceTMaxPlaceholder,
		// 🔴 邻居图案两枚：构造期校验过合法域，逐帧原样发（shader 里**没有**对应的常量，
		// 旧的 `kSpatialSampleCount` / `kSpatialRadius` 已删 ⟹ 这里写什么就跑什么）。
		// 两者都是**启动期常量**（不吃帧号）⟹ 逐帧方差恒 0，这正是它们能当口径用的根据。
		.neighborCount = samples,
		.neighborRadius = radius,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	// 组数来自执行器（sizeFrom = `restir_spatial0`）——本模块不再算第二遍。
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

}  // namespace RGL
