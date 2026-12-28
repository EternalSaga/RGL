module;
#include <nlohmann/json.hpp>  // 协议 JSON（第三方头，不受 GMF STL 白名单约束）
export module debug_rpc_graph_rest;

import kdxstd;
import render_graph_features;          // RgRefusal / refusalCodeName
import render_graph_editor_service;    // RgGraphEditorService / RgEditResult
import debug_rpc;                      // RpcResponder（跨帧兑现句柄）
import debug_rpc_payload;              // RpcOutcome / rpcFail / rpcOk
import debug_rpc_graph;                // rpcGraphState / rpcGraphEditResultJson / rpcGraphRefusalJson
import debug_rpc_graph_codec;          // 输入方向 codec（同层兄弟模块）
import rpc_schema_generated;           // rpc_field::<端点>::* 字段名唯一来源

// S5b-4 REST 写面的**编排层**：收单 → 排队 → 跨帧结算 → HTTP 状态码。
//
// ## 缝 = 生命周期阶段（与输入 codec、输出投影分开）
// 本模块不解析嵌套 JSON（那是 codec 的事），不拼只读面 JSON（那是 debug_rpc_graph 的事）；
// 它只回答两件事：这一条合法请求该进哪一种队列命令（mode / expectedRevision），以及一个
// RgEditResult 该翻成哪个状态码。失败形态分别是「排队策略错」与「协议归因错」，都不会
// 误伤图本身。HTTP 帧边界的 responder 表在这里定义，但真正持有它的是 debug_rpc_exec_impl
// （与 /shot、/decorate 同构：协议逻辑住可测模块，接线宿主只管调）。
//
// 🔴 preview 永远 200：它是一次查询（"如果提交会怎样"），语义拒绝是查询结果 `ok:false`，
// 不是写失败。PUT/DELETE 才按 409/422/429/503 分状态码。

