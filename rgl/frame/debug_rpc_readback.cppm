module;
#include <entt/entt.hpp>      // registry.ctx() 取 RenderOrigin / Camera
#include <glm/glm.hpp>        // glm::degrees（fov 弧度 → 度）
#include <nlohmann/json.hpp>  // 请求体字段 + 回包拼装（第三方头，不受 GMF STL 白名单约束）
export module debug_rpc_readback;

import rlstd;
import debug_rpc;              // RpcResponder
import debug_rpc_payload;      // rpcOk / rpcReject / rpcFail（应答形状闸）
import debug_rpc_capabilities; // rpcStatusForCaptureFailure（失败类别 → 状态码）
import rpc_schema_generated;   // rpc_field::readback
import vk_renderer;            // Renderer（raw 帧捕获 + 落盘）
import capture_sink;              // RawCaptureMeta / writeRawCapture
import raw_image;              // kRawReadbackAttachments（唯一附件名单）
import scene_context;          // RenderOrigin
import camera;                 // Camera

// /readback 的会话状态与两个跨帧步骤。
//
// ## 为什么从 debug_rpc_exec_impl 拆出来
//
// 本端点要同时碰「帧捕获（Renderer）」「相机/渲染原点（registry ctx）」「落盘（截图落盘模块）」
// 与「协议（schema 生成物）」，四种职责的代码全塞进分发宿主会把它的代码行数顶过 500 红线。
// 拆的判据不是行数而是**生命周期**：这里的状态（pendingReadback + dir/prefix）只在
// 「收单 → 下个帧边界结算」之间活着，与分发宿主里那批常驻状态（frame / passToggle /
// decorate session）不同寿命，单独立一处才不会让"哪个状态跨几帧"变成要通读 900 行才答得出的问题。
//
// ## 与 /shot、/shotburst 三方互斥
//
// 三者抢同一个 FrameCapturer 回读槽（单 staging + 单 inFlight fence）。同时挂两种采集
// 会让其中一方拿到另一方的产物；静默排队则会让客户端拿到错帧的图。任一在途都 409，
// 文案点名谁在途——客户端据此决定等谁。

namespace RGL {

/** /readback 的跨帧会话状态（登记一次、帧边界结算一次）。 */
export struct ReadbackSession {
	std::optional<RpcResponder> pending;  ///< 在途请求（兑现后清）
	std::string dir;                      ///< 输出目录（相对 CWD）
	std::string prefix = "raw_";          ///< 文件名前缀

