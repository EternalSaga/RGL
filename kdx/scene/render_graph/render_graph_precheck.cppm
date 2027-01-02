module;
export module render_graph_compiler:precheck;
import kdxfmt;

import render_graph_compiler;  // 本模块主接口（编译入口声明；同模块分区须显式 import）
import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import vkerror;
import :compute;  // precheckComputePass（compute 档预检，已先一步拆出）

// pass 声明的**合法性预检**（S2c 外部消费者边界布局开工前置；2026-11-25）。
//
// ## 为什么这是一条缝（判据 = 职责边界，不是文件余量）
//
// 本分区只回答「这一条 pass **申报**合不合法」：输入只有 `RgPassDesc` + 与 pass 无关的
// usage 角色谓词，输出只有一个 Error。它**不碰游标、不产 barrier、不产 beginRendering
// 条目、不写编译图**——那四件事都是 `:impl` 的「布局链推导主循环」，失效形态也不同轴：
//   ① 本分区漏判 = 坏图被放行到执行器深处（VVL 或静默错）；
//   ② 主循环错 = 全图 barrier / 布局链错（每条边都错）。
// 与此前 `:compute` 的拆法同型（那里是「compute 这一档的申报合法性」），只不过这里收的是
// drawMesh / drawLight / blit 三档的公共预检。
//
// ## 触发点
//
// 本刀要往 `:impl` 加 S2c 的「外部消费者锚点解析 + 布局注入」（约 +85 代码行），
// 而 `:impl` 实测 **478/500** 代码行贴线（读数是本次 `tools/checks/main.py --only style`
// 现算，不是缓存）。按职责拆，不压行数、不找空位。
//
// ## 纯搬移说明
//
// 下面四个函数的函数体与注释逐字搬自 `:impl`（`rgError` 同名同形，落在自己的匿名命名空间，
// 与 `:impl` 的那一份互不可见）；唯一文本差异是 `precheckPass` 定义前多一个 `export`，
// 让兄弟分区能调到它。非注释行多重集差 = 那一个 `export` 前缀。

namespace Knodax {

namespace {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message（与 :impl 的 rgError 同口径）。 */
Error rgError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

/**
 * pass 输入侧的 usage 白名单（drawMesh 与 drawLight 两档**同一条**规则：只准采样读或
 * storage 读）。批次 B2-3 给两边各加了一个 `|| storageRead`，加完两处的认知复杂度都过线；
 * 抽成共享函数既降复杂度，也堵住"以后只改一边"的漂移面（两个 pass 形态的输入规则本来
 * 就是同一句话，写两遍才是问题）。
 * @param pass  所属 pass（错误信息用）
 * @param kindLabel 错误信息里的 pass 形态名（"draw" / "light"，逐字沿用原两条文案）
 * @return 失败带 Error（首个非法输入）
 */
std::expected<void, Error> precheckReadUsages(
	const RgPassDesc& pass, std::string_view kindLabel) {
	for (const auto& a : pass.inputs)
		if (a.usage != RgUsage::sampleRead && a.usage != RgUsage::storageRead)
			return std::unexpected(rgError(fmt::format(
				"render_graph: {} pass '{}' input '{}' must be sampleRead or storageRead",
				kindLabel, pass.name, a.attachment)));
	return {};
}

/** drawMesh pass 预检：state/drawSource 必填、至少一个写附件（color 或 depth）、depthWrite ≤1、读只 sampleRead、写只渲染类。 */
std::expected<void, Error> precheckDrawPass(const RgPassDesc& pass) {
	if (pass.state.empty() || pass.drawSource.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' requires non-empty state and drawSource", pass.name)));
	const bool hasColor = std::ranges::any_of(
		pass.outputs, [](const auto& a) { return a.usage == RgUsage::colorWrite; });
	uint32_t depthWrites = 0;
	for (const auto& a : pass.outputs)
		if (a.usage == RgUsage::depthWrite) ++depthWrites;
	// 原规则是"必须有 colorWrite"，把 **depth-only pass 整个挡在门外**（阴影深度 pass
	// 只写深度、不写色，批 11.2 硬阻塞 B1，见 git:docs/archive/phase11_plan.md §10.1）。放宽为
	// "至少一个写附件"，并保留对偶校验：一个写都没有 = 空 pass，没有可渲染对象，
	// 让它在这里报错而不是到 GPU 上静默跑一趟 begin/endRendering。
	if (!hasColor && depthWrites == 0)
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' has no write output (need colorWrite or depthWrite)",
			pass.name)));
	if (depthWrites > 1)
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' has {} depthWrite outputs (max 1)", pass.name,
			depthWrites)));
	if (auto r = precheckReadUsages(pass, "draw"); !r)
		return std::unexpected(std::move(r).error());
	for (const auto& a : pass.outputs)
		if (!isWriteUsage(a.usage))
			return std::unexpected(rgError(fmt::format(
				"render_graph: draw pass '{}' output '{}' must be a write usage", pass.name,
				a.attachment)));
	if (std::ranges::any_of(pass.outputs,
		    [](const auto& a) { return a.usage == RgUsage::transferWrite; }))
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' cannot declare transferWrite outputs (blit pass only)",
			pass.name)));
	return {};
}

