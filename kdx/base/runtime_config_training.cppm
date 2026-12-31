module;
/***
 * runtime_config:training —— `training.lua`（dev-only 训练子系统配置）的严格解析分区。
 *
 * 职责 = 只解析训练子系统的配置表（enabled / dataset / frame_index / loss），与 runtime.lua
 * 的键表/装配解耦；失效形态不同轴（config shape vs runtime config mapping）。核心启动流经
 * `runtime_config` 主接口调用 `loadTrainingConfig`（声明在主接口、定义在此分区），不产生
 * 新的模块 import 闭包。
 */
module runtime_config:training;
import kdxfmt;

import runtime_config;  // 分区实现单元必须显式 import 主接口
import kdxstd;
import vkerror;
import lua_config;
import lua_roles_generated;

namespace Knodax {
namespace {

/** ConfigLoadFailed 值通道构造。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 根表键白名单（未知键/非字符串键都拒）。 */
[[nodiscard]] std::optional<Error> lintRootKeys(const LuaTable& root) {
	constexpr std::string_view kAllowed[]{"enabled", "dataset", "frame_index", "loss"};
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

/** 可选 loss 口径键：当前只认占位 L2（与后续正式 loss 设计隔离）。 */
[[nodiscard]] std::expected<std::string, Error> readLoss(const LuaTable& root) {
	const LuaValue value = root["loss"];
	if (!value.valid())
		return std::string{"l2"};
	const auto parsed = value.asString();
	if (!parsed)
		return bad(fmt::format("training config: key 'loss' must be a string, got {}",
			luaTypeName(value.get_type())));
	if (*parsed != "l2")
		return bad(fmt::format(
			"training config: key 'loss' = '{}' 不受支持（当前占位 loss 只支持 'l2'）",
			*parsed));
	return *parsed;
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
	auto loss = readLoss(root);
	if (!loss)
		return std::unexpected(std::move(loss.error()));
	TrainingConfig config;
	config.enabled = *enabled;
	config.dataset = std::move(*dataset);
	config.frameIndex = *frameIndex;
	config.loss = std::move(*loss);
	return config;
}

}  // namespace Knodax
