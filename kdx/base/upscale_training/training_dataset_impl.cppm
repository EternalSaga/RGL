module;
/**
 * training_dataset:impl —— manifest + KDXRAW01 GT 帧/窗口 + 输入帧读取/校验的实现分区。
 *
 * 与接口分离的理由 = 接口只给纯值类型与声明（消费者 BMI 不背 JSON/IO 解析体）；失效形态是
 * 数据集格式/路径校验（fail-fast 消息要能点名帧、文件、字段、输入名）。
 *
 * 分块：① manifest 装载/校验（`loadManifestDoc`，全 API 共用一份：schema/frames 校验与
 * 错误消息只有一份）；② GT 单帧（`loadGtFrameAt`）与窗口（`loadTrainingGtWindow`）；
 * ③ 输入帧（`loadTrainingInputFrame`，四输入规格表 + KDXRAW01/半精度解码/有限校验）。
 * half→float 吃 `raw_image::rawHalfToFloat` 单源，不在此另写位级实现。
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

/** 已装载的 manifest（目录/路径/JSON；schema 与 frames 数组形态已校验）。 */
struct ManifestDoc {
	std::filesystem::path dir;
	std::filesystem::path manifestPath;
	nlohmann::json json;
};

/** 读 manifest + 校验 schema/frames 数组（消息与单帧时代逐字一致）。 */
[[nodiscard]] std::expected<ManifestDoc, Error> loadManifestDoc(std::string_view datasetDir) {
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
	return ManifestDoc{dir, manifestPath, std::move(manifest)};
}

/** 帧下标越界校验（单帧与输入帧共用同一句消息）。 */
[[nodiscard]] std::expected<void, Error> requireFrameIndex(const ManifestDoc& doc,
	size_t frameIndex) {
	const auto& frames = doc.json.at("frames");
	if (frameIndex >= frames.size())
		return bad(fmt::format("training dataset: frame_index {} 越界（manifest frames={}，{}）",
			frameIndex, frames.size(), doc.manifestPath.string()));
	return {};
}

/** 读出 GT 文件字节并解析 KDXRAW01 头 + 像素有限性校验（消息逐字保留）。 */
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

/** 读并校验指定帧的 GT（字段 + 容器 + 尺寸 + 非有限；单帧与窗口共用）。 */
[[nodiscard]] std::expected<TrainingGtImage, Error> loadGtFrameAt(const ManifestDoc& doc,
	size_t frameIndex) {
	const auto& frame = doc.json.at("frames").at(frameIndex);
	if (!frame.is_object() || !frame.contains("gt") || !frame.at("gt").is_object())
		return bad(fmt::format("training dataset: frames[{}] 缺 'gt' 对象（{}）", frameIndex,
			doc.manifestPath.string()));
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
	const std::filesystem::path gtPath = doc.dir / *file;
	return loadGtRaw(gtPath, *width, *height);
}

/** 一个输入的规格（manifest 键 → 期望容器格式 / 解码通道数）。 */
struct InputSpec {
	std::string_view name;    ///< manifest `inputs` 下的键
	std::string_view format;  ///< 期望容器 formatTag
	uint32_t channels;        ///< 解码后的 float 通道数
};

/** 四个输入的唯一规格表（顺序 = 错误检查顺序 = 结构体字段顺序）。 */
constexpr std::array<InputSpec, 4> kInputSpecs{{
	{.name = "color", .format = "rgba16_sfloat", .channels = 4},
	{.name = "scene_hdr", .format = "rgba16_sfloat", .channels = 4},
	{.name = "depth", .format = "d32_sfloat", .channels = 1},
	{.name = "velocity", .format = "rgba16_sfloat", .channels = 4},
}};

