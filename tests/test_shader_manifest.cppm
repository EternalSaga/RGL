module;
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>
/**
 * test_shader_manifest —— `shader_manifest.tsv` 纯解析器的判据（kdxbase，纯 CPU）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 正例/反例全是手写清单文本（不依赖 build 目录产物，测试可单独跑）；期望的字段、
 * 阶段枚举、deps 顺序与错误消息关键词独立写在用例里。stage 词表由本文件逐个断言。
 *
 * ## 变异红线（改哪一行 → 哪条用例红）
 *
 * M1 删空行/`#` 注释跳过 → 正例在头部注释/空行处报列数错，整个正例 FAIL；
 * M2 按任意空白切列或容忍列数 ≠5 →「列数错（4 列 / 6 列）」用例红；flags 含空格
 *    的正例在按空白切列时被拆成 6 列而 FAIL；
 * M3 parseShaderStage 把未知文本映射成 Unknown（不拒绝）→「stage 非法」用例红；
 * M4 删 output 非空检查 →「空 output」用例红；
 * M5 删 source 非空检查 →「空 source」用例红；
 * M6 删 duplicate output 检查 →「duplicate output」用例红（点名行号/键）；
 * M7 删空条目检查 →「无条目」用例红；
 * M8 deps 切分不校验空项（或忽略 deps 列）→「空 deps 段」反例红 / 正例 deps 断言红；
 * M9 shaderStageName / parseShaderStage 任一词拼错或枚举值错配 →「stage 名称与解析」
 *    用例红；
 * M10 错误码改成 ConfigLoadFailed 之外 → expectParseError 的 code 断言红；
 * M11 行号不按物理行累计（从 0 起或跳过注释不计数）→「带注释/空行后的行号」反例红。
 */
export module test_shader_manifest;

import kdxstd;
import shader_manifest;
import vkerror;

