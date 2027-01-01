module;
/**
 * test_debug_rpc_graph_rest —— S5b-4：REST 请求 codec + 状态码映射（纯 CPU，无设备/无 HTTP）
 *
 * 拆文件理由 = 数据流方向：这里判的是「JSON → 服务值类型」的嵌套形状闸门与「RgEditResult
 * → HTTP 状态」的纯映射；test_debug_rpc_graph.cppm 判的是服务只读面 → JSON 的投影。
 * 两者失效形态不同轴（前者 = 把坏请求放进去或把合法请求拒掉，后者 = 回包字段错）。
 *
 * B5  round-trip / 缺 state / PUT 缺 baseRevision；
 * B6  六层未知键各自 400（顶层 / state / intent 项 / orthogonal 项 / param / override）；
 * B7  类型不符（choice / enabled / 三值参数 / baseRevision）各自 400；
 * B8  preview 可省 baseRevision；PUT state 省 overrides = 保持 committed 的列表；
 * C9  成功 200 / revisionConflict 409（带 currentRevision）/ notCommittable 503 /
 *     其它拒绝 422；preview 被拒仍 200 + ok:false。
 * 另有 accept → drain → settle 的端到端（同线程模拟帧边界）与一次性兑现。
 */
#include <doctest/doctest.h>
export module test_debug_rpc_graph_rest;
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
import debug_rpc_graph_codec;
import debug_rpc_graph_rest;
import rpc_schema_generated;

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

RgGraphAssemblyContext makeContext() {
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = ShadowConfig{}, .diagnosticsPicking = false};
}

RgGraphState stateA() { return builtinIntent(baseRuntime(), ShadowConfig{}, false); }

struct SinkSpy {
	int calls = 0;
	RgGraphCommitSink fn() {
		return [this](RgGraphCommitRequest&&) {
			++calls;
			return RgRefusal{};
		};
	}
};

RgNodeParamSink noopParam() {
	return [](std::span<const RgNodeParamAssignment>) {};
}

RgGraphEditorService makeService() {
	static SinkSpy spy;
	return RgGraphEditorService(makeContext(), stateA(), {}, spy.fn(), noopParam());
}

const RgRestFieldNames& restFields() {
	static const RgRestFieldNames names{
		rpc_field::graphStatePut::state, rpc_field::graphStatePut::overrides,
		rpc_field::graphStatePut::baseRevision};
	return names;
}

nlohmann::json stateBody(uint32_t revision = 1) {
	auto service = makeService();
	nlohmann::json body = nlohmann::json::object();
	body[restFields().state] = rpcGraphState(service).body["state"];
	body[restFields().baseRevision] = revision;
	return body;
}

/** 顶层未知键。 */
nlohmann::json withTopUnknown(nlohmann::json body) {
	body["zzz"] = 1;
	return body;
}

/** state 对象未知键。 */
nlohmann::json withStateUnknown(nlohmann::json body) {
	body["state"]["zzz"] = 1;
	return body;
}

/** intent 项未知键。 */
nlohmann::json withIntentUnknown(nlohmann::json body) {
	body["state"]["intent"][0]["zzz"] = 1;
	return body;
}

/** orthogonal 项未知键。 */
nlohmann::json withOrthogonalUnknown(nlohmann::json body) {
	body["state"]["orthogonal"][0]["zzz"] = 1;
	return body;
}

/** param 对象未知键。 */
nlohmann::json withParamUnknown(nlohmann::json body) {
	body["state"]["intent"][0]["params"] = nlohmann::json::array({
		{{"name", "temporal.feedback"}, {"zzz", 1}}});
	return body;
}

/** 把某个语义槽的 choice 改成 want（不假设槽序）。 */
void setChoice(nlohmann::json& body, std::string_view slot, std::string_view choice) {
	for (auto& entry : body["state"]["intent"])
		if (entry["slot"].get<std::string>() == slot)
			entry["choice"] = choice;
}

bool decodeBad(const nlohmann::json& body, RgRestKind kind) {
	auto service = makeService();
	auto decoded = decodeRestRequest(body, kind, restFields(), service.state().state,
		service.state().overrides);
	return !decoded.has_value() && decoded.error().status == 400;
}

RgEditResult resultWith(RgRefusalCode code, bool preview = false) {
	RgEditResult result;
	result.ticket = RgEditTicket{.id = 7};
	result.applied = code == RgRefusalCode::none;
	result.executable = code == RgRefusalCode::none;
	result.committed = !preview && code == RgRefusalCode::none;
	result.snapshot.revision = 4;
	if (code != RgRefusalCode::none)
		result.refusal = RgRefusal{.code = code, .feature = "aa", .anchor = "baseRevision",
			.message = "拒绝"};
	return result;
}

