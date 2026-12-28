module;
#include <fmt/format.h>
/**
 * shader_manifest —— shader 编译配方清单（`shader_manifest.tsv`）的纯解析器
 * （kdxbase，纯 CPU、零设备、零文件 IO）。
 *
 * ## 这条缝是什么
 *
 * 单一来源 = CMake 里 `kdx_shader*` 的产物声明 → configure 期写出基础配方
 * `shader_recipes.tsv` → 构建期 `tools/gen_shader_manifest.py` 展开源/输出/阶段/
 * 完整 slangc flags/import 闭包 → `build/kdx/generated_shaders/shader_manifest.tsv`。
 * 输入 = 清单文本；输出 = `std::vector<ShaderRecipe>`。文件在哪、什么时候读归调用方
 * （热重载器），本模块只解析文本；零设备零 IO ⟹ 住 kdxbase，`just test` 可用手写
 * 文本闭环断言。
 *
 * ## 列与校验口径（严格拒绝，不静默跳过）
 *
 * 每行 5 列 tab 分隔：`output_rel\tsource_rel\tstage\tflags\tdeps_comma`。
 * - 跳过空行与 `#` 开头的注释行（含生成器文件头）；
 * - 必须恰 5 列；`output` / `source` 必填非空；`flags` 允许为空（生成物恒含公共
 *   flags，但解析器不把「无额外 flag」当格式错；列本身必须存在）；
 * - `stage` 只认 `mesh` / `frag` / `comp` / `task` / `trace` / `unknown`（大小写敏感）。
 *   未知非空文本直接拒绝并带行号——生成器的后缀表与本枚举是同一套词表，拼错说明
 *   两侧漂了；悄悄归到 Unknown 会把「阶段覆盖缺失」藏起来；
 * - `deps_comma` 空 = 空 vector；非空按 `,` 切分、逐项非空（拒绝空段/尾逗号）；
 * - `duplicate output` 拒绝（点名 output、当前行与首次出现行）；
 * - 没有任何条目 = 错误（空清单不是「零依赖」而是生成链坏了）。
 *
 * 错误码统一 `ConfigLoadFailed`（与 subsystem_manifest 同族：都是文本清单解析失败）。
 */
export module shader_manifest;

import kdxstd;
import vkerror;

