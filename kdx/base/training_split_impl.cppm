module;
/**
 * training_split:impl —— `gt-split-v1` 列表 JSON 的严格解析与查询实现分区。
 *
 * 与接口分离的理由 = 接口只给值类型与声明（消费者 BMI 不背 JSON/IO 解析体）；失效形态是
 * 列表文件格式/项合法性/留出隔离（fail-fast 消息点名路径 + 列表 + 项）。
 */
module training_split:impl;
import kdxfmt;

import training_split;
import kdxstd;
import kdxxjson;
import file_io;
import vkerror;

namespace Knodax {
namespace {

/** ConfigLoadFailed 值通道构造。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 键是否形如相对路径（非空且不以路径分隔符开头）。 */
[[nodiscard]] bool splitKeyIsRelative(std::string_view key) {
	return !key.empty() && key.front() != '/' && key.front() != '\\';
}

/** 归一化串是否越出列表根（前导 `..` 段）或为空。 */
[[nodiscard]] bool splitKeyEscapesOrEmpty(std::string_view normalized) {
	return normalized.empty() || normalized == ".." || normalized.rfind("../", 0) == 0;
}

/** 校验并归一化一个列表项；错误点名路径 + 列表 + 下标 + 原项。 */
[[nodiscard]] std::expected<std::string, Error> normalizeSplitKey(std::string_view raw,
	std::string_view path, std::string_view listKey, size_t index) {
	if (raw.empty())
		return bad(fmt::format("training split: {}: 列表 '{}'[{}] 不得为空字符串", path, listKey,
			index));
	if (!splitKeyIsRelative(raw))
		return bad(fmt::format(
			"training split: {}: 列表 '{}'[{}] '{}' 必须是相对路径（不得以路径分隔符开头）",
			path, listKey, index, raw));
	std::string normalized = trainingSplitNormalize(raw);
	if (normalized.empty())
		return bad(fmt::format("training split: {}: 列表 '{}'[{}] '{}' 归一化后为空", path, listKey,
			index, raw));
	if (splitKeyEscapesOrEmpty(normalized))
		return bad(fmt::format(
			"training split: {}: 列表 '{}'[{}] '{}' 不得含越出列表根的 '..'", path, listKey, index,
			raw));
	return normalized;
}

/** 解析一个列表字段（必需、非空数组、元素非空字符串、归一化后列表内去重）。 */
[[nodiscard]] std::expected<std::vector<std::string>, Error> parseSplitItems(
	const nlohmann::json& root, std::string_view listKey, std::string_view path) {
	if (!root.contains(listKey))
		return bad(fmt::format("training split: {}: missing key '{}'", path, listKey));
	const auto& array = root.at(listKey);
	if (!array.is_array())
		return bad(fmt::format("training split: {}: key '{}' must be an array", path, listKey));
	if (array.empty())
		return bad(fmt::format("training split: {}: 列表 '{}' 不得为空数组", path, listKey));
	std::vector<std::string> out;
	out.reserve(array.size());
	std::set<std::string> seen;
	for (size_t index = 0; index < array.size(); ++index) {
		if (!array.at(index).is_string())
			return bad(fmt::format("training split: {}: 列表 '{}'[{}] 必须是字符串", path, listKey,
				index));
		const std::string raw = array.at(index).get<std::string>();
		auto normalized = normalizeSplitKey(raw, path, listKey, index);
		if (!normalized)
			return std::unexpected(std::move(normalized.error()));
		if (!seen.insert(*normalized).second)
			return bad(fmt::format(
				"training split: {}: 列表 '{}'[{}] 重复项 '{}'（归一化后 '{}'）", path, listKey,
				index, raw, *normalized));
		out.push_back(std::move(*normalized));
	}
	return out;
}

/** 根键白名单校验（唯一允许 = schema/train/validation，无其它可选键）。 */
[[nodiscard]] std::expected<void, Error> requireKnownRootKeys(const nlohmann::json& root,
	std::string_view path) {
	constexpr std::array<std::string_view, 3> kAllowedKeys{"schema", "train", "validation"};
	for (auto it = root.begin(); it != root.end(); ++it) {
		bool known = false;
		for (const std::string_view key : kAllowedKeys)
			if (it.key() == key)
				known = true;
		if (!known)
			return bad(fmt::format(
				"training split: {}: 未知根键 '{}'（只允许 schema/train/validation）", path,
				it.key()));
	}
	return {};
}

}  // namespace

/** 归一化段栈压入一个路径组件（`.`/空段丢、`..` 弹前段或保留、普通段 push）。 */
void pushNormalizedComponent(std::vector<std::string_view>& parts, std::string_view component) {
	if (component.empty() || component == ".")
		return;
	if (component == "..") {
		if (!parts.empty() && parts.back() != "..")
			parts.pop_back();
		else
			parts.push_back(component);
		return;
	}
	parts.push_back(component);
}

std::string trainingSplitNormalize(std::string_view key) {
	std::string text{key};
	for (char& ch : text)
		if (ch == '\\')
			ch = '/';
	std::vector<std::string_view> parts;
	const std::string_view view{text};
	size_t pos = 0;
	while (true) {
		const size_t slash = view.find('/', pos);
		const std::string_view component = slash == std::string_view::npos
			? view.substr(pos)
			: view.substr(pos, slash - pos);
		pushNormalizedComponent(parts, component);
		if (slash == std::string_view::npos)
			break;
		pos = slash + 1;
	}
	std::string out;
	for (size_t i = 0; i < parts.size(); ++i) {
		if (i > 0)
			out.push_back('/');
		out.append(parts[i].data(), parts[i].size());
	}
	return out;
}

TrainingSplitRole trainingSplitRole(const TrainingSplitList& list, std::string_view sequenceId) {
	if (!splitKeyIsRelative(sequenceId))
		return TrainingSplitRole::kNone;
	const std::string key = trainingSplitNormalize(sequenceId);
	if (splitKeyEscapesOrEmpty(key))
		return TrainingSplitRole::kNone;
	for (const std::string& item : list.train)
		if (trainingSplitNormalize(item) == key)
			return TrainingSplitRole::kTrain;
	for (const std::string& item : list.validation)
		if (trainingSplitNormalize(item) == key)
			return TrainingSplitRole::kValidation;
	return TrainingSplitRole::kNone;
}

bool trainingSplitContains(const TrainingSplitList& list, std::string_view sequenceId) {
	return trainingSplitRole(list, sequenceId) != TrainingSplitRole::kNone;
}

std::expected<TrainingSplitList, Error> loadTrainingSplitList(std::string_view path) {
	const std::filesystem::path filePath{path};
	auto text = file_io::readText(filePath);
	if (!text)
		return bad(fmt::format("training split: 文件读不到 '{}'", filePath.string()));
	nlohmann::json root;
	try {
		root = nlohmann::json::parse(*text);
	} catch (const std::exception& e) {
		return bad(fmt::format(
			"training split: JSON 解析失败（{}）：{}", filePath.string(), e.what()));
	}
	const std::string pathText = filePath.string();
	if (!root.is_object())
		return bad(fmt::format("training split: {}: 根必须是对象", pathText));
	if (auto keys = requireKnownRootKeys(root, pathText); !keys)
		return std::unexpected(std::move(keys.error()));
	if (!root.contains("schema"))
		return bad(fmt::format("training split: {}: missing key 'schema'", pathText));
	if (!root.at("schema").is_string())
		return bad(fmt::format(
			"training split: {}: key 'schema' must be a string", pathText));
	const std::string schema = root.at("schema").get<std::string>();
	if (schema != "gt-split-v1")
		return bad(fmt::format("training split: {}: schema '{}' ≠ 'gt-split-v1'", pathText,
			schema));
	auto train = parseSplitItems(root, "train", pathText);
	if (!train)
		return std::unexpected(std::move(train.error()));
	auto validation = parseSplitItems(root, "validation", pathText);
	if (!validation)
		return std::unexpected(std::move(validation.error()));
	const std::set<std::string> trainSet{train->begin(), train->end()};
	for (size_t index = 0; index < validation->size(); ++index)
		if (trainSet.contains((*validation)[index]))
			return bad(fmt::format(
				"training split: {}: validation[{}] '{}' 与 train 重叠（留出隔离禁止）", pathText,
				index, (*validation)[index]));
	return TrainingSplitList{.train = std::move(*train),
		.validation = std::move(*validation)};
}

}  // namespace Knodax
