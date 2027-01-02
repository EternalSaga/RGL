module;
/**
 * training_config:impl —— `training.lua`（dev-only 训练子系统配置）的严格解析实现分区。
 *
 * 阶段 4b 自 `runtime_config:training` 整体迁出：职责不变（只解析 `training.lua` 的
 * enabled / dataset / frame_index / loss / temporal_weight + host 优化器键 optimizer /
 * learning_rate / steps / candidate_path）；与运行期通用 `runtime_config` 的键表/装配解耦。
 * 核心启动流不直接调用它：训练子系统经 `SubsystemHooks::loadConfig` 回调调用主接口声明
 * `loadTrainingConfig`（定义在本分区），主接口的 import 闭包不含 lua_config / lua_roles。
 * **不新增 `fsr.tunables` 键**。
 */
export module training_config:impl;
import kdxfmt;

import training_config;  // 分区实现单元必须显式 import 主接口
import upscale_optimizer_contract;  // TrainingOptimizerKind（原住 runtime_config）
import kdxstd;
import vkerror;
import lua_config;
import lua_roles_generated;

namespace Knodax {
namespace {

/** 学习率合法域上界（SGD 面对归一化 loss 的梯度 ~1e-4 量级时仍能走一档；非有限/越界拒）。 */
constexpr double kMaxLearningRate = 1.0e6;

/** 时域 loss 权重 λ_T 的缺省值（论文 eq.3 口径，大权重会冻结历史）与合法域上界。 */
constexpr double kDefaultTemporalWeight = 0.05;
constexpr double kMaxTemporalWeight = 1.0e6;

/** ConfigLoadFailed 值通道构造。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 根表键白名单（未知键/非字符串键都拒）。 */
[[nodiscard]] std::optional<Error> lintRootKeys(const LuaTable& root) {
	constexpr std::string_view kAllowed[]{"enabled", "dataset", "frame_index", "loss",
		"temporal_weight", "optimizer", "learning_rate", "steps", "candidate_path"};
	for (const auto& [key, value] : root.entries()) {
		(void)value;
		const auto name = key.asString();
		if (!name)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("training config: root keys must be strings, got {}",
					luaTypeName(key.get_type()))};
		bool known = false;
		for (const std::string_view candidate : kAllowed)
			if (*name == candidate) {
				known = true;
				break;
			}
		if (!known)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("training config: unknown key '{}'", *name)};
	}
	return std::nullopt;
}

/** 可选 bool 键（存在但非 boolean = 拒）。 */
[[nodiscard]] std::expected<bool, Error> readEnabled(const LuaTable& root) {
	const LuaValue value = root["enabled"];
	if (!value.valid())
		return false;
	const auto parsed = value.asBool();
	if (!parsed)
		return bad(fmt::format("training config: key 'enabled' must be a boolean, got {}",
			luaTypeName(value.get_type())));
	return *parsed;
}

/** 可选 string 键（存在但类型错/空串 = 拒，缺键 = 空串）。 */
[[nodiscard]] std::expected<std::string, Error> readDataset(const LuaTable& root) {
	const LuaValue value = root["dataset"];
	if (!value.valid())
		return std::string{};
	const auto parsed = value.asString();
	if (!parsed)
		return bad(fmt::format("training config: key 'dataset' must be a string, got {}",
			luaTypeName(value.get_type())));
	if (parsed->empty())
		return bad("training config: key 'dataset' must be a non-empty string");
	return *parsed;
}

/** 可选非负整数键（缺键 = 0；非整数/负数 = 拒）。 */
[[nodiscard]] std::expected<uint32_t, Error> readFrameIndex(const LuaTable& root) {
	const LuaValue value = root["frame_index"];
	if (!value.valid())
		return 0u;
	const auto parsed = value.asInt();
	if (!parsed)
		return bad(fmt::format("training config: key 'frame_index' must be an integer, got {}",
			luaTypeName(value.get_type())));
	if (*parsed < 0)
		return bad(fmt::format("training config: key 'frame_index' must be >= 0, got {}",
			*parsed));
	return static_cast<uint32_t>(*parsed);
}

/** 可选 loss 口径键：只认 "l2"（占位空间 L2）与 "l2_temporal"（空间 L2 + 时域 L1 warp）。 */
[[nodiscard]] std::expected<std::string, Error> readLoss(const LuaTable& root) {
	const LuaValue value = root["loss"];
	if (!value.valid())
		return std::string{"l2"};
	const auto parsed = value.asString();
	if (!parsed)
		return bad(fmt::format("training config: key 'loss' must be a string, got {}",
			luaTypeName(value.get_type())));
	if (*parsed != "l2" && *parsed != "l2_temporal")
		return bad(fmt::format(
			"training config: key 'loss' = '{}' 不受支持（合法：'l2' / 'l2_temporal'）",
			*parsed));
	return *parsed;
}

