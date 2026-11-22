module;
#include <fmt/format.h>  // 门位缺失消息的拼装
export module vk_renderer:offgraph_declare;

/**
 * vk_renderer:offgraph_declare —— **图外工作的申报面与帧末对账**（批次 B1 的 Renderer 侧胶水）
 *
 * ## 这条缝按什么切（不是"offgraph 满了找一块搬"）
 * `vk_renderer:offgraph` = 各**图外客户**（IZB / EVSSM / FSR / 逐簇剔除 / TLAS 逐帧 refit）的
 * 录制编舞：它的失效形态是**画面错**（少一条 dispatch、barrier 挡错 mask）。本分区 = 那套
 * **护栏机制**在 Renderer 侧的胶水：申报名、申报表、门位规则、帧末两条对账（覆盖 = 工作项
 * 有没有在挂点录 / 发射 = barrier 有没有发够）。它的失效形态是**判据静默失效而画面全对**
 * ——「在册却没有门位规则」那一行 error 就是为这一格准备的。两类东西对账方式不同、修复位置
 * 不同，混在一个文件里时"加一个图外客户"要同时改两件事，最容易漏的恰好是后者。
 *
 * 机制侧在本仓**早已是两个独立模块**（`offgraph_contract` = 相位表 / 覆盖对账，
 * `offgraph_sync` = usage 词表 / 发射账），本分区只是同一条缝在 Renderer 内的延伸——
 * 先例 = `rt_assembly:core`（共享内核分区，兄弟分区 import 它取自由函数）。
 *
 * ## 为什么是**接口**分区（`export module`）而不是实现分区
 * 两块内容被 `:offgraph` 反向消费：五个申报名常量（各客户的 `offGraphEnter` 调用点）与
 * `reportOffGraphViolation`（RT 退役、布局漂移等处的出声口径）。匿名 namespace 是 TU 内部
 * 链接，兄弟分区看不见 ⟹ 它们必须改挂 `namespace RGL` + `export`（module 链接），
 * 这正是 `rt_assembly:core` 文件头点名的那一步。
 */

import vk_renderer;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;
import rllogger;
import vkerror;           // Error::describe（违规出声的载体）
import frame_draw_list;   // segmentSpan（izb mask 段是否真的录了 = 门位重算的输入）
import scene_context;     // shadowDrawSource（段名单一来源）
import render_graph;      // RgPassKind（申报锚点）
import pass_vocabulary;   // kDeferredLightState / kTonemapState（锚点的状态名，不用字面量）
import offgraph_contract; // RgOffGraphWorkDecl / RgOffGraphAnchor（申报表的条目与锚点类型）
import offgraph_sync;     // RgSyncGate / kSyncGateCount / 发射账对账

