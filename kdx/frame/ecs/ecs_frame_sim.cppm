module;

/**
 * ecs:frame_sim —— 帧循环里的**本帧模拟时间解析 + 丢步记账**（确定性议题二 T1b-1，自 :impl 拆出）
 *
 * ## 这条缝是什么（按职责，不按行数）
 *
 * `:impl` 负责「这一帧画什么」（system 链 + drawFrame 驱动）；本分区只回答
 * 「墙钟样本 → 本帧跑几步、步号几、丢了几步」，并把结果写回同一枚 `FrameTime`。
 * 输入/输出类型与失效形态都不同：这里错了是**记账与调度**（步号/丢步/动画相位基准），
 * `:impl` 错了是画面装配。墙钟采样仍在 `:impl` 的唯一入口，本分区不读任何时钟源。
 *
 * ## 为什么单独拆
 *
 * 加入 `advanceSim` 接线与限频丢步日志后 `renderSystem` 认知复杂度 18 > 15 报红，
 * 而 `ecs_impl.cppm` 当时 499/500 代码行，就地抽 helper 会同时撞两条护栏。
 * 按既有先例（`:frame_diag` / `:frame_input`）抽成**接口分区**：可见性只在 `ecs` 内部，
 * 主接口不 `export import`，模块外不可见（等价于原来的匿名命名空间）。
 *
 * ## 丢步日志限频
 *
 * 首次 + 每 600 帧一次，点名本帧与累计丢步；realtime 超追步上限时才会触发，
 * deterministic 档 `droppedThisFrame` 恒 0，逐帧零日志开销。
 */
export module ecs:frame_sim;

import kdxstd;
import frame_time;    // FrameTime
import sim_config;    // SimTuning / SimMode / simModeName
import sim_clock;     // SimClockState / SimControl / SimStepPlan / advanceSim
import kdxlogger;      // KDXLogger

namespace Knodax {

/** 丢步日志节流状态（由帧循环持有，本分区是唯一写者）。 */
export struct SimDropLogThrottle {
	bool everLogged = false;
	uint32_t lastFrame = 0u;
};

/**
 * 本帧时间解析的唯一入口：`advanceFrame` 已产出 frameId / 墙钟 dt，这里按策略发步号。
 *
 * - T2a：本帧表现层 dt 只有一份来源 —— `plan.dtSeconds`（pause=0 / 单步=固定步 /
 *   deterministic=固定步 / realtime=按 speed 缩放后再夹的 dt）；本分区不再算第二份，
 *   T1b-1 那条「deterministic 覆盖 ft.dtSeconds」的分支已删。
 * - 步数来自逐字复刻的累积器；超上限的整步限频点名进日志。
 *
 * @param ft       本帧时间（就地补上步号三字段 + 表现层 dt）
 * @param simClock 调度状态（唯一写者 = advanceSim）
 * @param sim      sim.lua 解析结果
 * @param simControl 会话控制（registry ctx，唯一写者 = RPC 的 applySimControl）
 * @param logger   日志（可空 = 静默）
 * @param throttle 限频状态（首次 + 每 600 帧一次）
 */
export inline void resolveFrameSim(FrameTime& ft, SimClockState& simClock,
	const SimTuning& sim, SimControl& simControl, KDXLogger* logger,
	SimDropLogThrottle& throttle) {
	const SimStepPlan plan = advanceSim(simClock, sim, simControl, ft.dtSeconds);
	ft.dtSeconds = plan.dtSeconds;
	ft.stepIndex = plan.stepIndex;
	ft.stepsThisFrame = plan.stepsThisFrame;
	ft.droppedThisFrame = plan.droppedThisFrame;
	if (ft.droppedThisFrame == 0u || logger == nullptr)
		return;
	if (throttle.everLogged && ft.frameId - throttle.lastFrame < 600u)
		return;
	logger->warn("sim clock: frame {} dropped {} whole tick(s) this frame "
		"(total {}, mode={}); realtime 追步上限触发，重放需记账",
		ft.frameId, ft.droppedThisFrame, simClock.droppedTicks, simModeName(sim.mode));
	throttle.everLogged = true;
	throttle.lastFrame = ft.frameId;
}

}  // namespace Knodax