/** 可选时域权重键的解析产物（present = 键在场；l2 时在场即拒）。 */
struct TemporalWeightReading {
	float value = 0.0f;   ///< 收窄到 float 后的值
	bool present = false; ///< 键是否在场
};

/** 可选 number 键：必须有限、落 [0, 1e6] 且收窄到 float 后仍有限（否则拒）。 */
[[nodiscard]] std::expected<TemporalWeightReading, Error> readTemporalWeight(const LuaTable& root) {
	const LuaValue value = root["temporal_weight"];
	if (!value.valid())
		return TemporalWeightReading{};
	const auto parsed = value.asDouble();
	if (!parsed)
		return bad(fmt::format("training config: key 'temporal_weight' must be a number, got {}",
			luaTypeName(value.get_type())));
	if (!std::isfinite(*parsed))
		return bad("training config: key 'temporal_weight' must be finite");
	if (*parsed < 0.0 || *parsed > kMaxTemporalWeight)
		return bad(fmt::format("training config: key 'temporal_weight' must be in [0, 1e6], got {}",
			fmt::format("{}", *parsed)));
	const float narrowed = static_cast<float>(*parsed);
	if (!std::isfinite(narrowed))
		return bad("training config: key 'temporal_weight' 收窄到 float 后非有限");
	return TemporalWeightReading{narrowed, true};
}

/** 可选优化器策略键（缺键 = none；非字符串/非法策略名 = 拒）。 */
[[nodiscard]] std::expected<TrainingOptimizerKind, Error> readOptimizer(const LuaTable& root) {
	const LuaValue value = root["optimizer"];
	if (!value.valid())
		return TrainingOptimizerKind::none;
	const auto parsed = value.asString();
	if (!parsed)
		return bad(fmt::format("training config: key 'optimizer' must be a string, got {}",
			luaTypeName(value.get_type())));
	if (*parsed == "none")
		return TrainingOptimizerKind::none;
	if (*parsed == "sgd")
		return TrainingOptimizerKind::sgd;
	if (*parsed == "adam")
		return TrainingOptimizerKind::adam;
	return bad(fmt::format(
		"training config: key 'optimizer' = '{}' 不受支持（合法：none / sgd / adam）", *parsed));
}

/** 可选学习率键的解析产物（present = 键在场；缺键 = 0 且 present=false）。 */
struct LearningRateReading {
	float value = 0.0f;  ///< 收窄到 float 后的值
	bool present = false;  ///< 键是否在场（optimizer 非 none 时必填判据）
};

/** 可选 number 键：必须有限、落 [0, 1e6] 且收窄到 float 后仍有限（否则拒）。 */
[[nodiscard]] std::expected<LearningRateReading, Error> readLearningRate(const LuaTable& root) {
	const LuaValue value = root["learning_rate"];
	if (!value.valid())
		return LearningRateReading{};
	const auto parsed = value.asDouble();
	if (!parsed)
		return bad(fmt::format("training config: key 'learning_rate' must be a number, got {}",
			luaTypeName(value.get_type())));
	if (!std::isfinite(*parsed))
		return bad("training config: key 'learning_rate' must be finite");
	if (*parsed < 0.0 || *parsed > kMaxLearningRate)
		return bad(fmt::format(
			"training config: key 'learning_rate' must be in [0, 1e6], got {}",
			fmt::format("{}", *parsed)));
	const float narrowed = static_cast<float>(*parsed);
	if (!std::isfinite(narrowed))
		return bad("training config: key 'learning_rate' 收窄到 float 后非有限");
	return LearningRateReading{narrowed, true};
}

/** 可选步数上限键（缺键 = 0 = 不限；非整数/负数 = 拒）。 */
[[nodiscard]] std::expected<uint32_t, Error> readSteps(const LuaTable& root) {
	const LuaValue value = root["steps"];
	if (!value.valid())
		return 0u;
	const auto parsed = value.asInt();
	if (!parsed)
		return bad(fmt::format("training config: key 'steps' must be an integer, got {}",
			luaTypeName(value.get_type())));
	if (*parsed < 0)
		return bad(fmt::format("training config: key 'steps' must be >= 0, got {}", *parsed));
	return static_cast<uint32_t>(*parsed);
}

