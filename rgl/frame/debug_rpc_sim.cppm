module;
#include <entt/entt.hpp>       // registry.ctx() 查找 SimSchedule
#include <nlohmann/json.hpp>   // 协议 JSON（第三方头，不受 GMF STL 白名单约束）

/**
 * debug_rpc_sim —— GET /sim/schedule 的**只读投影**（确定性议题二 T1b-2b）。
 *
 * ## 这条缝是什么（为什么另起模块）
 *
 * 输入只有 registry ctx 里那枚 `SimSchedule`（帧循环每帧 push 一次），输出是一份
 * JSON 回包。既不需要 Renderer、也不碰相机 / 参数页 / 截图会话——与分发宿主
 * `debug_rpc_exec_impl` 的「协议装配 + 跨帧会话编排」不同职责。后者当时 409/500
 * 代码行，继续往里塞端点会贴护栏；按既有先例（`debug_rpc_camera` / `debug_rpc_claim` /
 * `debug_rpc_readback`）把单个端点的投影搬成兄弟模块，缝 = 输入输出类型与失效形态：
 * 这里错了是回包字段名/类型/schema 不一致，宿主错了是帧边界时序。
 *
 * **不**写 /state、/shot、/readback 的任何既有字段；**不**做落盘录制、seek、UI——
 * 本端点只是给 T3 / 编辑器提供录制数据源。字段名与 `rpc_schema.lua` 的
 * `simScheduleEntry` / `simSchedule.response` 逐字一致（响应面无 C++ 消费者，靠
 * `tools/rpc_endpoints_live.py` 的顶层键集对拍兜底）。
 *
 * u64 的 `stepIndex` / `total` / `droppedTicks` 走 `number` 档：现有词表没有 uint64
 * （schema 里也不打算加），note 已说明消费方按 64 位整数读。
 */
export module debug_rpc_sim;

import rlstd;              // uint32_t / uint64_t / std::string / std::move
import sim_schedule;       // SimSchedule（registry ctx 的调度环）
import sim_config;         // simModeName（策略名的唯一拼写来源）
import debug_rpc_payload;  // RpcOutcome / rpcOk / rpcErrorJson

namespace RGL {

/**
 * GET /sim/schedule：把调度环投影成 RPC 回包（只读，零设备、零 I/O）。
 * @param rg 场景 registry；SimSchedule 由 renderSystem 在循环前按 `sim.mode` emplace
 * @return 200 + `{ok, mode, capacity, total, droppedTicks, entries}`；
 *         环未在 ctx（帧循环没跑过）= 503 + 统一错误体
 */
export RpcOutcome rpcHandleSimSchedule(entt::registry& rg) {
	const auto* schedule = rg.ctx().find<SimSchedule>();
	if (schedule == nullptr)
		return RpcOutcome{503, rpcErrorJson("sim schedule not assembled")};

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

}  // namespace RGL
