module;
#include <glm/glm.hpp>

export module param_registry;

import rlstd;

namespace RGL {

/**
 * 调试面板参数条目（Phase 10 批 10.2b；git:docs/archive/phase10_plan.md §3.2）。
 *
 * **单一事实来源约定**：条目只携带「语义层（label/range/speed）+ 读写回调对」，
 * **不镜像任何 GPU 布局**——字段结构由回调两端各自引用源头类型（ECS 组件 /
 * SceneEnv ctx / 反射生成物），布局改动自动跟随，注册表零副本。写入通道时序 =
 * 改 ctx/组件本体，`renderListSystem` 下一帧消费（生效 = 下一帧）。
 *
 * 条目由 `buildDebugParamPages(registry)` 每帧重建（调试路径，分配可接受；
 * 回调捕获的组件指针在重建帧内即取即用，无跨帧悬垂）。
 */

/** 标量滑条条目（曝光/intensity/range 类）。get 读源、set 写源（下一帧生效）。 */
export struct SliderEntry {
	std::string label;
	float minValue = 0.0f;
	float maxValue = 1.0f;
	float speed = 0.01f;  // 拖拽灵敏度（imgui DragSpeed 语义）
	std::function<float()> get;
	std::function<void(float)> set;
};

/** 颜色编辑条目（灯光色/ambient，HDR 线性域，0..1 滑面 + 自由拖拽）。 */
export struct Color3Entry {
	std::string label;
	std::function<glm::vec3()> get;
	std::function<void(const glm::vec3&)> set;
};

/** 三维拖拽条目（光方向类向量；speed 为 imgui DragFloat3 语义）。 */
export struct Drag3Entry {
	std::string label;
	float minValue = -10.0f;
	float maxValue = 10.0f;
	float speed = 0.05f;
	std::function<glm::vec3()> get;
	std::function<void(const glm::vec3&)> set;
};

/** 整型滑条条目（材质 id 选择器等离散量）。 */
export struct SliderIntEntry {
	std::string label;
	int minValue = 0;
	int maxValue = 0;
	std::function<int()> get;
	std::function<void(int)> set;
};

/** 布尔开关条目（运行期图特性开关等；点击时 set 一次）。 */
export struct BoolEntry {
	std::string label;
	std::function<bool()> get;
	std::function<void(bool)> set;
};

/** 只读文本行（信息提示：如"材质 M3 · 共享实体数 12"）。 */
export struct TextEntry {
	std::function<std::string()> text;
};

/**
 * 面板跨帧持久状态（registry context，main emplace；param_registry 契约类型）。
 * 选择器类 UI 态（当前页/当前材质）不在条目里（条目每帧重建），集中放这里由
 * buildDebugParamPages 读写。
 */
export struct DebugPanelState {
	uint32_t materialSel = 0;  // 材质页当前材质 id（buildDebugParamPages 每帧按 materialSize 钳位）
	// 批 10.7：点选跳转请求（一次性）。pickingTick 检出「本帧有新选中」时置位，
	// buildParamTabs 消费后清零——不跨帧保持，故不会把用户从别的页反复弹回。
	// 为什么不用 imgui 自己的 tab 记忆：BeginTabBar 的选中态由 imgui 内部按 label
	// 维持，外部无法「主动切过去」，只能靠 ImGuiTabItemFlags_SetSelected 触发
	// 一次切换（仍需知道自己想切到哪一页，故要有这个请求位）。
	bool pendingSelectJump = false;
};

/** 参数页（面板一个 Tab 页；页名 = 参数组名，如"渲染"/"灯光"）。 */
export struct ParamPage {
	std::string name;
	// 批 10.7：点选跳转目标标记——true = 「点中物体后应切到本页」。构建器在
	// DebugPanelState.pendingSelectJump 为真时给「选中」页置位，buildParamTabs 据此
	// 传 ImGuiTabItemFlags_SetSelected 并清零请求。放在页结构上（而非让 imgui 层
	// 认页名字符串）= 跳转目标由构建器声明，渲染层零业务知识。
	bool selectOnPick = false;
	std::vector<SliderEntry> sliders;
	std::vector<SliderIntEntry> intSliders;
	std::vector<BoolEntry> bools;
	std::vector<Color3Entry> colors;
	std::vector<Drag3Entry> drags;
	std::vector<TextEntry> texts;
};

}  // namespace RGL
