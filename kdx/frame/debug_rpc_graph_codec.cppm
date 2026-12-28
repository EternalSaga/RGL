module;
#include <nlohmann/json.hpp>  // 协议 JSON（第三方头，不受 GMF STL 白名单约束）
export module debug_rpc_graph_codec;

import kdxstd;
import render_graph_features;  // RgGraphState / RgParamValue / RgResolutionOverride
import debug_rpc_payload;      // RpcOutcome / rpcFail（400 的统一错误体）
import rpc_schema_generated;   // 顶层字段名常量由调用方从生成表传入

// S5b-4 REST 写请求的**输入方向 codec**（JSON → 服务值类型）。
//
// ## 缝 = 数据流方向 + 失效形态
// 输入只有「已解析的 JSON + 调用方从生成表取来的三个顶层字段名 + committed 的两份值」，
// 输出只有 RgRestRequest 或一个 400；不认 HTTP、不认 service、不认 ticket。它失败的形态是
// 「该拒的嵌套形状被放过去 / 合法的形状被误拒」，与 debug_rpc_graph 的「只读面 → JSON」
// 投影、debug_rpc_graph_rest 的「结果 → 状态码」映射都不同轴，故按此拆开。
//
// schema 只登记顶层三个字段名（manualShape）；逐层未知键、类型、必填之所以留在这里，是因为
// 约束语言只表达扁平字段——为一条端点把它扩成 OpenAPI 是计划明确禁止的（§7.9 成本 2）。

