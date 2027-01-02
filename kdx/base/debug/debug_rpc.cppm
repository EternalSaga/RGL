/**
 * debug_rpc —— RPC 的**纯值类型**（kdxbase，零设备、零 HTTP）。
 *
 * 传输实现已迁出引擎库：HTTP 服务器住在 `plugins/rpc/plugin`（独立动态库 `kdxrpc`），
 * 宿主侧队列 / 超时 / 停机结算住在 `plugins/rpc/host`（支持库 `kdxrpc_host`）。本模块只留
 * 请求 / 应答 / 响应句柄与场景 provider 三件跨层共享的值类型，因此
 * **httplib 不再出现在 kdxbase / kdxframe 的任何 TU 里**。
 */
export module debug_rpc;

import kdxstd;

namespace Knodax {

/** RPC 请求（HTTP 线程构造 → 入队 → 帧边界渲染线程消费；body = 原始 UTF-8 JSON）。 */
export struct RpcRequest {
	std::string method;  // HTTP 方法（GET / POST / PUT / DELETE；词表 = rpc_schema.lua 生成表）
	std::string path;    // 路径（端点名单 = kdx/rpc_schema.lua，本文件不抄）
	std::string body;    // 请求体（无 body = 空串）
};

/** RPC 应答载荷（promise 传递：HTTP 状态码 + JSON 响应体）。 */
export struct RpcReply {
	int status = 200;
	std::string body;
};

/**
 * 响应句柄（**可跨帧持有**——`/shot` 本帧收单、下帧捕获完成才结算）。
 *
 * 幂等性由 promise 语义保证：重复 resolve 抛 `promise_already_satisfied` 就地吞掉；
 * 持有方析构而未兑现 = 等待方拿 `broken_promise` 兜底（HTTP 侧转 503）；
 * `RpcHost::stop()`（plugins/rpc/host）会主动把所有未兑现请求结算成 503，正常停机不等超时。
 */
export class RpcResponder {
  public:
	/** 空句柄（未绑定；resolve 为 no-op）。 */
	RpcResponder() = default;

	/**
	 * 绑定待兑现的 promise（传输层构造用）。
	 * @param reply promise 共享状态（非空）
	 */
	explicit RpcResponder(std::shared_ptr<std::promise<RpcReply>> reply)
		: reply(std::move(reply)) {}

	/**
	 * 兑现响应（幂等；任意线程可调，HTTP 线程在等它）。
	 * @param status HTTP 状态码（200/400/404/409/500…）
	 * @param body JSON 响应体（UTF-8）
	 */
	void resolve(int status, std::string body) const {
		if (!reply)
			return;
		try {
			reply->set_value(RpcReply{status, std::move(body)});
		} catch (const std::future_error&) {
			// 已兑现 / 已破坏：幂等 no-op（stop() 与 applier 竞态的正常出口）
		}
	}

	/** @return true = 已绑定（可兑现）。 */
	[[nodiscard]] bool bound() const { return reply != nullptr; }

  private:
	std::shared_ptr<std::promise<RpcReply>> reply;  // 共享状态（跨线程兑现）
};

/**
 * 场景作用域 RPC provider（由 `debug_rpc_exec` 的场景装配产出，app 持久的宿主调用它）。
 *
 * `apply` = 协议分发；`settle` = 每帧帧首结算跨帧端点（/shot /readback /gt-direct /
 * decorate / graph REST）；`shutdown` = 场景卸载前把在途应答结算成 503（随后 app 注销
 * provider，保证回调不再持有悬空的 registry/renderer）。
 *
 * 为什么是纯值结构而不是接口类：它跨 kdxframe（产出方）与 app（注册方）两个模块边界，
 * 成员只有标准库回调，不需要虚表或 ABI 约定；空 = 未注册。
 */
export struct RpcProvider {
	std::function<void(const RpcRequest&, RpcResponder)> apply;  ///< 分发一次请求
	std::function<void()> settle;    ///< 帧首结算（可空）
	std::function<void()> shutdown;  ///< 注销前结算在途请求（可空）

	/** @return true = 至少能分发请求 */
	[[nodiscard]] explicit operator bool() const { return static_cast<bool>(apply); }
};

}  // namespace Knodax