/** 可选候选参数路径键（存在但非字符串/空串/指向 runtime.lua = 拒；缺键 = 空串）。 */
[[nodiscard]] std::expected<std::string, Error> readCandidatePath(const LuaTable& root) {
	const LuaValue value = root["candidate_path"];
	if (!value.valid())
		return std::string{};
	const auto parsed = value.asString();
	if (!parsed)
		return bad(fmt::format("training config: key 'candidate_path' must be a string, got {}",
			luaTypeName(value.get_type())));
	if (parsed->empty())
		return bad("training config: key 'candidate_path' must be a non-empty string");
	if (std::filesystem::path(*parsed).filename() == "runtime.lua")
		return bad("training config: key 'candidate_path' must not point at runtime.lua"
			"（候选参数另落文件，绝不自动改配置/交付默认）");
	return *parsed;
}

/** loss + temporal_weight 的联合解析产物（严格白名单：l2 时 temporal_weight 出现即拒）。 */
struct LossConfigReading {
	std::string loss = "l2";
	float temporalWeight = 0.0f;
};

/** 联合解析 `loss` 与 `temporal_weight`（l2_temporal 缺省 λ_T = 0.05；l2 时禁止该键）。 */
[[nodiscard]] std::expected<LossConfigReading, Error> readLossConfig(const LuaTable& root,
	std::string_view path) {
	auto loss = readLoss(root);
	if (!loss)
		return std::unexpected(std::move(loss.error()));
	auto temporal = readTemporalWeight(root);
	if (!temporal)
		return std::unexpected(std::move(temporal.error()));
	if (*loss == "l2" && temporal->present)
		return bad(fmt::format("training config ({}): key 'temporal_weight' is only valid when "
			"loss='l2_temporal'", path));
	LossConfigReading out;
	out.loss = std::move(*loss);
	out.temporalWeight = temporal->present
		? temporal->value
		: (out.loss == "l2_temporal" ? static_cast<float>(kDefaultTemporalWeight) : 0.0f);
	return out;
}

/** optimizer 非 none 时的跨键约束（enabled/lr/candidate_path）。 */
[[nodiscard]] std::optional<Error> checkOptimizerRequirements(const TrainingConfig& config,
	const LearningRateReading& rate, std::string_view path) {
	if (config.optimizer == TrainingOptimizerKind::none)
		return std::nullopt;
	if (!config.enabled)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("training config ({}): key 'optimizer' requires enabled=true", path)};
	if (!rate.present)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("training config ({}): key 'learning_rate' is required when optimizer "
				"!= 'none'", path)};
	if (!(rate.value > 0.0f))
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("training config ({}): key 'learning_rate' must be > 0 when optimizer "
				"!= 'none'", path)};
	if (config.candidatePath.empty())
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("training config ({}): key 'candidate_path' is required and non-empty "
				"when optimizer != 'none'", path)};
	return std::nullopt;
}

}  // namespace

/** 读取并严格解析 `training.lua`（契约见 runtime_config 主接口声明处）。 */
std::expected<TrainingConfig, Error> loadTrainingConfig(std::string_view path) {
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return bad(fmt::format("training config ({}): {}", path, loaded.error()));
	const LuaTable& root = *loaded;
	if (!root.valid())
		return bad(fmt::format("training config ({}): root must be a table", path));
	if (auto error = lintRootKeys(root))
		return bad(fmt::format("training config ({}): {}", path, error->message));
	auto enabled = readEnabled(root);
	if (!enabled)
		return std::unexpected(std::move(enabled.error()));
	auto dataset = readDataset(root);
	if (!dataset)
		return std::unexpected(std::move(dataset.error()));
	if (*enabled && dataset->empty())
		return bad(fmt::format(
			"training config ({}): key 'dataset' is required and non-empty when enabled=true",
			path));
	auto frameIndex = readFrameIndex(root);
	if (!frameIndex)
		return std::unexpected(std::move(frameIndex.error()));
	auto loss = readLossConfig(root, path);
	if (!loss)
		return std::unexpected(std::move(loss.error()));
	auto optimizer = readOptimizer(root);
	if (!optimizer)
		return std::unexpected(std::move(optimizer.error()));
	auto rate = readLearningRate(root);
	if (!rate)
		return std::unexpected(std::move(rate.error()));
	auto steps = readSteps(root);
	if (!steps)
		return std::unexpected(std::move(steps.error()));
	auto candidate = readCandidatePath(root);
	if (!candidate)
		return std::unexpected(std::move(candidate.error()));
	TrainingConfig config;
	config.enabled = *enabled;
	config.dataset = std::move(*dataset);
	config.frameIndex = *frameIndex;
	config.loss = std::move(loss->loss);
	config.temporalWeight = loss->temporalWeight;
	config.optimizer = *optimizer;
	config.learningRate = rate->value;
	config.optimizerSteps = *steps;
	config.candidatePath = std::move(*candidate);
	if (auto error = checkOptimizerRequirements(config, *rate, path))
		return std::unexpected(std::move(*error));
	return config;
}

}  // namespace Knodax
