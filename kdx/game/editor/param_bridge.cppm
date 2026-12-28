module;
#include <glm/glm.hpp>  // ParamPage 的颜色 / 三维向量回调值

/**
 * param_bridge —— 渲染参数页的**线程安全值通道**（kdxeditor: `game/editor`；零 wx / 零 SDL / 零 ECS / 零设备）。
 *
 * ## 为什么需要它
 * 参数页（`ParamPage`）里的 get/set 回调直接读写 registry / AssetTable，只能在引擎线程执行；
 * wx 控件在 GUI 线程。两边不共享回调或指针，只交换两份纯值：
 * - 引擎线程每帧（帧边界）把 `ParamPage` 列表拷成 `ParamPanelSnapshot` 发布；
 * - wx 线程改控件时提交 `ParamWrite`（按 page + label 合并，连续拖动只留最新值）；
 * - 引擎线程下一帧取走写请求，写回真实来源，再发布新快照。
 *
 * 与 `EditorProtocol` 同一条规则：引擎是唯一写者，GUI 只提交意图 / 读快照；这里也不引入
 * 票据（参数拖动是连续量，最新值覆盖即可）。
 *
 * 判据 = tests/test_param_bridge.cppm。
 */

export module param_bridge;

import kdxstd;
import param_registry;  // ParamPage / 六类条目

namespace Knodax {

/** 面板条目的值类型（与 ParamPage 的六个条目数组一一对应）。 */
export enum class ParamEntryKind : uint8_t {
	Slider,
	SliderInt,
	Bool,
	Color3,
	Drag3,
	Text,
};

/** 一条参数控件的只读快照（wx 侧按 kind 建控件；不携带任何回调）。 */
export struct ParamEntryView {
	ParamEntryKind kind = ParamEntryKind::Text;  ///< 控件种类
	std::string label;                           ///< 条目标签（页内唯一；写回寻址键）
	float minValue = 0.0f;                       ///< 滑条 / 整型 / 三维拖拽下界
	float maxValue = 1.0f;                       ///< 滑条 / 整型 / 三维拖拽上界
	float speed = 0.01f;                         ///< 步进（显示/提示用）
	std::array<float, 3> value{0.0f, 0.0f, 0.0f}; ///< 标量在 [0]，颜色 / 三维在 [0..2]
	int intValue = 0;                            ///< SliderInt 当前值
	bool boolValue = false;                      ///< Bool 当前值
	std::string text;                            ///< Text 当前文本
};

/** 一个参数页 / 弹窗的值快照。 */
export struct ParamPageView {
	std::string name;                  ///< 页名（如“渲染”“灯光”“水面”）
	bool selectOnPick = false;         ///< true = 本次应自动弹出 / 置前此窗口（点选跳转）
	std::vector<ParamEntryView> entries;  ///< 条目（按页面构建顺序）
};

/** 性能窗口读数（profiler 帧窗口快照；正式 fps / 1% low 走 1Hz ticket 回执，不在这份状态槽里重算）。 */
export struct ParamPerfView {
	float fps = 0.0f;               ///< 旧快照字段（正式口径见 1Hz 性能票据回执）
	float frameMs = 0.0f;           ///< 旧快照字段（正式口径见 1Hz 性能票据回执）
	bool profilerEnabled = false;   ///< diagnostics.profiler 是否开着
	uint64_t frame = 0;             ///< profiler 当前帧号
	uint32_t sampleFrames = 0;      ///< profiler 窗口样本帧数
	double lastFrameMs = 0.0;       ///< 最近完整帧墙钟时长（ms）
	double frameAvgMs = 0.0;        ///< profiler 窗口平均帧时长（ms）
	double cpuRecordAvgMs = 0.0;    ///< drawFrame CPU 主段窗口均值（ms）
	double gpuFrameAvgMs = 0.0;     ///< gpu.frame 跨度窗口均值（ms）
};

/** 引擎 → wx 的整份参数面板快照。 */
export struct ParamPanelSnapshot {
	uint64_t revision = 0;          ///< 发布版本号（bridge 每次 publish 自增）
	ParamPerfView perf;             ///< 性能读出
	std::vector<ParamPageView> pages;  ///< 当前应存在的页（不存在的场景上下文不出现）
};

/** wx → 引擎的一次参数写请求（按 page + label + kind 寻址，值已转成纯值）。 */
export struct ParamWrite {
	std::string page;      ///< 页名
	std::string label;     ///< 条目标签
	ParamEntryKind kind = ParamEntryKind::Text;  ///< 条目种类（不匹配则拒绝）
	std::array<float, 3> value{0.0f, 0.0f, 0.0f}; ///< Slider 用 [0]，Color3 / Drag3 用 [0..2]
	int intValue = 0;      ///< SliderInt 新值
	bool boolValue = false;///< Bool 新值
};

/**
 * 引擎线程与 wx 线程之间的参数值通道（一把 mutex 保护；临界区只做值拷贝 / 移动）。
 *
 * 写请求按 (page, label) 合并：同一控件连续拖动只保留最新一条；队列容量固定，满时
 * `submitWrite` 返回 false（不阻塞 GUI、不扩容）。快照单槽覆盖写，wx 读到的最新版即可。
 */
export class ParamBridge {
  public:
	/** 待处理写请求容量（合并后仍超过则拒绝新 key）。 */
	static constexpr size_t kMaxPendingWrites = 256;