/** accept → drain → settle 一步到位（同线程模拟帧边界；promise 直接可取）。 */
RpcReply runRest(RgGraphEditorService& service, RgRestKind kind, const nlohmann::json& body) {
	auto accepted = rpcGraphRestAccept(service, body, kind);
	if (!accepted)
		return RpcReply{accepted.error().status, accepted.error().body.dump()};
	service.drain();
	auto promise = std::make_shared<std::promise<RpcReply>>();
	auto future = promise->get_future();
	RgRestWaiters waiters;
	waiters.emplace(accepted->ticket.id,
		RgRestWaiter{.responder = RpcResponder(promise), .preview = accepted->preview});
	settleGraphRestEdits(service, waiters);
	CHECK(waiters.empty());
	return future.get();
}

}  // namespace

TEST_CASE("S5b-4 B5：state/overrides round-trip；缺 state / PUT 缺 baseRevision → 400") {
	auto service = makeService();
	auto body = stateBody();
	body["overrides"] = nlohmann::json::array({
		{{"implementationSlot", "aa"}, {"implementation", "aa.taa"}}});
	auto decoded = decodeRestRequest(body, RgRestKind::statePut, restFields(),
		service.state().state, service.state().overrides);
	REQUIRE(decoded.has_value());
	CHECK(decoded->state == service.state().state);
	CHECK(decoded->baseRevision == 1);
	REQUIRE(decoded->overrides.size() == 1);
	CHECK(decoded->overrides[0].implementation == "aa.taa");

	auto missingState = body;
	missingState.erase("state");
	CHECK(decodeBad(missingState, RgRestKind::statePut));
	auto missingRevision = body;
	missingRevision.erase("baseRevision");
	CHECK(decodeBad(missingRevision, RgRestKind::statePut));
}

TEST_CASE("S5b-4 B6：六层未知键各自 400") {
	CHECK(decodeBad(withTopUnknown(stateBody()), RgRestKind::statePut));
	CHECK(decodeBad(withStateUnknown(stateBody()), RgRestKind::statePut));
	CHECK(decodeBad(withIntentUnknown(stateBody()), RgRestKind::statePut));
	CHECK(decodeBad(withOrthogonalUnknown(stateBody()), RgRestKind::statePut));
	CHECK(decodeBad(withParamUnknown(stateBody()), RgRestKind::statePut));
	nlohmann::json overrides = stateBody();
	overrides["overrides"] = nlohmann::json::array({
		{{"implementationSlot", "aa"}, {"implementation", "aa.taa"}, {"zzz", 1}}});
	CHECK(decodeBad(overrides, RgRestKind::statePut));
}

TEST_CASE("S5b-4 B7：类型不符（choice / enabled / 三值参数 / baseRevision）→ 400") {
	auto badChoice = stateBody();
	badChoice["state"]["intent"][0]["choice"] = 7;
	CHECK(decodeBad(badChoice, RgRestKind::statePut));
	auto badEnabled = stateBody();
	badEnabled["state"]["orthogonal"][0]["enabled"] = "true";
	CHECK(decodeBad(badEnabled, RgRestKind::statePut));
	for (const char* key : {"number", "boolean", "text"}) {
		auto badParam = stateBody();
		badParam["state"]["intent"][0]["params"] = nlohmann::json::array({
			{{"name", "temporal.feedback"}, {key, nlohmann::json::object()}}});
		CHECK(decodeBad(badParam, RgRestKind::statePut));
	}
	auto badRevision = stateBody();
	badRevision["baseRevision"] = "2";
	CHECK(decodeBad(badRevision, RgRestKind::statePut));
	auto badOverride = stateBody();
	badOverride["overrides"] = nlohmann::json::array({{{"implementationSlot", 3},
		{"implementation", "aa.taa"}}});
	CHECK(decodeBad(badOverride, RgRestKind::statePut));
}

TEST_CASE("S5b-4 B8：preview 可省 baseRevision；省 overrides = 保持 committed 列表") {
	auto service = makeService();
	auto body = stateBody();
	body.erase("baseRevision");
	auto preview = decodeRestRequest(body, RgRestKind::preview, restFields(),
		service.state().state, service.state().overrides);
	REQUIRE(preview.has_value());
	CHECK_FALSE(preview->baseRevision.has_value());

	auto noOverrides = stateBody();
	auto decoded = decodeRestRequest(noOverrides, RgRestKind::statePut, restFields(),
		service.state().state, service.state().overrides);
	REQUIRE(decoded.has_value());
	CHECK(decoded->overrides.empty());

	auto cleared = stateBody();
	cleared["overrides"] = nlohmann::json::array();
	auto empty = decodeRestRequest(cleared, RgRestKind::statePut, restFields(),
		service.state().state, service.state().overrides);
	REQUIRE(empty.has_value());
	CHECK(empty->overrides.empty());
}

