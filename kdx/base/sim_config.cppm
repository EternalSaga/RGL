module;
#include <fmt/format.h>
/**
 * sim_config —— 时间策略数据档（确定性议题二 T1a）的**纯值 + 严格解析层**（kdxbase）。
 *
 * ## 这条缝是什么
 *
 * 输入是一张 Lua 表（`configs/sim.lua` 的根表），输出是一枚策略枚举 + 三枚标量 + 一个
 * 派生量；既不需要 VkDevice，也不需要 entt / Jolt / SDL ⟹ 住 kdxbase，`just test` 可直接
 * 喂 `parseLuaConfig` 的句柄做闭式断言。装载点故意不在本模块：文件在哪、什么时候读
 * 是组合根（`main:startup::loadAllConfigs`）的职责，本模块只认「一张已经执行好的表」。
 *
 * ## 为什么默认值不写进 C++
 *
 * 用户口径是**参数化、数据化**：`configs/sim.lua` 是唯一来源。所以 `SimTuning`
 * 四个字段**都没有成员初始化器**，四个键**都必填**，缺键 / 类型错 / 未知键 /
 * 越界一律 fail-fast；C++ 里留一份「兜底默认」就会造出「文件一份、代码一份」的
 * 双真相源，而且漏读配置时不会出声。T0 的 dt 上限与旧物理常量已删，不要在别处
 * 再写 60 / 4 / 0.1 / realtime 作为运行期默认值。
 *
 * `mode` 是闭集合字符串（T1b-1）：只认 `"realtime"` / `"deterministic"`，其它字符串
 * fail-fast。出厂档 realtime，16 个 QA 档 deterministic（保住「一帧一激励」语义）。
 *
 * ## 逐位不变
 *
 * `fixedStepSeconds()` = `1.0f / fixedHz`，`fixedHz = 60` 时与旧 constexpr
 * `1.0f / 60.0f` 逐位相同（float 域、同一算式）；测试用逐位 `==` 钉住，不靠容差。
 *
 * ## 变异红线
 *
 * 解析器忽略未知键 → `tests/test_sim_config.cppm` 的未知键用例红；
 * 去掉范围检查 → 两条边界外用例红；把派生量写成硬编码 1/60 → 逐位用例红；
 * `mode` 未知字符串静默回落 realtime → 未知 mode 用例红（QA 档会被悄悄跑成实时档）。
 */
export module sim_config;

import kdxstd;
import vkerror;       // Error / ErrorCode::ConfigLoadFailed
import lua_config;    // LuaTable / LuaValue / luaTypeName（只读值树）

namespace Knodax {

/** 时钟策略闭集合（T1b-1；出厂 realtime / QA deterministic）。 */
export enum class SimMode : uint8_t {
	realtime = 0,        ///< 墙钟折算步数、追步上限、超限丢步（复刻旧物理桥累积器）
	deterministic = 1,   ///< 每帧恰好 1 步、不看墙钟、不丢步
};

/** 策略名（启动日志与错误消息的唯一拼写来源；改字面量就是改可观测契约）。 */
export constexpr std::string_view simModeName(SimMode mode) {
	return mode == SimMode::deterministic ? "deterministic" : "realtime";
}

/** 解析后的时间参数（全部来自 sim.lua；无成员初始化器 = 不许漏填）。 */
export struct SimTuning {
	SimMode mode;                   ///< 时钟策略，"realtime" / "deterministic"
	float fixedHz;                  ///< 物理固定步频率，[10, 1000]
	uint32_t maxSubSteps;           ///< 单帧最多追几步，[1, 16]
	float frameDeltaClampSeconds;   ///< 帧间 dt 上限（秒），[0.01, 1]