/** manifest `file` 必须是数据集内相对路径（不得绝对、不得含 `..` 段）。 */
[[nodiscard]] std::expected<void, Error> requireRelativeInputFile(const std::filesystem::path& file,
	std::string_view where) {
	const std::filesystem::path p{file};
	bool hasParent = false;
	for (const auto& part : p)
		if (part == "..")
			hasParent = true;
	if (file.empty() || p.is_absolute() || hasParent)
		return bad(fmt::format("training dataset: {}: file '{}' 必须是数据集内相对路径", where,
			file.string()));
	return {};
}

/** KDXRAW01 payload → float 像素（rgba16_sfloat 走 rawHalfToFloat 单源；d32_sfloat 原 float）。 */
[[nodiscard]] std::expected<TrainingInputImage, Error> decodeInputPayload(
	const std::vector<uint8_t>& bytes, const RawImageHeader& header, const InputSpec& spec,
	std::string_view where, const std::filesystem::path& path) {
	TrainingInputImage out;
	out.width = header.width;
	out.height = header.height;
	out.channels = spec.channels;
	out.pixels.resize(static_cast<size_t>(header.width) * header.height * spec.channels);
	const uint8_t* payload = bytes.data() + kRawImageHeaderBytes;
	if (spec.format == "rgba16_sfloat") {
		for (size_t i = 0; i < out.pixels.size(); ++i) {
			const uint16_t bits = static_cast<uint16_t>(
				payload[i * 2] | (static_cast<uint16_t>(payload[i * 2 + 1]) << 8u));
			const float value = rawHalfToFloat(bits);
			if (!std::isfinite(value))
				return bad(fmt::format(
					"training dataset: {}: 输入含非有限值（channel index {}，{}x{}）{}", where, i,
					out.width, out.height, path.string()));
			out.pixels[i] = value;
		}
		return out;
	}
	for (size_t i = 0; i < out.pixels.size(); ++i) {
		float value = 0.0f;
		std::memcpy(&value, payload + i * sizeof(float), sizeof(float));
		if (!std::isfinite(value))
			return bad(fmt::format(
				"training dataset: {}: 输入含非有限值（channel index {}，{}x{}）{}", where, i,
				out.width, out.height, path.string()));
		out.pixels[i] = value;
	}
	return out;
}

/** 已校验的输入引用（manifest 声明 → 磁盘路径 + 声明尺寸）。 */
struct ParsedInputRef {
	std::filesystem::path path;
	uint32_t width = 0;
	uint32_t height = 0;
};

/** 校验 inputs.<name> 对象/字段/格式/尺寸/相对路径，解析出引用。 */
[[nodiscard]] std::expected<ParsedInputRef, Error> parseInputRef(const ManifestDoc& doc,
	size_t frameIndex, const nlohmann::json& inputs, const InputSpec& spec, std::string_view where) {
	if (!inputs.contains(spec.name) || !inputs.at(spec.name).is_object())
		return bad(fmt::format("training dataset: frames[{}].inputs 缺 '{}' 对象（{}）", frameIndex,
			spec.name, doc.manifestPath.string()));
	const auto& entry = inputs.at(spec.name);
	const auto file = requiredString(entry, "file", where);
	if (!file)
		return std::unexpected(std::move(file.error()));
	const auto format = requiredString(entry, "format", where);
	if (!format)
		return std::unexpected(std::move(format.error()));
	if (*format != spec.format)
		return bad(fmt::format("training dataset: {}: format '{}' ≠ 期望 '{}'（{}）", where,
			*format, spec.format, doc.manifestPath.string()));
	const auto width = requiredPositiveUint(entry, "width", where);
	if (!width)
		return std::unexpected(std::move(width.error()));
	const auto height = requiredPositiveUint(entry, "height", where);
	if (!height)
		return std::unexpected(std::move(height.error()));
	if (auto rel = requireRelativeInputFile(*file, where); !rel)
		return std::unexpected(std::move(rel.error()));
	return ParsedInputRef{doc.dir / *file, *width, *height};
}