namespace Knodax {

/** shader 阶段（清单 stage 列的枚举形态）。 */
export enum class ShaderStage : uint8_t {
	Mesh,     ///< mesh shader（`.mesh.slang`）
	Frag,     ///< fragment shader（`.frag.slang`）
	Comp,     ///< compute shader（`.comp.slang`）
	Task,     ///< task/mesh pipeline task shader（`.task.slang`）
	Trace,    ///< ray tracing shader（`.trace.slang`）
	Unknown,  ///< 工具显式归类为 `unknown` 的其它后缀
};

/**
 * 阶段 → 清单词（`mesh` / `frag` / `comp` / `task` / `trace` / `unknown`）。
 * @param stage 阶段枚举
 * @return 稳定小写名字
 */
export [[nodiscard]] std::string_view shaderStageName(ShaderStage stage);

/**
 * 清单词 → 阶段枚举（严格：只认六个词、大小写敏感；其它串 = nullopt）。
 * @param text stage 列文本
 * @return 命中枚举；未知文本 = nullopt（调用方应报格式错并带行号）
 */
export [[nodiscard]] std::optional<ShaderStage> parseShaderStage(std::string_view text);

/** 清单里一条 shader 编译配方（字段与列一一对应；deps 含主源本身）。 */
export struct ShaderRecipe {
	std::string output;  ///< 输出 SPV 路径（相对构建 CWD，如 generated_shaders/model.mesh.spv）
	std::string source;  ///< 主源路径（相对 shaders 目录，如 model.mesh.slang）
	ShaderStage stage = ShaderStage::Unknown;  ///< 阶段
	std::string flags;  ///< 完整 slangc flags（公共 flags + 额外 flags；可为空）
	std::vector<std::string> deps;  ///< import/include 传递闭包（相对 shaders 目录，升序，含主源）
};

/**
 * 解析 `shader_manifest.tsv` 文本（列与校验口径见文件头）。
 * @param text 清单全文
 * @return 条目列表；失败 = ConfigLoadFailed，message 带行号与出错列/键
 */
export [[nodiscard]] std::expected<std::vector<ShaderRecipe>, Error> parseShaderManifest(
	std::string_view text);

namespace {

/** 构造 ConfigLoadFailed（值通道，不抛异常）。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 按 tab 切列（保留空字段；返回列视图列表）。 */
[[nodiscard]] std::vector<std::string_view> splitTabs(std::string_view line) {
	std::vector<std::string_view> cols;
	size_t start = 0;
	while (true) {
		const size_t tab = line.find('\t', start);
		if (tab == std::string_view::npos) {
			cols.push_back(line.substr(start));
			break;
		}
		cols.push_back(line.substr(start, tab - start));
		start = tab + 1;
	}
	return cols;
}

/** 解析 deps_comma：空 = 空 vector；非空按 ',' 切分，逐项非空。 */
[[nodiscard]] std::expected<std::vector<std::string>, Error> parseDeps(
	std::string_view field, size_t line_no) {
	std::vector<std::string> deps;
	if (field.empty())
		return deps;
	size_t start = 0;
	while (true) {
		const size_t comma = field.find(',', start);
		const std::string_view item = comma == std::string_view::npos
			? field.substr(start)
			: field.substr(start, comma - start);
		if (item.empty())
			return bad(fmt::format(
				"shader manifest: line {}: column 'deps' has an empty entry (field '{}')",
				line_no, field));
		deps.emplace_back(item);
		if (comma == std::string_view::npos)
			break;
		start = comma + 1;
	}
	return deps;
}

/** 找重复 output：已存在则返回其首次行号，否则 nullopt。 */
[[nodiscard]] std::optional<size_t> firstOutputLine(
	const std::vector<ShaderRecipe>& recipes, const std::vector<size_t>& lines,
	std::string_view output) {
	for (size_t i = 0; i < recipes.size(); ++i)
		if (recipes[i].output == output)
			return lines[i];
	return std::nullopt;
}

/** 解析单条数据行（已跳过注释/空行）并追加到 recipes；失败返回 Error（带行号）。 */
[[nodiscard]] std::expected<void, Error> parseRow(std::string_view line, size_t line_no,
	std::vector<ShaderRecipe>& recipes, std::vector<size_t>& lines) {
	const std::vector<std::string_view> cols = splitTabs(line);
	if (cols.size() != 5)
		return bad(fmt::format(
			"shader manifest: line {}: expected 5 tab-separated columns "
			"(output, source, stage, flags, deps), got {}",
			line_no, cols.size()));
	if (cols[0].empty())
		return bad(fmt::format(
			"shader manifest: line {}: column 'output' must be non-empty", line_no));
	if (cols[1].empty())
		return bad(fmt::format(
			"shader manifest: line {}: column 'source' must be non-empty", line_no));
	const std::optional<ShaderStage> stage = parseShaderStage(cols[2]);
	if (!stage)
		return bad(fmt::format(
			"shader manifest: line {}: unknown stage '{}' "
			"(expected mesh|frag|comp|task|trace|unknown)",
			line_no, cols[2]));
	if (const std::optional<size_t> first = firstOutputLine(recipes, lines, cols[0]))
		return bad(fmt::format(
			"shader manifest: line {}: duplicate output '{}' (first seen at line {})",
			line_no, cols[0], *first));
	auto deps = parseDeps(cols[4], line_no);
	if (!deps)
		return std::unexpected(std::move(deps.error()));
	recipes.push_back(ShaderRecipe{
		.output = std::string(cols[0]),
		.source = std::string(cols[1]),
		.stage = *stage,
		.flags = std::string(cols[3]),
		.deps = std::move(*deps),
	});
	lines.push_back(line_no);
	return {};
}

}  // namespace

/** 阶段 → 清单词（接口语义见上方声明注释）。 */
std::string_view shaderStageName(ShaderStage stage) {
	switch (stage) {
		case ShaderStage::Mesh: return "mesh";
		case ShaderStage::Frag: return "frag";
		case ShaderStage::Comp: return "comp";
		case ShaderStage::Task: return "task";
		case ShaderStage::Trace: return "trace";
		case ShaderStage::Unknown: return "unknown";
	}
	return "unknown";
}

/** 清单词 → 阶段枚举（接口语义见上方声明注释）。 */
std::optional<ShaderStage> parseShaderStage(std::string_view text) {
	if (text == "mesh") return ShaderStage::Mesh;
	if (text == "frag") return ShaderStage::Frag;
	if (text == "comp") return ShaderStage::Comp;
	if (text == "task") return ShaderStage::Task;
	if (text == "trace") return ShaderStage::Trace;
	if (text == "unknown") return ShaderStage::Unknown;
	return std::nullopt;
}

/** 解析 `shader_manifest.tsv` 文本（接口语义见上方声明注释）。 */
std::expected<std::vector<ShaderRecipe>, Error> parseShaderManifest(std::string_view text) {
	std::vector<ShaderRecipe> recipes;
	std::vector<size_t> lines;
	size_t line_no = 0;
	size_t start = 0;
	while (start <= text.size()) {
		const size_t newline = text.find('\n', start);
		std::string_view line = newline == std::string_view::npos
			? text.substr(start)
			: text.substr(start, newline - start);
		++line_no;
		if (!line.empty() && line.back() == '\r')
			line.remove_suffix(1);
		if (!line.empty() && line.front() != '#') {
			if (auto row = parseRow(line, line_no, recipes, lines); !row)
				return std::unexpected(std::move(row.error()));
		}
		if (newline == std::string_view::npos)
			break;
		start = newline + 1;
	}
	if (recipes.empty())
		return bad("shader manifest: no entries (only comments/blank lines)");
	return recipes;
}

}  // namespace Knodax
