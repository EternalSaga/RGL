module;

/**
 * sim_schedule —— 每帧调度条目的**环形缓冲**（确定性议题二 T1b-2b，kdxbase 纯 CPU）。
 *
 * ## 这条缝是什么（为什么住 kdxbase）
 *
 * 输入只有一枚 `FrameTime`（帧循环已经解析好的不可变值），输出是一段按时间排序的
 * `SimScheduleEntry` 与两枚累计量。不认识 entt / Vulkan / SDL / 时钟源：既不读墙钟、
 * 不做 I/O，也不改模拟或渲染行为——`resolveFrameSim` 之后 O(1) 写一次，仅此而已。
 * 零设备 ⇒ `just test` 能用闭式输入逐字段断言，不需要起引擎。它既不是调度策略
 * （`sim_clock` 决定每帧跑几步），也不是摘要（`sim_hash` 算当前状态指纹）：这里记的是
 * **调度流水账**，给 T3 / 编辑器当录制数据源。
 *
 * ## 容量 512 的含义
 *
 * 60 fps 下约 8.5 s 的帧历史。超过就覆盖最旧的一条，不扩容、不落盘（录制落盘与 seek
 * 属于 T3，本刀不做）。容量是编译期常量 `kCapacity`，消费方按 `total` 自行判断有没有
 * 被覆盖过——`total` 是累计 push 次数，可以大于容量。
 *
 * ## 为什么只记这四枚
 *
 * 时间线上每一帧占的步区间可由 `stepIndex - stepsThisFrame + 1 .. stepIndex` 复原
 * （`stepsThisFrame == 0` = 本帧没跨步，区间为空）；加上 `droppedThisFrame` 就能复述
 * 「这一帧该跑几步、实际跑了几步、丢了几步」。`frameId` 是绝对帧锚，与 `/shot` /
 * `/readback` 的 manifest 同口径。相机 / TAA / 渲染图是图像状态，另账（见 sim_hash）。
 * 不记墙钟、不记 dt：真实时间不可复现，记下来也帮不了重放。
 *
 * ## 变异红线
 *
 * 覆盖索引从旧端开始写（应写 `total % kCapacity` 的当前槽）→ 「push kCapacity+5 条」
 * 用例的首条/末条红；`snapshot` 不按旧→新拼接 → 同一用例的顺序红；
 * `droppedTicks` 不累加 → 「丢步累加」用例红；`total` 改成 `min(total, capacity)`
 * → 「total 可超容量」用例红。
 */
export module sim_schedule;

import kdxstd;        // uint32_t / uint64_t / std::array / std::vector
import frame_time;   // FrameTime
import sim_config;   // SimMode

namespace Knodax {

/** 一帧的调度记录；时间线区间 = stepIndex - stepsThisFrame + 1 .. stepIndex。 */
export struct SimScheduleEntry {
	uint32_t frameId;            ///< 绝对帧号（0 起，与 /shot 的帧锚同口径）
	uint64_t stepIndex;          ///< 本帧执行完后的已步数（FrameTime 同口径）
	uint32_t stepsThisFrame;     ///< 本帧实际执行的固定步数（0 = 没跨步）
	uint32_t droppedThisFrame;   ///< 本帧丢掉的整步（realtime 超上限才非 0）
};

/** 最近 N 帧的调度环；生命周期随 registry ctx，唯一写者 = 帧循环的 push。 */
export class SimSchedule {
  public:
	/** 环形容量：60 fps 下约 8.5 s，超出覆盖最旧；测试用它构造覆盖用例。 */
	static constexpr uint32_t kCapacity = 512;

	/** 构造收策略且无默认值：谁在记、记的是哪种时钟必须显式。 */
	explicit SimSchedule(SimMode mode) : clockMode(mode) {}

	/** 记一帧（O(1) 覆盖写；不读墙钟、不做 I/O）。 */
	void push(const FrameTime& ft) {
		entries[static_cast<size_t>(totalCount % kCapacity)] = SimScheduleEntry{
			.frameId = ft.frameId,
			.stepIndex = ft.stepIndex,
			.stepsThisFrame = ft.stepsThisFrame,
			.droppedThisFrame = ft.droppedThisFrame,
		};
		++totalCount;
		droppedTotal += ft.droppedThisFrame;
	}

	/** @return 构造时传入的时钟策略（push 不改它）。 */
	[[nodiscard]] SimMode mode() const { return clockMode; }

	/** 累计 push 次数（可 > kCapacity；覆盖不会让它回退或封顶）。 */
	[[nodiscard]] uint64_t total() const { return totalCount; }

	/** 累计丢步（自维护，来源 = ft.droppedThisFrame；deterministic 恒 0）。 */
	[[nodiscard]] uint64_t droppedTicks() const { return droppedTotal; }

	/** 旧→新的快照；长度 = min(total, kCapacity)，覆盖后从最旧那条开始。 */
	[[nodiscard]] std::vector<SimScheduleEntry> snapshot() const {
		const size_t count = static_cast<size_t>(std::min<uint64_t>(totalCount, kCapacity));
		std::vector<SimScheduleEntry> out;
		out.reserve(count);
		// 起点 = 最旧那条：未写满时恒 0；写满后 = (total - capacity) % capacity。
		const size_t oldest = static_cast<size_t>((totalCount - count) % kCapacity);
		for (size_t i = 0u; i < count; ++i)
			out.push_back(entries[(oldest + i) % kCapacity]);
		return out;
	}

  private:
	SimMode clockMode;
	std::array<SimScheduleEntry, kCapacity> entries{};
	uint64_t totalCount = 0u;
	uint64_t droppedTotal = 0u;
};

}  // namespace Knodax
