module;
#include <fmt/format.h>       // 404 文案拼路径
#include <nlohmann/json.hpp>  // 形状闸的请求体（第三方头）
export module debug_rpc_claim;

import rlstd;
import debug_rpc;            // RpcRequest / RpcOutcome
import debug_rpc_payload;    // rpcFail
import debug_rpc_shape;      // rpcValidateRequest
import rpc_schema_generated; // 路由表（唯一真相源 = rgl/rpc_schema.lua）

// 请求认领阶段：查路由表 → 方法核对 → 请求形状闸。
//
// ## 为什么从 debug_rpc_exec_impl 拆出来
//
// 这是分发函数的**纯分类前半段**：输入只有「原始请求 + 是否 POST」，输出只有「拒绝应答
// 或命中路由身份」，不碰任何运行期状态（Renderer / registry / pending 会话）。原来它与
// 后半段（穷尽 switch + 跨帧句柄移交）同住一文件，结果是给 /readback 加一条路由就会把
// 分发宿主顶过 500 代码行红线——红线本身不是目的，它暴露的是「分类」与「编排」两种
// 职责被塞进了同一个函数壳里。
//
// ## 不变的事实
//
// 形状校验**只有 POST 查**（GET 端点调用侧不解析 body），且这里是服务端**唯一**调用点：
// 新增端点「忘了接形状闸」不可能发生（对比：把校验散进各处理函数，忘接是静默的）。

namespace RGL {

/**
 * 认领这条请求：查生成表 → 方法核对 → 形状闸门。
 *
 * 方法对着表里登记的那一档核一遍（原 §10 自述的「方法不判」盲区由此关闭）：httplib 已在
 * 传输层按注册方法过滤过，这条兜的是「不经 HTTP 直接喂 applier」的调用形态。
 * 未知字段在这里被响亮拒绝（批 2 拍板 5 的行为变更：以前静默忽略）。
 * @param request 原始请求（取路径）
 * @param isPost 上线方法是不是 POST（同时决定要不要过形状闸）
 * @param body 已解析的请求体（仅 isPost 时有意义）
 * @param route 认领成功时写入命中的路由身份
 * @return 失败应答（404 / 400）；空 = 认领成功
 */
export std::optional<RpcOutcome> rpcClaimRoute(const RpcRequest& request, bool isPost,
	const nlohmann::json& body, RpcRouteId& route) {
	const auto id = rpcRouteByPath(request.path);
	if (!id)
		return rpcFail(404, fmt::format("unknown route: {}", request.path));
	if (rpcRouteById(*id).method != (isPost ? RpcRouteMethod::post : RpcRouteMethod::get))
		return rpcFail(404, fmt::format("unknown route: {}", request.path));
	if (isPost) {
		if (auto err = rpcValidateRequest(*id, body); !err.empty())
			return rpcFail(400, err);
	}
	route = *id;
	return {};
}

}  // namespace RGL
