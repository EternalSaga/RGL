module;
export module vk_renderer:offgraph_declare;
import kdxfmt;

/**
 * vk_renderer:offgraph_declare —— **图外工作的申报面与帧末对账**（批次 B1 的 Renderer 侧胶水）
 *
 * ## 这条缝按什么切（不是"offgraph 满了找一块搬"）
 * `vk_renderer:offgraph` = 各**图外客户**（FSR / 点光 EVSSM / TLAS 逐帧 refit 等）的
 * 录制编舞：它的失效形态是**画面错**（少一条 dispatch、barrier 挡错 mask）。本分区 = 那套
 * **护栏机制**在 Renderer 侧的胶水：门位规则（S4b-3b 起引擎-owned 申报项归零，目录三项）、
 * 帧末两条对账（覆盖 = 工作项有没有在挂点录 / 发射 = barrier 有没有发够）。特性-owned 三项
 * （izb_mask / fsr_upscale 于 S4a，rtgi_tlas_refit 于 S4b-1）的申报已归位到
 * `render_graph_features` 目录；五个申报名常量统一住 `offgraph_contract`（其中
 * meshlet_cull / evssm_moments 已退役为历史名）。
 * 它的失效形态是**判据静默失效而画面全对**
 * ——「在册却没有门位规则」那一行 error 就是为这一格准备的。两类东西对账方式不同、修复位置
 * 不同，混在一个文件里时"加一个图外客户"要同时改两件事，最容易漏的恰好是后者。
 *
 * 机制侧在本仓**早已是两个独立模块**（`offgraph_contract` = 相位表 / 覆盖对账，
 * `offgraph_sync` = usage 词表 / 发射账），本分区只是同一条缝在 Renderer 内的延伸——
 * 先例 = `rt_assembly:core`（共享内核分区，兄弟分区 import 它取自由函数）。
 *
 * ## 为什么是**接口**分区（`export module`）而不是实现分区
 * `reportOffGraphViolation` 被 `:offgraph` 反向消费（RT 退役、布局漂移等处的出声口径）；
 * 五个申报名常量已移到 `offgraph_contract`，两边 import 同一份。匿名 namespace 是 TU 内部
 * 链接，兄弟分区看不见 ⟹ 它们必须改挂 `namespace Knodax` + `export`（module 链接），
 * 这正是 `rt_assembly:core` 文件头点名的那一步。
 */

import vk_renderer;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import kdxstd;
import kdxlogger;
import vkerror;           // Error::describe（违规出声的载体）
import frame_draw_list;   // segmentSpan（izb mask 段是否真的录了 = 门位重算的输入）
import scene_context;     // shadowDrawSource（段名单一来源）
import render_graph;      // RgPassKind（申报锚点）+ graphHasPassState（帧末 EVSSM 同步门）
import pass_vocabulary;   // kEvssmMomentsState（帧末同步门的图事实判据）
import offgraph_contract; // RgOffGraphWorkDecl / RgOffGraphAnchor（申报表的条目与锚点类型）
import offgraph_sync;     // RgSyncGate / kSyncGateCount / 发射账对账 / 图外写账本
import point_evssm_shadow;  // pointEvssm 门位的选灯判据（pointShadowHasSelectedLights）
import shadow_config;    // pointEvssm 门位的灯预算（PointShadowPolicy::evssmMaxLights）
import render_graph_assembly;  // offGraphWriteCoverages / findOffGraphWriteCoverage（写账本）

