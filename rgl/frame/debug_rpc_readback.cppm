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
 * 把请求体里的 `attachments` 读成名单，并**并进候选名单**（缺省 = 四项逐字不变）。
 *
 * 为什么是一条独立函数而不是一行：这里有两次「类型不对」要分开归因——JSON 里不是数组 / 数组里
 * 某项不是字符串，都是**协议层**的错（400，客户端改请求）；而"名字合法但落盘侧不认识"是
 * **语义层**的错（也 400，但文案要给白名单）。两类合一条文案 = 客户端按文案改错东西。
 * schema 侧那条字段**故意不声明 kind**（数组档不在请求约束语言里，见 rpc_schema.lua 的注释），
 * 所以形状层只保证"这个键被登记过"，逐元素类型必须由这里查——用 `get<std::vector<…>>()`
 * 让 nlohmann 抛，会把一个客户端拼错的类型报成 500。
 * @param body 已过未知字段闸门的请求体
 * @param out 实际要交给 capture 层的名单（固定三项 + 条件项 + 点名项，顺序即落盘顺序）
 * @return 错误文案（空 = 通过）
 */
export std::string rpcParseReadbackAttachments(const nlohmann::json& body,
	std::vector<std::string>& out) {
	std::vector<std::string_view> requested;
	if (body.contains(rpc_field::readback::attachments)) {
		const auto& value = body.at(rpc_field::readback::attachments);
		if (!value.is_array())
			return "rpc: 'attachments' must be an array of attachment names";
		requested.reserve(value.size());
		for (std::size_t i = 0; i < value.size(); ++i) {
			if (!value[i].is_string())
				return "rpc: 'attachments'[" + std::to_string(i) + "] must be a string";
			requested.push_back(value[i].get<std::string_view>());
		}
	}
	auto merged = mergeRawReadbackCandidates(requested);
	if (!merged)
		return merged.error();
	out = std::move(merged).value();
	return {};
}

/**
 * POST /readback：登记同帧原始多附件回读（应答跨帧兑现）。
 *
 * 名单 = `kRawReadbackCandidates`（固定三项 + 末尾**条件追加**的 DDGI 辐照度）；请求给了
 * `attachments` 时把点名的 debug 附件**再追加在它后面**（`rpcParseReadbackAttachments`）。
 * 🔴 「追加在末尾、固定三项下标不动」是本端点能被当判据用的前提（`imgqa readback` 的 J1
 * 按前三项定位字节），所以这里没有"整份名单由客户端给"的口子；能点名的只有
 * `kRawReadbackOptionalAttachments` 那六枚，理由（白名单管语义不管能力）在 raw_image 头注。
 * @param session 会话（写入 pending/dir/prefix）
 * @param shotPending /shot 在途
 * @param burstPending /shotburst 在途
 * @param body 已过形状校验的请求体（dir 必填非空、prefix? / attachments? 见上）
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
	std::vector<std::string> names;
	if (auto why = rpcParseReadbackAttachments(body, names); !why.empty()) {
		rpcReject(responder, 400, std::move(why));
		return;
	}
	// ⚠ `views` 只借 `names` 的字节（requestRawFrameCapture 内部拷成 std::string），所以
	//   两个 vector 都必须活过这一行；把 names 挪进临时作用域就是悬空指针（生命周期红线
	//   里"CreateInfo 的 pNext 必须是类成员"同一类，只是这里短到一行）。
	std::vector<std::string_view> views;
	views.reserve(names.size());
	for (const auto& name : names)
		views.push_back(name);
	// 交**候选**全量：不在图里的那一项（工厂配置下的 `ddgi_irradiance`）由 capture 层按图事实
	// 过滤掉 ⟹ 工厂仍回 3 项、DDGI 门开回 4 项，本端点不必知道门的状态（门的真相只有一份，
	// 住编译后的图里）。点名的 debug 附件**不放宽**：图里没有 = unresolved ⟹ 404 点名。
	renderer.requestRawFrameCapture(views);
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