	/**
	 * wx 线程提交一条参数写。同 page + label 的旧值被覆盖（连续拖动合并）。
	 * @param write 写请求
	 * @return true = 已接收（覆盖或入队）；false = 队列满且是新 key
	 */
	[[nodiscard]] bool submitWrite(ParamWrite write) {
		std::lock_guard<std::mutex> lock(mutex);
		for (ParamWrite& pendingWrite : pending) {
			if (pendingWrite.page == write.page && pendingWrite.label == write.label) {
				pendingWrite = std::move(write);
				return true;
			}
		}
		if (pending.size() >= kMaxPendingWrites)
			return false;
		pending.push_back(std::move(write));
		return true;
	}

	/** 引擎线程取走全部待处理写（取走即清空）。 */
	[[nodiscard]] std::vector<ParamWrite> takeWrites() {
		std::lock_guard<std::mutex> lock(mutex);
		std::vector<ParamWrite> out;
		out.swap(pending);
		return out;
	}

	/**
	 * 引擎线程发布最新整份快照；revision 由本类单调递增分配。
	 * @param snapshot 新快照（revision 字段会被覆盖）
	 */
	void publish(ParamPanelSnapshot snapshot) {
		std::lock_guard<std::mutex> lock(mutex);
		snapshot.revision = ++nextRevision;
		latest = std::move(snapshot);
	}

	/** wx 线程读取最新整份快照副本（未发布 = revision 0 的空快照）。 */
	[[nodiscard]] ParamPanelSnapshot snapshot() const {
		std::lock_guard<std::mutex> lock(mutex);
		return latest;
	}