/** drawLight pass 预检（Phase 8 ①泛化：state ∈ kFullscreenPassStates）：恰一 colorWrite、无 depth、读只 sampleRead。 */
std::expected<void, Error> precheckFullscreenPass(const RgPassDesc& pass) {
	if (pass.state.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: light pass '{}' requires non-empty state", pass.name)));
	uint32_t colorWrites = 0, depthWrites = 0;
	for (const auto& a : pass.outputs) {
		if (a.usage == RgUsage::colorWrite)
			++colorWrites;
		else if (a.usage == RgUsage::depthWrite)
			++depthWrites;
		else if (a.usage == RgUsage::storageWrite)
			;  // buffer 附件的写（批次 B2-3）：不占 color/depth 名额，"恰一 colorWrite"那条判据
			   // 因此仍然只数真正的颜色附件——storageWrite 混进来不会把它挤掉
		else
			return std::unexpected(rgError(fmt::format(
				"render_graph: light pass '{}' output '{}' must be colorWrite", pass.name,
				a.attachment)));
	}
	if (colorWrites != 1)
		return std::unexpected(rgError(fmt::format(
			"render_graph: light pass '{}' must have exactly one colorWrite output (got {})",
			pass.name, colorWrites)));
	if (depthWrites != 0)
		return std::unexpected(rgError(fmt::format(
			"render_graph: light pass '{}' must have no depth output", pass.name)));
	return precheckReadUsages(pass, "light");
}

/**
 * graphics pass 预检（下一批收口第 2 刀：图内自定义图形节点）。
 *
 * 与 drawMesh/drawLight 的分工：后两者的绘制内容由图字段决定（drawSource / 全屏条目），
 * 所以图要替它们校验段名、色/深度附件与 state 条目；本档的录制体整个在节点体里
 * （beginRendering / 动态状态 / draw / endRendering），图只拥有位置与依赖边，因此：
 *  - `state` 必填（= GraphicsRegistry 条目名，同时是 StateKit 状态名）；
 *  - `drawSource` 必须为空（画什么归节点体，不由图字段表达）；
 *  - 输入只准 sampleRead / storageRead / storageImageRead（buffer 或模块自有图像）；
 *  - 输出只准 storageWrite / storageImageWrite / storageImageReadWrite / colorWrite /
 *    depthWrite。`storageImageReadWrite`（阶段 3 小步 B parity）是单次引用同时读+写的节点体
 *    声明，**只放 outputs**（输入侧不放开它：读+写已在同一引用里表达完，再进 inputs 会有
 *    第二个引用）。
 *    节点体自持渲染目标仍是主形态（IZB mask 零附件、EVSSM face 自持深度图集）；
 *    声明 `colorWrite`/`depthWrite` 时改由图负责该目标：布局链与 barrier 由编译器
 *    照常产出，执行器把解析好的 view/layout/load-store/clear 作为 `GraphicsPassTargets`
 *    交给节点体（见 graphics_registry.cppm）。`storageImage*` 的 pass-kind 规则
 *    （仅 compute / graphics）由 validateUsageKindMatch 判，不在本函数重复。
 * @param pass 待预检的 pass 声明
 * @return 失败带定位 Error（消息点名 pass 与违例字段）
 */
std::expected<void, Error> precheckGraphicsPass(const RgPassDesc& pass) {
	if (pass.state.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: graphics pass '{}' requires non-empty state (the GraphicsEntry name "
			"registered in the C++ graphics registry)", pass.name)));
	if (!pass.drawSource.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: graphics pass '{}' must not declare draws (the node body owns what it "
			"renders; draws is for drawMesh passes)", pass.name)));
	for (const auto& a : pass.inputs)
		if (a.usage != RgUsage::sampleRead && a.usage != RgUsage::storageRead
		    && a.usage != RgUsage::storageImageRead)
			return std::unexpected(rgError(fmt::format(
				"render_graph: graphics pass '{}' input '{}' must be sampleRead, storageRead or "
				"storageImageRead", pass.name, a.attachment)));
	for (const auto& a : pass.outputs)
		if (a.usage != RgUsage::storageWrite && a.usage != RgUsage::storageImageWrite
		    && a.usage != RgUsage::storageImageReadWrite && a.usage != RgUsage::colorWrite
		    && a.usage != RgUsage::depthWrite)
			return std::unexpected(rgError(fmt::format(
				"render_graph: graphics pass '{}' output '{}' must be storageWrite, "
				"storageImageWrite, storageImageReadWrite, colorWrite or depthWrite (the node "
				"body may own its render targets; declaring colorWrite/depthWrite makes the "
				"graph own that target's layout chain and hand the resolved target to the body)",
				pass.name, a.attachment)));
	return {};
}

}  // namespace

/**
 * ② 逐 pass 预检分派。🔴 **穷尽 switch、不写 default**（AGENTS 红线四「让错的东西编不过」）：
 * 加一个 RgPassKind 而这里没回答「它怎么预检」= 编译不过。此前 blit 是隐式兜底档（if 链的
 * else），compute pass 档一加进去，兜底就会把 compute 当 blit 拒——正是"新档静默走错链"
 * 的形态，随本次改造一并拆掉。
 */
export std::expected<void, Error> precheckPass(const RgPassDesc& pass, uint32_t passIdx) {
	if (pass.name.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: pass #{} has empty name", passIdx)));
	switch (pass.kind) {
		case RgPassKind::drawMesh: return precheckDrawPass(pass);
		case RgPassKind::drawLight: return precheckFullscreenPass(pass);
		// compute 预检本体住兄弟分区 :compute（拆分区理由与三条规则逐条见该文件头）
		case RgPassKind::compute: return precheckComputePass(pass);
		case RgPassKind::graphics: return precheckGraphicsPass(pass);
		case RgPassKind::blit:
			if (pass.outputs.size() != 1 || pass.inputs.size() != 1
			    || pass.outputs[0].usage != RgUsage::transferWrite
			    || pass.inputs[0].usage != RgUsage::transferRead)
				return std::unexpected(rgError(fmt::format(
					"render_graph: blit pass '{}' must have exactly one transferWrite output and "
					"one transferRead input", pass.name)));
			return {};
	}
	return {};  // 不可达（穷尽），消 -Wreturn-type
}

}  // namespace Knodax
