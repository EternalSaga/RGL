module;
#include <fmt/format.h>
module diagnostics:material_debug;

import diagnostics;  // 分区必须显式 import 主接口（枚举/配置/键轨迹声明）
import kdxstd;
import lua_config;   // LuaTable（配置解析边界）

// diagnostics 的**材质标定 debug 视图枚举**分区（A3d-1）。
//
// ## 为什么是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 本分区只回答「material_debug 字符串 ↔ MaterialDebugView 枚举 ↔ shader push 编码」与它
// 的配置解析（解析失败 fail-fast）；诊断配置主体（门回显表/通用门解析/毒化/探针）仍住
// `:impl`。触发点 = A3d-1 给 diagnostics_impl 加本键后实测 515/500 代码行，按职责把这两类
// 映射搬出（与 `asset_profile:lua_read` / `:material` 的同类拆法一致），不压行数。

namespace Knodax {

namespace {

/** `material_debug` 字符串 → 枚举；未知值返回 nullopt（调用方给 fail-fast 消息）。 */
std::optional<MaterialDebugView> materialDebugViewFromName(std::string_view name) {
	if (name == "off")
		return MaterialDebugView::off;
	if (name == "diffuse_base")
		return MaterialDebugView::diffuseBase;
	if (name == "spec_f0")
		return MaterialDebugView::specF0;
	if (name == "transmission")
		return MaterialDebugView::transmission;
	if (name == "roughness")
		return MaterialDebugView::roughness;
	return std::nullopt;
}

}  // namespace

/** `materialDebugViewName` 定义（与 `applyMaterialDebugKey` 的解析表同集合）。 */
const char* materialDebugViewName(MaterialDebugView view) {
	switch (view) {
		case MaterialDebugView::off: return "off";
		case MaterialDebugView::diffuseBase: return "diffuse_base";
		case MaterialDebugView::specF0: return "spec_f0";
		case MaterialDebugView::transmission: return "transmission";
		case MaterialDebugView::roughness: return "roughness";
	}
	return "?";
}

/** `materialDebugViewShaderCode` 定义（= shader 的 `kMaterialDebug*` 常量）。 */
uint32_t materialDebugViewShaderCode(MaterialDebugView view) {
	return static_cast<uint32_t>(view);
}

/**
 * `material_debug` 字符串枚举读取段（A3d-1）：off / diffuse_base / spec_f0 / transmission /
 * roughness，**未知值 = 解析期 fail-fast**（同 cull_replay：静默回落 = 以为在拍某视图，其实
 * 拍的是默认/空门）。
 * @param root diagnostics.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息
 * @param trace 键轨迹（缺键也记）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
std::optional<std::string> applyMaterialDebugKey(const LuaTable& root, DiagnosticsConfig& cfg,
	std::string_view path, DiagnosticsKeyTrace& trace) {
	trace.read.emplace_back("material_debug");
	std::optional<std::string> raw = root["material_debug"].asString();
	if (!raw)
		return std::nullopt;
	const auto parsed = materialDebugViewFromName(*raw);
	if (!parsed)
		return fmt::format(
			"diagnostics config ({}): material_debug must be \"off\", \"diffuse_base\", "
			"\"spec_f0\", \"transmission\" or \"roughness\", got \"{}\"",
			path, *raw);
	cfg.materialDebug = *parsed;
	return std::nullopt;
}

}  // namespace Knodax
