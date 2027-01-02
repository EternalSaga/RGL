module;

/**
 * sim_clock —— 每帧模拟调度的**唯一解析层**（确定性议题二 T1b-1 / T2a，kdxbase 纯函数）。
 *
 * ## 这条缝是什么
 *
 * 输入 = 一枚时钟状态 + 一份 SimTuning + 一枚会话控制 + 本帧墙钟 dt；输出 = 一张 SimStepPlan
 * （本帧执行完后的步号、跑几步、丢几步、表现层 dtSeconds）。不认识 entt / Jolt / SDL / VkDevice：
 * 物理桥今天把 float 累积器藏在 C ABI 里，于是「每帧跑几步」既测不到也记不下来。
 * 本模块把它搬进 kdxbase —— 调度是**策略 + 纯计算**，执行（Jolt 的 system.Update）
 * 才归物理桥，两者失效形态不同轴：这里错了是步号/丢步记账错，桥错了是位姿错。
 *
 * ## realtime 复刻口径（逐字，不许"顺手优化"）
 *
 * `physics_jolt_bridge.cpp::kdxPhysicsWorldStep` 今天的算法原样搬来，float 域、运算序不变：
 *   dt = min(dtSeconds * control.speed, tuning.frameDeltaClampSeconds)；若 dt <= 0 = 0 步；
 *   acc += dt；while (acc >= fixedStep && steps < maxSubSteps) { acc -= fixedStep; ++steps; }
 *   若 steps == maxSubSteps && acc >= fixedStep：dropped = floor(acc / fixedStep)、acc = 0
 *   （今天"超限清零"的语义：剩余整步直接丢，不留到下一帧）；
 *   stepIndex += steps，droppedTicks += dropped。
 * `dropped` 只记**整步**：被清掉的是 acc 里放得下几个 fixedStep，不是被清掉的秒数。
 * **注意**：换成 double 累加或改写循环条件都会改末位，因此会动实时档的物理落点。
 * speed 是 T2a 新增的缩放入口，只改喂进累积器的 dt，不动 fixedStep / 上限 / 丢步算式。
 *
 * ## deterministic 语义
 *
 * 每帧恰好 1 步，不读 dt、不碰 accumulator、不丢步。QA 的 velocity / light_orbit /
 * motion= 刚体判据都是按帧写的，1 tick/帧保住旧语义（设计 §2 T1b-1）。
 * T2a：deterministic 不消费 speed（RPC 侧 speed != 1 直接 400），这里也不读它。
 *
 * ## T2a 会话控制（暂停 / 单步 / 倍速）
 *
 * `SimControl` 住 registry ctx，默认 running / 1.0 / 0；它改的是**调度**（0 步/帧、排队单步、
 * 累积器缩放），不改 fixed step。paused 且无排队 = 0 步 + dtSeconds=0（相机 WASD / 动画 / 灯停，
 * 鼠标视角仍事件驱动）；paused 且有排队 = 每帧 1 步、pending--、dtSeconds=固定步；
 * running deterministic = 1 步/帧；running realtime = dtScaled 按累积器。
 * speed <= 0 视为 0 步 / dt=0（不崩）。`applySimControl` 是编辑的纯逻辑（RPC 与测试共用），
 * 会话状态不写项目文件。
 *
 * ## 变异红线
 *
 * M1 deterministic 分支改成 0 步 → `test_sim_clock` 的「连续 10 帧 steps 恒 1」红；
 * M2 realtime 忽略 maxSubSteps（恒 4） → 「上限 1 vs 4」红；
 * M3 stepIndex 从 1 起 / 返回前多自增 → 「首帧 = 1」与「连续 10 帧 1..10」红；
 * M4 paused 不清 pending / step 不置 paused → `test_sim_control` 的恢复与排队用例红；
 * M5 deterministic 不拒绝 speed → `test_sim_control` 的模式拒绝用例红；
 * M6 单步不消费 pending → `test_sim_control` 的队列用例红。
 */
export module sim_clock;

import kdxstd;       // uint32_t / uint64_t / std::min / std::floor / optional / expected / string
import sim_config;  // SimTuning / SimMode（调度参数的唯一来源）

namespace Knodax {

/** 调度器状态：由帧循环持有，唯一写者 = advanceSim。 */
export struct SimClockState {
	float accumulator = 0.0f;      ///< realtime 专用；deterministic 分支不读也不写
	uint64_t stepIndex = 0;        ///< 已完成步数（u64，长会话不回绕）
	uint64_t droppedTicks = 0;     ///< 累计丢掉的整步（诊断；deterministic 恒 0）
};

/**
 * 会话级模拟控制（T2a）：会话状态，不写项目文件。随 registry ctx 存活、唯一实例。
 * 构造收 SimMode 且无默认值：谁被控制、控制的是哪种时钟必须显式。
 */
export struct SimControl {
	bool paused = false;           ///< true = 每帧 0 步（除非有排队单步）
	float speed = 1.0f;            ///< 只 realtime 消费；deterministic 恒视作 1
	uint32_t pendingSteps = 0;     ///< 排队单步数；每帧消费 1 步直到 0
	SimMode mode;                  ///< 构造时钉死；RPC 用它判断 deterministic 的 speed 拒绝

