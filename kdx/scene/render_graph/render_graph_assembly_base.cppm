/**
 * render_graph_assembly:base —— 基础图 plan 的**单次求值**（`plan base` / `plan stylized`）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界 + 生命周期阶段，不是文件余量）
 * 本模块只回答「本次 `assembleGraph` 从**空图**求值一份 base plan，得到 base 图声明」：
 * 输入 = (选路 provider, 选路 key, backprop)，输出 = base `RgGraphDesc` 或结构化拒绝。
 * 它与 `render_graph_assembly:impl` 的装配主流程（reserved 注入 → 特性编译 → 变体 state →
 * compileRenderGraph）失效形态不同轴：本模块错 = 选路/参数注入/plan 求值错，`:impl` 错 =
 * 装配编排/拒绝面错。触发 = P1 把 base 图源从启动拷贝改成每次重求值后 `:impl` 代码行逼近
 * 500 红线，按职责拆出不压行数。
 *
 * 🔴 本模块不缓存求值结果（每次调用都新建空图、调 plan 函数、`applyFeaturePlan`）；
 * provider 只缓存已装载宿主。shadow 参数（级联数 / map size / 列数 / 块边长 / 格式 / 名字）
 * 从 C++ 单一来源注入 `RgPlanInput::params`，Lua 不抄图集公式。
 */

module render_graph_assembly:base;

import render_graph_assembly;  // 主接口导出声明（本分区提供定义）
import kdxstd;
import render_graph;            // RgGraphDesc / kShadowMapSize / kShadowMapFormat / kShadowMapName
import render_graph_features;   // RgBasePlanProvider / RgPlanInput / RgParamValue / RgRefusal
import render_graph_feature_compiler;  // applyFeaturePlan
import scene_data;              // kActiveShadowCascades
import scene_context;           // shadowPassName

namespace Knodax {

/**
 * 求值本次选路的 base 图声明（空图 → plan → applyFeaturePlan）。
 *
 * 参数来源（单一真相源）：`kActiveShadowCascades`（scene_data）、`kShadowMapSize` /
 * `kShadowMapFormat` / `kShadowMapName` / `shadowAtlasColumns` / `shadowTileSize`
 * （render_graph）、`shadowPassName`（scene_context）。provider 返回空 / plan 拒绝 /
 * apply 拒绝 = 原样结构化拒绝（不回落 C++ 图）。
 *
 * @param provider base plan 来源（必须非空）
 * @param selection 选路 key（`builtin_deferred` / `stylized/<name>`）
 * @param backprop 图级反向开关（`RgGraphState::backprop`）
 * @return base 图声明或结构化拒绝
 */
std::expected<RgGraphDesc, RgRefusal> evaluateBasePlanGraph(
	const RgBasePlanProvider* provider, std::string_view selection, bool backprop,
	RgFeatureCatalog* catalog) {
	if (provider == nullptr)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::invalidEdit,
			.feature = "base_plan", .anchor = "basePlanProvider",
			.message = "RgGraphAssemblyContext::basePlanProvider 为空：base 图必须由 Lua plan "
				"选路产出（不回落 C++ 基图）"});
	const RgFeaturePlanFn planFn = provider->resolve(selection);
	if (!planFn)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::invalidEdit,
			.feature = "base_plan", .anchor = std::string{selection},
			.message = "render graph base plan provider 对选路 '" + std::string{selection}
				+ "' 没有返回 plan 函数（不回落 C++ 基图）"});
	const uint32_t cascades = kActiveShadowCascades;
	const uint32_t columns = shadowAtlasColumns(cascades);
	const uint32_t tileSize = shadowTileSize(columns);
	std::vector<RgParamValue> params;
	params.push_back(
		RgParamValue{.name = "shadow.cascades", .number = static_cast<double>(cascades)});
	params.push_back(
		RgParamValue{.name = "shadow.mapSize", .number = static_cast<double>(kShadowMapSize)});
	params.push_back(
		RgParamValue{.name = "shadow.columns", .number = static_cast<double>(columns)});
	params.push_back(
		RgParamValue{.name = "shadow.tileSize", .number = static_cast<double>(tileSize)});
	params.push_back(RgParamValue{.name = "shadow.format", .text = std::string{kShadowMapFormat}});
	params.push_back(
		RgParamValue{.name = "shadow.attachment", .text = std::string{kShadowMapName}});
	params.push_back(
		RgParamValue{.name = "shadow.pass", .text = std::string{shadowPassName()}});
	const RgPlanInput input{.params = params, .activeFeatures = {}, .backprop = backprop};
	RgGraphDesc base;
	const RgFeaturePlan plan = planFn(base, input);
	if (plan.refusal.refused())
		return std::unexpected(plan.refusal);
	const RgRefusal applied = applyFeaturePlan(base, plan);
	if (applied.refused())
		return std::unexpected(applied);
	if (catalog != nullptr) {
		// 目录 base 名字从**本次实际求值的 base desc** 派生（含 base plan 声明的 shadow 拓扑；
		// reserved 注入前取，reserved 归运行期预规划注释）。不读 C++ oracle 名单。
		fillCatalogBaseNames(*catalog, base);
		catalog->basePreset = selection;
	}
	return base;
}

}  // namespace Knodax
