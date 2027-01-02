module;
/**
 * test_debug_rpc_graph —— /graph 三个只读面的 JSON 投影（纯 CPU，无设备 / 无 registry）
 *
 * 被测 = kdx/frame/debug/debug_rpc_graph.cppm：
 *   ① catalog 只读面投影（7 语义槽 / 能力键 / base 名字）；
 *   ② state 结构齐全且 **state 段递归无 implementation 键**（实现名只在 resolution）；
 *   ③ resolution 的 aa → aa.off / resolved、provenance.unknownCount = 0。
 *
 * S5b-4 起写操作全走 REST（PUT /graph/state、POST /graph/state/preview、PUT|DELETE
 * /graph/overrides），嵌套 codec 与状态码映射另在 test_debug_rpc_graph_rest.cppm——
 * 失效形态不同轴：这里判「只读面 → JSON」，那里判「JSON → 值」与「结果 → HTTP 状态」。
 * 键集 ↔ schema 的逐端点对拍由 tools/rpc_endpoints_live.py 承担，这里不抄第二份名单。
 */
#include <doctest/doctest.h>
export module test_debug_rpc_graph;
import kdxxjson;

import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）
import render_graph_editor_service;
import runtime_config;
import shadow_config;
import debug_rpc;
import debug_rpc_payload;
import debug_rpc_graph;

namespace Knodax {
namespace {

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

RgGraphEditorService makeService() {
	return RgGraphEditorService(RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = ShadowConfig{}, .diagnosticsPicking = false},
		builtinIntent(baseRuntime(), ShadowConfig{}, false));
}

/** 递归找键名（state 段不许出现实现名字段；值本身也扫一遍语义档名）。 */
bool hasKeyRecursive(const nlohmann::json& node, std::string_view key) {
	if (node.is_object()) {
		for (auto it = node.begin(); it != node.end(); ++it)
			if (it.key() == key || hasKeyRecursive(it.value(), key))
				return true;
	} else if (node.is_array()) {
		for (const auto& item : node)
			if (hasKeyRecursive(item, key))
				return true;
	}
	return false;
}

std::string choiceOf(const nlohmann::json& state, std::string_view slot) {
	for (const auto& entry : state["intent"])
		if (entry["slot"].get<std::string>() == slot)
			return entry["choice"].get<std::string>();
	return {};
}

}  // namespace

TEST_CASE("S5a-4 graph RPC：catalog 目录面投影（7 语义槽 / 能力 / base 名字）") {
	auto service = makeService();
	const auto outcome = rpcGraphCatalog(service);
	CHECK(outcome.status == 200);
	const auto& body = outcome.body;
	CHECK(body["ok"] == true);
	CHECK(body["basePasses"].size() > 0);
	CHECK(body["baseAttachments"].size() > 0);
	CHECK(body["intentSlots"].size() == 7);
	bool hasDiSlot = false;
	for (const auto& slot : body["intentSlots"])
		if (slot["id"] == "di" && slot["defaultChoice"] == "raster")
			hasDiSlot = true;
	CHECK(hasDiSlot);
	bool rayTracing = false;
	for (const auto& cap : body["capabilities"])
		if (cap["key"] == "rayTracing")
			rayTracing = cap["available"].get<bool>();
	CHECK(rayTracing);
	// catalog 是实现名表（允许），但解析结果不在这里
	CHECK_FALSE(body.contains("resolutions"));
}

TEST_CASE("S5a-4 graph RPC：state 结构齐全，state 段递归无 implementation 键") {
	auto service = makeService();
	const auto outcome = rpcGraphState(service);
	CHECK(outcome.status == 200);
	const auto& body = outcome.body;
	CHECK(body.contains("state"));
	CHECK(body.contains("overrides"));
	CHECK(body.contains("snapshot"));
	const auto& state = body["state"];
	CHECK(state.contains("preset"));
	CHECK(state.contains("intent"));
	CHECK(state.contains("orthogonal"));
	CHECK_FALSE(hasKeyRecursive(state, "implementation"));
	CHECK(body["snapshot"].contains("stateHash"));
	CHECK(body["snapshot"]["revision"] == 1);
	CHECK(choiceOf(state, "aa") == "off");
}

TEST_CASE("S5a-4 graph RPC：resolution 的 aa 实现与 provenance") {
	auto service = makeService();
	const auto outcome = rpcGraphResolution(service);
	CHECK(outcome.status == 200);
	const auto& body = outcome.body;
	std::string implementation;
	std::string status;
	bool found = false;
	for (const auto& entry : body["resolutions"]) {
		if (entry["intentSlot"] == "aa") {
			found = true;
			implementation = entry["implementation"].get<std::string>();
			status = entry["status"].get<std::string>();
		}
		CHECK(entry.contains("switchCost"));
		CHECK(entry["refusal"].contains("code"));
	}
	CHECK(found);
	CHECK(implementation == "aa.off");
	CHECK(status == "resolved");
	CHECK(body["provenance"]["unknownCount"] == 0);
	CHECK(body["snapshot"]["stateHash"] == rpcGraphState(service).body["snapshot"]["stateHash"]);
}

}  // namespace Knodax