namespace Knodax {
namespace {

/** 断言解析失败、错误码 = ConfigLoadFailed，且消息含全部片段（逐条可归因）。 */
void expectParseError(std::string_view text, std::initializer_list<std::string_view> fragments) {
	auto result = parseShaderManifest(text);
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺 '" << fragment << "'：" << result.error().message);
}

}  // namespace

TEST_CASE("shader_manifest：stage 名称与解析（六词严格）") {
	CHECK(shaderStageName(ShaderStage::Mesh) == "mesh");
	CHECK(shaderStageName(ShaderStage::Frag) == "frag");
	CHECK(shaderStageName(ShaderStage::Comp) == "comp");
	CHECK(shaderStageName(ShaderStage::Task) == "task");
	CHECK(shaderStageName(ShaderStage::Trace) == "trace");
	CHECK(shaderStageName(ShaderStage::Unknown) == "unknown");
	CHECK(parseShaderStage("mesh") == ShaderStage::Mesh);
	CHECK(parseShaderStage("frag") == ShaderStage::Frag);
	CHECK(parseShaderStage("comp") == ShaderStage::Comp);
	CHECK(parseShaderStage("task") == ShaderStage::Task);
	CHECK(parseShaderStage("trace") == ShaderStage::Trace);
	CHECK(parseShaderStage("unknown") == ShaderStage::Unknown);
	CHECK_FALSE(parseShaderStage("compute").has_value());
	CHECK_FALSE(parseShaderStage("MESH").has_value());
	CHECK_FALSE(parseShaderStage("vertex").has_value());
	CHECK_FALSE(parseShaderStage("").has_value());
	CHECK_FALSE(parseShaderStage("mesh ").has_value());
}

TEST_CASE("shader_manifest：正例（各阶段 / 多 deps / flags 含空格 / 注释 / 空行 / 空字段列）") {
	const std::string text =
		"# shader manifest header\n"
		"# second comment line\n"
		"\n"
		"generated_shaders/model.mesh.spv\tmodel.mesh.slang\tmesh\t"
		"-target spirv -capability spvDescriptorHeapEXT\tmodel.mesh.slang,model.slang,scene.slang\n"
		"generated_shaders/light.frag_IZB_CONSUME.spv\tlight.frag.slang\tfrag\t"
		"-target spirv -DIZB_CONSUME\tlight.frag.slang,scene.slang\n"
		"generated_shaders/cull.comp.spv\tcull.comp.slang\tcomp\t\tcull.comp.slang\n"
		"generated_shaders/shadow_meshlet.task.spv\tshadow_meshlet.task.slang\ttask\t"
		"-target spirv\tshadow_meshlet.task.slang\n"
		"generated_shaders/rt_gt.trace.spv\trt_gt.trace.slang\ttrace\t"
		"-flags with spaces\trt_gt.trace.slang\n"
		"generated_shaders/odd.stage.spv\todd.stage.slang\tunknown\t"
		"-target spirv\t\n";
	auto result = parseShaderManifest(text);
	REQUIRE(result.has_value());
	REQUIRE(result->size() == 6u);
	CHECK((*result)[0].output == "generated_shaders/model.mesh.spv");
	CHECK((*result)[0].source == "model.mesh.slang");
	CHECK((*result)[0].stage == ShaderStage::Mesh);
	CHECK((*result)[0].flags == "-target spirv -capability spvDescriptorHeapEXT");
	REQUIRE((*result)[0].deps.size() == 3u);
	CHECK((*result)[0].deps[0] == "model.mesh.slang");
	CHECK((*result)[0].deps[1] == "model.slang");
	CHECK((*result)[0].deps[2] == "scene.slang");
	CHECK((*result)[1].stage == ShaderStage::Frag);
	CHECK((*result)[1].flags == "-target spirv -DIZB_CONSUME");
	REQUIRE((*result)[1].deps.size() == 2u);
	CHECK((*result)[1].deps[1] == "scene.slang");
	CHECK((*result)[2].stage == ShaderStage::Comp);
	CHECK((*result)[2].flags.empty());
	REQUIRE((*result)[2].deps.size() == 1u);
	CHECK((*result)[3].stage == ShaderStage::Task);
	CHECK((*result)[4].stage == ShaderStage::Trace);
	CHECK((*result)[4].flags == "-flags with spaces");
	CHECK((*result)[5].stage == ShaderStage::Unknown);
	CHECK((*result)[5].deps.empty());
}

TEST_CASE("shader_manifest：没有注释/尾空行也正常（单行）") {
	auto result = parseShaderManifest(
		"generated_shaders/a.frag.spv\ta.frag.slang\tfrag\t-flag\ta.frag.slang");
	REQUIRE(result.has_value());
	REQUIRE(result->size() == 1u);
	CHECK((*result)[0].stage == ShaderStage::Frag);
	CHECK((*result)[0].flags == "-flag");
}

TEST_CASE("shader_manifest：列数不是 5 拒绝（带行号）") {
	expectParseError(
		"generated_shaders/a.comp.spv\ta.comp.slang\tcomp\t-flag\n",
		{"line 1", "expected 5", "got 4"});
	expectParseError(
		"generated_shaders/a.comp.spv\ta.comp.slang\tcomp\t-fl\tag\ta.comp.slang\n",
		{"line 1", "expected 5", "got 6"});
}

TEST_CASE("shader_manifest：stage 非法拒绝（带行号与非法文本）") {
	expectParseError(
		"# header\n"
		"\n"
		"generated_shaders/bad.comp.spv\tbad.comp.slang\tcompute\t-flag\tbad.comp.slang\n",
		{"line 3", "unknown stage", "compute"});
	expectParseError(
		"generated_shaders/bad.comp.spv\tbad.comp.slang\tMESH\t-flag\tbad.comp.slang\n",
		{"line 1", "unknown stage", "MESH"});
	expectParseError(
		"generated_shaders/bad.comp.spv\tbad.comp.slang\t\t-flag\tbad.comp.slang\n",
		{"line 1", "unknown stage"});
}

TEST_CASE("shader_manifest：空 output / 空 source 拒绝（带行号）") {
	expectParseError(
		"\tmodel.mesh.slang\tmesh\t-flag\tmodel.mesh.slang\n",
		{"line 1", "output", "non-empty"});
	expectParseError(
		"generated_shaders/a.mesh.spv\t\tmesh\t-flag\ta.mesh.slang\n",
		{"line 1", "source", "non-empty"});
}

TEST_CASE("shader_manifest：duplicate output 拒绝（点名 output 与两处行号）") {
	expectParseError(
		"generated_shaders/dup.spv\ta.mesh.slang\tmesh\t-flag\ta.mesh.slang\n"
		"# comment\n"
		"generated_shaders/dup.spv\tb.mesh.slang\tmesh\t-flag\tb.mesh.slang\n",
		{"line 3", "duplicate output", "generated_shaders/dup.spv", "line 1"});
}

TEST_CASE("shader_manifest：空条目拒绝（只有注释与空行）") {
	expectParseError("\n# only comment\n\n# another\n", {"no entries"});
	expectParseError("", {"no entries"});
}

TEST_CASE("shader_manifest：deps 空段/尾逗号拒绝（带行号）") {
	expectParseError(
		"generated_shaders/a.comp.spv\ta.comp.slang\tcomp\t-flag\ta.comp.slang,,b.slang\n",
		{"line 1", "deps", "empty entry"});
	expectParseError(
		"generated_shaders/a.comp.spv\ta.comp.slang\tcomp\t-flag\ta.comp.slang,\n",
		{"line 1", "deps", "empty entry"});
	expectParseError(
		"generated_shaders/a.comp.spv\ta.comp.slang\tcomp\t-flag\t,a.comp.slang\n",
		{"line 1", "deps", "empty entry"});
}

TEST_CASE("shader_manifest：行号按物理行累计（注释/空行计入）") {
	expectParseError(
		"# c1\n"
		"# c2\n"
		"\n"
		"generated_shaders/a.comp.spv\ta.comp.slang\tcomp\t-flag\n",
		{"line 4", "expected 5", "got 4"});
}

}  // namespace Knodax
