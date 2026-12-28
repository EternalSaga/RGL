module;
#include <glm/glm.hpp>        // glm::dvec3（渲染原点/RT 原点）
#include <nlohmann/json.hpp>  // 回包拼装（第三方头，不受 GMF STL 白名单约束）
export module debug_rpc_gt_direct;

/**
 * `/gt-direct` —— GT **逐像素直接辐照度**的 RPC 端点（会话 + 帧边界执行）。
 *
 * ## 为什么另开一个模块（与 `/readback` 同一条理由）
 * 状态寿命 = 「收单 → 下一个帧边界执行」。它不碰帧捕获（只消费 `/readback` 已缓存的
 * payload），也不改图；把它塞进 `debug_rpc_exec_impl` 会让那个分发宿主同时背"HTTP 线程
 * 形状检查"与"渲染线程 Vulkan 提交"，而两者失效形态完全不重叠。
 *
 * ## 🔴 HTTP 线程不能碰 Vulkan
 * 收单在 HTTP applier 里只做三件事：会话互斥、前置检查（有缓存 / GT 门开）、把 responder
 * 存下。真正的 `RtGtPixel::run`（上传像素、`vkCmdTraceRaysKHR`、读回、落盘）在帧边界 tick
 * 里同步执行——与 `/decorate` 的"登记 pending、帧边界结算"同形，但本端点只跑一拍（没有
 * 逐帧队列）。代价是该端点执行期间渲染线程被阻塞；它是一次性 GT 量级，schema 给 120s 超时。
 *
 * ## 前置（两条 400）
 *  · 没有 `/readback` 缓存 → "call /readback first"（没有像素几何，追不了）；
 *  · `rtgi.reference` 关 / `RtGtPixel` 未构造 → 服务 `available = false`。
 */

import kdxstd;
import debug_rpc;              // RpcResponder
import debug_rpc_payload;      // rpcOk / rpcReject（应答形状闸）
import debug_rpc_readback;     // ReadbackSession（最近一次 /readback 的缓存）
import rt_gt;                  // GtDirectService / RtGtPixel
import rt_gt_pixel_math;       // decodeGtPixelInput

namespace Knodax {

/** `/gt-direct` 的在途状态（一帧一个意图；由 RpcWiring 持有一份）。 */
export struct GtDirectSession {
	std::optional<RpcResponder> pending;  ///< 在途请求（帧边界执行后兑现）
};

/**
 * POST `/gt-direct`：登记一次逐像素 direct 计算（应答在下一个帧边界兑现）。
 *
 * 请求体为空（schema 一个字段都不收）；输出路径固定
 * `gt_pixel_direct/rt_gt_pixel_direct.bin`——不 flag 化，避免判据读到一个"客户端改名"的文件。
 * @param session 会话（写入 pending）
 * @param readback 最近一次 `/readback` 的缓存（前置）
 * @param service registry ctx 里的 GT direct 服务；nullptr = 门关 / 未装配
 * @param responder 跨帧响应句柄
 */
export void rpcHandleGtDirect(GtDirectSession& session, const ReadbackSession& readback,
	const GtDirectService* service, RpcResponder responder) {
	if (session.pending) {
		rpcReject(responder, 409, "another /gt-direct is still pending");
		return;
	}
	if (!service || !service->available || service->pixel == nullptr) {
		rpcReject(responder, 400,
			"/gt-direct unavailable: rtgi.reference is off or RtGtPixel was not constructed");
		return;
	}
	if (!readback.cached) {
		rpcReject(responder, 400, "call /readback first");
		return;
	}
	session.pending = std::move(responder);
}

/**
 * `/gt-direct` 帧边界结算：把缓存的像素几何换算到 RT 原点空间 → 渲染线程同步跑
 * `RtGtPixel::run` → 兑现响应。未在途 = 立即返回。
 *
 * 失败分类：输入换算失败（payload 尺寸/原点非有限）= 500（缓存坏了，重试不收敛）；
 * GPU 运行/写盘失败 = 500，消息带引擎原文（归因靠原文，不靠解析）。
 * @param session 会话（在途才动作）
 * @param readback 缓存（执行期间只读）
 * @param service GT direct 服务；nullptr = 门关（收单时已拒，这里兜并发）
 * @param tMax 射线远界（= `Camera::farPlane`，与探针/烘焙同源）
 * @param frameCounter 当前帧计数（回包回显）
 */
export void rpcSettleGtDirect(GtDirectSession& session, ReadbackSession& readback,
	const GtDirectService* service, float tMax, uint32_t frameCounter) {
	if (!session.pending)
		return;
	auto responder = std::move(*session.pending);
	session.pending.reset();
	if (!service || !service->available || service->pixel == nullptr) {
		rpcReject(responder, 400,
			"/gt-direct unavailable: rtgi.reference is off or RtGtPixel was not constructed");
		return;
	}
	if (!readback.cached) {
		rpcReject(responder, 400, "call /readback first");
		return;
	}
	const glm::dvec3 renderOrigin{readback.renderOrigin[0], readback.renderOrigin[1],
		readback.renderOrigin[2]};
	auto input = decodeGtPixelInput(readback.positionPayload, readback.normalPayload,
		readback.width, readback.height, renderOrigin, service->rtOrigin, tMax);
	if (!input) {
		rpcReject(responder, 500, input.error().message);
		return;
	}
	auto stats = service->pixel->run(*input);
	if (!stats) {
		rpcReject(responder, 500, stats.error().message);
		return;
	}
	// 🔴 debug-only（门 rtgi.direct_gt）：run 成功后**同帧边界**把 out buffer 拷进 direct-GT
	// 屏幕纹理（light.frag binding 47 的采样源）。两个失效分开：纹理没建（非 deferred 装配）
	// = 回包 `directGtInstalled=false`（不是错误，门本来没有消费者）；拷贝失败 = 500 且消息
	// 明写文件已落盘（否则客户端拿着 200 以为下一帧就是真 GT 臂 = 2AFC 混源）。
	auto installed = service->pixel->installDirectGt();
	if (!installed) {
		rpcReject(responder, 500,
			"gt file written; direct-GT texture copy failed: " + installed.error().message);
		return;
	}
	responder.resolve(200, rpcOk({{"ok", true},
		{"frame", frameCounter},
		{"width", readback.width},
		{"height", readback.height},
		{"pixels", stats->pixels},
		{"file", stats->file},
		{"directGtInstalled", *installed}}).body.dump());
}

}  // namespace Knodax
