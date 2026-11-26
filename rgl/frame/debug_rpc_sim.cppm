module;
#include <entt/entt.hpp>       // registry.ctx() 查找 SimSchedule / SimControl
#include <nlohmann/json.hpp>   // 协议 JSON（第三方头，不受 GMF STL 白名单约束）

/**
 * debug_rpc_sim —— `/sim/schedule` 只读投影 + `/sim/control` 读写投影（确定性议题二 T1b-2b / T2a）。
 *
 * ## 这条缝是什么（为什么另起模块）
 *
 * 输入只有 registry ctx 里那两枚会话状态（`SimSchedule` 帧循环每帧 push、`SimControl` RPC 编辑），
 * 输出是一份 JSON 回包。既不需要 Renderer、也不碰相机 / 参数页 / 截图会话——与分发宿主
 * `debug_rpc_exec_impl` 的「协议装配 + 跨帧会话编排」不同职责。后者当时 409/500
 * 代码行，继续往里塞端点会贴护栏；按既有先例（`debug_rpc_camera` / `debug_rpc_claim` /
 * `debug_rpc_readback`）把单个端点的投影搬成兄弟模块，缝 = 输入输出类型与失效形态：
 * 这里错了是回包字段名/类型/schema 不一致，宿主错了是帧边界时序。
 *
 * **不**写 /state、/shot、/readback 的任何既有字段；**不**做落盘录制、seek、UI——
 * 本模块只是给 T3 / 编辑器提供录制数据源与会话控制面。字段名与 `rpc_schema.lua` 的
 * `simScheduleEntry` / `simControlState` / `simControlSet.request` 逐字一致（响应面无 C++
 * 消费者，靠 `tools/rpc_endpoints_live.py` 的顶层键集对拍兜底）。
 *
 * u64 的 `stepIndex` / `total` / `droppedTicks` 走 `number` 档：现有词表没有 uint64
 * （schema 里也不打算加），note 已说明消费方按 64 位整数读。
 *
 * ## T2a 控制面
 *
 * `GET /sim/control` 与 `POST /sim/control` 共用一枚状态投影（不写两份拼装）；编辑的纯逻辑
 * 住在 `sim_clock::applySimControl`，本模块只做「JSON → SimControlEdit → 错误转 400」。
 * `step` 与 `paused=false` 的互斥由那一层判，不靠 schema 的 exclusive（两层文案不同轴）。
 * 缺 `SimControl` ctx（帧循环没跑过）= 503。
 */
export module debug_rpc_sim;

import rlstd;              // uint32_t / uint64_t / std::string / std::string_view
import sim_schedule;       // SimSchedule（registry ctx 的调度环）
import sim_clock;          // SimControl / SimControlEdit / applySimControl（T2a 会话控制）
import sim_config;         // simModeName（策略名的唯一拼写来源）
import debug_rpc_payload;  // RpcOutcome / rpcOk / rpcFail
import rpc_schema_generated;  // rpc_field::simControlSet::*（字段名唯一来源）

namespace RGL {

namespace {

/** stepIndex 取调度环最后一条（环空 = 0）；frame 来自装配态，纯观测。 */
uint64_t simControlStepIndex(const SimSchedule* schedule) {
	if (schedule == nullptr)
		return 0u;
	const auto entries = schedule->snapshot();
	return entries.empty() ? 0u : entries.back().stepIndex;
}

/** 状态投影：GET 与 POST 共用一份拼装，绝不各写一份（字段名逐字对照 simControlState）。 */
nlohmann::json simControlStateJson(const SimControl& control,
	const SimSchedule* schedule, uint32_t frame) {
	return nlohmann::json{
		{"frame", frame},
		{"mode", std::string(simModeName(control.mode))},
		{"paused", control.paused},
		{"speed", control.speed},
		{"pendingSteps", control.pendingSteps},
		{"stepIndex", simControlStepIndex(schedule)},
	};
}

/** JSON → 纯编辑值；字段名吃生成物常量（schema 改名 = 本处编译不过）。 */
SimControlEdit simControlEditFromJson(const nlohmann::json& body) {
	SimControlEdit edit;
	if (body.contains(rpc_field::simControlSet::paused))
		edit.paused = body.at(rpc_field::simControlSet::paused).get<bool>();
	if (body.contains(rpc_field::simControlSet::step))
		edit.step = body.at(rpc_field::simControlSet::step).get<uint32_t>();
	if (body.contains(rpc_field::simControlSet::speed))
		edit.speed = body.at(rpc_field::simControlSet::speed).get<float>();
	return edit;
}

}  // namespace

/**
 * GET /sim/schedule：把调度环投影成 RPC 回包（只读，零设备、零 I/O）。
 * @param rg 场景 registry；SimSchedule 由 renderSystem 在循环前按 `sim.mode` emplace
 * @return 200 + `{ok, mode, capacity, total, droppedTicks, entries}`；
 *         环未在 ctx（帧循环没跑过）= 503 + 统一错误体
 */
export RpcOutcome rpcHandleSimSchedule(entt::registry& rg) {
	const auto* schedule = rg.ctx().find<SimSchedule>();
	if (schedule == nullptr)
		return rpcFail(503, "sim schedule not assembled");

	nlohmann::json entries = nlohmann::json::array();
	for (const auto& entry : schedule->snapshot()) {
		entries.push_back(nlohmann::json{
			{"frame", entry.frameId},
			{"stepIndex", entry.stepIndex},
			{"steps", entry.stepsThisFrame},
			{"dropped", entry.droppedThisFrame},
		});
	}
	return rpcOk({
		{"ok", true},
		{"mode", std::string(simModeName(schedule->mode()))},
		{"capacity", SimSchedule::kCapacity},
		{"total", schedule->total()},
		{"droppedTicks", schedule->droppedTicks()},
		{"entries", std::move(entries)},
	});
}

/**
 * GET /sim/control：读会话控制状态（不写项目文件；live 会话唯一真相 = ctx 那枚 SimControl）。
 * @return 200 + `{ok, state}`；缺 SimControl ctx = 503 统一错误体
 */
export RpcOutcome rpcHandleSimControl(entt::registry& rg, uint32_t frame) {
	const auto* control = rg.ctx().find<SimControl>();
	if (control == nullptr)
		return rpcFail(503, "sim control not assembled");
	return rpcOk({
		{"ok", true},
		{"state", simControlStateJson(*control, rg.ctx().find<SimSchedule>(), frame)},
	});
}

/**
 * POST /sim/control：编辑会话控制（paused? / step? / speed?）。
 * 形状（类型 / 区间 / 未知字段）已由 schema 生成的字段表在分发前查；这里只管跨字段语义
 * （step 与 paused=false 互斥、deterministic 拒 speed），错误转 400 统一错误体。
 */
export RpcOutcome rpcHandleSimControlSet(entt::registry& rg, uint32_t frame,
	const nlohmann::json& body) {
	auto* control = rg.ctx().find<SimControl>();
	if (control == nullptr)
		return rpcFail(503, "sim control not assembled");
	const SimControlEdit edit = simControlEditFromJson(body);
	if (const auto err = applySimControl(*control, edit); !err.has_value())
		return rpcFail(400, err.error());
	return rpcOk({
		{"ok", true},
		{"state", simControlStateJson(*control, rg.ctx().find<SimSchedule>(), frame)},
	});
}

}  // namespace RGL
