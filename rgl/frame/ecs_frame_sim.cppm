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

import rlstd;
import frame_time;    // FrameTime
import sim_config;    // SimTuning / SimMode / simModeName
import sim_clock;     // SimClockState / SimStepPlan / advanceSim
import rllogger;      // RLLogger

namespace RGL {

/** 丢步日志节流状态（由帧循环持有，本分区是唯一写者）。 */
export struct SimDropLogThrottle {
	bool everLogged = false;
	uint32_t lastFrame = 0u;
};

/**
 * 本帧时间解析的唯一入口：`advanceFrame` 已产出 frameId / 墙钟 dt，这里按策略发步号。
 *
 * - deterministic：dtSeconds 改成固定步（相机/动画走模拟时间），每帧恰好 1 步；
 * - realtime：保留墙钟 dt，步数来自逐字复刻的累积器；超上限的整步限频点名进日志。
 *
 * @param ft       本帧时间（就地补上步号三字段；deterministic 下改 dtSeconds）
 * @param simClock 调度状态（唯一写者 = advanceSim）
 * @param sim      sim.lua 解析结果
 * @param logger   日志（可空 = 静默）
 * @param throttle 限频状态（首次 + 每 600 帧一次）
 */
export inline void resolveFrameSim(FrameTime& ft, SimClockState& simClock,
	const SimTuning& sim, RLLogger* logger, SimDropLogThrottle& throttle) {
	const SimStepPlan plan = advanceSim(simClock, sim, ft.dtSeconds);
	if (sim.mode == SimMode::deterministic)
		ft.dtSeconds = sim.fixedStepSeconds();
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

}  // namespace RGL
