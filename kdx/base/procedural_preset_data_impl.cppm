module;
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <fmt/ranges.h>  // fmt::join（可用性判据失败时把原因拼成一行）
/**
 * procedural_preset_data 的实现分区单元（module procedural_preset_data:impl;）。
 *
 * 【为什么从 475 代码行的单体拆成两个模块】缝 = **输入形态与失效形态**：
 *   · `procedural_preset_parse` 吃"磁盘上的一个路径"，失效形态 = **该炸的时候没炸**
 *     （缺文件 / 沙箱被破 / 键名拼错 / 数值非法被静默兜底）；
 *   · 本单元吃"一次查表请求"，失效形态 = **该装载的时候没装载 / 该出声的时候没出声**
 *     （惰性早退过头 ⟹ 出厂场景被拖去要文件；寻址漂 ⟹ 烘了源码树绝对路径；
 *      首装旗说谎 ⟹ "永远不装载"的假实现全绿）。
 * 两套判据互不相干，压在一个文件里会互相掩护，而 4b-1（闭式追交器）要加的校验**只属于前一侧**。
 * 完整裁决 → `procedural_preset_parse.cppm` 头注释 + git:docs/rtgi批2_场景TLAS.md §1.9.6。
 *
 * 【搬移无损性】本单元的函数体逐字搬自拆分前的自己（除 loadProceduralPresetData 的调用序列
 * 整段搬进 parseProceduralPresetFile），非注释行多重集差 = 0 的核对与读数 → §1.9.6。
 */
module procedural_preset_data:impl;

import procedural_preset_data;   // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import procedural_preset_parse;  // 解析与校验（本单元只留"路径 + 惰性 + 缓存 + 抛口径"）
import kdxstd;
import kdxlogger;  // 加载行（工具侧独立解析的对照对象）

namespace Knodax {
namespace {

/** 数据档的跨调用状态（只有下面 `presetState()` 能拿到它）。 */
struct PresetState {
	std::string overridePath;  ///< 测试侧路径覆盖（空 = 用 CWD 相对路径）
	bool loaded = false;       ///< 首次成功装载后置真（**只置真不回退**）
};

/**
 * 路径覆盖 + "已装载"旗 —— 本模块**唯一**的可变状态，收在函数内 static 里。
 *
 * 🔴 为什么不是 namespace 作用域的全局：本仓 §9 R-EC4 对 kdx 下的 .cppm 的要求是
 * **namespace 作用域可变变量 0 条**（基线里只有 profiler 那一处存量，"只准降不准升，
 * 新增的处置是搬进 registry context / 函数参数 / 类成员，不是去登记额度"）。
 * 这两样确实需要跨调用活着（一个是进程级配置、一个是首装旗），但没有 VkDevice 也不属于
 * 场景状态 ⟹ 形态取"函数内 static"（C++11 起线程安全初始化），访问只经本函数。
 * @param override_path     非空指针 = 本次调用当作**设置**覆盖路径（同值幂等；已装载后换路径 = 抛）
 * @param mark_loaded       为真 = 本次调用当作**装载成功**落旗（`procPresets()` 专用）
 * @param query_loaded_only 为真 = 只读旗，任何参数都不生效
 * @return 状态本体（调用方只读它需要的字段）
 */
inline PresetState& presetState(const std::string_view* override_path = nullptr,
	bool mark_loaded = false, bool query_loaded_only = false) {
	static PresetState state;
	if (query_loaded_only)
		return state;
	if (override_path) {
		if (*override_path == state.overridePath)
			return state;  // 幂等：每个用例第一行都会调它
		// 🔴 已装载过再**换**路径 = 静默给出"另一个文件的内容"，正是本刀要消灭的形态 ⟹ 直接拒。
		if (state.loaded)
			throw std::runtime_error("setProceduralPresetDataPathForTest: 预设表已装载，"
				"不能换数据档路径（覆盖必须在首次装载之前）");
		state.overridePath = std::string{*override_path};
	}
	if (mark_loaded)
		state.loaded = true;
	return state;
}

/** 逐枚打一行 INFO（工具侧独立解析的**逐字对照对象**；字段顺序与工具输出一致）。 */
void logLoadedPresets(const ProceduralPresetTable& table) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("proc_preset: 装载 {} 枚预设 <- {}", table.presets.size(), proceduralPresetDataPath());
	for (const auto& p : table.presets) {
		const glm::vec4& c = p.appearance.baseColor;
		if (p.shape == ProcShapeKind::uvSphere) {
			logger->info("proc_preset: type={} key={} shape={} radius={:.6g} stacks={} slices={} "
				"baseColor={:.6g},{:.6g},{:.6g},{:.6g} metallic={:.6g} roughness={:.6g}",
				p.type, p.key, shapeNameOf(p.shape), p.radius, p.stacks, p.slices, c.r, c.g, c.b, c.a,
				p.appearance.metallic, p.appearance.roughness);
			continue;
		}
		logger->info("proc_preset: type={} key={} shape={} halfExtent={:.6g} halfWidth={:.6g} "
			"halfHeight={:.6g} halfThickness={:.6g} baseColor={:.6g},{:.6g},{:.6g},{:.6g} "
			"metallic={:.6g} roughness={:.6g}",
			p.type, p.key, shapeNameOf(p.shape), p.halfExtent, p.halfWidth, p.halfHeight,
			p.halfThickness, c.r, c.g, c.b, c.a, p.appearance.metallic, p.appearance.roughness);
	}
}

}  // namespace

std::string_view proceduralPresetDataPath() {
	// 引擎侧**恒为 CWD 相对路径**（本函数编在 kdxbase 里，看不到测试目标才有的宏；
	// 为什么不能在这里 `#ifdef` → 接口注释）。测试侧覆盖若非空则优先。
	const auto& state = presetState();
	return state.overridePath.empty() ? kProcPresetDataRelativePath
									  : std::string_view{state.overridePath};
}

void setProceduralPresetDataPathForTest(std::string_view path) {
	presetState(&path);  // 幂等与"已装载后不许换路径"都在 presetState 里
}

bool procPresetTypeMaybe(std::string_view type) {
	return type.compare(0, kProcTypePrefix.size(), kProcTypePrefix) == 0;
}

std::expected<ProceduralPresetTable, Error> loadProceduralPresetData(std::string_view path) {
	// 路径解析归本模块（"按哪条路径装载"是生命周期问题），**解析与校验全在 procedural_preset_parse**
	// （"这个输入该不该炸"是解析问题）。两边各自出声，互不掩护。
	if (path.empty())
		path = proceduralPresetDataPath();
	auto table = parseProceduralPresetFile(path);
	if (!table)
		return table;
	logLoadedPresets(*table);  // 只在**全部校验通过**后打（半坏的档不该留下"装载成功"的指纹）
	return table;
}

const ProceduralPresetTable& procPresets() {
	static const ProceduralPresetTable stored = [] {
		auto loaded = loadProceduralPresetData();
		if (!loaded)
			throw std::runtime_error(loaded.error().describe());
		if (const auto why = checkProceduralPresetsUsable(*loaded); !why.empty())
			throw std::runtime_error(fmt::format(
				"procedural preset data 可用性判据失败（{}）：{}", proceduralPresetDataPath(),
				fmt::join(why, "；")));
		return *loaded;
	}();
	presetState(nullptr, true);  // 只在**全部校验通过**后落旗（抛出去 ⟹ 到不了这一行）
	return stored;
}

bool proceduralPresetLoaded() {
	return presetState(nullptr, false, true).loaded;
}

}  // namespace Knodax
