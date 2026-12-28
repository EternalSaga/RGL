module;
#include <fmt/format.h>
module render_graph_features:params;

import render_graph_features;  // RgGraphState / RgFeatureCatalog / RgParamDesc / RgGraphEdit
import kdxstd;

// S1b：节点参数的**唯一判据面**（schema 查找 / 默认值 / setNodeParam 校验与落值）。
//
// ## 为什么这是一条缝（拆的判据 = 生命周期阶段 + 失效形态，不是文件余量）
// `:impl` 管解析与归属（失效 = 槽选错/报告与图不符）；本分区管「编辑一次状态里的参数值」
// （失效 = 类型/范围/生效档写错，或者写到了错误的宿主）。`RgGraphState` 不变、目录不变，
// 只改 params 向量——所以独立成实现分区。触发点 = `:impl` 实测 459/500 代码行，节点编辑
// 逻辑再塞进去就贴上限；按职责拆，不压行数。

namespace Knodax {

namespace {

/** 造一条参数域的拒绝（feature=节点，anchor=参数/范围）。 */
RgRefusal paramRefusal(RgRefusalCode code, std::string_view node, std::string_view anchor,
	std::string_view message) {
	return RgRefusal{.code = code, .feature = std::string{node},
		.anchor = std::string{anchor}, .message = std::string{message}};
}

/** 参数名在 schema 内查找（未命中 = null）。 */
const RgParamDesc* findParam(const RgNodeParamSchema& schema, std::string_view name) {
	const auto it = std::ranges::find_if(schema.params,
		[&](const RgParamDesc& param) { return param.name == name; });
	return it == schema.params.end() ? nullptr : &*it;
}

/**
 * 类型 / 范围 / 生效档校验：失败不改 state。
 * 数值档必须是纯 number（boolean=false 且 text 空）；integer 还要求整数值。
 */
RgRefusal validateBoolean(const RgParamDesc& param, const RgParamValue& value) {
	if (value.number == 0.0 && value.text.empty())
		return {};
	return paramRefusal(RgRefusalCode::invalidEdit, param.name, "type",
		"boolean 参数只能用 boolean 字段写（number 必须为 0 且 text 必须为空）");
}

/** enumeration 档：只准 text，且必须在 choices 里（第一版没有枚举参数）。 */
RgRefusal validateEnumeration(const RgParamDesc& param, const RgParamValue& value) {
	if (value.boolean || value.number != 0.0 || value.text.empty())
		return paramRefusal(RgRefusalCode::invalidEdit, param.name, "type",
			"enumeration 参数只能用 text 字段写（boolean=false 且 number=0）");
	if (std::ranges::find(param.choices, value.text) == param.choices.end())
		return paramRefusal(RgRefusalCode::invalidEdit, param.name, value.text,
			"枚举值不在 schema.choices 里（第一版没有枚举参数）");
	return {};
}

/** integer/floating 档：只准 number，bounded 时查 [min,max]。 */
RgRefusal validateNumeric(const RgParamDesc& param, const RgParamValue& value) {
	if (value.boolean || !value.text.empty())
		return paramRefusal(RgRefusalCode::invalidEdit, param.name, "type",
			"数值参数只能用 number 字段写（boolean=false 且 text 为空）");
	if (param.type == RgParamType::integer && value.number != std::floor(value.number))
		return paramRefusal(RgRefusalCode::invalidEdit, param.name, "type",
			"integer 参数收到非整数值");
	if (param.bounded && (value.number < param.minValue || value.number > param.maxValue))
		return paramRefusal(RgRefusalCode::invalidEdit, param.name, "range",
			fmt::format("参数 '{}' 越界：允许 [{}, {}]，收到 {}", param.name,
				param.minValue, param.maxValue, value.number));
	return {};
}

/** 按参数类型分派到上面三档（穷尽 switch，无 default）。 */
RgRefusal validateValue(const RgParamDesc& param, const RgParamValue& value) {
	switch (param.type) {
		case RgParamType::boolean: return validateBoolean(param, value);
		case RgParamType::enumeration: return validateEnumeration(param, value);
		case RgParamType::integer: return validateNumeric(param, value);
		case RgParamType::floating: return validateNumeric(param, value);
	}
	return {};
}

/** 默认值（无存值时）：boolean 用 defaultBoolean，enumeration 用 defaultText，数值用 defaultValue。 */
RgParamValue defaultValueOf(const RgParamDesc& param) {
	RgParamValue out{.name = param.name};
	switch (param.type) {
		case RgParamType::boolean: out.boolean = param.defaultBoolean; break;
		case RgParamType::integer: out.number = param.defaultValue; break;
		case RgParamType::floating: out.number = param.defaultValue; break;
		case RgParamType::enumeration: out.text = param.defaultText; break;
	}
	return out;
}

/** 参数宿主：有 slot 写语义槽，否则写正交实现的 params；不存在则按目录建一条（enabled=false）。 */
std::vector<RgParamValue>* ensureParams(RgGraphState& state, const RgFeatureCatalog& catalog,
	const RgNodeParamSchema& schema) {
	if (!schema.slot.empty()) {
		for (auto& slot : state.intent)
			if (slot.slot == schema.slot)
				return &slot.params;
		const auto* declared = catalog.intentSlot(schema.slot);
		if (!declared)
			return nullptr;
		state.intent.push_back(RgIntentSlotState{.slot = schema.slot,
			.choice = declared->defaultChoice});
		return &state.intent.back().params;
	}
	const auto* impl = catalog.implementation(schema.node);
	if (!impl || !impl->implementationSlot.empty())
		return nullptr;
	for (auto& feature : state.orthogonal)
		if (feature.id == schema.node)
			return &feature.params;
	state.orthogonal.push_back(RgFeatureState{.id = schema.node, .enabled = false});
	return &state.orthogonal.back().params;
}

}  // namespace

/** state 里显式存过的节点参数（声明/契约见主接口；不取 schema 默认值）。 */
const std::vector<RgParamValue>* rgStoredParams(const RgGraphState& state,
	const RgNodeParamSchema& schema) {
	if (!schema.slot.empty()) {
		for (const auto& slot : state.intent)
			if (slot.slot == schema.slot)
				return &slot.params;
		return nullptr;
	}
	for (const auto& feature : state.orthogonal)
		if (feature.id == schema.node)
			return &feature.params;
	return nullptr;
}

/** 节点参数 schema 查找（声明/契约见主接口）。 */
const RgNodeParamSchema* RgFeatureCatalog::nodeParamSchema(std::string_view node) const {
	const auto it = std::ranges::find_if(nodeParams,
		[&](const RgNodeParamSchema& schema) { return schema.node == node; });
	return it == nodeParams.end() ? nullptr : &*it;
}

/** 节点参数当前值（声明/契约见主接口）：先查存值，否则返回 schema 默认值。 */
std::optional<RgParamValue> nodeParamValue(const RgGraphState& state,
	const RgNodeParamSchema& schema, std::string_view param) {
	const auto* declared = findParam(schema, param);
	if (!declared)
		return std::nullopt;
	if (const auto* params = rgStoredParams(state, schema)) {
		const auto it = std::ranges::find_if(*params,
			[&](const RgParamValue& value) { return value.name == param; });
		if (it != params->end())
			return *it;
	}
	return defaultValueOf(*declared);
}

/** 节点参数值的唯一校验面（声明/契约见主接口）。 */
RgRefusal validateNodeParam(const RgFeatureCatalog& catalog, std::string_view node,
	std::string_view param, const RgParamValue& value, bool ignoreEffect) {
	const auto* schema = catalog.nodeParamSchema(node);
	if (!schema)
		return paramRefusal(RgRefusalCode::unknownParam, node, param,
			"节点没有参数 schema（先把它登记进 catalog.nodeParams，或改对节点名）");
	const auto* declared = findParam(*schema, param);
	if (!declared)
		return paramRefusal(RgRefusalCode::unknownParam, node, param,
			"参数不在该节点的 schema 里（查 catalog.nodeParams）");
	if (!ignoreEffect
		&& (schema->effect == RgParamEffect::reload || declared->effect == RgParamEffect::reload))
		return paramRefusal(RgRefusalCode::notRuntimeEditable, node, param,
			"该参数是 reload 档：保存后重载，不在运行期改写");
	return validateValue(*declared, value);
}

/** setNodeParam 全量校验 + 落值（声明/契约见主接口；失败不改 state）。 */
RgRefusal setNodeParamEdit(RgGraphState& state, const RgFeatureCatalog& catalog,
	const RgGraphEdit& edit) {
	// 判据只有这一份；下面只负责「全过了才落值」，不再复制一份 schema/类型检查。
	if (const RgRefusal bad = validateNodeParam(catalog, edit.node, edit.param, edit.value);
		bad.refused())
		return bad;
	const auto* schema = catalog.nodeParamSchema(edit.node);
	if (!schema)  // 不可达：validateNodeParam 命中才返回 none；不写第二份判据
		return paramRefusal(RgRefusalCode::unknownParam, edit.node, edit.param,
			"节点没有参数 schema（先把它登记进 catalog.nodeParams）");
	// 🔴 全部判据过了才创建宿主并写值——失败不改 state（含"顺手建一条默认槽"也不能发生）。
	auto* params = ensureParams(state, catalog, *schema);
	if (!params)
		return paramRefusal(RgRefusalCode::invalidEdit, edit.node, edit.param,
			"参数的宿主既不是已知语义槽，也不是可写的正交实现");
	RgParamValue stored = edit.value;
	stored.name = edit.param;
	const auto it = std::ranges::find_if(*params,
		[&](const RgParamValue& value) { return value.name == edit.param; });
	if (it != params->end())
		*it = std::move(stored);
	else
		params->push_back(std::move(stored));
	return {};
}

}  // namespace Knodax