	// ── `/gt-direct` 的输入缓存（最近一次成功 /readback 的产物）──
	std::vector<uint8_t> positionPayload;  ///< gbuffer_position payload（去 64B 容器头）
	std::vector<uint8_t> normalPayload;    ///< gbuffer_normal payload（去 64B 容器头）
	uint32_t width = 0;                    ///< 捕获宽
	uint32_t height = 0;                   ///< 捕获高
	std::array<double, 3> renderOrigin{};  ///< 那一帧的渲染原点（绝对层）
	bool cached = false;                   ///< true = 上述缓存可用（`/gt-direct` 的前置）
};

/** @return true = 已有一条 /readback 在途。 */
export bool rpcReadbackPending(const ReadbackSession& session) {
	return session.pending.has_value();
}

/**
 * 供 /shot、/shotburst 的互斥检查调用：在途则 409 并返回 true。
 * @param session readback 会话
 * @param responder 要拒绝的请求句柄
 * @return true = 已拒绝（调用方直接 return）
 */
export bool rpcRejectIfReadbackPending(const ReadbackSession& session,
	const RpcResponder& responder) {
	if (!session.pending)
		return false;
	rpcReject(responder, 409, "a /readback is still pending");
	return true;
}

/**
 * POST /readback：登记同帧原始多附件回读（应答跨帧兑现）。
 *
 * 名单 = `kRawReadbackCandidates`（固定三项 + 末尾**条件追加**的 DDGI 辐照度），
 * **不接受自定义附件名**：manifest 的 `attachments` 顺序契约要能当判据用，允许自定义名单
 * 就等于允许顺序失去确定含义。追加与否由**编译后的图**决定（工厂 3 项、DDGI 门开 4 项），
 * 客户端不参与 ⟹ 「前三项的下标与顺序」在任何配置下都是稳定判据。
 * @param session 会话（写入 pending/dir/prefix）
 * @param shotPending /shot 在途
 * @param burstPending /shotburst 在途
 * @param body 已过形状校验的请求体（dir 必填非空、prefix? 字符串）
 * @param responder 跨帧响应句柄
 * @param renderer 执行器（挂 raw 帧捕获请求）
 */
export void rpcHandleReadback(ReadbackSession& session, bool shotPending,
	bool burstPending, const nlohmann::json& body, RpcResponder responder,
	Renderer& renderer) {
	if (shotPending) {
		rpcReject(responder, 409, "a /shot is still pending");
		return;
	}
	if (burstPending) {
		rpcReject(responder, 409, "a /shotburst is still pending");
		return;
	}
	if (session.pending) {
		rpcReject(responder, 409, "another /readback is still pending");
		return;
	}
	// 交**候选**四项：不在图里的那一项（工厂配置下的 `ddgi_irradiance`）由 capture 层按图事实
	// 过滤掉 ⟹ 工厂仍回 3 项、DDGI 门开回 4 项，本端点不必知道门的状态（门的真相只有一份，
	// 住编译后的图里）。
	renderer.requestRawFrameCapture(kRawReadbackCandidates);
	session.dir = body.at(rpc_field::readback::dir).get<std::string>();
	session.prefix = "raw_";
	if (body.contains(rpc_field::readback::prefix))
		session.prefix = body.at(rpc_field::readback::prefix).get<std::string>();
	session.pending = std::move(responder);
}

/**
 * /readback 帧边界结算：原始产物就绪 → .bin + PNG + manifest → 兑现响应。
 *
 * 两种「未就绪」分开处置（与 /shot 同构）：失败通道立即 400/404（回读源注定不存在，
 * 重试不收敛）；暂时无产物（acquire 跳帧）保持 pending 下帧重试。
 * `frame = frameCounter - 1`：钩子计数已 +1，产物是上一帧 drawFrame 画的。
 * @param session 会话（在途才动作）
 * @param registry 场景 registry（RenderOrigin / Camera 的来源）
 * @param renderer 执行器（takeRawFrameCapture + 写盘）
 * @param frameCounter 帧首钩子里的帧计数（已 +1）
 */
export void rpcSettleReadback(ReadbackSession& session, entt::registry& registry,
	Renderer& renderer, uint32_t frameCounter) {
	if (!session.pending)
		return;
	if (renderer.hasFrameCaptureFailure()) {
		const auto why = renderer.takeFrameCaptureFailure();
		auto responder = std::move(*session.pending);
		session.pending.reset();
		rpcReject(responder, why ? rpcStatusForCaptureFailure(why->kind) : 500,
		          why ? std::move(why->message) : std::string("frame capture source unavailable"));
		return;
	}
	if (!renderer.hasRawFrameCapture())
		return;  // acquire 跳帧：请求保持 pending，下个帧边界重试
	auto responder = std::move(*session.pending);
	session.pending.reset();
	const auto& origin = registry.ctx().get<RenderOrigin>();
	const auto& cam = registry.ctx().get<Camera>();
	RawCaptureMeta meta;
	meta.dir = session.dir;
	meta.prefix = session.prefix;
	meta.renderOrigin = {origin.position.x, origin.position.y, origin.position.z};
	meta.cameraPosition = {cam.position.x, cam.position.y, cam.position.z};
	meta.cameraTarget = {cam.target.x, cam.target.y, cam.target.z};
	meta.cameraFovDegrees = glm::degrees(static_cast<double>(cam.fov));
	meta.frame = frameCounter - 1;  // 产物 = 上一帧 drawFrame 画的（同 /shotburst 的落帧口径）
	auto out = writeRawCapture(renderer, meta);
	if (!out) {
		rpcReject(responder, 500, out.error().message);
		return;
	}
	// 缓存像素几何给 `/gt-direct`（同一帧的渲染原点 + position/normal payload）。失败不成缓存：
	// 没有几何就不是"可用的前置"，`/gt-direct` 据此回 400 而不是拿半份数据去追。
	session.positionPayload = std::move(out->positionPayload);
	session.normalPayload = std::move(out->normalPayload);
	session.width = out->width;
	session.height = out->height;
	session.renderOrigin = meta.renderOrigin;
	session.cached = !session.positionPayload.empty() && !session.normalPayload.empty() &&
		session.width > 0u && session.height > 0u;
	responder.resolve(200, rpcOk({{"ok", true},
		{"frame", static_cast<uint32_t>(meta.frame)},
		{"files", out->files}, {"pngs", out->pngs}, {"manifest", out->manifest}}).body.dump());
}

}  // namespace RGL
