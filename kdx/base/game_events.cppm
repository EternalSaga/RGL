/**
 * game_events —— 游戏逻辑发给外界的**中性语义事件队列**（kdxbase，零设备、零音频概念）。
 *
 * ## 为什么住 kdxbase
 *
 * 玩法脚本只表达"发生了什么"（`play.footstep` / `play.chest_opened`），不认识音频。
 * 队列放在 registry context 里，由运行时组合根在挂载音频时创建；没有音频时 `emit_event`
 * 找不到队列，直接 no-op——老场景不增加任何 ctx 键。类型本身只有 std::string /
 * std::vector 与标量，测试与渲染/游戏层都可以无设备使用。
 *
 * ## 生命周期
 *
 * 每帧有效：音频帧钩子在 postCamera 尾部（玩法之后）取走并清空，事件不跨帧累积。
 * 队列不负责线程同步（单线程帧边界使用）。
 */
export module game_events;

import kdxstd;

namespace Knodax {

/** 一条语义事件：事件名 + 可选世界坐标（hasPosition=false 时坐标字段恒 0）。 */
export struct GameEvent {
	std::string name;            ///< 语义事件名（如 `play.footstep`）
	bool hasPosition = false;    ///< 是否带世界坐标
	double x = 0.0;              ///< 世界 X（米；hasPosition=false 时无效）
	double y = 0.0;              ///< 世界 Y（米）
	double z = 0.0;              ///< 世界 Z（米）
};

/**
 * 帧内语义事件队列（registry context，仅音频挂载时存在）。
 *
 * 空事件名与非有限坐标被丢弃（不制造无法定位的播放请求）；其余事件按发出顺序保留。
 */
export class GameEventQueue {
  public:
	/**
	 * 追加一条无位置事件（空名字忽略）。
	 * @param name 语义事件名
	 */
	void push(std::string_view name) {
		if (name.empty())
			return;
		GameEvent event;
		event.name = std::string{name};
		events.push_back(std::move(event));
	}

	/**
	 * 追加一条带世界坐标的事件（空名字或非有限坐标忽略）。
	 * @param name 语义事件名
	 * @param x 世界 X（米）
	 * @param y 世界 Y（米）
	 * @param z 世界 Z（米）
	 */
	void pushAt(std::string_view name, double x, double y, double z) {
		if (name.empty() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
			return;
		GameEvent event;
		event.name = std::string{name};
		event.hasPosition = true;
		event.x = x;
		event.y = y;
		event.z = z;
		events.push_back(std::move(event));
	}

	/** @return 当前排队的事件数 */
	[[nodiscard]] size_t size() const { return events.size(); }

	/** @return 队列是否为空 */
	[[nodiscard]] bool empty() const { return events.empty(); }

	/**
	 * 取走并清空本帧全部事件（保持发出顺序）。
	 * @return 事件列表（调用方负责消费）
	 */
	[[nodiscard]] std::vector<GameEvent> drain() {
		std::vector<GameEvent> out;
		out.swap(events);
		return out;
	}

	/** 丢弃本帧全部事件（不返回）。 */
	void clear() { events.clear(); }

  private:
	std::vector<GameEvent> events;
};

}  // namespace Knodax