/** 校验 manifest `bytes` 字段（若声明）与文件实际字节数一致。 */
[[nodiscard]] std::expected<void, Error> requireDeclaredBytesMatches(const nlohmann::json& entry,
	const RawImageHeader& header, std::string_view where, const std::filesystem::path& path) {
	if (!entry.contains("bytes"))
		return {};
	const auto& declaredJson = entry.at("bytes");
	if (!declaredJson.is_number_integer())
		return bad(fmt::format("training dataset: {}: key 'bytes' must be an integer", where));
	const int64_t declared = declaredJson.get<int64_t>();
	const uint64_t actual = static_cast<uint64_t>(kRawImageHeaderBytes) + header.payloadBytes;
	if (declared < 0 || static_cast<uint64_t>(declared) != actual)
		return bad(fmt::format("training dataset: {}: manifest bytes {} ≠ 文件实际 {}（{}）", where,
			declared, actual, path.string()));
	return {};
}

/** 读容器 + 头校验（格式/尺寸/bytesPerPixel/manifest bytes）+ 解码。 */
[[nodiscard]] std::expected<TrainingInputImage, Error> loadInputContainer(
	const ParsedInputRef& ref, const nlohmann::json& entry, const InputSpec& spec,
	std::string_view where) {
	auto bytes = file_io::readBytes(ref.path);
	if (!bytes)
		return bad(fmt::format("training dataset: {}: 输入文件读不到 '{}'", where,
			ref.path.string()));
	const auto header = parseRawImageHeader(*bytes);
	if (!header)
		return bad(fmt::format(
			"training dataset: {}: 输入容器非法（KDXRAW01 头/长度校验失败）'{}'", where,
			ref.path.string()));
	if (header->formatTag != spec.format)
		return bad(fmt::format("training dataset: {}: 容器格式 '{}' ≠ 期望 '{}'（{}）", where,
			header->formatTag, spec.format, ref.path.string()));
	if (header->width != ref.width || header->height != ref.height)
		return bad(fmt::format(
			"training dataset: {}: 容器尺寸 {}x{} ≠ manifest 声明 {}x{}（{}）", where,
			header->width, header->height, ref.width, ref.height, ref.path.string()));
	const uint32_t expectedBpp = rawImageFormatBytes(spec.format);
	if (header->bytesPerPixel != expectedBpp)
		return bad(fmt::format("training dataset: {}: 容器 bytesPerPixel {} ≠ 期望 {}（{}）", where,
			header->bytesPerPixel, expectedBpp, ref.path.string()));
	if (auto declared = requireDeclaredBytesMatches(entry, *header, where, ref.path); !declared)
		return std::unexpected(std::move(declared.error()));
	return decodeInputPayload(*bytes, *header, spec, where, ref.path);
}

/** 读并校验单个输入（manifest 字段 + 相对路径 + 容器 + 解码 + 有限）。 */
[[nodiscard]] std::expected<TrainingInputImage, Error> loadOneInput(const ManifestDoc& doc,
	size_t frameIndex, const nlohmann::json& inputs, const InputSpec& spec) {
	const std::string where
		= fmt::format("frames[{}].inputs.{}", frameIndex, spec.name);
	auto ref = parseInputRef(doc, frameIndex, inputs, spec, where);
	if (!ref)
		return std::unexpected(std::move(ref.error()));
	return loadInputContainer(*ref, inputs.at(spec.name), spec, where);
}

}  // namespace

std::expected<uint32_t, Error> trainingDatasetFrameCount(std::string_view datasetDir) {
	auto doc = loadManifestDoc(datasetDir);
	if (!doc)
		return std::unexpected(std::move(doc.error()));
	const size_t count = doc->json.at("frames").size();
	if (count > static_cast<size_t>(0xFFFFFFFFu))
		return bad(fmt::format("training dataset: frames 数量 {} 超出 uint32 上界（{}）", count,
			doc->manifestPath.string()));
	return static_cast<uint32_t>(count);
}

