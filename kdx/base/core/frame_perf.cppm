module;

/**
 * frame_perf —— 引擎侧**高频性能测量源**（纯 CPU、kdxbase 无设备，owner-thread-only）。
 *
 * ## 这条缝是什么（为什么住 kdxbase）
 *
 * 输入只有「每帧墙钟间隔（ms）」或「每帧墙钟时间戳（ns）」，输出是一枚不可变的
 * `FramePerfSummary`。不认识 SDL / Vulkan / entt，不读时钟、不做文件 IO、不加锁：
 * 只由引擎 owner 线程在帧循环最外层逐帧调用；若要从其它线程消费，由调用点做跨线程
 * 快照传递（本类本身不是线程安全的）。零设备 ⟹ `just test` 能用闭式输入逐字段断言
 * （判据 = tests/test_frame_perf.cppm）。
 *
 * 它不是 profiler（分段 CPU/GPU 计时）、也不是确定性 dt 计算（`frame_time` 负责限幅）
 * 或调度流水账（`sim_schedule`）：这里只量「真实帧率与最慢的 1% 帧」，给编辑器状态栏 /
 * RPC 读面等高频消费方一个单一口径。
 *
 * ## 1% low 口径（测量侧单源，唯一定义处）
 *
 * - 窗口内有效样本数 `sampleFrames >= kFramePerfOnePercentMinSamples`（100）才算有效；
 *   不足时 `onePercentLowValid = false` 且三个 1% low 字段全 0（不拿少量样本冒充 1% low）。
 * - `slowCount = max(1, ceil(sampleFrames * 0.01))`：参与统计的**最慢帧数**（100 帧 → 1、
 *   600 帧 → 6、101 帧 → 2）。
 * - 取窗口内**帧时长最大**的 `slowCount` 帧做算术平均 = `onePercentLowFrameMs`；
 *   `onePercentLowFps = 1000 / onePercentLowFrameMs`。不是按秩取单个分位帧，也不是最快帧。
 * - 窗口平均：`frameMs = 全部窗口样本的算术平均`，`fps = 1000 / frameMs`（先平均帧时长再
 *   取倒数，不是逐帧 fps 的平均）。
 *
 * ## 环形覆盖与非法输入
 *
 * 固定窗口 `kFramePerfWindowFrames = 600`（约 10 秒 @ 60 fps），超过即覆盖最旧样本；
 * `sampleSequence` 累计受理的合法样本总数（不受覆盖影响），`sampleFrames` 封顶 600。
 * `recordFrameIntervalMs` 只接受有限且 > 0 的样本，其余静默忽略（不污染窗口与计数）。
 * `recordFrameTimeNs` 首次调用只建立基准不产样本；此后只在 `nowNs > lastAcceptedNs` 时
 * 记录 `(nowNs - lastAcceptedNs) / 1e6` ms 并推进基准；非递增时间戳**完全忽略**（不推进
 * 基准、不产样本），因此时钟倒退后下一帧仍与上一个有效基准求差，不会造出巨大 delta。
 */
export module frame_perf;

import kdxstd;  // uint32_t / uint64_t / std::array / std::ceil / std::isfinite / std::max / std::sort

namespace Knodax {

/** 固定窗口帧数：60 fps 下约 10 秒；超出覆盖最旧样本。 */
export inline constexpr uint32_t kFramePerfWindowFrames = 600u;

/** 1% low 最少有效样本数：不足则不输出 1% low。 */
export inline constexpr uint32_t kFramePerfOnePercentMinSamples = 100u;

/** 一次读面的不可变性能摘要；所有派生字段由 FramePerfTracker::summary() 单源计算。 */
export struct FramePerfSummary {
	uint64_t sampleSequence = 0u;        ///< 累计受理的合法样本总数（可 > windowFrames）
	uint32_t sampleFrames = 0u;          ///< 当前窗口内有效样本数（<= windowFrames）
	uint32_t windowFrames = kFramePerfWindowFrames;  ///< 固定窗口帧数常量
	double fps = 0.0;                    ///< 窗口平均帧率 = 1000 / frameMs
	double frameMs = 0.0;                ///< 窗口平均帧时长（ms）
	double lastFrameMs = 0.0;            ///< 最近一个合法样本的帧时长（ms）
	bool onePercentLowValid = false;     ///< sampleFrames >= kFramePerfOnePercentMinSamples
	double onePercentLowFps = 0.0;       ///< 1000 / onePercentLowFrameMs（invalid 时为 0）
	double onePercentLowFrameMs = 0.0;   ///< 最慢 slowCount 帧帧时长的算术平均（invalid 时为 0）
	uint32_t onePercentLowSlowFrames = 0u;  ///< 参与 1% low 的最慢帧数（invalid 时为 0）
};

/**
 * 高频帧时长环形统计器：**只由引擎 owner 线程调用**，无锁。
 *
 * 生命周期随帧循环上下文；不持有设备资源、不读墙钟（时间戳由调用点采样后传入）。
 */
export class FramePerfTracker {
  public:
	/** 清空窗口、计数与时间戳基准，回到 summary() 全 0 / invalid 的出厂态。 */
	void reset() {
		samples.fill(0.0);
		sampleFrames = 0u;
		sampleSequence = 0u;
		lastFrameMs = 0.0;
		hasTimeBase = false;
		lastAcceptedNs = 0u;
	}