namespace Knodax {

/** 一条写请求的路由语义（决定哪些字段必填、state 是否来自请求体）。 */
export enum class RgRestKind : uint8_t { statePut, preview, overridesPut, overridesDelete };

/** 顶层字段名（调用方吃 `rpc_field::<端点>::*` 常量，schema 改名 = 调用方编译不过）。 */
export struct RgRestFieldNames {
	std::string_view state;
	std::string_view overrides;
	std::string_view baseRevision;
};

/**
 * 解码后的写请求。
 * `state` 恒有值：statePut/preview 来自请求体，overrides 两路直接沿用 committed state，
 * 于是 service 侧四条路由都能走同一个 `submitState`（JSON/HTTP 语义不进 kdxscene）。
 */
export struct RgRestRequest {
	RgGraphState state;
	std::vector<RgResolutionOverride> overrides;
	/** preview 恒 nullopt（即便 body 带了也忽略），其余三路必填。 */
	std::optional<uint32_t> baseRevision;
};

namespace {

/** 键白名单：未知键一律 400（嵌套每一层都过这一把尺）。 */
bool keysAllowed(const nlohmann::json& node,
	const std::vector<std::string_view>& allowed) {
	if (!node.is_object())
		return false;
	for (auto it = node.begin(); it != node.end(); ++it) {
		bool found = false;
		for (const auto name : allowed)
			if (it.key() == name) {
				found = true;
				break;
			}
		if (!found)
			return false;
	}
	return true;
}

/** 必填非空字符串（类型不符 / 空串都失败）。 */
bool readString(const nlohmann::json& node, std::string_view key, std::string& out) {
	const auto it = node.find(key);
	if (it == node.end() || !it->is_string() || it->get_ref<const std::string&>().empty())
		return false;
	out = it->get<std::string>();
	return true;
}

/** 参数对象：至少 name；number/boolean/text 可省（与 RgParamValue 同形）。 */
std::expected<RgParamValue, std::string> decodeParam(const nlohmann::json& node) {
	if (!keysAllowed(node, {"name", "number", "boolean", "text"}))
		return std::unexpected("param: 未知键或不是对象");
	RgParamValue out;
	if (!readString(node, "name", out.name))
		return std::unexpected("param.name 必须是非空字符串");
	if (node.contains("number")) {
		if (!node["number"].is_number())
			return std::unexpected("param.number 必须是数值");
		out.number = node["number"].get<double>();
	}
	if (node.contains("boolean")) {
		if (!node["boolean"].is_boolean())
			return std::unexpected("param.boolean 必须是布尔");
		out.boolean = node["boolean"].get<bool>();
	}
	if (node.contains("text")) {
		if (!node["text"].is_string())
			return std::unexpected("param.text 必须是字符串");
		out.text = node["text"].get<std::string>();
	}
	return out;
}

/** params 数组（缺省 = 空）。 */
std::expected<std::vector<RgParamValue>, std::string> decodeParams(const nlohmann::json& node,
	std::string_view key) {
	std::vector<RgParamValue> out;
	const auto it = node.find(key);
	if (it == node.end())
		return out;
	if (!it->is_array())
		return std::unexpected(std::string{key} + " 必须是数组");
	for (const auto& item : *it) {
		auto param = decodeParam(item);
		if (!param)
			return std::unexpected(std::move(param.error()));
		out.push_back(std::move(*param));
	}
	return out;
}

/** state.intent[]：slot + choice 必填，params 可选。 */
std::expected<std::vector<RgIntentSlotState>, std::string> decodeIntent(
	const nlohmann::json& node) {
	const auto it = node.find("intent");
	if (it == node.end())
		return std::vector<RgIntentSlotState>{};
	if (!it->is_array())
		return std::unexpected("state.intent 必须是数组");
	std::vector<RgIntentSlotState> out;
	for (const auto& item : *it) {
		if (!keysAllowed(item, {"slot", "choice", "params"}))
			return std::unexpected("state.intent[]: 未知键或不是对象");
		RgIntentSlotState slot;
		if (!readString(item, "slot", slot.slot) || !readString(item, "choice", slot.choice))
			return std::unexpected("state.intent[] 需要非空 slot 与 choice");
		auto params = decodeParams(item, "params");
		if (!params)
			return std::unexpected(std::move(params.error()));
		slot.params = std::move(*params);
		out.push_back(std::move(slot));
	}
	return out;
}

/** state.orthogonal[]：id + 布尔 enabled 必填，params 可选。 */
std::expected<std::vector<RgFeatureState>, std::string> decodeOrthogonal(
	const nlohmann::json& node) {
	const auto it = node.find("orthogonal");
	if (it == node.end())
		return std::vector<RgFeatureState>{};
	if (!it->is_array())
		return std::unexpected("state.orthogonal 必须是数组");
	std::vector<RgFeatureState> out;
	for (const auto& item : *it) {
		if (!keysAllowed(item, {"id", "enabled", "params"}))
			return std::unexpected("state.orthogonal[]: 未知键或不是对象");
		RgFeatureState feature;
		if (!readString(item, "id", feature.id) || !item.contains("enabled")
			|| !item["enabled"].is_boolean())
			return std::unexpected("state.orthogonal[] 需要非空 id 与布尔 enabled");
		feature.enabled = item["enabled"].get<bool>();
		auto params = decodeParams(item, "params");
		if (!params)
			return std::unexpected(std::move(params.error()));
		feature.params = std::move(*params);
		out.push_back(std::move(feature));
	}
	return out;
}

/** 整份 state（嵌套校验的里层；未知槽/未知档留给 service，见文件头）。 */
std::expected<RgGraphState, std::string> decodeState(const nlohmann::json& node) {
	if (!keysAllowed(node, {"preset", "intent", "orthogonal"}))
		return std::unexpected("state: 未知键或不是对象");
	RgGraphState out;
	if (node.contains("preset")) {
		if (!node["preset"].is_string())
			return std::unexpected("state.preset 必须是字符串");
		out.preset = node["preset"].get<std::string>();
	}
	auto intent = decodeIntent(node);
	if (!intent)
		return std::unexpected(std::move(intent.error()));
	auto orthogonal = decodeOrthogonal(node);
	if (!orthogonal)
		return std::unexpected(std::move(orthogonal.error()));
	out.intent = std::move(*intent);
	out.orthogonal = std::move(*orthogonal);
	return out;
}

/** overrides[]：每项恰两枚非空字符串，未知键 400。 */
std::expected<std::vector<RgResolutionOverride>, std::string> decodeOverrides(
	const nlohmann::json& node) {
	if (!node.is_array())
		return std::unexpected("overrides 必须是数组");
	std::vector<RgResolutionOverride> out;
	for (const auto& item : node) {
		if (!keysAllowed(item, {"implementationSlot", "implementation"}))
			return std::unexpected("overrides[]: 未知键或不是对象");
		RgResolutionOverride override;
		if (!readString(item, "implementationSlot", override.implementationSlot)
			|| !readString(item, "implementation", override.implementation))
			return std::unexpected("overrides[] 需要非空 implementationSlot 与 implementation");
		out.push_back(std::move(override));
	}
	return out;
}

/** baseRevision：非负整数且落在 uint32_t 内。 */
std::expected<uint32_t, std::string> decodeRevision(const nlohmann::json& node) {
	if (!node.is_number_unsigned() || node.get<uint64_t>() > UINT32_MAX)
		return std::unexpected("baseRevision 必须是 uint32 非负整数");
	return static_cast<uint32_t>(node.get<uint64_t>());
}

/** 顶层字段白名单（按路由语义；manualShape 端点在 schema 里只登记字段名）。 */
std::vector<std::string_view> allowedTopLevel(RgRestKind kind,
	const RgRestFieldNames& fields) {
	switch (kind) {
	case RgRestKind::statePut:
	case RgRestKind::preview:
		return {fields.state, fields.overrides, fields.baseRevision};
	case RgRestKind::overridesPut:
		return {fields.overrides, fields.baseRevision};
	case RgRestKind::overridesDelete:
		return {fields.baseRevision};
	}
	return {};
}

/** 顶层未知键的第一条（空 = 通过）。 */
std::optional<std::string> unknownTopKey(const nlohmann::json& body,
	const std::vector<std::string_view>& allowed) {
	for (auto it = body.begin(); it != body.end(); ++it) {
		bool found = false;
		for (const auto name : allowed)
			if (it.key() == name) {
				found = true;
				break;
			}
		if (!found)
			return it.key();
	}
	return std::nullopt;
}

/** state 段：PUT state / preview 必填并解码；overrides 路由沿用 committed state。 */
std::expected<void, std::string> applyState(const nlohmann::json& body, RgRestKind kind,
	std::string_view stateField, const RgGraphState& committedState, RgRestRequest& out) {
	if (kind != RgRestKind::statePut && kind != RgRestKind::preview) {
		out.state = committedState;
		return {};
	}
	const auto it = body.find(stateField);
	if (it == body.end())
		return std::unexpected("请求缺少必填字段 state");
	auto state = decodeState(*it);
	if (!state)
		return std::unexpected(std::move(state.error()));
	out.state = std::move(*state);
	return {};
}

/**
 * overrides 段：PUT state / preview 省略 = 保持 committed；PUT overrides 必填；
 * DELETE overrides 恒清空（顶层白名单根本不收这个键）。
 */
std::expected<void, std::string> applyOverrides(const nlohmann::json& body, RgRestKind kind,
	std::string_view overridesField,
	const std::vector<RgResolutionOverride>& committedOverrides, RgRestRequest& out) {
	const auto it = body.find(overridesField);
	const bool required = kind == RgRestKind::overridesPut;
	if (it == body.end()) {
		if (required)
			return std::unexpected("请求缺少必填字段 overrides");
		if (kind == RgRestKind::statePut || kind == RgRestKind::preview)
			out.overrides = committedOverrides;
		return {};
	}
	auto overrides = decodeOverrides(*it);
	if (!overrides)
		return std::unexpected(std::move(overrides.error()));
	out.overrides = std::move(*overrides);
	return {};
}

/** baseRevision 段：preview 可省（省 = 不查；带了也只验类型、不传给 service）。 */
std::expected<void, std::string> applyRevision(const nlohmann::json& body, RgRestKind kind,
	std::string_view revisionField, RgRestRequest& out) {
	const auto it = body.find(revisionField);
	if (it == body.end()) {
		if (kind == RgRestKind::preview)
			return {};
		return std::unexpected("请求缺少必填字段 baseRevision");
	}
	auto revision = decodeRevision(*it);
	if (!revision)
		return std::unexpected(std::move(revision.error()));
	if (kind != RgRestKind::preview)
		out.baseRevision = *revision;
	return {};
}

}  // namespace

/**
 * 解码一条 REST 写请求（形状错误统一 400）。
 * @param body 已解析的请求体对象
 * @param kind 路由语义（决定必填组合）
 * @param fields 顶层字段名常量（从生成表取）
 * @param committedState overrides 两路沿用它的 state
 * @param committedOverrides PUT state 省略 overrides 时沿用它；`[]` 表示清空
 * @return 解码后的请求，或 400 错误体
 */
export [[nodiscard]] std::expected<RgRestRequest, RpcOutcome> decodeRestRequest(
	const nlohmann::json& body, RgRestKind kind, const RgRestFieldNames& fields,
	const RgGraphState& committedState,
	const std::vector<RgResolutionOverride>& committedOverrides) {
	auto fail = [](std::string message) {
		return std::unexpected(rpcFail(400, std::move(message)));
	};
	if (!body.is_object())
		return fail("body 必须是 JSON 对象");
	if (const auto bad = unknownTopKey(body, allowedTopLevel(kind, fields)))
		return fail("请求体含未知字段: " + *bad);
	RgRestRequest out;
	if (auto bad = applyState(body, kind, fields.state, committedState, out); !bad)
		return fail(std::move(bad.error()));
	if (auto bad = applyOverrides(body, kind, fields.overrides, committedOverrides, out); !bad)
		return fail(std::move(bad.error()));
	if (auto bad = applyRevision(body, kind, fields.baseRevision, out); !bad)
		return fail(std::move(bad.error()));
	return out;
}

}  // namespace Knodax