	/** 显式钉死时钟策略：会话控制不许有「不知道自己在控哪种时钟」的默认构造。 */
	explicit SimControl(SimMode m) : mode(m) {}
};

/** 控制编辑的纯值（三字段各自可选；无字段 = 只读，见 applySimControl）。 */
export struct SimControlEdit {
	std::optional<bool> paused;
	std::optional<uint32_t> step;
	std::optional<float> speed;
};

/** 会话安全边界（不是时间策略常量；fixed step / clamp 仍只在 sim.lua 里）。 */
inline constexpr uint32_t kSimControlStepMin = 1u;
inline constexpr uint32_t kSimControlStepMax = 10000u;
inline constexpr float kSimControlSpeedMin = 0.1f;
inline constexpr float kSimControlSpeedMax = 8.0f;

namespace {

/** 校验一条字段：成功返回空串。跨字段互斥只在这里判（schema 管类型 / 区间，两层不抢文案）。 */
std::string_view validateSimStep(const SimControlEdit& e) {
	if (!e.step)
		return {};
	if (e.paused.has_value() && !*e.paused)
		return "step and paused=false are mutually exclusive";
	if (*e.step < kSimControlStepMin || *e.step > kSimControlStepMax)
		return "step must be in [1, 10000]";
	return {};
}

/** speed 的校验：会话安全边界 + 确定性档的模式承诺（与 step 的校验失效形态不同轴）。 */
std::string_view validateSimSpeed(const SimControl& c, const SimControlEdit& e) {
	if (!e.speed)
		return {};
	if (!(*e.speed >= kSimControlSpeedMin && *e.speed <= kSimControlSpeedMax))
		return "speed must be in [0.1, 8.0]";
	if (c.mode == SimMode::deterministic && *e.speed != 1.0f)
		return "speed is not supported in deterministic mode";
	return {};
}

/**
 * 落值（只在整体验证通过后调用）：排队单步优先于 paused=false；恢复清队列。
 * 拆的判据 = 数据流方向：上面两个 validate 只读输入吐错误串，本函数只写状态、不判合法性。
 */
void commitSimControlEdit(SimControl& c, const SimControlEdit& e) {
	if (e.step) {
		c.paused = true;
		c.pendingSteps += *e.step;
	} else if (e.paused) {
		c.paused = *e.paused;
		if (!*e.paused)
			c.pendingSteps = 0u;
	}
	if (e.speed)
		c.speed = *e.speed;
}

}  // namespace

/**
 * 应用一次控制编辑：先整体验证（任何一条失败都不改状态），再一次性落值。
 *
 * - `step` 存在 → paused=true、pending += step；同时给 `paused=false` = 互斥错误；
 * - `step` ∈ [1, 10000]，`speed` ∈ [0.1, 8.0]（会话安全边界，越界 = 错误）；
 * - deterministic 且 speed != 1.0 = 错误（不能用一个会话开关偷偷改掉 1 步/帧的承诺）；
 * - `paused=false` 且无 `step` → 清空 pending（恢复取消排队单步）；
 * - 三字段全无 = 只读，一字不改。
 *
 * 错误文案即 RPC 400 的统一错误体正文；与 schema 的字段文案是两层（schema 管类型/区间，
 * 本函数管跨字段语义），都由同一处处理函数转成 400。
 */
export std::expected<void, std::string> applySimControl(SimControl& c, const SimControlEdit& e) {
	// 先按字段分别验证（step 优先归因），任一红就不落值 —— 被拒的编辑不许留半截状态。
	for (const std::string_view err : {validateSimStep(e), validateSimSpeed(c, e)}) {
		if (!err.empty())
			return std::unexpected(std::string(err));
	}
	commitSimControlEdit(c, e);
	return {};
}

/** 本帧调度结果：stepIndex = 本帧执行完后的已步数；dtSeconds = 本帧表现层 dt。 */
export struct SimStepPlan {
	uint64_t stepIndex;            ///< 本帧执行完后的已步数（首帧 1 步 ⇒ 1）
	uint32_t stepsThisFrame;       ///< 本帧交给物理执行的固定步数
	uint32_t droppedThisFrame;     ///< 本帧丢掉的整步（realtime 超上限才非 0）
	float dtSeconds;               ///< 本帧表现层 dt（pause=0 / 单步=固定步 / realtime=dtScaled）
};

/**
 * 解析本帧该跑几步、发步号，并给出本帧表现层 dt。
 * @param state  帧循环持有的调度状态（唯一写者）
 * @param tuning sim.lua 解析结果（mode / fixed_hz / max_sub_steps / clamp）
 * @param control 会话控制（暂停 / 排队单步 / 倍速；唯一写者 = RPC 的 applySimControl）
 * @param dtSeconds 本帧墙钟间隔（deterministic 忽略；realtime 先按 speed 缩放再按 clamp 限一次）
 * @return 本帧步号、步数、丢步与表现层 dt（表现层只消费 dtSeconds，不再自己算第二份）
 */
export SimStepPlan advanceSim(SimClockState& state, const SimTuning& tuning,
	SimControl& control, float dtSeconds) {
	const float step = tuning.fixedStepSeconds();
	// paused 优先：0 步帧 accumulator 一字不动；排队单步每次只走 1 步、dt = 固定步。
	if (control.paused) {
		if (control.pendingSteps == 0u)
			return SimStepPlan{state.stepIndex, 0u, 0u, 0.0f};
		--control.pendingSteps;
		state.stepIndex += 1u;
		return SimStepPlan{state.stepIndex, 1u, 0u, step};
	}
	if (tuning.mode == SimMode::deterministic) {
		state.stepIndex += 1u;
		return SimStepPlan{state.stepIndex, 1u, 0u, step};
	}

	// realtime：speed 缩放后，负 / 零 dt 直接 0 步（与旧桥首行 dt <= 0 早退逐字同）。
	const float dtScaled = std::min(dtSeconds * control.speed, tuning.frameDeltaClampSeconds);
	if (!(dtScaled > 0.0f))
		return SimStepPlan{state.stepIndex, 0u, 0u, 0.0f};

	state.accumulator += dtScaled;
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
	return SimStepPlan{state.stepIndex, steps, dropped, dtScaled};
}

}  // namespace Knodax