std::expected<TrainingGtImage, Error> loadTrainingGtFrame(std::string_view datasetDir,
	uint32_t frameIndex) {
	auto doc = loadManifestDoc(datasetDir);
	if (!doc)
		return std::unexpected(std::move(doc.error()));
	if (auto inRange = requireFrameIndex(*doc, frameIndex); !inRange)
		return std::unexpected(std::move(inRange.error()));
	return loadGtFrameAt(*doc, frameIndex);
}

std::expected<std::vector<TrainingGtImage>, Error> loadTrainingGtWindow(
	std::string_view datasetDir, uint32_t startFrame, uint32_t count) {
	if (count == 0)
		return bad("training dataset: window count 0 非法（count 必须 ≥ 1）");
	auto doc = loadManifestDoc(datasetDir);
	if (!doc)
		return std::unexpected(std::move(doc.error()));
	const auto& frames = doc->json.at("frames");
	if (static_cast<uint64_t>(startFrame) >= frames.size())
		return bad(fmt::format("training dataset: window startFrame {} 越界（manifest frames={}，{}）",
			startFrame, frames.size(), doc->manifestPath.string()));
	const uint64_t end
		= static_cast<uint64_t>(startFrame) + static_cast<uint64_t>(count);
	if (end > frames.size())
		return bad(fmt::format(
			"training dataset: window 越界（startFrame={} count={} frames={}，{}）", startFrame,
			count, frames.size(), doc->manifestPath.string()));
	std::vector<TrainingGtImage> out;
	out.reserve(count);
	for (uint32_t offset = 0; offset < count; ++offset) {
		const size_t frameIndex = static_cast<size_t>(startFrame) + offset;
		auto image = loadGtFrameAt(*doc, frameIndex);
		if (!image)
			return std::unexpected(std::move(image.error()));
		if (!out.empty() && (image->width != out.front().width
				|| image->height != out.front().height))
			return bad(fmt::format(
				"training dataset: window 内 GT 尺寸不一致（frames[{}] {}x{} ≠ frames[{}] {}x{}，{}）",
				frameIndex, image->width, image->height, startFrame, out.front().width,
				out.front().height, doc->manifestPath.string()));
		out.push_back(std::move(*image));
	}
	return out;
}

std::expected<TrainingInputFrame, Error> loadTrainingInputFrame(std::string_view datasetDir,
	uint32_t frameIndex) {
	auto doc = loadManifestDoc(datasetDir);
	if (!doc)
		return std::unexpected(std::move(doc.error()));
	if (auto inRange = requireFrameIndex(*doc, frameIndex); !inRange)
		return std::unexpected(std::move(inRange.error()));
	const auto& frame = doc->json.at("frames").at(frameIndex);
	if (!frame.is_object() || !frame.contains("inputs") || !frame.at("inputs").is_object())
		return bad(fmt::format("training dataset: frames[{}] 缺 'inputs' 对象（{}）", frameIndex,
			doc->manifestPath.string()));
	const auto& inputs = frame.at("inputs");
	std::array<TrainingInputImage, 4> decoded;
	for (size_t i = 0; i < kInputSpecs.size(); ++i) {
		auto image = loadOneInput(*doc, frameIndex, inputs, kInputSpecs[i]);
		if (!image)
			return std::unexpected(std::move(image.error()));
		decoded[i] = std::move(*image);
	}
	for (size_t i = 1; i < decoded.size(); ++i)
		if (decoded[i].width != decoded[0].width || decoded[i].height != decoded[0].height)
			return bad(fmt::format(
				"training dataset: frames[{}].inputs: 输入尺寸不一致（{} {}x{} ≠ {} {}x{}，{}）",
				frameIndex, kInputSpecs[i].name, decoded[i].width, decoded[i].height,
				kInputSpecs[0].name, decoded[0].width, decoded[0].height,
				doc->manifestPath.string()));
	return TrainingInputFrame{
		.color = std::move(decoded[0]),
		.sceneHdr = std::move(decoded[1]),
		.depth = std::move(decoded[2]),
		.velocity = std::move(decoded[3]),
	};
}

}  // namespace Knodax
