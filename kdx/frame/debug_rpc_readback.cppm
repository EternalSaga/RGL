module;
export module debug_rpc_readback;
import kdxentt;
import kdxglm;
import kdxxjson;

import kdxstd;
import debug_rpc_burst;        // resolveFrameAnchor（绝对帧号裁决的唯一实现，与 /shotburst 共用）
import debug_rpc;              // RpcResponder
import debug_rpc_payload;      // rpcOk / rpcReject / rpcFail（应答形状闸）
import debug_rpc_capabilities; // rpcStatusForCaptureFailure（失败类别 → 状态码）
import rpc_schema_generated;   // rpc_field::readback
import vk_renderer;            // Renderer（raw 帧捕获 + 落盘）
import capture_sink;              // RawCaptureMeta / writeRawCapture
import raw_image;              // kRawReadbackAttachments（唯一附件名单）
import scene_context;          // RenderOrigin / SceneLightClock
import camera;                 // Camera
import sim_hash;               // simStateHash（产物帧模拟状态摘要，只读 registry）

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
//
// ## 绝对帧号锚（债-199 第二半，与 /shotburst 同语义）
//
// `start_frame` 不给 = 现行为逐字不变（收单当帧登记回读、下个帧边界结算，落帧随墙钟）。
// 给了 = 帧首钩子等到绝对帧 N 才登记回读，于是产物帧号（= 回包/manifest 的 `frame`）恒等于
// N。锚已过 = 409 点名，绝不静默退回相对；锚帧被 acquire 跳帧 = 500 响亮拒，绝不交下一帧
// 冒充。判据本体在 `debug_rpc_burst::resolveFrameAnchor`（中性共享），这里只管会话状态。
// 引擎侧没有单测：锚点落帧由 `just regress raw` 真实采集的 `manifest.frame` 自证。
//
// ## 模拟状态摘要（T1b-2a）
//
// 结算时顺手把 `stepIndex`（SceneLightClock，缺 = 0）与 `simStateHash` 写进 manifest，
// 供回放对账「同一模拟状态」；不动 `/readback` 回包字段（manifest 路径已够），
// `/shot` 本轮也不加字段（避免 RPC schema + 反射契约变更）。

