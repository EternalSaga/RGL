module;
/**
 * training_dataset:impl —— manifest + KDXRAW01 GT 帧读取/校验的实现分区。
 *
 * 与接口分离的理由 = 接口只给纯值类型与声明（消费者 BMI 不背 JSON/IO 解析体）；失效形态是
 * 数据集格式/路径校验（fail-fast 消息要能点名帧、文件、字段）。
 */
module training_dataset:impl;
import kdxfmt;

import training_dataset;
import kdxstd;
import kdxxjson;
import file_io;
import raw_image;
import vkerror;

namespace Knodax {
namespace {

/** ConfigLoadFailed 值通道构造。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 取必需字符串字段（缺/类型错 = 点名）。 */
[[nodiscard]] std::expected<std::string, Error> requiredString(const nlohmann::json& object,
	std::string_view key, std::string_view where) {
	if (!object.is_object() || !object.contains(key))
		return bad(fmt::format("training dataset: {}: missing key '{}'", where, key));
	if (!object.at(key).is_string())
		return bad(fmt::format("training dataset: {}: key '{}' must be a string", where, key));
	return object.at(key).get<std::string>();
}

/** 取必需正整数尺寸（缺/类型错/<=0 = 点名）。 */
[[nodiscard]] std::expected<uint32_t, Error> requiredPositiveUint(const nlohmann::json& object,
	std::string_view key, std::string_view where) {
	if (!object.is_object() || !object.contains(key))
		return bad(fmt::format("training dataset: {}: missing key '{}'", where, key));
	const auto& value = object.at(key);
	if (!value.is_number_integer())
		return bad(fmt::format(
			"training dataset: {}: key '{}' must be an integer", where, key));
	const int64_t parsed = value.get<int64_t>();
	if (parsed <= 0 || parsed > static_cast<int64_t>(0xFFFFFFFFLL))
		return bad(fmt::format(
			"training dataset: {}: key '{}' must be in (0, 2^32), got {}", where, key, parsed));
	return static_cast<uint32_t>(parsed);
}

/** 读出 GT 文件字节并解析 KDXRAW01 头 + 像素有限性校验。 */
[[nodiscard]] std::expected<TrainingGtImage, Error> loadGtRaw(const std::filesystem::path& path,
	uint32_t expectW, uint32_t expectH) {
	auto bytes = file_io::readBytes(path);
	if (!bytes)
		return bad(fmt::format("training dataset: GT 文件读不到 '{}'", path.string()));
	const auto header = parseRawImageHeader(*bytes);
	if (!header)
		return bad(fmt::format(
			"training dataset: GT 容器非法（KDXRAW01 头/长度校验失败）'{}'", path.string()));
	if (header->formatTag != "rgba32_sfloat")
		return bad(fmt::format("training dataset: GT 格式 '{}' ≠ 期望 'rgba32_sfloat'（{}）",
			header->formatTag, path.string()));
	if (header->width != expectW || header->height != expectH)
		return bad(fmt::format(
			"training dataset: GT 尺寸 {}x{} ≠ manifest 声明 {}x{}（{}）", header->width,
			header->height, expectW, expectH, path.string()));
	const size_t payloadBytes = static_cast<size_t>(header->payloadBytes);
	if (payloadBytes % sizeof(float) != 0)
		return bad(fmt::format("training dataset: GT payload 字节数 {} 不是 float 对齐（{}）",
			payloadBytes, path.string()));
	TrainingGtImage out;
	out.width = header->width;
	out.height = header->height;
	out.pixels.resize(payloadBytes / sizeof(float));
	std::memcpy(out.pixels.data(), bytes->data() + kRawImageHeaderBytes, payloadBytes);
	for (size_t i = 0; i < out.pixels.size(); ++i)
		if (!std::isfinite(out.pixels[i]))
			return bad(fmt::format(
				"training dataset: GT 含非有限值（float index {}，{}x{}）{}", i, out.width,
				out.height, path.string()));
	return out;
}

}  // namespace

std::expected<TrainingGtImage, Error> loadTrainingGtFrame(std::string_view datasetDir,
	uint32_t frameIndex) {
	const std::filesystem::path dir{datasetDir};
	const std::filesystem::path manifestPath = dir / "manifest.json";
	auto manifestText = file_io::readText(manifestPath);
	if (!manifestText)
		return bad(fmt::format("training dataset: manifest 读不到 '{}'", manifestPath.string()));
	nlohmann::json manifest;
	try {
		manifest = nlohmann::json::parse(*manifestText);
	} catch (const std::exception& e) {
		return bad(fmt::format(
			"training dataset: manifest JSON 解析失败（{}）：{}", manifestPath.string(), e.what()));
	}
	const auto schema = requiredString(manifest, "schema", "manifest");
	if (!schema)
		return std::unexpected(std::move(schema.error()));
	if (*schema != "gt-dynamic-seq-v1")
		return bad(fmt::format("training dataset: schema '{}' ≠ 'gt-dynamic-seq-v1'（{}）",
			*schema, manifestPath.string()));
	if (!manifest.contains("frames") || !manifest.at("frames").is_array())
		return bad(fmt::format(
			"training dataset: manifest 缺 'frames' 数组（{}）", manifestPath.string()));
	const auto& frames = manifest.at("frames");
	if (frameIndex >= frames.size())
		return bad(fmt::format("training dataset: frame_index {} 越界（manifest frames={}，{}）",
			frameIndex, frames.size(), manifestPath.string()));
	const auto& frame = frames.at(frameIndex);
	if (!frame.is_object() || !frame.contains("gt") || !frame.at("gt").is_object())
		return bad(fmt::format("training dataset: frames[{}] 缺 'gt' 对象（{}）", frameIndex,
			manifestPath.string()));
	const auto& gt = frame.at("gt");
	const std::string where = fmt::format("frames[{}].gt", frameIndex);
	const auto file = requiredString(gt, "file", where);
	if (!file)
		return std::unexpected(std::move(file.error()));
	const auto format = requiredString(gt, "format", where);
	if (!format)
		return std::unexpected(std::move(format.error()));
	if (*format != "rgba32_sfloat")
		return bad(fmt::format("training dataset: {}: format '{}' ≠ 'rgba32_sfloat'", where,
			*format));
	const auto width = requiredPositiveUint(gt, "width", where);
	if (!width)
		return std::unexpected(std::move(width.error()));
	const auto height = requiredPositiveUint(gt, "height", where);
	if (!height)
		return std::unexpected(std::move(height.error()));
	const std::filesystem::path gtPath = dir / *file;
	return loadGtRaw(gtPath, *width, *height);
}

}  // namespace Knodax
