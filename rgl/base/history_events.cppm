export module history_events;

import rlstd;  // std::array

// 时域历史的重置事件与代际判据（**纯词表/纯策略层**，rlbase）。
//
// 放 rlbase 的理由（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）：不需要。
// 事件位、失效策略、generation epoch 都是纯值运算，出错的代价是「历史该丢没丢 = 鬼影 /
// 不该丢却丢 = 时域噪声回来」，两者都能在毫秒级单测里钉住。
//
// ## 为什么要有这个模块（单一来源）
// 首帧 / resize / 相机跳切 / 渲染原点 rebase / 材质换代这几件事，此前分散在：
//   · `taa_jitter.cppm::taaHistoryUsable`（TAA 与去噪尾的 bool）；
//   · `rtgi_restir_impl.cppm` / `rtgi_di_impl.cppm` / `rtgi_denoise_impl.cppm` 各自的
//     frameIndex 与 RT generation 数组；
//   · `vkrenderer_offgraph.cppm` FSR 的 `fsrDispatchedOnce`（只认首帧）；
//   · `restir_window.cppm` 的位移预算窗口（另一条近似公式）。
// 每多一个消费者就会多一份「哪些事件算失效」的手抄判断，漂一处不报错。本模块只做两件事：
// ① 定义**事件词表**与**哪几位真的失效历史**这一个策略；
// ② 定义**世代快照的精确比较**（见 `HistoryGenerationEpoch`）。
// 事件的**探测**（相机连续性的阈值算术）仍住在 `taa_jitter.cppm::cameraJumps` 的唯一实现里，
// 由那边的 `historyEventsFor` 组装成位集；本模块不复制任何阈值。
//
// ## 原点 rebase 是「通知位」不是「失效位」
// 原点移动时上一帧的世界与这一帧不是同一个空间，但重投影的 `payloadMotion` 已经精确复合了
// 两帧原点差（`coordinate_rebase.cppm::motionWithOriginShift`）⟹ 丢历史反而会让静止场景
// 的时域噪声回来。所以 `OriginRebase` 只置位供消费者知情（例如比较旧空间里存的世界点时），
// 不进 `invalidatesTemporalHistory`。判据 = `tests/test_history_events.cppm` 的「原点 rebase
// 只是通知位」用例；`tests/test_taa_cross_frame.cppm` 的 rebase 用例钉的是 motion 复合
// （变异实测：把 OriginRebase 加进失效集合，它**不会**红——那批只断言 aa=off 时恒 false）。
//
// ## MaterialEpoch 是「已词表化、暂无生产者」
// 材质切换（per-object 材质表换代）今天没有跨帧修订号来源，`historyEventsFor` 的两个修订号
// 参数默认 0（= 无生产者）。位已定义、策略已定（不失效：材质变化由逐像素材质相似判据处理），
// 等真有修订号来源时只需接线，不再改词表。

namespace RGL {

/**
 * 历史重置/通知事件的一位。（位值进 `HistoryEvents` 位集，日志里按名字打。）
 */
export enum class HistoryEvent : uint32_t {
	FirstFrame = 1u << 0u,     ///< 本进程/本视图的首帧：历史图内容未定义
	Resize = 1u << 1u,         ///< 渲染网格变了：RT 重建，旧内容不可复用
	CameraCut = 1u << 2u,      ///< 相机跳切/传送（判据 = cameraJumps，阈值只有一份）
	OriginRebase = 1u << 3u,   ///< **通知位**：渲染原点移动（motion 已补偿，不失效历史）
	MaterialEpoch = 1u << 4u,  ///< **通知位**：材质修订号变了（今天无生产者；不失效历史）
};

/** 事件位集（位值 = `HistoryEvent`）。 */
export using HistoryEvents = uint32_t;

/** 单个事件 → 位。 */
export constexpr HistoryEvents historyEventBit(HistoryEvent event) noexcept {
	return static_cast<HistoryEvents>(event);
}

/** 位集 | 单个事件（`events |= HistoryEvent::Resize` 的右半边）。 */
export constexpr HistoryEvents operator|(HistoryEvents events, HistoryEvent event) noexcept {
	return events | historyEventBit(event);
}

/** 位集 |= 单个事件。 */
export constexpr HistoryEvents& operator|=(HistoryEvents& events, HistoryEvent event) noexcept {
	events = events | historyEventBit(event);
	return events;
}

/** 位集里有没有这一位。 */
export constexpr bool hasHistoryEvent(HistoryEvents events, HistoryEvent event) noexcept {
	return (events & historyEventBit(event)) != 0u;
}

/**
 * 真正让时域历史不可复用的那几位——**唯一策略点**。
 * 只有首帧 / resize / 相机跳切：原点 rebase 由 motion 精确补偿，材质换代由逐像素判据处理。
 */
export inline constexpr HistoryEvents kInvalidatingHistoryEvents =
	historyEventBit(HistoryEvent::FirstFrame) | historyEventBit(HistoryEvent::Resize)
	| historyEventBit(HistoryEvent::CameraCut);

/**
 * 本帧历史是否因事件而作废（所有消费者同一个答案）。
 * @param events 本帧事件位集（来源 = `taaSystem` 的 `HistoryEvents`）
 * @return true = 至少一位在 `kInvalidatingHistoryEvents` 里
 */
export constexpr bool invalidatesTemporalHistory(HistoryEvents events) noexcept {
	return (events & kInvalidatingHistoryEvents) != 0u;
}

export {
/**
 * 一组历史 RT 的 generation 快照（**精确值，不是哈希**）。
 *
 * 为什么不用摘要：换代判据的价值在「分叉了会响」——哈希碰撞会把「某张图被重建」读成
 * 「没变」，那正是最不该静默的一类错。快照保存逐元素数组，比较 = 逐元素精确相等。
 * 类型存在的意义是让「比较 + 基准就地推进」只有一份实现（`historyGenerationAdvanced`），
 * 消费者不会写出「比了但忘了推进基准」= 换代只红一帧的那种 bug。
 * @tparam N 历史图枚数（每个消费者自己的名单长度）
 */
template <size_t N>
struct HistoryGenerationEpoch {
	std::array<uint64_t, N> generations{};  ///< 逐图 generation（顺序 = 消费者的名单顺序）

	/** 逐元素精确相等（任一枚不同 = 不同世代）。 */
	constexpr bool operator==(const HistoryGenerationEpoch& other) const noexcept {
		return generations == other.generations;
	}
};

/**
 * 从当前 generation 读数构造快照。
 * @param generations 逐图 generation（顺序 = 消费者的名单顺序）
 */
template <size_t N>
constexpr HistoryGenerationEpoch<N> historyGenerationEpoch(
	const std::array<uint64_t, N>& generations) noexcept {
	return HistoryGenerationEpoch<N>{generations};
}

/**
 * 是否换代，并把基准推进到当前值（**必须每帧调用一次**，无论红绿）。
 * @param baseline    上一帧的快照（就地更新）
 * @param generations 本帧读数
 * @return true = 任一图 generation 与基准不同（新图内容未定义 ⟹ 本帧历史不可用）
 */
template <size_t N>
bool historyGenerationAdvanced(HistoryGenerationEpoch<N>& baseline,
	const std::array<uint64_t, N>& generations) noexcept {
	const HistoryGenerationEpoch<N> next = historyGenerationEpoch(generations);
	const bool changed = !(next == baseline);
	baseline = next;
	return changed;
}
}  // export

}  // namespace RGL