namespace RGL {

/**
 * 五个图外工作的**申报名**（批次 B1）。
 *
 * 申报表（`Renderer::offGraphWorkDecls`）与各 `offGraphEnter` 调用点共用这批常量：
 * 名字一旦两处各写一份字面量，拼错的那一份会退化成「未申报」运行期报错，
 * 而不是编译期或启动期发现。
 */
export constexpr std::string_view kWorkMeshletCull = "meshlet_cull";
export constexpr std::string_view kWorkIzbMask = "izb_mask";
export constexpr std::string_view kWorkEvssmMoments = "evssm_moments";
export constexpr std::string_view kWorkFsrUpscale = "fsr_upscale";
export constexpr std::string_view kWorkTlasRefit = "rtgi_tlas_refit";

/** 违规出声（A 档口径：只点名不改行为，交付路径命令流逐位不变）。 */
export void reportOffGraphViolation(const Error& err) {
	if (auto* lg = RLLogger::getInstance())
		lg->error("{}", err.describe());  // describe() 自带 [Code] 前缀，消息本体已含归因
}

// ── 批次 B1：图外工作申报面接线（定案 → docs/compute_调研.md §6 D1；批次与判据 → §7）──

std::vector<RgOffGraphWorkDecl> Renderer::offGraphWorkDecls() {
	// 顺序 = 帧末门位数组的顺序（offGraphEndFrame），项数 = kOffGraphWorkCount（构造期核对）。
	// 锚点用 pass_vocabulary 的状态名常量，不用字面量：状态名一旦改名，这里跟着走，
	// 而原先写在 C++ 里的字符串比较会静默失配（判据 = 启动期 throw，不是画面悄悄不对）。
	// 🔴 三条 beforePass 全部标了 mayBeAbsent（债-128：申报集不随图形态缩小——无光照的自定义图
	// 没有 drawLight "light"（内建 forward 图曾是其生产者，刀②.2 已删），blit 上屏的自定义图没有
	// tonemap），meshlet_cull 挂帧首段恒可解析（且
	// framePrologue + mayBeAbsent 被 build 拒）。容忍仍是**逐条显式**：每条自带理由与兜底
	// （见各条注释），新申报默认必须命中 ⟹「state 改名 = 装配错」的启动期护栏对所有未标
	// 项活着（单元红点 = tests 债-128 段 ④；扩到第四条的读数 → §7.21 M-d/M-e）。
	return {
		RgOffGraphWorkDecl{
			.name = std::string{kWorkMeshletCull},
			.anchor = RgOffGraphAnchor{.kind = RgOffGraphAnchor::Kind::framePrologue},
		},
		RgOffGraphWorkDecl{
			// RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`）。锚点与 meshlet_cull **同为帧首段**：
			// 它录的是一条 AS 构建命令，必须在 heap 已绑定之后、任何 render pass 之外（barrier 的
			// eHost stage 不能在 pass 内），且必须早于消费它的 `rtgi_trace`（在 pass 循环里）。
			// 不标 mayBeAbsent：帧首段恒可解析（标了会被 build 拒，见上面那段）。
			.name = std::string{kWorkTlasRefit},
			.anchor = RgOffGraphAnchor{.kind = RgOffGraphAnchor::Kind::framePrologue},
		},
		RgOffGraphWorkDecl{
			.name = std::string{kWorkIzbMask},
			// 债-128：自定义图可以没有 drawLight "light" ⟹ 锚点**可缺席**（= 本图不可调度）。
			// 「izb 在无 light pass 的图上被静默打开」不会发生：gate_lint 门名 `izb` 的启动期 error
			// 拦配置（配了却必然无效），izbPreFrame 的非 deferred 早退保证 izbShadow 恒空
			// = 门恒关 = 帧末对账不响。
			.anchor = RgOffGraphAnchor{
				.kind = RgOffGraphAnchor::Kind::beforePass,
				.passKind = RgPassKind::drawLight,
				.passState = std::string{kDeferredLightState},
				.mayBeAbsent = true,
			},
		},
		RgOffGraphWorkDecl{
			.name = std::string{kWorkEvssmMoments},
			// 债-128：同 izb_mask（gate_lint 门名 `mode` 的 evssm 规则 + evssmPreFrame 的
			// deferred 判据保证无 light pass 的图上 evssmShadow 恒空）。
			.anchor = RgOffGraphAnchor{
				.kind = RgOffGraphAnchor::Kind::beforePass,
				.passKind = RgPassKind::drawLight,
				.passState = std::string{kDeferredLightState},
				.mayBeAbsent = true,
			},
		},
		RgOffGraphWorkDecl{
			.name = std::string{kWorkFsrUpscale},
			// 债-128 第二刀：无 tonemap pass 的图（原 offscreen 内建图，2026-10-18 刀①已删，
			// 该形态现仅自定义 blit 上屏图可写）⟹ FSR 在该图本无落点。**拿什么换了什么**：
			// 换掉的 = 本条申报「锚点命中 0 = 启动期 throw」；换回的 = 该形态能起跑（带 tonemap
			// pass 的图——如原 forward 图形态，其本体已随刀②.2 删除——该形态下本条**仍可调度**，
			// 单测钉住）。残余风险（输入齐备却没有
			// tonemap pass）不静默，三条兜底：
			// ① kTonemapState 是编译期常量——状态名改名走编译，不是运行期静默改名；
			// ② computeFsrUsable（main_scene）启动期 warn 点名原因位（velocityDecorated /
			//    shader16 / 输入齐备），输入不齐 = 不构造 fsr = 门恒关（Renderer::initFsr
			//    是同一判据的另一半，不一致即抛）；
			// ③ 输入齐备**且**无 tonemap pass = 门开而无锚点 ⟹ 帧末对账每帧点名
			//    「门开着却整帧没录 = 静默旁路」——响亮的位置从启动期挪到帧末，归因不变。
			.anchor = RgOffGraphAnchor{
				.kind = RgOffGraphAnchor::Kind::beforePass,
				.passKind = RgPassKind::drawLight,
				.passState = std::string{kTonemapState},
				.mayBeAbsent = true,
			},
		},
	};
}

void Renderer::offGraphEnter(std::string_view name) {
	if (auto r = offGraph.enter(name); !r)
		reportOffGraphViolation(r.error());
}

// 门位规则（B2-5 起按名字问；每条都必须关于**门与输入**，不许写成「刚才 enter 过没有」
// ——后者让覆盖对账自证。名字常量与 offGraphWorkDecls 同源，不写字面量）。
std::optional<bool> Renderer::offGraphGateActive(
	std::string_view name, const FrameDrawList& /*list*/) {
	if (name == kWorkMeshletCull)
		return meshletCull != nullptr;
	if (name == kWorkTlasRefit)
		return tlasRefit != nullptr;
	if (name == kWorkIzbMask)
		return izbShadow != nullptr;
	if (name == kWorkEvssmMoments)
		return evssmShadow != nullptr;
	if (name == kWorkFsrUpscale)
		return fsr != nullptr && fsrInputs().has_value();
	// 在册却没有规则 = 申报表加了项而门位没跟上。返回 nullopt 让调用方出声：
	// 原先的 `std::array<bool, N>` 形态下这种漏法是**编译不过**（长度不符），改成
	// 按名求值后必须留一条运行期的等价护栏，否则「新增图外工作静默不参与对账」复活。
	return std::nullopt;
}

void Renderer::offGraphEndFrame(const FrameDrawList& list) {
	offGraph.advanceTo(offGraph.frameEndPhase());
	// 门位在**帧末**求值：IZB / EVSSM 是首帧 drawFrame 内懒构造（izbPreFrame / evssmPreFrame
	// 在 pass 循环之前），帧首求值会把它们误判成「不该发生」。
	// 位序 = 在册表的**在场投影**（与 OffGraphSchedule::build 的输入同一个表达式，
	// 两处各写一份就会漂 ⟹ checkCoverage 的「同序同长」要求靠同源而不是靠自觉）。
	std::array<bool, kOffGraphWorkCount> gate{};
	size_t gateCount = 0;
	bool missingGateRule = false;
	for (const auto& decl : offGraphWorks.activeDecls()) {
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
	const bool izbOn = izbShadow != nullptr;
	const bool cullOn = cullDriver.gpuPassRuns();
	const std::array<bool, kSyncGateCount> syncActive{
		evssmShadow != nullptr,
		izbOn,
		// 门之间不独立（dump ⊂ izb、mask 段 ⊂ izb）：不带上 `izbOn`，运行中途关掉 IZB 会让
		// 这两道门按**配置/场景**算成开、而 barrier 一条没发 ⟹ 假阳性（§7.5 第 1 条）。
		izbOn && izbDumpDue(),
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
		// DDGI 的门 = 注册表里有 `ddgi_trace` 条目（**不另开一个 bool 成员**：那张表本身就是
		// 「DDGI 三条 pass 在不在场」的唯一真相源，Renderer 构造期还拿它核对过图事实）。
		// 本门位目前只服务一条 `expectedPerFrame = 0` 的边（启动期 relocation），所以它对帧末
		// 读数的影响是恒真的；它真正生效的那天是动态/temporal relocation 把那条边改成逐帧发射
		// （口径见 `RgSyncEdgeId::ddgiProbeRelocateToTrace` 的枚举注释）。
		computeRegistry.contains(std::string{kDdgiTracePassName}),
		// C1 动态 BLAS 的门 = 服务在场（启动期"动画门 ∧ RTGI 门 ∧ dynamic_tlas"三项合取后
		// 真的建出动态 BLAS 才非空）。与 tlasRefit 分开判，避免"refit 开着但无蒙皮实例"时
		// 帧末假阳性；CPU 半边失败时同帧 barrier 0 次 ⟹ 日志是根因、这条对账是症状。
		skinnedBlas != nullptr,
	};
	if (auto r = offGraphSync.checkEmission(std::span<const bool>{syncActive}); !r)
		reportOffGraphViolation(r.error());
}

}  // namespace RGL