	/** 固定步长秒数：**唯一**派生点，`fixedHz = 60` 时与旧 1/60 常量逐位相同。 */
	[[nodiscard]] float fixedStepSeconds() const { return 1.0f / fixedHz; }
};

namespace {

/** 允许出现的四个键（未知键 lint 的判据表；与下面四处读取的键名同一份字面量）。 */
constexpr std::string_view kAllowedKeys[] = {
	"mode", "fixed_hz", "max_sub_steps", "frame_delta_clamp_seconds",
};

/** 未知键 fail-fast：拼错键或从别的文件抄来的键不许静默忽略。 */
[[nodiscard]] std::optional<Error> lintSimKeys(const LuaTable& root) {
	for (const auto& [key, value] : root.entries()) {
		(void)value;
		const auto name = key.asString();
		bool allowed = false;
		for (const auto candidate : kAllowedKeys)
			if (name && *name == candidate) {
				allowed = true;
				break;
			}
		if (!allowed)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("sim config: unknown key '{}' (allowed: mode, fixed_hz, "
					"max_sub_steps, frame_delta_clamp_seconds)",
					name ? *name : std::string(luaTypeName(key.get_type())))};
	}
	return std::nullopt;
}

/** 必填策略键（mode）：字符串闭集合，未知字符串 fail-fast，绝不静默回落。 */
[[nodiscard]] std::expected<SimMode, Error> readRequiredMode(const LuaTable& root) {
	const LuaValue value = root["mode"];
	if (!value.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: missing key 'mode'")});
	const auto text = value.asString();
	if (!text)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: key 'mode' must be a string, got {}",
				luaTypeName(value.get_type()))});
	if (*text == "realtime")
		return SimMode::realtime;
	if (*text == "deterministic")
		return SimMode::deterministic;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("sim config: key 'mode' = '{}' unknown (allowed: realtime, deterministic)",
			*text)});
}

/** 必填浮点键：缺键 / 非 number / NaN / 越界全部点名键、值与合法区间。 */
[[nodiscard]] std::expected<double, Error> readRequiredNumber(const LuaTable& root,
	const char* key, double minValue, double maxValue) {
	const LuaValue value = root[key];
	if (!value.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: missing key '{}'", key)});
	const auto number = value.asDouble();
	if (!number)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: key '{}' must be a number, got {}", key,
				luaTypeName(value.get_type()))});
	if (!(*number >= minValue && *number <= maxValue))
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: key '{}' = {} out of range [{}, {}]", key, *number,
				minValue, maxValue)});
	return *number;
}

/** 必填整数键（max_sub_steps）：小数 / 负数同样算类型错，不静默截断。 */
[[nodiscard]] std::expected<uint32_t, Error> readRequiredUint(const LuaTable& root,
	const char* key, uint32_t minValue, uint32_t maxValue) {
	const LuaValue value = root[key];
	if (!value.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: missing key '{}'", key)});
	const auto number = value.asUint32();
	if (!number)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: key '{}' must be an integer number, got {}", key,
				luaTypeName(value.get_type()))});
	if (*number < minValue || *number > maxValue)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config: key '{}' = {} out of range [{}, {}]", key, *number,
				minValue, maxValue)});
	return *number;
}

}  // namespace

/**
 * 解析 sim.lua 的根表（接口语义见文件头：四键必填、未知键/类型/越界 fail-fast）。
 * @param root `parseLuaConfig` / `loadLuaConfigFile` 拿到的根表
 * @return SimTuning；失败 = ConfigLoadFailed，message 点名键与原因
 */
export [[nodiscard]] std::expected<SimTuning, Error> parseSimTuning(const LuaTable& root) {
	if (!root.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"sim config: root must be a table"});
	if (auto error = lintSimKeys(root))
		return std::unexpected(std::move(*error));
	auto mode = readRequiredMode(root);
	if (!mode)
		return std::unexpected(std::move(mode.error()));
	auto fixedHz = readRequiredNumber(root, "fixed_hz", 10.0, 1000.0);
	if (!fixedHz)
		return std::unexpected(std::move(fixedHz.error()));
	auto maxSubSteps = readRequiredUint(root, "max_sub_steps", 1u, 16u);
	if (!maxSubSteps)
		return std::unexpected(std::move(maxSubSteps.error()));
	auto clamp = readRequiredNumber(root, "frame_delta_clamp_seconds", 0.01, 1.0);
	if (!clamp)
		return std::unexpected(std::move(clamp.error()));
	return SimTuning{*mode, static_cast<float>(*fixedHz), *maxSubSteps,
		static_cast<float>(*clamp)};
}

}  // namespace Knodax
