module;
#include <fmt/format.h>       // 404 文案拼路径
#include <nlohmann/json.hpp>  // 形状闸的请求体（第三方头）
export module debug_rpc_claim;

import kdxstd;
import debug_rpc;            // RpcRequest / RpcOutcome
import debug_rpc_payload;    // rpcFail
import debug_rpc_shape;      // rpcValidateRequest
import rpc_schema_generated; // 路由表（唯一真相源 = kdx/rpc_schema.lua）

// 请求认领阶段：查路由表 → 方法核对 → 请求形状闸。
//
// ## 为什么从 debug_rpc_exec_impl 拆出来
//
// 这是分发函数的**纯分类前半段**：输入只有「原始请求 + 已识别的 HTTP 方法 + body」，
// 输出只有「拒绝应答或命中路由身份」，不碰任何运行期状态（Renderer / registry / pending
// 会话）。原来它与后半段（穷尽 switch + 跨帧句柄移交）同住一文件，结果是给 /readback 加一条
// 路由就会把分发宿主顶过 500 代码行红线——红线本身不是目的，它暴露的是「分类」与「编排」
// 两种职责被塞进了同一个函数壳里。
//
// ## 不变的事实
//
// 形状校验**只有非 GET 查**（GET 端点调用侧不解析 body；POST/PUT/DELETE 解析后的 body 都过闸），
// 且这里是服务端**唯一**调用点：新增端点「忘了接形状闸」不可能发生（对比：把校验散进各
// 处理函数，忘接是静默的）。方法词表只在这里映射一次（405 与 404 共用同一把尺）。

namespace Knodax {

/**
 * HTTP 方法文本 → 生成表的枚举档。
 * @return nullopt = 不在四档词表里（分发侧出 405，连路径都不查）
 */
export [[nodiscard]] std::optional<RpcRouteMethod> rpcMethodFromText(std::string_view text) {
	if (text == "GET")
		return RpcRouteMethod::GET;
	if (text == "POST")
		return RpcRouteMethod::POST;
	if (text == "PUT")
		return RpcRouteMethod::PUT;
	if (text == "DELETE")
		return RpcRouteMethod::Delete;
	return std::nullopt;
}

/**
 * 认领这条请求：查生成表 → 方法核对 → 形状闸门。
 *
 * 方法对着表里**同一路径的那一条**核一遍：REST 之后 `/graph/state` 同时有 GET 与 PUT，
 * 按路径先查再比方法会把 PUT 误判成 404。httplib 已在传输层按注册方法过滤过，这条兜的是
 * 「不经 HTTP 直接喂 applier」的调用形态。未知字段在这里被响亮拒绝（批 2 拍板 5 的行为变更）。
 * @param request 原始请求（取路径）
 * @param method 已识别的 HTTP 方法（`rpcMethodFromText` 的结果）
 * @param body 已解析的请求体（GET 恒为空对象，不查形状）
 * @param route 认领成功时写入命中的路由身份
 * @return 失败应答（404 / 400）；空 = 认领成功
 */
export std::optional<RpcOutcome> rpcClaimRoute(const RpcRequest& request, RpcRouteMethod method,
	const nlohmann::json& body, RpcRouteId& route) {
	const auto id = rpcRouteByPathAndMethod(request.path, method);
	if (!id)
		return rpcFail(404, fmt::format("unknown route: {}", request.path));
	if (method != RpcRouteMethod::GET) {
		if (auto err = rpcValidateRequest(*id, body); !err.empty())
			return rpcFail(400, err);
	}
	route = *id;
	return {};
}

}  // namespace Knodax
