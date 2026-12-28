module;
#include <SDL3/SDL.h>       // SDL_GetTicksNS（FrameStatsTracker 帧尾时刻）
#include <entt/entt.hpp>    // registry（诊断只读它，不参与画什么）
export module ecs:frame_diag;

/**
 * ecs:frame_diag —— 帧循环里的**帧时间统计旁路**（批 14.3 自 :impl 拆出）
 *
 * 职责边界（为什么这个 struct 不跟 system 待在一起）：
 * - `:impl` = **system 语义**：camera / origin / animation / bounds / projection / taa / renderlist
 *   与 resize 处理——它们决定"这一帧画什么"。
 * - 本分区 = **观测旁路**：帧时间统计。由诊断门控制、默认关 = 早退零开销，且
 *   **不参与本帧画什么的决策**（只读时钟）。
 *
 * 为什么单独拆而不是留在 :impl：批 14.3 给渲染网格引入 render extent 后 :impl 已顶到文件
 * 长度红线；观测旁路与 system 语义的**变更频率和评审关注点都不同**，分开后各自的 diff 更干净。
 *
 * 可见性：本分区是 `ecs` 的**接口分区**，struct 用 `export` 只为让 `:impl` 看见；
 * 主接口 `ecs` 不 `export import` 本分区 ⟹ 模块外不可见（等价于原来的匿名命名空间）。
 */

import kdxstd;
import kdxlogger;
import scene_context;  // SceneLightClock（帧号钟对账读数，只读）

namespace Knodax {

/** 帧时间统计（diagnostics.frame_stats = N：每 N 帧一行 avg/min/max，0 = 关）：
 * 帧循环整周期（input+systems+drawFrame），headless 无 present 限帧时 ≈ GPU/提交吞吐。 */
export struct FrameStatsTracker {
	/** 打印周期 N（0 = 关闭）。 */
	uint32_t n;
	/** 上一帧帧尾时刻（ns；0 = 首帧只记起点、不累积）。 */
	uint64_t prevNs = 0;
	/** 本周期帧时长累加（ms）。 */
	double sumMs = 0.0;
	/** 本周期最小帧时长（ms）。 */
	double minMs = 1e30;
	/** 本周期最大帧时长（ms）。 */
	double maxMs = 0.0;
	/** 本周期已累积帧数（达 N 打印并清零）。 */
	uint32_t count = 0;

	/** 帧尾调用：累积本帧整周期；周期满 N 帧打一行 avg/min/max 并复位。 */
	void tick() {
		if (n == 0) {
			return;
		}
		const uint64_t nowNs = SDL_GetTicksNS();  // 帧尾 = 本帧整周期终点
		if (prevNs != 0) {
			const double ms = static_cast<double>(nowNs - prevNs) / 1'000'000.0;
			sumMs += ms;
			++count;
			minMs = std::min(minMs, ms);
			maxMs = std::max(maxMs, ms);
		}
		prevNs = nowNs;
		if (count >= n) {
			if (auto logger = KDXLogger::getInstance())
				logger->info("frame stats: avg={:.3f}ms min={:.3f} max={:.3f} ({} 帧)",
					sumMs / count, minMs, maxMs, count);
			sumMs = 0.0;
			count = 0;
			minMs = 1e30;
			maxMs = 0.0;
		}
	}
};

/**
 * 帧号钟对账诊断（每 60 帧一行「引擎帧号 ↔ 光照帧号钟」，diagnostics.frame_stats > 0 才打）。
 *
 * 从 `ecs:impl` 搬来的判据 = **观测旁路 vs system 语义**：它只读 registry 里的时钟，
 * 不决定这一帧画什么，与本分区的 FrameStatsTracker 同族（都在帧尾/帧首打诊断行）。
 * 触发点 = ecs_impl 的帧循环；搬走它给 :impl 留出行数余量（债-215 加帧循环 tick 后
 * 实测 501/500 贴线，按职责拆而不是压注释）。为什么要这条标定 → 在飞帧_plan §3.3.2。
 */
export void logFrameClock(entt::registry& rg, uint64_t frame, bool enabled) {
	if (!enabled || frame % 60u != 0u)
		return;
	const auto* lightClock = rg.ctx().find<SceneLightClock>();
	auto* clockLogger = KDXLogger::getInstance();
	if (clockLogger && lightClock)
		clockLogger->info("frame clock: engine frame {} / light clock {}", frame,
			lightClock->stepIndex);
}
}  // namespace Knodax
