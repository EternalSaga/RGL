export module render_graph_config;

import kdxstd;
import vkerror;
import render_graph;

namespace Knodax {

// 渲染图选路配置（configs/render_graph.lua → RgGraphSelection）。
//
// ## 选路语义（阶段 3 P1：显式选路 + 图源统一 Lua plan）
// 本文件只回答「用哪份 Lua base/stylized 图源」，不再声明 attachment/pass 数据表，
// 也不再隐式回落 C++ 内建图。唯一两种合法形态：
//   ① `return { preset = "<preset>" }` → `plan base`（`kdx/data/plans/base/<preset>.lua`）；
//   ② `return { graph = "stylized/<name>" }` → `plan stylized`
//      （`kdx/data/plans/stylized/<name>.lua`）。
// 空表 / 缺文件 / 旧 `attachments` / `passes` 数据表形态 / `variant` 键 / 两个键同时出现
// 全部结构化失败（ConfigLoadFailed，消息点名改用 Lua plan 选路），不静默回落。
//
// 选路结果经 `RgGraphState::preset`（key = `<preset>` 或 `stylized/<name>`）传给装配层；
// base plan 每次 `assembleGraph` 按当前选路重新求值（`LuaBasePlanProvider`，失败 =
// 结构化拒绝，不回落 C++ 图）。加载 = lua_cpp `Lib::None` 沙箱（无标准库/IO）。

/**
 * 渲染图选路（`render_graph.lua` 的显式解析结果）。
 */
export struct RgGraphSelection {
	bool stylized = false;  ///< false = `preset`（plan base）；true = `graph = "stylized/<name>"`
	std::string name;       ///< preset 名 / stylized 名（不含 `stylized/` 前缀）
	/**
	 * 传给 `RgGraphState::preset` / `RgBasePlanProvider::resolve` 的选路 key。
	 * @return `stylized/<name>`（stylized）或 `<preset>`（base）
	 */
	[[nodiscard]] std::string key() const {
		return stylized ? "stylized/" + name : name;
	}
};

/**
 * 从 Lua 配置解析渲染图选路（configs/render_graph.lua → RgGraphSelection）。
 * 缺文件 / 空表 / 旧 attachments/passes 数据表形态 / variant / 未知键 / 两键同现 /
 * 名字非法 / 脚本或类型错误 → `ConfigLoadFailed`，消息点名规范的 Lua plan 选路形态。
 * @param path 配置文件路径（相对 CWD，须为 build/kdx）
 * @return 选路；解析失败返回 Error
 */
export [[nodiscard]] std::expected<RgGraphSelection, Error> loadRenderGraphConfig(std::string_view path);

}  // namespace Knodax