  private:
	mutable std::mutex mutex;       ///< 保护下面全部字段
	std::vector<ParamWrite> pending;///< 待处理写（按 page+label 合并）
	ParamPanelSnapshot latest;      ///< 最新整份快照
	uint64_t nextRevision = 0;      ///< 快照版本发号器
};

/** @return 夹到 [lo, hi] 的 float（lo > hi 时取 lo） */
export inline float clampParamValue(float value, float lo, float hi) {
	if (value < lo)
		return lo;
	if (value > hi)
		return hi;
	return value;
}

/**
 * 引擎线程：把一帧构建好的 ParamPage 列表拷成纯值快照（调用方保证在引擎线程）。
 * @param pages 当帧页面（回调会被读一次）
 * @param perf 性能窗口读数
 * @return 快照（revision 留给 bridge.publish 填）
 */
export ParamPanelSnapshot buildParamSnapshot(const std::vector<ParamPage>& pages,
	const ParamPerfView& perf = {}) {
	ParamPanelSnapshot snapshot;
	snapshot.perf = perf;
	snapshot.pages.reserve(pages.size());
	for (const ParamPage& page : pages) {
		ParamPageView pageView;
		pageView.name = page.name;
		pageView.selectOnPick = page.selectOnPick;
		pageView.entries.reserve(page.sliders.size() + page.intSliders.size() + page.bools.size()
			+ page.colors.size() + page.drags.size() + page.texts.size());
		for (const SliderEntry& entry : page.sliders) {
			pageView.entries.push_back(ParamEntryView{.kind = ParamEntryKind::Slider,
				.label = entry.label, .minValue = entry.minValue, .maxValue = entry.maxValue,
				.speed = entry.speed, .value = {entry.get(), 0.0f, 0.0f}});
		}
		for (const SliderIntEntry& entry : page.intSliders) {
			pageView.entries.push_back(ParamEntryView{.kind = ParamEntryKind::SliderInt,
				.label = entry.label, .minValue = static_cast<float>(entry.minValue),
				.maxValue = static_cast<float>(entry.maxValue), .intValue = entry.get()});
		}
		for (const BoolEntry& entry : page.bools) {
			pageView.entries.push_back(ParamEntryView{.kind = ParamEntryKind::Bool,
				.label = entry.label, .boolValue = entry.get()});
		}
		for (const Color3Entry& entry : page.colors) {
			const glm::vec3 value = entry.get();
			pageView.entries.push_back(ParamEntryView{.kind = ParamEntryKind::Color3,
				.label = entry.label, .value = {value.x, value.y, value.z}});
		}
		for (const Drag3Entry& entry : page.drags) {
			const glm::vec3 value = entry.get();
			pageView.entries.push_back(ParamEntryView{.kind = ParamEntryKind::Drag3,
				.label = entry.label, .minValue = entry.minValue, .maxValue = entry.maxValue,
				.speed = entry.speed, .value = {value.x, value.y, value.z}});
		}
		for (const TextEntry& entry : page.texts) {
			pageView.entries.push_back(
				ParamEntryView{.kind = ParamEntryKind::Text, .text = entry.text()});
		}
		snapshot.pages.push_back(std::move(pageView));
	}
	return snapshot;
}

namespace detail {

/** 在页内按 label 找 float 滑条。 */
inline SliderEntry* findSlider(ParamPage& page, std::string_view label) {
	for (SliderEntry& entry : page.sliders)
		if (entry.label == label)
			return &entry;
	return nullptr;
}

/** 在页内按 label 找整型滑条。 */
inline SliderIntEntry* findSliderInt(ParamPage& page, std::string_view label) {
	for (SliderIntEntry& entry : page.intSliders)
		if (entry.label == label)
			return &entry;
	return nullptr;
}

/** 在页内按 label 找布尔开关。 */
inline BoolEntry* findBool(ParamPage& page, std::string_view label) {
	for (BoolEntry& entry : page.bools)
		if (entry.label == label)
			return &entry;
	return nullptr;
}

/** 在页内按 label 找颜色条目。 */
inline Color3Entry* findColor(ParamPage& page, std::string_view label) {
	for (Color3Entry& entry : page.colors)
		if (entry.label == label)
			return &entry;
	return nullptr;
}

/** 在页内按 label 找三维拖拽条目。 */
inline Drag3Entry* findDrag(ParamPage& page, std::string_view label) {
	for (Drag3Entry& entry : page.drags)
		if (entry.label == label)
			return &entry;
	return nullptr;
}

/** 在页列表按页名找页（找不到 = nullptr）。 */
inline ParamPage* findPage(std::vector<ParamPage>& pages, std::string_view name) {
	for (ParamPage& page : pages)
		if (page.name == name)
			return &page;
	return nullptr;
}

/** 把一条写请求落到对应类型的条目上（找到并写入 = true）。 */
inline bool applySlider(ParamPage& page, const ParamWrite& write) {
	SliderEntry* entry = findSlider(page, write.label);
	if (entry == nullptr)
		return false;
	entry->set(clampParamValue(write.value[0], entry->minValue, entry->maxValue));
	return true;
}

/** @see applySlider（整型滑条，按声明范围夹取） */
inline bool applySliderInt(ParamPage& page, const ParamWrite& write) {
	SliderIntEntry* entry = findSliderInt(page, write.label);
	if (entry == nullptr)
		return false;
	entry->set(std::clamp(write.intValue, entry->minValue, entry->maxValue));
	return true;
}

/** @see applySlider（布尔开关） */
inline bool applyBool(ParamPage& page, const ParamWrite& write) {
	BoolEntry* entry = findBool(page, write.label);
	if (entry == nullptr)
		return false;
	entry->set(write.boolValue);
	return true;
}

/** @see applySlider（线性 RGB 颜色，不夹取） */
inline bool applyColor(ParamPage& page, const ParamWrite& write) {
	Color3Entry* entry = findColor(page, write.label);
	if (entry == nullptr)
		return false;
	entry->set(glm::vec3{write.value[0], write.value[1], write.value[2]});
	return true;
}

/** @see applySlider（三维拖拽，逐分量夹取） */
inline bool applyDrag(ParamPage& page, const ParamWrite& write) {
	Drag3Entry* entry = findDrag(page, write.label);
	if (entry == nullptr)
		return false;
	entry->set(glm::vec3{
		clampParamValue(write.value[0], entry->minValue, entry->maxValue),
		clampParamValue(write.value[1], entry->minValue, entry->maxValue),
		clampParamValue(write.value[2], entry->minValue, entry->maxValue)});
	return true;
}

}  // namespace detail

/**
 * 引擎线程：把一批写请求应用到当前页面的回调（按 page + label + kind 精确匹配，未知目标
 * 忽略并跳过；滑条 / 整型 / 三维按声明范围夹取）。文本条目不可写。
 * @param pages 当帧页面（回调仍有效）
 * @param writes 待应用写请求
 * @return 实际命中的条数（测试 / 归因用）
 */
export size_t applyParamWrites(std::vector<ParamPage>& pages, const std::vector<ParamWrite>& writes) {
	size_t applied = 0;
	for (const ParamWrite& write : writes) {
		ParamPage* page = detail::findPage(pages, write.page);
		if (page == nullptr || write.kind == ParamEntryKind::Text)
			continue;
		bool hit = false;
		switch (write.kind) {
			case ParamEntryKind::Slider: hit = detail::applySlider(*page, write); break;
			case ParamEntryKind::SliderInt: hit = detail::applySliderInt(*page, write); break;
			case ParamEntryKind::Bool: hit = detail::applyBool(*page, write); break;
			case ParamEntryKind::Color3: hit = detail::applyColor(*page, write); break;
			case ParamEntryKind::Drag3: hit = detail::applyDrag(*page, write); break;
			case ParamEntryKind::Text: break;  // 上面已早退；这里穷尽枚举
		}
		if (hit)
			++applied;
	}
	return applied;
}

}  // namespace Knodax