namespace Knodax {

/** /readback 的跨帧会话状态（登记一次、帧边界结算一次）。 */
export struct ReadbackSession {
	std::optional<RpcResponder> pending;  ///< 在途请求（兑现后清）
	std::string dir;                      ///< 输出目录（相对 CWD）
	std::string prefix = "raw_";          ///< 文件名前缀
	// ── 绝对帧号锚（0 = 无锚，现行为）──
	uint32_t anchor = 0;                  ///< 请求的绝对帧号（回包自证：manifest.frame 必须等于它）
	uint32_t armedAnchor = 0;             ///< >0 = 帧首钩子继续等，到这一帧才登记回读
	std::vector<std::string> captureNames;  ///< 延后登记用的附件名单（string_view 不能跨调用存）
	// ── dev-only 连续多帧原始回读（`frames`，缺省 1 = 单帧现行为逐字不变）──
	uint32_t framesTotal = 1;              ///< 本批总帧数
	uint32_t framesRemaining = 0;          ///< 还差几帧（0 = 本批已收完/未在途）
	uint32_t framesDone = 0;               ///< 已落盘帧数（锚点自证只在首帧查）
	nlohmann::json framesOutput = nlohmann::json::array();  ///< frames>1 时逐帧条目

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

namespace {

/**
 * 阶段 1B：把产物帧 manifest 需要的**状态事实**从 registry 读进 RawCaptureMeta
 * （相机姿态/模式/up + ViewProjection 的 view/未抖 proj/jitter/near/far + SceneEnv 的
 * exposure/固定 frameTimeDelta）。抽成 helper 是因为直接塞进 `rpcSettleReadback` 会让
 * 它认知复杂度顶过 15 红线（实测 27）；这里只读 ctx、不碰捕获/落盘/协议。
 * @param registry 场景 registry（产物帧的 systems 产物）
 * @param meta 写目标（其余字段由调用方填）
 */
void fillReadbackStateFacts(entt::registry& registry, RawCaptureMeta& meta) {
	meta.cameraMode = registry.ctx().get<Camera>().mode == CameraMode::Fps ? "fps" : "trackball";
	const auto& cam = registry.ctx().get<Camera>();
	meta.cameraUp = {cam.up.x, cam.up.y, cam.up.z};
	meta.cameraYawDegrees = glm::degrees(static_cast<double>(cam.yaw));
	meta.cameraPitchDegrees = glm::degrees(static_cast<double>(cam.pitch));
	if (const auto* vp = registry.ctx().find<ViewProjection>()) {
		for (int c = 0; c < 4; ++c)
			for (int r = 0; r < 4; ++r) {
				meta.viewMatrix[static_cast<size_t>(c * 4 + r)] = vp->view[c][r];
				meta.projMatrix[static_cast<size_t>(c * 4 + r)] = vp->projUnjittered[c][r];
			}
		meta.nearPlane = vp->nearPlane;
		meta.farPlane = vp->farPlane;
		meta.jitterPx = {vp->jitterPx.x, vp->jitterPx.y};
	}
	if (const auto* env = registry.ctx().find<SceneEnv>()) {
		meta.exposure = env->exposure;
		meta.frameTimeDeltaMs = env->fsrFixedFrameTimeMs > 0.0f ? env->fsrFixedFrameTimeMs : -1.0;
	}
}

/** 用会话存的附件名单挂一次帧内 raw 回读（首帧 / 锚点帧 / 多帧续拍共用一份）。 */
void requestReadbackCapture(const ReadbackSession& session, Renderer& renderer) {
	std::vector<std::string_view> views;
	views.reserve(session.captureNames.size());
	for (const auto& name : session.captureNames)
		views.push_back(name);
	renderer.requestRawFrameCapture(views);
}

/** 清掉多帧批次状态（成功收口 / 任一失败出口都走它，防止残留状态毒化下一次请求）。 */
void resetReadbackBatch(ReadbackSession& session) {
	session.framesTotal = 1u;
	session.framesRemaining = 0u;
	session.framesDone = 0u;
	session.framesOutput = nlohmann::json::array();
}

}  // namespace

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
 * 名单 = `kRawReadbackCandidates`（固定三项）；请求给了 `attachments` 时把点名的 debug
 * 附件**追加在它后面**（`rpcParseReadbackAttachments`）。
 * 🔴 「追加在末尾、固定三项下标不动」是本端点能被当判据用的前提（`imgqa readback` 的 J1
 * 按前三项定位字节），所以这里没有"整份名单由客户端给"的口子；能点名的只有
 * `kRawReadbackOptionalAttachments` 那几枚，理由（白名单管语义不管能力）在 raw_image 头注。
 * @param session 会话（写入 pending/dir/prefix）
 * @param shotPending /shot 在途
 * @param burstPending /shotburst 在途
 * @param body 已过形状校验的请求体（dir 必填非空、prefix? / attachments? / start_frame? 见上）
 * @param responder 跨帧响应句柄
 * @param renderer 执行器（挂 raw 帧捕获请求）
 * @param frameNow 帧首钩子里的当前帧号（直接给裁决函数判"锚已过 = 409"；不传就没有绝对锚）
 */
export void rpcHandleReadback(ReadbackSession& session, bool shotPending,
	bool burstPending, const nlohmann::json& body, RpcResponder responder,
	Renderer& renderer, uint32_t frameNow) {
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
	// 绝对帧号锚（0 = 缺省 = 现行为）。判据函数只认运行期帧号，形状（整数、[1, 2^32)）
	// 已由 schema 生成表验过，这里取值即可；锚已过响亮拒，**绝不**改成"下一帧"再交图。
	const uint32_t startFrame = body.contains(rpc_field::readback::start_frame)
		? static_cast<uint32_t>(body.at(rpc_field::readback::start_frame).get<int64_t>())
		: 0u;
	const uint32_t frames = body.contains(rpc_field::readback::frames)
		? static_cast<uint32_t>(body.at(rpc_field::readback::frames).get<int64_t>())
		: 1u;
	uint32_t armed = 0;
	if (auto err = resolveFrameAnchor(frameNow, startFrame, armed, "readback"); !err.empty()) {
		rpcReject(responder, 409, std::move(err));
		return;
	}
	session.anchor = startFrame;
	session.armedAnchor = armed;
	session.captureNames = std::move(names);
	session.framesTotal = frames;
	session.framesRemaining = frames;
	session.framesDone = 0u;
	session.framesOutput = nlohmann::json::array();
	// 交**候选**全量（固定三项 + 点名的 debug 附件）。点名的 debug 附件**不放宽**：图里没有
	// = unresolved ⟹ 404 点名。
	// armedAnchor > 0 = 锚未到：这里**不登记**，帧首钩子等到锚点帧才登记（与 /shotburst 同拍）。
	if (armed == 0)
		requestReadbackCapture(session, renderer);
	session.dir = body.at(rpc_field::readback::dir).get<std::string>();
	session.prefix = "raw_";
	if (body.contains(rpc_field::readback::prefix))
		session.prefix = body.at(rpc_field::readback::prefix).get<std::string>();
	session.pending = std::move(responder);
}

namespace {

/** 锚点门的两个出口：proceed = 继续走通用结算；hold = 本次不写盘（等锚 / 已响亮拒）。 */
enum class AnchorGate { proceed, hold };

/**
 * 锚点专属结算：等待期不登记回读、到锚点帧才登记、落帧不符响亮拒。
 *
 * 为什么从 `rpcSettleReadback` 拆出来：这一段只管"什么时候才允许看产物"（生命周期 = 锚点
 * 等待），与后面"产物怎么落盘"是两件事；合在一个函数里认知复杂度顶破 15 红线（实测 21），
 * 拆开后两侧都只做一件事。
 */
AnchorGate settleReadbackAnchor(ReadbackSession& session, Renderer& renderer,
	uint32_t frameCounter, uint32_t productFrame) {
	if (session.armedAnchor != 0) {
		// frameCounter = 帧首钩子已 +1 的帧号：**本帧**即将 drawFrame 的帧；
		// productFrame = 上一帧刚画的产物。与"acquire 跳帧就保持 pending"同构，这里多一层
		// 锚点门：上一帧还没到锚点就继续等（零 GPU 成本）；恰在锚点帧才登记本帧回读，
		// 于是下个边界的产物帧号恰等于锚点（回包/manifest 的 `frame` = 锚，客户端可自证）。
		if (productFrame < session.armedAnchor) {
			if (frameCounter == session.armedAnchor) {
				requestReadbackCapture(session, renderer);
				session.armedAnchor = 0;
			}
			return AnchorGate::hold;
		}
		// 越过锚点仍在等 = 锚帧被 acquire 跳帧吃掉。响亮拒，**绝不**拿下一帧的产物冒充锚帧。
		auto responder = std::move(*session.pending);
		session.pending.reset();
		rpcReject(responder, 500, "start_frame " + std::to_string(session.anchor)
			+ " was skipped (frame " + std::to_string(frameCounter)
			+ ") — readback 锚点是绝对帧号：不会静默改交下一帧的产物");
		return AnchorGate::hold;
	}
	if (session.anchor != 0 && session.framesDone == 0u && productFrame != session.anchor) {
		// 二次自证：登记在锚帧、产物却不是锚帧（锚帧 acquire 跳帧后抓到了下一帧）⟹ 宁可
		// 500，也不交一份"frame 与请求不符"的 manifest 让 rawdiff 拿它当同落帧证据。
		auto responder = std::move(*session.pending);
		session.pending.reset();
		rpcReject(responder, 500, "start_frame " + std::to_string(session.anchor)
			+ " 的产物帧号是 " + std::to_string(productFrame)
			+ " — readback 绝不交落帧不符的 raw");
		return AnchorGate::hold;
	}
	return AnchorGate::proceed;
}

}  // namespace

/**
 * /readback 帧边界结算：原始产物就绪 → .bin + PNG + manifest → 兑现响应。
 *
 * 两种「未就绪」分开处置（与 /shot 同构）：失败通道立即 400/404（回读源注定不存在，
 * 重试不收敛）；暂时无产物（acquire 跳帧）保持 pending 下帧重试。
 * `frame = frameCounter - 1`：钩子计数已 +1，产物是上一帧 drawFrame 画的。
 * 带 `start_frame` 时先过锚点门（见函数体）：未到锚不登记、到锚才登记，故产物帧号 = 锚点。
 * @param session 会话（在途才动作）
 * @param registry 场景 registry（RenderOrigin / Camera 的来源）
 * @param renderer 执行器（takeRawFrameCapture + 写盘）
 * @param frameCounter 帧首钩子里的帧计数（已 +1）
 */
export void rpcSettleReadback(ReadbackSession& session, entt::registry& registry,
	Renderer& renderer, uint32_t frameCounter) {
	if (!session.pending)
		return;
	const uint32_t productFrame = frameCounter - 1;  // 产物 = 上一帧 drawFrame 画的
	if (settleReadbackAnchor(session, renderer, frameCounter, productFrame) == AnchorGate::hold)
		return;
	if (renderer.hasFrameCaptureFailure()) {
		const auto why = renderer.takeFrameCaptureFailure();
		auto responder = std::move(*session.pending);
		session.pending.reset();
		resetReadbackBatch(session);
		rpcReject(responder, why ? rpcStatusForCaptureFailure(why->kind) : 500,
		          why ? std::move(why->message) : std::string("frame capture source unavailable"));
		return;
	}
	if (!renderer.hasRawFrameCapture())
		return;  // acquire 跳帧：请求保持 pending，下个帧边界重试
	const auto& origin = registry.ctx().get<RenderOrigin>();
	const auto& cam = registry.ctx().get<Camera>();
	RawCaptureMeta meta;
	meta.dir = session.dir;
	if (session.framesTotal > 1u)
		meta.dir += "/f" + std::to_string(productFrame);  // 多帧逐帧一个子目录（manifest 不互覆盖）
	meta.prefix = session.prefix;
	meta.renderOrigin = {origin.position.value.x, origin.position.value.y, origin.position.value.z};
	meta.cameraPosition = {cam.position.x, cam.position.y, cam.position.z};
	meta.cameraTarget = {cam.target.x, cam.target.y, cam.target.z};
	meta.cameraFovDegrees = glm::degrees(static_cast<double>(cam.fov));
	// 阶段 1B 状态事实（相机姿态/ViewProjection/exposure/固定 frameTimeDelta）另起 helper。
	fillReadbackStateFacts(registry, meta);
	meta.frame = productFrame;  // 产物 = 上一帧 drawFrame 画的（同 /shotburst 的落帧口径）
	// 产物帧 = 上一帧 drawFrame；本函数是**帧首钩子**结算，registry 仍是那一帧 systems 的产物
	// （下一帧的 camera / animation 尚未跑），所以此刻读到的步号与变换/灯位正对应 manifest.frame。
	// find 而不是 get：某些嵌入调用 / 单测没装 SceneLightClock，缺失按 0，不抛。
	const auto* lightClock = registry.ctx().find<SceneLightClock>();
	meta.stepIndex = lightClock ? lightClock->stepIndex : 0ull;
	meta.simHash = simStateHash(registry, meta.stepIndex);
	auto out = writeRawCapture(renderer, meta);
	if (!out) {
		auto responder = std::move(*session.pending);
		session.pending.reset();
		resetReadbackBatch(session);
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
	if (session.framesTotal > 1u) {
		session.framesOutput.push_back({{"frame", static_cast<uint32_t>(meta.frame)},
			{"files", out->files}, {"pngs", out->pngs}, {"manifest", out->manifest}});
	}
	++session.framesDone;
	--session.framesRemaining;
	if (session.framesRemaining > 0u) {
		// 本钩子先于 drawFrame ⟹ 立刻登记下一帧回读，产物落在紧邻的下一帧（连续，不跨 HTTP）。
		requestReadbackCapture(session, renderer);
		return;
	}
	auto responder = std::move(*session.pending);
	session.pending.reset();
	auto body = rpcOk({{"ok", true},
		{"frame", static_cast<uint32_t>(meta.frame)},
		{"files", out->files}, {"pngs", out->pngs}, {"manifest", out->manifest}});
	if (session.framesTotal > 1u)
		body.body["frames"] = session.framesOutput;
	resetReadbackBatch(session);
	responder.resolve(200, body.body.dump());
}

}  // namespace Knodax