namespace Knodax {

namespace {

/** 四条写路由各自的字段名常量（schema 改名 = 这里编译不过）。 */
RgRestFieldNames fieldNamesFor(RgRestKind kind) {
	switch (kind) {
	case RgRestKind::statePut:
		return {rpc_field::graphStatePut::state, rpc_field::graphStatePut::overrides,
			rpc_field::graphStatePut::baseRevision};
	case RgRestKind::preview:
		return {rpc_field::graphStatePreview::state, rpc_field::graphStatePreview::overrides,
			rpc_field::graphStatePreview::baseRevision};
	case RgRestKind::overridesPut:
		return {{}, rpc_field::graphOverridesPut::overrides,
			rpc_field::graphOverridesPut::baseRevision};
	case RgRestKind::overridesDelete:
		return {{}, {}, rpc_field::graphOverridesDelete::baseRevision};
	}
	return {};  // 不可达（穷尽）
}

/** 错误回包：统一 `{ok:false,error,refusal}`，409 额外带 currentRevision。 */
RpcOutcome errorOutcome(int status, const RgEditResult& result) {
	nlohmann::json body = nlohmann::json{
		{"ok", false},
		{"error", result.refusal.message.empty()
		    ? std::string("graph edit refused") : result.refusal.message},
		{"refusal", rpcGraphRefusalJson(result.refusal)},
	};
	if (status == 409)
		body["currentRevision"] = result.snapshot.revision;
	return RpcOutcome{status, std::move(body)};
}

}  // namespace

/** 一条受理成功、尚未兑现的 REST 写请求（preview 标记随句柄走，结算时决定状态码口径）。 */
export struct GraphRestAccept {
	RgEditTicket ticket;
	bool preview = false;
	RgEditMode mode = RgEditMode::commit;
};

/**
 * 收单：嵌套形状 → 服务提交（不在此查 baseRevision；两条相同 base 必须都能进队列）。
 * @note 调用方必须在 owner（渲染）线程：省略 overrides 时要读服务的只读面取 committed 列表。
 * @return 受理结果（ticket 留给在途表），或 400 形状错 / 429 队满，当场回
 */
export [[nodiscard]] std::expected<GraphRestAccept, RpcOutcome> rpcGraphRestAccept(
	RgGraphEditorService& service, const nlohmann::json& body, RgRestKind kind) {
	auto decoded = decodeRestRequest(body, kind, fieldNamesFor(kind), service.state().state,
		service.state().overrides);
	if (!decoded)
		return std::unexpected(std::move(decoded.error()));
	const bool preview = kind == RgRestKind::preview;
	const RgEditMode mode = preview ? RgEditMode::trial : RgEditMode::commit;
	const auto ticket = service.submitState(std::move(decoded->state),
		std::move(decoded->overrides), mode, decoded->baseRevision);
	if (!ticket)
		return std::unexpected(rpcFail(429, "graph edit 队列满（容量 64）；稍后重试"));
	return GraphRestAccept{.ticket = *ticket, .preview = preview, .mode = mode};
}

/**
 * 结果 → HTTP 状态码（纯函数，便于逐格钉；preview 分支恒 200）。
 * 409 = baseRevision 冲突；503 = 写者不存在 / 停机取消；422 = 其它图语义拒绝；
 * 200 = 成功（含无变化提交）。
 */
export [[nodiscard]] int graphRestStatusFor(const RgEditResult& result, bool preview) {
	if (preview)
		return 200;
	if (result.cancelled)
		return 503;
	switch (result.refusal.code) {
	case RgRefusalCode::none: return 200;
	case RgRefusalCode::revisionConflict: return 409;
	case RgRefusalCode::notCommittable: return 503;
	default: return 422;
	}
}

/**
 * 结果 → 应答（纯函数）。成功 / preview 用完整结果正文（键集 = schema 的 write response）；
 * 409 / 422 / 503 用统一错误体 + refusal（409 多带 currentRevision 供客户端重读）。
 */
export [[nodiscard]] RpcOutcome graphRestOutcome(const RgEditResult& result, bool preview) {
	const int status = graphRestStatusFor(result, preview);
	if (status == 200)
		return rpcOk(rpcGraphEditResultJson(result));
	return errorOutcome(status, result);
}

/** 跨帧在途登记：句柄 + 这条请求的状态码策略（preview 恒 200）。 */
export struct RgRestWaiter {
	RpcResponder responder;
	bool preview = false;
};

/** 在途表（ticket → 句柄 + 策略）；与 /graph 之外的会话互不干扰。 */
export using RgRestWaiters = std::map<uint64_t, RgRestWaiter>;

/**
 * 帧边界结算：逐 ticket poll 一次；有结果就按 preview 策略定案并擦除，没结果留到下帧。
 * map 里没有的 ticket（停机已结算）不碰，保证每 ticket 恰好兑现一次。
 */
export void settleGraphRestEdits(RgGraphEditorService& service, RgRestWaiters& waiters) {
	for (auto it = waiters.begin(); it != waiters.end();) {
		auto result = service.poll(RgEditTicket{.id = it->first});
		if (!result) {
			++it;
			continue;
		}
		const RpcOutcome outcome = graphRestOutcome(*result, it->second.preview);
		it->second.responder.resolve(outcome.status, outcome.body.dump());
		it = waiters.erase(it);
	}
}


/**
 * /graph 七条路由的具体分发：三个只读面立即兑现，四条写路由收单后把句柄连同 preview
 * 策略放进在途表（下个帧边界由 settleGraphRestEdits 结算）。
 * 从 debug_rpc_exec_impl 按职责搬来：那边只做帧边界编排，这里才认识 /graph 的路由语义；
 * 触发点 = exec_impl 实测 483/500 代码行，再往里塞写路由就会贴线。
 */
export void dispatchGraphRoute(RgGraphEditorService& service, RpcRouteId route,
	const nlohmann::json& body, const RpcResponder& responder, RgRestWaiters& waiters) {
	auto reply = [&](const RpcOutcome& outcome) {
		responder.resolve(outcome.status, outcome.body.dump());
	};
	switch (route) {
	case RpcRouteId::graphCatalog:
		reply(rpcGraphCatalog(service));
		return;
	case RpcRouteId::graphState:
		reply(rpcGraphState(service));
		return;
	case RpcRouteId::graphResolution:
		reply(rpcGraphResolution(service));
		return;
	case RpcRouteId::graphStatePut:
	case RpcRouteId::graphStatePreview:
	case RpcRouteId::graphOverridesPut:
	case RpcRouteId::graphOverridesDelete: {
		RgRestKind kind = RgRestKind::statePut;
		switch (route) {
		case RpcRouteId::graphStatePut: kind = RgRestKind::statePut; break;
		case RpcRouteId::graphStatePreview: kind = RgRestKind::preview; break;
		case RpcRouteId::graphOverridesPut: kind = RgRestKind::overridesPut; break;
		case RpcRouteId::graphOverridesDelete: kind = RgRestKind::overridesDelete; break;
		default: break;  // 不可达（外层 case 已筛过）
		}
		auto accepted = rpcGraphRestAccept(service, body, kind);
		if (!accepted) {
			reply(accepted.error());  // 400 畸形 / 429 队满，当场回
			return;
		}
		waiters.emplace(accepted->ticket.id,
			RgRestWaiter{.responder = responder, .preview = accepted->preview});
		return;  // 跨帧：本函数不兑现
	}
	default:
		return;  // 不可达（调用处已按穷尽 switch 筛过）
	}
}

}  // namespace Knodax
