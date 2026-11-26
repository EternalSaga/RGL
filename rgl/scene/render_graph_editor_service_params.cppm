module;
#include <fmt/format.h>  // 拒绝文案（唯一口径，不另造消息表）

module render_graph_editor_service:params;

import render_graph_editor_service;
import rlstd;
import render_graph_features;
import render_graph_editor_validation;  // 新解析实现的同一份差集（常驻门也吃它）

// S5 最后一刀：参数面闸门 + hot 镜像赋值收集。
//
// ## 为什么这是一条缝（拆的判据 = 输入输出类型 + 失效形态，不是文件余量）
// 本分区吃 (catalog, state, resolution, edit)，吐一枚 RgRefusal 或一组
// RgNodeParamAssignment；不碰队列、ticket、committed、sink、HTTP。失效形态 = 「该拒的参数
// 放过去了 / 节点的 hot 参数没同步到镜像」，与 :impl 的「换错版本、丢 ticket、写者失败却改
// 了状态」不同轴，要用不同的夹具复现。触发点 = :impl 已 377 代码行，参数面三块逻辑再塞进去
// 会贴 500 红线；按职责拆，不压行数。

namespace RGL {

namespace {

/** 参数生效档的人话（只用于拒绝消息，不参与判定）。 */
std::string_view effectName(RgParamEffect effect) {
	switch (effect) {
	case RgParamEffect::hot: return "hot";
	case RgParamEffect::graph: return "graph";
	case RgParamEffect::device: return "device";
	case RgParamEffect::reload: return "reload";
	}
	return "?";
}

/** 造一条参数域拒绝（feature=节点，anchor=参数名）。 */
RgRefusal paramRefusal(std::string_view node, std::string_view param,
	std::string_view effect, std::string_view detail) {
	return RgRefusal{.code = RgRefusalCode::notRuntimeEditable,
		.feature = std::string{node}, .anchor = std::string{param},
		.message = fmt::format("参数 '{}.{}' 是 {} 档：{}", node, param, effect, detail)};
}

/** 参数在节点 schema 里的声明；未命中 = null（校验已挡，这里不再抄第二份）。 */
const RgParamDesc* declaredParam(const RgFeatureCatalog& catalog, std::string_view node,
	std::string_view param) {
	const auto* schema = catalog.nodeParamSchema(node);
	if (!schema)
		return nullptr;
	for (const auto& desc : schema->params)
		if (desc.name == param)
			return &desc;
	return nullptr;
}

/** 生效档是否属于「运行期不能改」的两档。 */
bool nonEditable(RgParamEffect effect) {
	return effect == RgParamEffect::device || effect == RgParamEffect::reload;
}

/**
 * state 里**显式存过**的参数（不取 schema 默认值）。
 * 🔴 state 目前是稀疏的：未显式设置的 hot 参数以运行时镜像/启动配置为准，不写镜像；
 * `seedIntentParams`（配置 → 状态唯一化）留给后续那一刀，这里不替它补默认值。
 */
const std::vector<RgParamValue>* paramsOfNode(const RgGraphState& state,
	const RgNodeParamSchema& schema) {
	if (schema.slot.empty()) {
		for (const auto& feature : state.orthogonal)
			if (feature.id == schema.node)
				return &feature.params;
		return nullptr;
	}
	for (const auto& slot : state.intent)
		if (slot.slot == schema.slot)
			return &slot.params;
	return nullptr;
}

/** 在节点的显式参数列表里按名字找；未存过 = null（不回落到 schema 默认值）。 */
const RgParamValue* storedParam(const RgGraphState& state, const RgNodeParamSchema& schema,
	std::string_view param) {
	const auto* params = paramsOfNode(state, schema);
	if (!params)
		return nullptr;
	for (const auto& value : *params)
		if (value.name == param)
			return &value;
	return nullptr;
}

/** 状态里的值（含 schema 默认值），没有这条参数时也算「有值」——比较的是生效值。 */
std::optional<RgParamValue> effectiveCommitted(const RgFeatureCatalog& catalog,
	const RgGraphState& state, std::string_view node, std::string_view param) {
	const auto* schema = catalog.nodeParamSchema(node);
	if (!schema)
		return std::nullopt;
	return nodeParamValue(state, *schema, param);
}

/** 语义槽的 effective choice（状态没写就取目录缺省），与 resolver 同口径。 */
std::string slotChoice(const RgFeatureCatalog& catalog, const RgGraphState& state,
	std::string_view slot) {
	for (const auto& entry : state.intent)
		if (entry.slot == slot)
			return entry.choice;
	for (const auto& desc : catalog.intentSlots)
		if (desc.id == slot)
			return desc.defaultChoice;
	return {};
}

/**
 * 节点此刻有没有对应的图内实体：正交特性看 enabled；语义槽看 choice 不是 off/none
 * （aa=off 时 temporal.* 没有消费者，不能写镜像；ao 两档都有 ao pass，恒 active）。
 */
bool nodeActive(const RgFeatureCatalog& catalog, const RgNodeParamSchema& schema,
	const RgGraphState& state, const RgResolutionReport& report) {
	if (schema.slot.empty()) {
		for (const auto& feature : state.orthogonal)
			if (feature.id == schema.node)
				return feature.enabled;
		return false;
	}
	const auto* resolved = report.find(schema.slot);
	if (!resolved || resolved->status != RgResolutionStatus::resolved)
		return false;
	const std::string choice = slotChoice(catalog, state, schema.slot);
	return choice != "off" && choice != "none";
}

}  // namespace

/** delta `setNodeParam`：apply 之后、resolve 之前的效果门。reload 已被 :params 首门拒掉。 */
[[nodiscard]] RgRefusal rgGateDeltaParamEffect(const RgFeatureCatalog& catalog,
	const RgGraphEdit& edit) {
	if (edit.kind != RgGraphEditKind::setNodeParam)
		return {};
	const auto* desc = declaredParam(catalog, edit.node, edit.param);
	if (!desc || !nonEditable(desc->effect))
		return {};
	return paramRefusal(edit.node, edit.param, effectName(desc->effect),
		"运行期不能改；请保存后重载或改走图提交");
}

/** 整份状态：只查**值变了**的参数，原样带过来的 reload/device 参数必须放行。 */
[[nodiscard]] RgRefusal rgGateStateParamEffects(const RgFeatureCatalog& catalog,
	const RgGraphState& desired, const RgGraphState& committed) {
	auto check = [&](std::string_view node, const auto& params) -> RgRefusal {
		for (const auto& value : params) {
			const auto* desc = declaredParam(catalog, node, value.name);
			if (!desc || !nonEditable(desc->effect))
				continue;
			const auto before = effectiveCommitted(catalog, committed, node, value.name);
			if (before && *before == value)
				continue;
			return paramRefusal(node, value.name, effectName(desc->effect),
				"整份状态里改了生效档为 reload/device 的值；运行期不能改");
		}
		return {};
	};
	for (const auto& slot : desired.intent)
		if (const RgRefusal bad = check(slot.slot, slot.params); bad.refused())
			return bad;
	for (const auto& feature : desired.orthogonal)
		if (const RgRefusal bad = check(feature.id, feature.params); bad.refused())
			return bad;
	return {};
}

/** 实现门：本次**新解析出来**的实现若不可运行期编辑，整笔拒绝；已激活的旧项不重查。 */
[[nodiscard]] RgRefusal rgGateImplementationEditable(const RgFeatureCatalog& catalog,
	const RgResolutionReport& trial, const RgResolutionReport& committed) {
	for (const auto& id : rgNewlyResolvedImplementationIds(trial, committed)) {
		const auto* impl = catalog.implementation(id);
		if (!impl)
			continue;
		const bool reloadCost = impl->switchCost == RgSwitchCost::reload;
		if (impl->runtimeEditable && !reloadCost)
			continue;
		return RgRefusal{.code = RgRefusalCode::notRuntimeEditable,
			.feature = id, .anchor = id,
			.message = fmt::format("实现 '{}' 的运行期可编辑性为 {}：{}", id,
				impl->runtimeEditable ? "可编辑" : "不可编辑",
				reloadCost ? "切换代价是 reload" : "runtimeEditable=false")};
	}
	return {};
}

/**
 * 成功 commit 后的 hot 赋值：active 节点里**显式存在**于 state 的全部 hot 参数。
 * 🔴 不补 schema 默认值：state 目前是稀疏的，未显式设置的参数以镜像/启动配置为准，
 * 否则一次无关提交会把 di_point 的 ao.strength=0.5 悄悄改回 0.0（提交成功但画面变了）。
 * 节点新激活时，state 里已有的旧参数照写；state 里没有的仍然不写。
 */
[[nodiscard]] std::vector<RgNodeParamAssignment> rgCollectHotAssignments(
	const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgResolutionReport& report) {
	std::vector<RgNodeParamAssignment> out;
	for (const auto& schema : catalog.nodeParams) {
		if (!nodeActive(catalog, schema, state, report))
			continue;
		for (const auto& desc : schema.params) {
			if (desc.effect != RgParamEffect::hot)
				continue;
			if (const auto* value = storedParam(state, schema, desc.name))
				out.push_back(RgNodeParamAssignment{.node = schema.node, .value = *value});
		}
	}
	return out;
}

}  // namespace RGL
