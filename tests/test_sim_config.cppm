module;
#include <doctest/doctest.h>
/**
 * test_sim_config —— configs/sim.lua 解析层（`kdx/base/sim/sim_config.cppm`）的**无设备判据**。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 所有期望值都是测试源码里手写的闭式值（mode 闭集合、60 / 4 / 0.1、边界 10..1000 /
 * 1..16 / 0.01..1），不读 sim.lua、不读被测模块的任何常量。1/60 是数学值，逐位 `==`
 * 钉住（非 NaN 的 float 相等即逐位相等，这里刻意不用 Approx）。
 *
 * ## 变异红线（每条都给一个可红的用例）
 *
 * 1. **解析器忽略未知键**（M3）→ 「未知键 fail-fast」红：多写的 `bogus` 必须拒启动；
 * 2. 删掉某个范围检查 → 对应的「越界拒绝」红（9 / 1001、0 / 17、0.009 / 1.1）；
 * 3. 把 `fixedStepSeconds()` 换成硬编码 1/60 → 「逐位」用例在 fixed_hz=120 时红；
 * 4. 键改成可选并回落默认值 → 「缺键」红（缺哪个键就点名哪个）；
 * 5. `mode` 未知字符串静默回落 realtime → 「未知 mode fail-fast」红。
 *
 * 阳性锚点纪律：合法档用例先逐字段断言解析结果、再断言派生值；缺键/越界的反向
 * 用例都建立在「同一份合法档只改一处」之上，否则红的原因不可归因。
 */
export module test_sim_config;

import kdxstd;
import lua_config;   // parseLuaConfig
import vkerror;      // ErrorCode::ConfigLoadFailed
import sim_config;

namespace Knodax {
namespace {

/** 执行一段合法 Lua 文本 → 根表 → SimTuning（语法错也统一成 ConfigLoadFailed）。 */
std::expected<SimTuning, Error> parseSource(const char* source) {
	auto loaded = parseLuaConfig(source, "test_sim_config");
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed, loaded.error()});
	return parseSimTuning(*loaded);
}

/** 合法基线（缺键/越界/未知键用例都只改这一份的一处）。 */
constexpr const char* kValid = R"(
return {
    mode = "realtime",
    fixed_hz = 60,
    max_sub_steps = 4,
    frame_delta_clamp_seconds = 0.1,
}
)";

}  // namespace

TEST_CASE("sim_config：合法档四字段逐位 + fixedStepSeconds 逐位（阳性锚点）") {
	auto result = parseSource(kValid);
	REQUIRE(result.has_value());
	// 先钉解析结果本身（如果解析没生效，下面的派生值断言可能只是常量巧合）
	CHECK(result->mode == SimMode::realtime);
	CHECK(result->fixedHz == 60.0f);
	CHECK(result->maxSubSteps == 4u);
	CHECK(result->frameDeltaClampSeconds == 0.1f);
	// 再钉派生量：与手算 1/60 逐位相等（float 域，不用 Approx）
	CHECK(result->fixedStepSeconds() == 1.0f / 60.0f);
	CHECK(result->fixedStepSeconds() != 1.0f / 120.0f);
}

TEST_CASE("sim_config：派生量随 fixed_hz 变（120Hz 逐位，拒绝硬编码 60）") {
	const char* source = R"(
return { mode = "realtime", fixed_hz = 120, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }
)";
	auto result = parseSource(source);
	REQUIRE(result.has_value());
	CHECK(result->fixedHz == 120.0f);
	CHECK(result->fixedStepSeconds() == 1.0f / 120.0f);
}

TEST_CASE("sim_config：mode 闭集合两值都接受，逐字段钉住（deterministic = QA 档）") {
	const char* sources[] = {
		"return { mode = \"deterministic\", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
	};
	const SimMode expected[] = {SimMode::deterministic, SimMode::realtime};
	for (size_t i = 0; i < 2u; ++i) {
		const auto result = parseSource(sources[i]);
		REQUIRE(result.has_value());
		CHECK(result->mode == expected[i]);
		CHECK(simModeName(result->mode) == (i == 0u ? "deterministic" : "realtime"));
	}
}

TEST_CASE("sim_config：mode 未知字符串 fail-fast（消息点名值与闭集合）") {
	const char* source = R"(
return { mode = "step", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }
)";
	const auto result = parseSource(source);
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(result.error().message.find("mode") != std::string::npos);
	CHECK(result.error().message.find("step") != std::string::npos);
	CHECK(result.error().message.find("unknown") != std::string::npos);
}