	/**
	 * 记录一个帧间隔（ms）；非有限或 <= 0 静默忽略。
	 * 有效样本按环形顺序写入，满窗口时覆盖最旧样本。
	 */
	void recordFrameIntervalMs(double ms) {
		if (!std::isfinite(ms) || !(ms > 0.0))
			return;
		samples[static_cast<size_t>(sampleSequence % kFramePerfWindowFrames)] = ms;
		++sampleSequence;
		if (sampleFrames < kFramePerfWindowFrames)
			++sampleFrames;
		lastFrameMs = ms;
	}

	/**
	 * 用单调纳秒时间戳记录一帧：首次调用只建基准、不产样本；
	 * 之后仅当 nowNs > 上次**受理**的时间戳时记录 delta（ms）。
	 * 非递增（倒退或相等）完全忽略，不推进基准，避免之后出现巨大 delta。
	 */
	void recordFrameTimeNs(uint64_t nowNs) {
		if (!hasTimeBase) {
			hasTimeBase = true;
			lastAcceptedNs = nowNs;
			return;
		}
		if (nowNs <= lastAcceptedNs)
			return;
		const double deltaMs = static_cast<double>(nowNs - lastAcceptedNs) / 1000000.0;
		lastAcceptedNs = nowNs;
		recordFrameIntervalMs(deltaMs);
	}

	/** 当前窗口的摘要；窗口为空时所有派生值为 0 且 onePercentLowValid = false。 */
	[[nodiscard]] FramePerfSummary summary() const {
		FramePerfSummary out{};
		out.sampleSequence = sampleSequence;
		out.windowFrames = kFramePerfWindowFrames;
		if (sampleFrames == 0u)
			return out;

		std::array<double, kFramePerfWindowFrames> sorted{};
		double totalMs = 0.0;
		for (uint32_t i = 0u; i < sampleFrames; ++i) {
			sorted[static_cast<size_t>(i)] = samples[static_cast<size_t>(i)];
			totalMs += samples[static_cast<size_t>(i)];
		}
		out.sampleFrames = sampleFrames;
		out.frameMs = totalMs / static_cast<double>(sampleFrames);
		out.fps = 1000.0 / out.frameMs;
		out.lastFrameMs = lastFrameMs;

		if (sampleFrames >= kFramePerfOnePercentMinSamples) {
			const uint32_t slowCount = std::max<uint32_t>(1u,
				static_cast<uint32_t>(std::ceil(static_cast<double>(sampleFrames) * 0.01)));
			std::sort(sorted.begin(), sorted.begin() + static_cast<size_t>(sampleFrames));
			// 升序尾部 slowCount 枚即最慢帧；对其帧时长取算术平均（非秩分位单帧）。
			double slowSumMs = 0.0;
			for (uint32_t i = sampleFrames - slowCount; i < sampleFrames; ++i)
				slowSumMs += sorted[static_cast<size_t>(i)];
			out.onePercentLowValid = true;
			out.onePercentLowSlowFrames = slowCount;
			out.onePercentLowFrameMs = slowSumMs / static_cast<double>(slowCount);
			out.onePercentLowFps = 1000.0 / out.onePercentLowFrameMs;
		}
		return out;
	}

  private:
	std::array<double, kFramePerfWindowFrames> samples{};  // 环形槽，有效区 [0, sampleFrames)
	uint32_t sampleFrames = 0u;
	uint64_t sampleSequence = 0u;
	double lastFrameMs = 0.0;
	uint64_t lastAcceptedNs = 0u;
	bool hasTimeBase = false;
};

}  // namespace Knodax