namespace Knodax {

// S4a：五个申报名已归位到 `offgraph_contract`（本分区 continue 从那里 import，见文件头）；
// 这里不再定义第二份常量。特性目录与 Renderer 都从同一个模块取名字。

/** 违规出声（A 档口径：只点名不改行为，交付路径命令流逐位不变）。 */
export void reportOffGraphViolation(const Error& err) {
	if (auto* lg = KDXLogger::getInstance())
		lg->error("{}", err.describe());  // describe() 自带 [Code] 前缀，消息本体已含归因
}

// ── 批次 B1：图外工作申报面接线（定案 → docs/compute_调研.md §6 D1；批次与判据 → git:docs/compute_调研.md §7）──

std::vector<RgOffGraphWorkDecl> Renderer::offGraphWorkDecls(
	const std::vector<RgOffGraphWorkDecl>& featureWork) {
	// 顺序 = 帧末门位数组的顺序（offGraphEndFrame），项数 = kOffGraphWorkCount（构造期核对）。
	// S4b-3b：meshlet_cull 已纳图（图首 bodyOwned compute pass），引擎-owned 申报归零；
	// 下一批收口第 1 刀把 EVSSM 矩链收进图；第 2 刀又把 IZB 收进图 ⟹ 本表从此**原样**返回
	// 目录两项（fsr_upscale / rtgi_tlas_refit）。
	// 锚点仍用 pass_vocabulary 的状态名常量，不用字面量：状态名一旦改名，这里跟着走，
	// 而原先写在 C++ 里的字符串比较会静默失配（判据 = 启动期 throw，不是画面悄悄不对）。
	// 相位/门位/覆盖机制完全不动（仍按名字求值）；kOffGraphWorkCount 4→3→2 与之同步。
	return featureWork;
}

void Renderer::offGraphEnter(std::string_view name) {
	if (auto r = offGraph.enter(name); !r)
		reportOffGraphViolation(r.error());
}

// 门位规则（B2-5 起按名字问；每条都必须关于**门与输入**，不许写成「刚才 enter 过没有」
// ——后者让覆盖对账自证。名字常量与 offGraphWorkDecls 同源，不写字面量）。
std::optional<bool> Renderer::offGraphGateActive(
	std::string_view name, const FrameDrawList& /*list*/) {
	// S4b-3b：kWorkMeshletCull 的门位规则随工作项一起退役——它不再是图外工作项。
	// meshletCull 指针仍被帧末**发射账**（syncActive）读取，四道 buffer 边的对账口径不变。
	if (name == kWorkTlasRefit)
		// S4b-1：申报归目录，门位规则仍在这里（名字同源，不写字面量）；tlasRefit 指针由
		// 装配期 wireRtgiDynamicTlas 挂上，目录/resolver 只挡前置不满足的配置。
		return tlasRefit != nullptr;
	// next批收口第 2 刀：kWorkIzbMask 随 IZB 纳图退役（IZB 的两个节点体在 pass 循环内，
	// 不再有图外挂点）。它的 buffer 同步边仍由 OffGraphSync 对账，见 syncActive 的门。
	if (name == kWorkFsrUpscale)
		return fsr != nullptr && fsrInputs().has_value();
	// 在册却没有规则 = 申报表加了项而门位没跟上。返回 nullopt 让调用方出声：
	// 原先的 `std::array<bool, N>` 形态下这种漏法是**编译不过**（长度不符），改成
	// 按名求值后必须留一条运行期的等价护栏，否则「新增图外工作静默不参与对账」复活。
	return std::nullopt;
}

namespace {

/**
 * P3a2b 第一刀 → P3b 第一半 → P3a2c2：图外写的**发射覆盖**（帧末半边，与启动期
 * `buildBarrierLedger` 配对）。
 *
 * 判据：本帧门开的每个图外写申报都要在账本（`offGraphWriteCoverages`）里有一行，且那行的
 * 证明边真的发过；行上 `requiresGraphMemoryBarrier` 的（今天的 AS build→ray query）还要求
 * 执行器发过图计划里的内存屏障（P3b 起这条发射权归图，`OffGraphSync` 的账里不再有它）。
 * 任一为 0 ⟹ 点名「声明了却没兑现」；与 `checkEmission` 的逐边读数互补：那条说哪条边少发，
 * 这条说声明本身没被兑现。
 *
 * 🔴 调用方只传**本帧门开**的申报（`offGraphGateActive` 为 true）：目录申报集始终在册，
 * 门关时模块一条证明边都不发，拿在册名单去要求发过 = 每帧假阳性。`rtgi_tlas_refit` 的门
 * 就是 `tlasRefit != nullptr`。
 *
 * @param gatedDecls 本帧门开的图外工作申报
 * @param sync 本帧发射账（只读取数，不改计数语义）
 * @param graphMemoryBarriers 本帧执行器发出的图内存屏障条数（`recordPassLoop` 的读数）
 */
void checkOffGraphWriteEmission(std::span<const RgOffGraphWorkDecl*> gatedDecls,
	const OffGraphSync& sync, uint32_t graphMemoryBarriers) {
	for (const RgOffGraphWorkDecl* decl : gatedDecls)
		for (const RgOffGraphResourceUse& write : decl->writes) {
			const RgOffGraphWriteCoverage* row =
				findOffGraphWriteCoverage(write.resource, write.usage);
			if (row == nullptr) {
				reportOffGraphViolation(Error{ErrorCode::RenderGraphInvalid, fmt::format(
					"off-graph contract: '{}' 申报了写 '{}/{}'，但图外写账本没有这一行"
					"（启动期 buildBarrierLedger 是同一条判据；这里兜住运行期撤回/重插）",
					decl->name, write.resource, rgUsageName(write.usage))});
				continue;
			}
			const uint32_t emitted = sync.emitted(row->proveEdge);
			if (offGraphWriteCovered(row->requiresGraphMemoryBarrier, emitted,
					graphMemoryBarriers))
				continue;
			reportOffGraphViolation(Error{ErrorCode::RenderGraphInvalid, fmt::format(
				"off-graph contract: '{}' 申报了 '{}/{}'，但本帧没有兑现"
				"（证明边 {}={}、图内内存屏障={}{}；模块早退？还是图计划没发？）",
				decl->name, write.resource, rgUsageName(write.usage),
				syncEdgeDesc(row->proveEdge).name, emitted, graphMemoryBarriers,
				row->requiresGraphMemoryBarrier ? "（该写要求图屏障 > 0）" : "")});
		}
}

/**
 * 门开的图外申报 → 图外写发射覆盖（P3a2c2；拆出来是认知复杂度红线，判据一条没挪）。
 *
 * 🔴 调用条件只依赖 `missingGateRule`，**不再按 `tlasRefit` 外层门**：`gatedDecls` 已按运行期门
 * 过滤（门关的申报不在里面），空集自然空循环。今天只有 `rtgi_tlas_refit` 有 writes，所以旧写法
 * 行为等价；但泛化后若 IZB / EVSSM 等加了写申报，静态 AS 档（`tlasRefit == nullptr`）会把它们
 * 一起静默跳过。
 */
void checkGatedOffGraphWrites(std::span<const RgOffGraphWorkDecl> activeDecls,
	std::span<const bool> gate, const OffGraphSync& sync, uint32_t graphMemoryBarriers) {
	std::vector<const RgOffGraphWorkDecl*> gatedDecls;
	gatedDecls.reserve(gate.size());
	for (size_t i = 0; i < gate.size(); ++i)
		if (gate[i])
			gatedDecls.push_back(&activeDecls[i]);
	if (gatedDecls.empty())
		return;
	checkOffGraphWriteEmission(gatedDecls, sync, graphMemoryBarriers);
}

}  // namespace

void Renderer::offGraphEndFrame(const FrameDrawList& list) {
	offGraph.advanceTo(offGraph.frameEndPhase());
	// 门位在**帧末**求值：IZB 是首帧 drawFrame 内懒构造（izbPreFrame 在 pass 循环之前），
	// 帧首求值会把它误判成「不该发生」。
	// 位序 = 在册表的**在场投影**（与 OffGraphSchedule::build 的输入同一个表达式，
	// 两处各写一份就会漂 ⟹ checkCoverage 的「同序同长」要求靠同源而不是靠自觉）。
	std::array<bool, kOffGraphWorkCount> gate{};
	size_t gateCount = 0;
	bool missingGateRule = false;
	const std::vector<RgOffGraphWorkDecl> activeDecls = offGraphWorks.activeDecls();
	for (const auto& decl : activeDecls) {
		if (const auto g = offGraphGateActive(decl.name, list); g)
			gate[gateCount++] = *g;
		else {
			missingGateRule = true;
			reportOffGraphViolation(Error{ErrorCode::RenderGraphInvalid, fmt::format(
				"off-graph contract: 在册申报 '{}' 没有门位规则（offGraphGateActive 少一条）"
				"——只挂号不加门位 = 这一项静默不参与覆盖对账，比不挂号更糟", decl.name)});
		}
	}
	if (!missingGateRule)
		if (auto r = offGraph.checkCoverage(
			    std::span<const bool>{gate.data(), gateCount}); !r)
			reportOffGraphViolation(r.error());
	// 批次 B1b：图外**同步边**的帧末对账（实发次数 vs 应发次数）。与上面那条独立出声——
	// 一个查「工作项有没有在挂点录」，一个查「barrier 有没有发够」，两件事的修复位置不同。
	// IZB 自下一批收口第 2 刀起在图内：门 = 图里有 `izb_create` pass（节点体只在图事实成立
	// 时登记，record 必发 buffer 边）。判据取图事实而不是「对象在不在」：运行期关掉 IZB 后
	// 对象可能仍驻留，拿对象在场会让这条对账假阳性。
	const bool izbOn = graphHasPassState(renderGraph.passes, RgPassKind::compute, kIzbCreateState);
	const bool cullOn = cullDriver.gpuPassRuns();
	const std::array<bool, kSyncGateCount> syncActive{
		// 方向光 EVSSM 矩链现在是图内 compute pass（下一批收口第 1 刀）：门 = 图里有那条
		// pass（节点体只在那条图事实成立时登记，record 必发三条边）。判据取图事实而不是
		// 「刚才 enter 过没有」/「对象在不在」，后者会让这条对账自证。
		graphHasPassState(renderGraph.passes, RgPassKind::compute, kEvssmMomentsState),
		izbOn,
		// 门之间不独立（dump ⊂ izb、mask 段 ⊂ izb）：不带上 `izbOn`，运行中途关掉 IZB 会让
		// 这两道门按**配置/场景**算成开、而 barrier 一条没发 ⟹ 假阳性（§7.5 第 1 条）。
		// dump 判据与 create 节点体同源（IzbService::dumpDue，唯一表达式）。
		izbOn && izbService.dumpDue(),
		// mask pass 的门 = shadow0 段非空。**重算段跨度**而不是记「刚才调过 beginMaskPass 没有」：
		// 后者让这条断言自证（段真被跳过时它也"没调过"，两边一起消失 = 什么都测不到）。
		izbOn && !segmentSpan(shadowDrawSource(0), list).empty(),
		// cull 数据通路的门 = 本档真的录 + 提交 cull CB（`cpu` 档 = false ⟹ 一条边都不该发）。
		// 判据是**档**而不是「刚才录过没有」，理由同上一条。
		cullOn,
		// 扇出边挂**子门**（cullFanout ⊂ cull）：带父门的理由与 izbOn 那两条完全相同。
		cullOn && cullDriver.fanoutRuns(),
		// 逐簇剔除的门 = 服务在场 **且** 有剔除项。两个半边都是"门与输入"而不是"刚才录过没有"：
		// 前者是装配期事实（门关 = 恒 nullptr），后者是 uploadItems 的产物（空表 = recordDispatch
		// 第一行早退 = 零命令）。少掉后半边会让"注册了服务但一个剔除项都没有"的档帧末假阳性。
		// 🔴 四条边全挂这一道门，scene data 那条**不另挂子门**，理由见 RgSyncGate::meshlet 注释。
		meshletCull != nullptr && meshletCull->itemCount() > 0,
		// TLAS 逐帧 refit 的门 = 服务在场（**一个半边都不加**）。⚠ 刻意不写成「本帧扫到了实例描述」：
		// 门位口径一旦变成"这个状态合法吗"，护栏就在状态坏掉的那一刻主动闭嘴，而那个状态本身是 bug
		// （实例描述为空 = 场景里没有 MeshRef 而 TLAS 却建起来了 = 装配错，正该让帧末响）。
		// CPU 半边失败时 `recordTlasUpdate` 一条 barrier 都不发 ⟹ 这里读到 0 次 ⟹ 与那条 error
		// 一起出声：日志是根因、这条对账是症状（口径同 RgSyncGate::meshlet 那条裁决）。
		tlasRefit != nullptr,
		// C1 动态 BLAS 的门 = 服务在场（启动期"动画门 ∧ RTGI 门 ∧ dynamic_tlas"三项合取后
		// 真的建出动态 BLAS 才非空）。与 tlasRefit 分开判，避免"refit 开着但无蒙皮实例"时
		// 帧末假阳性；CPU 半边失败时同帧 barrier 0 次 ⟹ 日志是根因、这条对账是症状。
		skinnedBlas != nullptr,
		// 点光 EVSSM 矩链的门 = **图事实**（矩链 pass 在终图里）**且本帧真有灯进图集**。
		// 两个半边都是"门与输入"，不是「刚才录过没有」：两枚节点体只在图事实成立时登记，
		// 选灯判据与它们的早退同源（pointShadowHasSelectedLights）。判对象在场是错的——
		// 运行期关档/重编译撤掉矩链 pass 后对象可能仍驻留，那会让这条对账假阳性。
		pointEvssmSyncActive(renderGraph.passes, list,
			shadowConfig().pointShadowPolicy.evssmMaxLights),
		// VFX 粒子的门 = **图事实**（`vfx_sim` pass 在终图里）。节点体只在图事实成立时登记，
		// 它每帧恒发四条边（无活动实例 = 空 span 但仍发 barrier，见 VfxSimBody::record）。
		// 判据取图事实而不是「运行时本帧有没有实例」：后者是节点体刚做过的判断，拿它当门
		// 就是自证；前者与 plan 装载同源（门 vfx.enabled）。
		graphHasPassState(renderGraph.passes, RgPassKind::compute, kVfxSimState),
		// 共享 Hi-Z 深度金字塔（批 1D）的门 = **图事实**（图里有 `hi_z` compute pass）。
		// 节点体只在图事实成立时登记，record 里逐级恒发 kHiZMipLevels−1 次（不依赖本帧输入）。
		graphHasPassState(renderGraph.passes, RgPassKind::compute, kHiZState),
		// 光栅直接光 Tiled 剔除（阶段 1 批 1B-1）的门 = **图事实**（图里有 `di_tile_cull`
		// compute pass）。节点体在图事实成立时登记，每帧恒发 `di_tile_lights` 写→读边。
		graphHasPassState(renderGraph.passes, RgPassKind::compute, kDiTileCullState),
	};
	if (auto r = offGraphSync.checkEmission(std::span<const bool>{syncActive}); !r)
		reportOffGraphViolation(r.error());

	// P3a2b 第一刀 → P3b 第一半 → P3a2c2：图外写的发射覆盖（声明与发射缺一边就出声）。
	// 启动期那一半在 kdxscene（`buildBarrierLedger`）；判据本体在 `checkGatedOffGraphWrites`
	// （文件头匿名 namespace）。🔴 调用条件只依赖 `missingGateRule`：门位数组已经按运行期门
	// 过滤过，门关的申报（如静态 AS 档的 rtgi_tlas_refit）不会被要求发证明边。
	if (!missingGateRule)
		checkGatedOffGraphWrites(activeDecls, std::span<const bool>{gate.data(), gateCount},
			offGraphSync, graphMemoryBarrierEmissions);
}

}  // namespace Knodax