TEST_CASE("sim_config：未知键 fail-fast（M3 红点，消息点名键）") {
	const char* source = R"(
return { mode = "realtime", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1, bogus = 7 }
)";
	const auto result = parseSource(source);
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(result.error().message.find("bogus") != std::string::npos);
	CHECK(result.error().message.find("unknown key") != std::string::npos);
}

TEST_CASE("sim_config：四个键分别缺失都 fail-fast，消息点名缺的键") {
	const char* sources[] = {
		"return { fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 4 }",
	};
	const char* keys[] = {"mode", "fixed_hz", "max_sub_steps", "frame_delta_clamp_seconds"};
	for (size_t i = 0; i < 4u; ++i) {
		const auto result = parseSource(sources[i]);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(result.error().message.find(keys[i]) != std::string::npos);
		CHECK(result.error().message.find("missing key") != std::string::npos);
	}
}

TEST_CASE("sim_config：类型错 fail-fast（字符串 / 布尔 / 小数步数 / mode 非字符串）") {
	const char* sources[] = {
		"return { mode = \"realtime\", fixed_hz = \"60\", max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = true, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 4.5, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = \"0.1\" }",
		"return { mode = 7, fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
	};
	const char* keys[] = {"fixed_hz", "max_sub_steps", "max_sub_steps",
		"frame_delta_clamp_seconds", "mode"};
	for (size_t i = 0; i < 5u; ++i) {
		const auto result = parseSource(sources[i]);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(result.error().message.find(keys[i]) != std::string::npos);
	}
}

TEST_CASE("sim_config：三个范围的边界内值接受（10/1000、1/16、0.01/1）") {
	const char* sources[] = {
		"return { mode = \"realtime\", fixed_hz = 10, max_sub_steps = 1, frame_delta_clamp_seconds = 0.01 }",
		"return { mode = \"deterministic\", fixed_hz = 1000, max_sub_steps = 16, frame_delta_clamp_seconds = 1 }",
	};
	for (const char* source : sources) {
		const auto result = parseSource(source);
		REQUIRE(result.has_value());
		CHECK(result->fixedHz >= 10.0f);
		CHECK(result->fixedHz <= 1000.0f);
		CHECK(result->maxSubSteps >= 1u);
		CHECK(result->maxSubSteps <= 16u);
		CHECK(result->frameDeltaClampSeconds >= 0.01f);
		CHECK(result->frameDeltaClampSeconds <= 1.0f);
	}
	// 逐字段钉住两端（顺序断言，不靠区间不等式代替具体值）
	auto lo = parseSource(sources[0]);
	auto hi = parseSource(sources[1]);
	REQUIRE(lo.has_value());
	REQUIRE(hi.has_value());
	CHECK(lo->fixedHz == 10.0f);
	CHECK(lo->maxSubSteps == 1u);
	CHECK(lo->frameDeltaClampSeconds == 0.01f);
	CHECK(hi->fixedHz == 1000.0f);
	CHECK(hi->maxSubSteps == 16u);
	CHECK(hi->frameDeltaClampSeconds == 1.0f);
}

TEST_CASE("sim_config：三个范围的越界值拒绝，报错点名键/值/合法区间") {
	const char* sources[] = {
		"return { mode = \"realtime\", fixed_hz = 9, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 1001, max_sub_steps = 4, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 0, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 17, frame_delta_clamp_seconds = 0.1 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 0.009 }",
		"return { mode = \"realtime\", fixed_hz = 60, max_sub_steps = 4, frame_delta_clamp_seconds = 1.1 }",
	};
	const char* keys[] = {"fixed_hz", "fixed_hz", "max_sub_steps", "max_sub_steps",
		"frame_delta_clamp_seconds", "frame_delta_clamp_seconds"};
	for (size_t i = 0; i < 6u; ++i) {
		const auto result = parseSource(sources[i]);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(result.error().message.find(keys[i]) != std::string::npos);
		CHECK(result.error().message.find("out of range") != std::string::npos);
	}
}

TEST_CASE("sim_config：非表根 fail-fast（parseSimTuning 直喂空表句柄）") {
	const auto result = parseSimTuning(LuaTable{});
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(result.error().message.find("root") != std::string::npos);
}

}  // namespace Knodax