TEST_CASE("S5b-4 C9：结果 → HTTP 状态；preview 拒绝仍 200") {
	CHECK(graphRestStatusFor(resultWith(RgRefusalCode::none), false) == 200);
	CHECK(graphRestStatusFor(resultWith(RgRefusalCode::revisionConflict), false) == 409);
	CHECK(graphRestStatusFor(resultWith(RgRefusalCode::notCommittable), false) == 503);
	CHECK(graphRestStatusFor(resultWith(RgRefusalCode::unknownSlot), false) == 422);
	for (auto code : {RgRefusalCode::none, RgRefusalCode::revisionConflict,
			RgRefusalCode::notCommittable, RgRefusalCode::unknownSlot})
		CHECK(graphRestStatusFor(resultWith(code, true), true) == 200);

	const auto conflict = graphRestOutcome(resultWith(RgRefusalCode::revisionConflict), false);
	CHECK(conflict.status == 409);
	CHECK(conflict.body["currentRevision"] == 4);
	const auto refused = graphRestOutcome(resultWith(RgRefusalCode::unknownSlot), false);
	CHECK(refused.status == 422);
	CHECK(refused.body.contains("refusal"));
	CHECK(refused.body["refusal"]["code"] == "unknown-slot");
	const auto previewRefused = graphRestOutcome(resultWith(RgRefusalCode::unknownSlot, true), true);
	CHECK(previewRefused.status == 200);
	CHECK(previewRefused.body["ok"] == false);
}

TEST_CASE("S5b-4 REST 端到端：PUT 200 / 旧 base 409 / 语义拒绝 422 / preview 200") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto base = service.state().snapshot.revision;
	auto putBody = stateBody(base);
	setChoice(putBody, "aa", "aa");
	const auto ok = runRest(service, RgRestKind::statePut, putBody);
	CHECK(ok.status == 200);
	const auto okBody = nlohmann::json::parse(ok.body);
	CHECK(okBody["committed"] == true);
	CHECK(okBody["snapshot"]["revision"] == base + 1);

	const auto stale = runRest(service, RgRestKind::statePut, putBody);  // 同一份 body + 旧 base
	CHECK(stale.status == 409);
	CHECK(nlohmann::json::parse(stale.body)["currentRevision"] == base + 1);

	auto badState = stateBody(base + 1);
	for (auto& entry : badState["state"]["intent"])
		if (entry["slot"] == "aa")
			entry["slot"] = "zzz_unknown_slot";
	const auto refused = runRest(service, RgRestKind::statePut, badState);
	CHECK(refused.status == 422);
	CHECK(nlohmann::json::parse(refused.body)["refusal"]["code"] == "unknown-slot");

	auto previewBody = stateBody(base + 1);
	for (auto& entry : previewBody["state"]["intent"])
		if (entry["slot"] == "aa")
			entry["slot"] = "zzz_unknown_slot";
	const auto preview = runRest(service, RgRestKind::preview, previewBody);
	CHECK(preview.status == 200);
	CHECK(nlohmann::json::parse(preview.body)["ok"] == false);
	CHECK(service.state().snapshot.revision == base + 1);  // 全程只有一次真实提交
}

TEST_CASE("S5b-4 PUT/DELETE overrides：替换与清空都走 expectedRevision") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto base = service.state().snapshot.revision;
	nlohmann::json putBody = nlohmann::json::object();
	putBody["overrides"] = nlohmann::json::array({
		{{"implementationSlot", "aa"}, {"implementation", "aa.taa"}}});
	putBody["baseRevision"] = base;
	const auto put = runRest(service, RgRestKind::overridesPut, putBody);
	CHECK(put.status == 200);
	CHECK(service.state().overrides.size() == 1);

	auto staleBody = putBody;
	staleBody["baseRevision"] = base + 99;  // 明确过期（无变化提交不会推进 revision）
	const auto stale = runRest(service, RgRestKind::overridesPut, staleBody);
	CHECK(stale.status == 409);

	nlohmann::json delBody = nlohmann::json::object();
	delBody["baseRevision"] = service.state().snapshot.revision;
	const auto del = runRest(service, RgRestKind::overridesDelete, delBody);
	CHECK(del.status == 200);
	CHECK(service.state().overrides.empty());
}

TEST_CASE("S5b-4 没有 commit 目标 → PUT 503；队满 → 429 当场回") {
	RgGraphEditorService readOnly(makeContext(), stateA());
	auto noSinkBody = stateBody();
	setChoice(noSinkBody, "aa", "aa");
	const auto noSink = runRest(readOnly, RgRestKind::statePut, noSinkBody);
	CHECK(noSink.status == 503);
	CHECK(nlohmann::json::parse(noSink.body)["refusal"]["code"] == "not-committable");

	RgGraphEditorService full(makeContext(), stateA(), {});
	for (size_t i = 0; i < RgGraphEditorService::kQueueCapacity; ++i) {
		auto ok = rpcGraphRestAccept(full, stateBody(), RgRestKind::statePut);
		REQUIRE(ok.has_value());
	}
	auto overflow = rpcGraphRestAccept(full, stateBody(), RgRestKind::statePut);
	REQUIRE_FALSE(overflow.has_value());
	CHECK(overflow.error().status == 429);
}

}  // namespace Knodax
