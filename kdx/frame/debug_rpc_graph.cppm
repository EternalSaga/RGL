module;
#include <nlohmann/json.hpp>  // 协议 JSON（第三方头，不受 GMF STL 白名单约束）

export module debug_rpc_graph;

import kdxstd;
import render_graph_features;       // 值类型 + refusalCodeName / featureStatusName / switchCostName
import render_graph_editor_service; // RgGraphEditorService（只读面 / submit / poll）
import rpc_schema_generated;        // 路由表生成模块（本文件只投影值，不再读请求字段）
import debug_rpc;                   // RpcResponder（跨帧兑现的句柄）
import debug_rpc_payload;           // RpcOutcome / rpcOk / rpcFail（应答形状闸）

namespace Knodax {

/**
 * /graph 三个只读面的**输出方向投影**（catalog / state / resolution）+ 写操作结果正文。
 *
 * ## 缝 = 数据流方向
 * 输入只有 `RgGraphEditorService` 的三个只读面或一个 `RgEditResult`，输出只有 JSON。
 * 本模块不认 registry、设备、HTTP、帧计数；不调 `resolve` / `assembleGraph`（那才是第二份
 * 语义，见计划 §7.7）——解析与试算全由服务做，这里只把结果拼成 schema 声明的形状。
 *
 * S5b-4 起写操作全走 REST：**输入方向**的嵌套 JSON codec 住 `debug_rpc_graph_codec`，
 * **状态码策略/跨帧结算**住 `debug_rpc_graph_rest`。三者失效形态不同轴（只读面投影错 /
 * 把坏请求放进去 / 回错状态码），按数据流方向拆开而不是压行数。
 */

namespace {

/** 解析状态的可读名（自己写穷尽 switch：加一档不写映射 = 编译不过，不写数字）。 */
std::string_view resolutionStatusName(RgResolutionStatus status) {
	switch (status) {
	case RgResolutionStatus::resolved: return "resolved";
	case RgResolutionStatus::unavailable: return "unavailable";
	}
	return "?";  // 不可达（穷尽）
}

/** 归属种类的可读名（同上一把尺：没有第二份词表）。 */
std::string_view provenanceOwnerName(RgProvenanceOwnerKind owner) {
	switch (owner) {
	case RgProvenanceOwnerKind::base: return "base";
	case RgProvenanceOwnerKind::feature: return "feature";
	case RgProvenanceOwnerKind::unknown: return "unknown";
	}
	return "?";  // 不可达（穷尽）
}

/** 一串名字 → JSON 数组（四个 diff 数组与名字表共用一把尺）。 */
nlohmann::json stringArray(const std::vector<std::string>& values) {
	nlohmann::json out = nlohmann::json::array();
	for (const auto& value : values)
		out.push_back(value);
	return out;
}

/**
 * RgResidency → rgResidency[]（按 `RgResidencyKey` 枚举全序，与 capabilities 同形）。
 * key 走唯一 name 函数，没有第二份词表；available 直接读这次装配的正式快照。
 */
nlohmann::json residencyJson(const RgResidency& residency) {
	nlohmann::json out = nlohmann::json::array();
	for (size_t i = 0; i < kRgResidencyKeyCount; ++i) {
		const auto key = static_cast<RgResidencyKey>(i);
		out.push_back(nlohmann::json{{"key", std::string(residencyKeyName(key))},
			{"available", residency.has(key)}});
	}
	return out;
}

/** RgRefusal → rgRefusal（四个字段恒在；code 走唯一 name 函数）。 */
nlohmann::json refusalJson(const RgRefusal& refusal) {
	return nlohmann::json{
		{"code", std::string(refusalCodeName(refusal.code))},
		{"feature", refusal.feature},
		{"anchor", refusal.anchor},
		{"message", refusal.message},
	};
}

}  // namespace

/** 结构化拒绝的 JSON 投影（REST 错误体复用同一把尺，不另抄四键）。 */
export nlohmann::json rpcGraphRefusalJson(const RgRefusal& refusal) {
	return refusalJson(refusal);
}

/** RgGraphSnapshot → rgSnapshot（size_t 计数按 schema 写 uint32）。 */
nlohmann::json snapshotJson(const RgGraphSnapshot& snapshot) {
	return nlohmann::json{
		{"stateHash", snapshot.stateHash},
		{"revision", snapshot.revision},
		{"pendingEdits", snapshot.pendingEdits},
		{"lastTrialNs", static_cast<double>(snapshot.lastTrialNs)},
		{"passCount", static_cast<uint32_t>(snapshot.passCount)},
		{"attachmentCount", static_cast<uint32_t>(snapshot.attachmentCount)},
		{"dirty", snapshot.dirty},
		{"activeGraphHash", snapshot.activeGraphHash},
		{"attachmentTableHash", snapshot.attachmentTableHash},
	};
}

/** 参数值数组 → rgParam[]（number/boolean/text 都回显，按 schema 类型恰好一项有意义）。 */
nlohmann::json paramListJson(const std::vector<RgParamValue>& params) {
	nlohmann::json out = nlohmann::json::array();
	for (const auto& param : params)
		out.push_back(nlohmann::json{
			{"name", param.name}, {"number", param.number},
			{"boolean", param.boolean}, {"text", param.text}});
	return out;
}

/** 艺术意图 → rgState（🔴 这里没有、也不许有实现 id）。 */
nlohmann::json graphStateJson(const RgGraphState& state) {
	nlohmann::json intent = nlohmann::json::array();
	for (const auto& slot : state.intent)
		intent.push_back(nlohmann::json{{"slot", slot.slot}, {"choice", slot.choice},
			{"params", paramListJson(slot.params)}});
	nlohmann::json orthogonal = nlohmann::json::array();
	for (const auto& feature : state.orthogonal)
		orthogonal.push_back(nlohmann::json{{"id", feature.id}, {"enabled", feature.enabled},
			{"params", paramListJson(feature.params)}});
	return nlohmann::json{{"preset", state.preset}, {"intent", std::move(intent)},
		{"orthogonal", std::move(orthogonal)}};
}

/** 三段变化 → rg*Change[]（字段逐项投影，不在这里做语义）。 */
nlohmann::json redirectChangesJson(const std::vector<RgRedirectChange>& changes) {
	nlohmann::json out = nlohmann::json::array();
	for (const auto& change : changes)
		out.push_back(nlohmann::json{{"pass", change.pass}, {"index", change.index},
			{"before", change.before}, {"after", change.after}});
	return out;
}

/** RgStoreOpChange[] → rgStoreOpChange[]（三段投影共用一把尺）。 */
nlohmann::json storeOpChangesJson(const std::vector<RgStoreOpChange>& changes) {
	nlohmann::json out = nlohmann::json::array();
	for (const auto& change : changes)
		out.push_back(nlohmann::json{{"pass", change.pass}, {"attachment", change.attachment},
			{"before", change.before}, {"after", change.after}});
	return out;
}

/** RgReservedChange[] → rgReservedChange[]（键集 = schema 的 shape）。 */
nlohmann::json reservedChangesJson(const std::vector<RgReservedChange>& changes) {
	nlohmann::json out = nlohmann::json::array();
	for (const auto& change : changes)
		out.push_back(nlohmann::json{{"attachment", change.attachment},
			{"before", change.before}, {"after", change.after}});
	return out;
}

/**
 * RgGraphDiff → rgDiff（被拒时各数组空、四枚 hash 前后相等，键照样全给）。
 * 键集逐项对齐 schema 的 rgDiff / 三个 rg*Change shape（live 工具逐端点对拍）。
 */
nlohmann::json diffJson(const RgGraphDiff& diff) {
	return nlohmann::json{
		{"appearedPasses", stringArray(diff.appearedPasses)},
		{"disappearedPasses", stringArray(diff.disappearedPasses)},
		{"appearedAttachments", stringArray(diff.appearedAttachments)},
		{"disappearedAttachments", stringArray(diff.disappearedAttachments)},
		{"redirectChanges", redirectChangesJson(diff.redirectChanges)},
		{"storeOpChanges", storeOpChangesJson(diff.storeOpChanges)},
		{"reservedChanges", reservedChangesJson(diff.reservedChanges)},
		{"stateHashBefore", diff.stateHashBefore},
		{"stateHashAfter", diff.stateHashAfter},
		{"activeGraphHashBefore", diff.activeGraphHashBefore},
		{"activeGraphHashAfter", diff.activeGraphHashAfter},
		{"attachmentTableHashBefore", diff.attachmentTableHashBefore},
		{"attachmentTableHashAfter", diff.attachmentTableHashAfter},
	};
}

/** RgResolution[] → rgResolutionEntry[]（实现名只在这里 / override 段出现）。 */
nlohmann::json resolutionListJson(const std::vector<RgResolution>& rows) {
	nlohmann::json out = nlohmann::json::array();
	for (const auto& row : rows)
		out.push_back(nlohmann::json{
			{"intentSlot", row.intentSlot},
			{"implementationSlot", row.implementationSlot},
			{"implementation", row.implementation},
			{"status", std::string(resolutionStatusName(row.status))},
			{"switchCost", std::string(switchCostName(row.switchCost))},
			{"refusal", refusalJson(row.refusal)},
			{"overrideRefusal", refusalJson(row.overrideRefusal)},
		});
	return out;
}

/** RgProvenance → rgProvenance（两条名单各按自己的顺序）。 */
nlohmann::json provenanceJson(const RgProvenance& provenance) {
	auto entries = [](const std::vector<RgProvenanceEntry>& rows) {
		nlohmann::json out = nlohmann::json::array();
		for (const auto& entry : rows)
			out.push_back(nlohmann::json{
				{"name", entry.name},
				{"owner", std::string(provenanceOwnerName(entry.owner))},
				{"feature", entry.feature},
				{"reserved", entry.reserved},
			});
		return out;
	};
	return nlohmann::json{
		{"unknownCount", static_cast<uint32_t>(provenance.unknownCount())},
		{"passes", entries(provenance.passes)},
		{"attachments", entries(provenance.attachments)},
	};
}

/** GET /graph/catalog：目录面的一比一投影（不含解析结果）。 */
export RpcOutcome rpcGraphCatalog(const RgGraphEditorService& service) {
	const auto view = service.catalog();
	nlohmann::json intents = nlohmann::json::array();
	for (const auto& slot : view.catalog.intentSlots) {
		nlohmann::json choices = nlohmann::json::array();
		for (const auto& choice : slot.choices)
			choices.push_back(nlohmann::json{{"choice", choice.choice},
				{"implementations", stringArray(choice.implementations)}});
		intents.push_back(nlohmann::json{{"id", slot.id},
			{"implementationSlot", slot.implementationSlot},
			{"defaultChoice", slot.defaultChoice}, {"choices", std::move(choices)}});
	}
	nlohmann::json implSlots = nlohmann::json::array();
	for (const auto& slot : view.catalog.implementationSlots)
		implSlots.push_back(nlohmann::json{{"id", slot.id},
			{"defaultAlternative", slot.defaultAlternative},
			{"alternatives", stringArray(slot.alternatives)}});
	nlohmann::json capabilities = nlohmann::json::array();
	for (size_t i = 0; i < kRgCapabilityKeyCount; ++i) {
		const auto key = static_cast<RgCapabilityKey>(i);
		capabilities.push_back(nlohmann::json{{"key", std::string(capabilityKeyName(key))},
			{"available", view.capability.has(key)}});
	}
	return rpcOk({{"ok", true}, {"basePreset", view.catalog.basePreset},
		{"basePasses", stringArray(view.catalog.basePasses)},
		{"baseAttachments", stringArray(view.catalog.baseAttachments)},
		{"intentSlots", std::move(intents)}, {"implementationSlots", std::move(implSlots)},
		{"capabilities", std::move(capabilities)},
		{"residency", residencyJson(view.residency)}});
}

/** GET /graph/state：意图 + override + committed 快照（state 段无实现 id）。 */
export RpcOutcome rpcGraphState(const RgGraphEditorService& service) {
	const auto view = service.state();
	nlohmann::json overrides = nlohmann::json::array();
	for (const auto& override : view.overrides)
		overrides.push_back(nlohmann::json{
			{"implementationSlot", override.implementationSlot},
			{"implementation", override.implementation}});
	return rpcOk({{"ok", true}, {"state", graphStateJson(view.state)},
		{"overrides", std::move(overrides)}, {"snapshot", snapshotJson(view.snapshot)}});
}

/** GET /graph/resolution：解析 + 特性报告 + 归属 + 同一份快照。 */
export RpcOutcome rpcGraphResolution(const RgGraphEditorService& service) {
	const auto view = service.resolution();
	nlohmann::json features = nlohmann::json::array();
	for (const auto& entry : view.report.entries)
		features.push_back(nlohmann::json{{"id", entry.id},
			{"status", std::string(featureStatusName(entry.status))},
			{"legacy", entry.legacy}, {"refusal", refusalJson(entry.refusal)}});
	return rpcOk({{"ok", true},
		{"resolutions", resolutionListJson(view.resolution.resolutions)},
		{"activeFeatures", stringArray(view.resolution.activeFeatures)},
		{"selectionRefusal", refusalJson(view.resolution.selectionRefusal)},
		{"features", std::move(features)},
		{"provenance", provenanceJson(view.provenance)},
		{"snapshot", snapshotJson(view.snapshot)}});
}

/**
 * RgEditResult → 写操作结果正文（键集 = schema 的 REST write response.fields，恒齐全）。
 * preview 的拒绝也走这里（`ok=false` 但 HTTP 仍是 200，由 rest 模块定案）。
 */
export nlohmann::json rpcGraphEditResultJson(const RgEditResult& result) {
	std::vector<RgResolution> resolutions;
	if (result.executable && !result.refusal.refused())
		resolutions = result.resolution.resolutions;  // 被拒时 resolution 是空的（键仍给）
	return nlohmann::json{
		{"ok", result.applied && result.executable && !result.cancelled},
		{"ticket", result.ticket.id},
		{"applied", result.applied},
		{"executable", result.executable},
		{"committed", result.committed},
		{"cancelled", result.cancelled},
		{"refusal", refusalJson(result.refusal)},
		{"diff", diffJson(result.diff)},
		{"resolutions", resolutionListJson(resolutions)},
		{"activeFeatures", stringArray(result.resolution.activeFeatures)},
		{"snapshot", snapshotJson(result.snapshot)},
	};
}

}  // namespace Knodax
