module;

/**
 * sim_clock —— 每帧模拟调度的**唯一解析层**（确定性议题二 T1b-1，rlbase 纯函数）。
 *
 * ## 这条缝是什么
 *
 * 输入 = 一枚时钟状态 + 一份 SimTuning + 本帧墙钟 dt；输出 = 一张 SimStepPlan
 * （本帧执行完后的步号、跑几步、丢几步）。不认识 entt / Jolt / SDL / VkDevice：
 * 物理桥今天把 float 累积器藏在 C ABI 里，于是「每帧跑几步」既测不到也记不下来。
 * 本模块把它搬进 rlbase —— 调度是**策略 + 纯计算**，执行（Jolt 的 system.Update）
 * 才归物理桥，两者失效形态不同轴：这里错了是步号/丢步记账错，桥错了是位姿错。
 *
 * ## realtime 复刻口径（逐字，不许"顺手优化"）
 *
 * `physics_jolt_bridge.cpp::rglPhysicsWorldStep` 今天的算法原样搬来，float 域、运算序不变：
 *   dt = min(dtSeconds, tuning.frameDeltaClampSeconds)；若 dt <= 0 = 0 步；
 *   acc += dt；while (acc >= fixedStep && steps < maxSubSteps) { acc -= fixedStep; ++steps; }
 *   若 steps == maxSubSteps && acc >= fixedStep：dropped = floor(acc / fixedStep)、acc = 0
 *   （今天"超限清零"的语义：剩余整步直接丢，不留到下一帧）；
 *   stepIndex += steps，droppedTicks += dropped。
 * `dropped` 只记**整步**：被清掉的是 acc 里放得下几个 fixedStep，不是被清掉的秒数。
 * **注意**：换成 double 累加或改写循环条件都会改末位，因此会动实时档的物理落点。
 *
 * ## deterministic 语义
 *
 * 每帧恰好 1 步，不读 dt、不碰 accumulator、不丢步。QA 的 velocity / light_orbit /
 * motion= 刚体判据都是按帧写的，1 tick/帧保住旧语义（设计 §2 T1b-1）。
 *
 * ## 变异红线
 *
 * M1 deterministic 分支改成 0 步 → `test_sim_clock` 的「连续 10 帧 steps 恒 1」红；
 * M2 realtime 忽略 maxSubSteps（恒 4） → 「上限 1 vs 4」红；
 * M3 stepIndex 从 1 起 / 返回前多自增 → 「首帧 = 1」与「连续 10 帧 1..10」红。
 */
export module sim_clock;

import rlstd;       // uint32_t / uint64_t / std::min / std::floor
import sim_config;  // SimTuning / SimMode（调度参数的唯一来源）

namespace RGL {

/** 调度器状态：由帧循环持有，唯一写者 = advanceSim。 */
export struct SimClockState {
	float accumulator = 0.0f;      ///< realtime 专用；deterministic 分支不读也不写
	uint64_t stepIndex = 0;        ///< 已完成步数（u64，长会话不回绕）
	uint64_t droppedTicks = 0;     ///< 累计丢掉的整步（诊断；deterministic 恒 0）
};

/** 本帧调度结果：stepIndex = 本帧执行完后的已步数。 */
export struct SimStepPlan {
	uint64_t stepIndex;            ///< 本帧执行完后的已步数（首帧 1 步 ⇒ 1）
	uint32_t stepsThisFrame;       ///< 本帧交给物理执行的固定步数
	uint32_t droppedThisFrame;     ///< 本帧丢掉的整步（realtime 超上限才非 0）
};

/**
 * 解析本帧该跑几步并发步号。
 * @param state  帧循环持有的调度状态（唯一写者）
 * @param tuning sim.lua 解析结果（mode / fixed_hz / max_sub_steps / clamp）
 * @param dtSeconds 本帧墙钟间隔（deterministic 忽略；realtime 再按 clamp 限一次）
 * @return 本帧步号与步数（物理只消费 stepsThisFrame）
 */
export SimStepPlan advanceSim(SimClockState& state, const SimTuning& tuning, float dtSeconds) {
	if (tuning.mode == SimMode::deterministic) {
		state.stepIndex += 1u;
		return SimStepPlan{state.stepIndex, 1u, 0u};
	}

	// realtime：负 / 零 dt 直接 0 步（与旧桥首行 dt <= 0 早退逐字同）
	if (!(dtSeconds > 0.0f))
		return SimStepPlan{state.stepIndex, 0u, 0u};

	const float step = tuning.fixedStepSeconds();
	const float dt = std::min(dtSeconds, tuning.frameDeltaClampSeconds);
	state.accumulator += dt;
	uint32_t steps = 0u;
	while (state.accumulator >= step && steps < tuning.maxSubSteps) {
		state.accumulator -= step;
		++steps;
	}
	uint32_t dropped = 0u;
	if (steps == tuning.maxSubSteps && state.accumulator >= step) {
		dropped = static_cast<uint32_t>(std::floor(state.accumulator / step));
		state.accumulator = 0.0f;  // 超限清零（旧桥语义）
	}
	state.stepIndex += steps;
	state.droppedTicks += dropped;
	return SimStepPlan{state.stepIndex, steps, dropped};
}

}  // namespace RGL
