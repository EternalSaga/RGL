module;
#include <doctest/doctest.h>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>

/**
 * test_training_dataset —— `gt-dynamic-seq-v1` GT 单帧/窗口 + 四输入帧读取/校验判据
 * （kdxbase，零设备）。
 *
 * ## 被测
 * - `loadTrainingGtFrame(datasetDir, frameIndex)`：manifest schema/帧索引/字段校验 +
 *   KDXRAW01 容器（格式、尺寸、payload 字节、非有限 fail-fast）。
 * - `loadTrainingGtWindow(datasetDir, startFrame, count)`：窗口边界（count=0、start 越界、
 *   窗口越界含 uint32 加法回绕）、manifest 单次装载、窗内 GT 尺寸一致性。
 * - `loadTrainingInputFrame(datasetDir, frameIndex)`：`inputs.{color,scene_hdr,depth,velocity}`
 *   四键 + 相对路径 + 期望格式（rgba16_sfloat / d32_sfloat）+ 容器格式/尺寸/bytesPerPixel/
 *   manifest bytes + 四输入尺寸一致 + 解码有限性；half→float 吃
 *   `raw_image::rawHalfToFloat` 单源。
 * - `raw_image::rawHalfToFloat` / `rawFloatToHalf`：全 65536 位模式与既有 `capture_sink_pixel`
 *   `halfToFloat` 位对拍 + 已知位值（次正规/±0/±Inf/NaN/大值）+ 编码溢出。
 *
 * ## 变异红线
 *  M1 schema 不比对 → 「schema 不符」红；
 *  M2 frameIndex 不查界 → 「越界」红；
 *  M3 格式不查 → 「格式不符」红；
 *  M4 尺寸与 manifest 不比对 → 「尺寸不符」红；
 *  M5 非有限值不拒 → 「NaN/Inf」红。
 *  M6 窗口 count=0 或 startFrame 越界不查 → 「window count 0」/「window startFrame 越界」红；
 *  M7 窗口越界用 32 位加法（uint32 回绕）→ 「uint32 溢出」窗口越界用例红；
 *  M8 窗口不查窗内 GT 尺寸一致 → 「window 内 GT 尺寸不一致」用例红；
 *  M9 输入 manifest format 不与期望比对 → 「输入 manifest format 错」红；
 *  M10 输入容器 format/尺寸/bytesPerPixel/manifest bytes 不比对 → 对应四用例各自红；
 *  M11 half 解码错（次正规/负零/NaN 位级）→
 *      「half→float 全 65536 位模式对拍」+「已知位值」红（含 rawFloatToHalf 溢出）；
 *  M12 输入解码后非有限值不拒 → 「half NaN/Inf」或「depth NaN」红；
 *  M13 输入缺键/缺字段/相对路径不校验 → 对应缺键/缺 file/绝对路径/`..` 用例红；
 *  M14 四输入尺寸不一致不查 → 「输入尺寸不一致」用例红。
 *  M15 frameCount 不读 manifest frames 长度 / 不共用 manifest 校验 → 「帧数」与坏 schema 用例红。
 */
export module test_training_dataset;

import kdxstd;
import kdxxjson;
import file_io;
import raw_image;
import training_dataset;
import vkerror;

namespace Knodax {
namespace {

/** 临时数据集目录（manifest + raw GT/输入；析构递归删除）。 */
class TempDataset {
  public:
	explicit TempDataset(std::string_view tag)
		: dir_(std::filesystem::temp_directory_path() / ("kdx_training_ds_" + std::string{tag})) {
		std::error_code ec;
		std::filesystem::remove_all(dir_, ec);
		std::filesystem::create_directories(dir_, ec);
		REQUIRE_MESSAGE(!ec, "建临时数据集目录失败");
	}
	TempDataset(const TempDataset&) = delete;
	TempDataset& operator=(const TempDataset&) = delete;
	~TempDataset() {
		std::error_code ec;
		std::filesystem::remove_all(dir_, ec);
	}

	void ensureParent(std::string_view name) {
		const std::filesystem::path target = dir_ / name;
		std::error_code ec;
		std::filesystem::create_directories(target.parent_path(), ec);
		REQUIRE_MESSAGE(!ec, "建子目录失败");
	}

	void writeGtRaw(std::string_view name, const TrainingGtImage& img) {
		ensureParent(name);
		std::vector<uint8_t> payload(img.pixels.size() * sizeof(float));
		std::memcpy(payload.data(), img.pixels.data(), payload.size());
		const std::vector<uint8_t> encoded
			= encodeRawImage(img.width, img.height, "rgba32_sfloat", payload);
		REQUIRE_MESSAGE(file_io::writeBytes(dir_ / name,
			std::span<const std::byte>(reinterpret_cast<const std::byte*>(encoded.data()),
				encoded.size())), "写 GT KDXRAW01 失败");
	}

	void writeRawBytes(std::string_view name, std::span<const std::byte> bytes) {
		ensureParent(name);
		REQUIRE_MESSAGE(file_io::writeBytes(dir_ / name, bytes), "写原始字节失败");
	}

	void writeEncoded(std::string_view name, std::span<const uint8_t> bytes) {
		ensureParent(name);
		REQUIRE_MESSAGE(file_io::writeBytes(dir_ / name, bytes), "写 KDXRAW01 字节失败");
	}

	void writeManifest(const nlohmann::json& manifest) {
		REQUIRE_MESSAGE(file_io::writeText(dir_ / "manifest.json", manifest.dump()),
			"写 manifest 失败");
	}
	std::string path() const { return dir_.string(); }

  private:
	std::filesystem::path dir_;
};

nlohmann::json manifestWithFrame(std::string_view schema, std::string_view file,
	std::string_view format, uint32_t width, uint32_t height) {
	return nlohmann::json{
		{"schema", schema},
		{"frames", nlohmann::json::array({nlohmann::json{
			{"gt", {{"file", file}, {"format", format}, {"width", width}, {"height", height}}}}})}};
}

nlohmann::json gtFrameEntry(std::string_view file, uint32_t width, uint32_t height) {
	return nlohmann::json{
		{"gt", {{"file", file}, {"format", "rgba32_sfloat"}, {"width", width}, {"height", height}}}};
}

nlohmann::json windowManifest(const nlohmann::json& frames) {
	return nlohmann::json{{"schema", "gt-dynamic-seq-v1"}, {"frames", frames}};
}

TrainingGtImage makeImage(uint32_t w, uint32_t h, float seed) {
	TrainingGtImage img;
	img.width = w;
	img.height = h;
	img.pixels.resize(static_cast<size_t>(w) * h * 4u);
	for (size_t i = 0; i < img.pixels.size(); ++i)
		img.pixels[i] = seed + static_cast<float>(i) * 0.25f;
	return img;
}

void expectError(const std::expected<TrainingGtImage, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺片段 '" << fragment << "'： " << result.error().message);
}

void expectWindowError(const std::expected<std::vector<TrainingGtImage>, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺片段 '" << fragment << "'： " << result.error().message);
}

void expectInputError(const std::expected<TrainingInputFrame, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	std::string joined;
	for (const std::string_view fragment : fragments) {
		if (!joined.empty())
			joined += "|";
		joined += fragment;
	}
	INFO("期望错误片段: " << joined);
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺片段 '" << fragment << "'： " << result.error().message);
}

/** 既有 `capture_sink_pixel.cppm` 的私有 `halfToFloat` 公式（冻结参考实现，位对拍用）。 */
float legacyHalfToFloat(uint16_t h) {
	const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
	int32_t exp = (h >> 10) & 0x1F;
	uint32_t frac = h & 0x3FFu;
	auto fromBits = [](uint32_t b) {
		float f = 0.0f;
		std::memcpy(&f, &b, sizeof(f));
		return f;
	};
	if (exp == 0) {
		if (frac == 0)
			return fromBits(sign);
		exp = 127 - 15 + 1;
		while ((frac & 0x400u) == 0) {
			frac <<= 1;
			--exp;
		}
		frac &= 0x3FFu;
		return fromBits(sign | (static_cast<uint32_t>(exp) << 23) | (frac << 13));
	}
	if (exp == 31)
		return fromBits(sign | 0x7F800000u | (frac << 13));
	exp = exp - 15 + 127;
	return fromBits(sign | (static_cast<uint32_t>(exp) << 23) | (frac << 13));
}

std::vector<uint8_t> halfPayload(std::span<const uint16_t> bits) {
	std::vector<uint8_t> out;
	out.reserve(bits.size() * 2);
	for (const uint16_t b : bits) {
		out.push_back(static_cast<uint8_t>(b & 0xFFu));
		out.push_back(static_cast<uint8_t>((b >> 8u) & 0xFFu));
	}
	return out;
}

std::vector<uint8_t> floatPayload(std::span<const float> values) {
	std::vector<uint8_t> out(values.size() * sizeof(float));
	std::memcpy(out.data(), values.data(), out.size());
	return out;
}

/** 一帧四个输入的原始位模式（文件与 manifest 都由它派生）。 */
struct InputBits {
	std::vector<uint16_t> color;     ///< w*h*4
	std::vector<uint16_t> sceneHdr;  ///< w*h*4
	std::vector<uint16_t> velocity;  ///< w*h*4
	std::vector<float> depth;        ///< w*h
};

/** 2x2 输入的确定性位模式（已知 half 值：1.0/-2.0/最小次正规/-0/65504/最小正规/0.5/-1.0/1.5/0…）。 */
InputBits makeInputBits() {
	InputBits bits;
	bits.color = {0x3C00, 0xC000, 0x0001, 0x8000, 0x7BFF, 0x0400, 0x3800, 0xBC00, 0x3E00, 0x0000,
		0x03FF, 0x4200, 0xC500, 0x3400, 0x0000, 0x3C00};
	bits.sceneHdr = {0x3C00, 0x3C00, 0x3C00, 0x3C00, 0x3800, 0x3800, 0x3800, 0x3800, 0x4000, 0x4000,
		0x4000, 0x4000, 0x4200, 0x4200, 0x4200, 0x4200};
	bits.velocity = {0x0000, 0x0000, 0x3C00, 0x0000, 0x0000, 0x0000, 0x3C00, 0x0000, 0xBC00, 0x0000,
		0x3C00, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000};
	bits.depth = {0.25f, 0.5f, 0.75f, 1.0f};
	return bits;
}

nlohmann::json inputEntry(std::string_view file, std::string_view format, uint32_t width,
	uint32_t height, uint64_t bytes) {
	return nlohmann::json{{"file", file}, {"format", format}, {"width", width},
		{"height", height}, {"bytes", bytes}};
}

/**
 * 写一帧合法四输入（文件 + manifest `inputs` 段）。`prefix` 是相对数据集的目录，
 * 默认 `frames/<frameIndex>/inputs/`。
 */
nlohmann::json writeInputs(TempDataset& ds, uint32_t frameIndex, const InputBits& bits,
	uint32_t width, uint32_t height) {
	std::string frameDir = std::to_string(frameIndex);
	while (frameDir.size() < 4u)
		frameDir.insert(frameDir.begin(), '0');
	const std::string prefix = "frames/" + frameDir + "/inputs/";
	const std::vector<uint8_t> colorPayload = halfPayload(bits.color);
	const std::vector<uint8_t> scenePayload = halfPayload(bits.sceneHdr);
	const std::vector<uint8_t> velocityPayload = halfPayload(bits.velocity);
	const std::vector<uint8_t> depthPayload = floatPayload(bits.depth);
	const std::vector<uint8_t> colorRaw
		= encodeRawImage(width, height, "rgba16_sfloat", colorPayload);
	const std::vector<uint8_t> sceneRaw
		= encodeRawImage(width, height, "rgba16_sfloat", scenePayload);
	const std::vector<uint8_t> velocityRaw
		= encodeRawImage(width, height, "rgba16_sfloat", velocityPayload);
	const std::vector<uint8_t> depthRaw
		= encodeRawImage(width, height, "d32_sfloat", depthPayload);
	ds.writeEncoded(prefix + "color.bin", colorRaw);
	ds.writeEncoded(prefix + "scene_hdr.bin", sceneRaw);
	ds.writeEncoded(prefix + "depth.bin", depthRaw);
	ds.writeEncoded(prefix + "velocity.bin", velocityRaw);
	return nlohmann::json{
		{"color", inputEntry(prefix + "color.bin", "rgba16_sfloat", width, height, colorRaw.size())},
		{"scene_hdr",
			inputEntry(prefix + "scene_hdr.bin", "rgba16_sfloat", width, height, sceneRaw.size())},
		{"depth", inputEntry(prefix + "depth.bin", "d32_sfloat", width, height, depthRaw.size())},
		{"velocity",
			inputEntry(prefix + "velocity.bin", "rgba16_sfloat", width, height, velocityRaw.size())},
	};
}

nlohmann::json inputsManifest(const nlohmann::json& inputs) {
	return nlohmann::json{
		{"schema", "gt-dynamic-seq-v1"},
		{"frames", nlohmann::json::array({nlohmann::json{{"inputs", inputs}}})}};
}

}  // namespace

TEST_CASE("training_dataset：合法 manifest + KDXRAW01 帧往返（阳性锚点，取第 1 帧）") {
	TempDataset ds{"valid"};
	const TrainingGtImage img0 = makeImage(4, 3, 1.0f);
	const TrainingGtImage img1 = makeImage(4, 3, 7.5f);
	ds.writeGtRaw("gt_0.raw", img0);
	ds.writeGtRaw("gt_1.raw", img1);
	ds.writeManifest(nlohmann::json{
		{"schema", "gt-dynamic-seq-v1"},
		{"frames", nlohmann::json::array({
			{{"gt", {{"file", "gt_0.raw"}, {"format", "rgba32_sfloat"}, {"width", 4}, {"height", 3}}}},
			{{"gt", {{"file", "gt_1.raw"}, {"format", "rgba32_sfloat"}, {"width", 4}, {"height", 3}}}},
		})}});
	auto loaded = loadTrainingGtFrame(ds.path(), 1);
	REQUIRE(loaded.has_value());
	CHECK(loaded->width == 4u);
	CHECK(loaded->height == 3u);
	REQUIRE(loaded->pixels.size() == img1.pixels.size());
	for (size_t i = 0; i < img1.pixels.size(); ++i)
		CHECK(loaded->pixels[i] == img1.pixels[i]);
}

TEST_CASE("training_dataset：坏 schema / 帧越界 / 缺字段 / 格式错逐项拒绝") {
	TempDataset ds{"bad_manifest"};
	const TrainingGtImage img = makeImage(2, 2, 0.5f);
	ds.writeGtRaw("gt.raw", img);

	ds.writeManifest(manifestWithFrame("gt-dynamic-seq-v2", "gt.raw", "rgba32_sfloat", 2, 2));
	expectError(loadTrainingGtFrame(ds.path(), 0), {"schema", "gt-dynamic-seq-v1"});

	ds.writeManifest(nlohmann::json{{"schema", "gt-dynamic-seq-v1"}, {"frames", nlohmann::json::array()}});
	expectError(loadTrainingGtFrame(ds.path(), 0), {"frame_index", "越界"});

	ds.writeManifest(manifestWithFrame("gt-dynamic-seq-v1", "gt.raw", "rgba16_sfloat", 2, 2));
	expectError(loadTrainingGtFrame(ds.path(), 0), {"rgba32_sfloat", "format"});

	ds.writeManifest(nlohmann::json{{"schema", "gt-dynamic-seq-v1"}});
	expectError(loadTrainingGtFrame(ds.path(), 0), {"frames"});
}

TEST_CASE("training_dataset：GT 尺寸不符 manifest / 容器损坏 / 非有限值拒绝") {
	{
		TempDataset ds{"size_mismatch"};
		ds.writeGtRaw("gt.raw", makeImage(2, 2, 1.0f));
		ds.writeManifest(manifestWithFrame("gt-dynamic-seq-v1", "gt.raw", "rgba32_sfloat", 3, 2));
		expectError(loadTrainingGtFrame(ds.path(), 0), {"尺寸", "3x2", "2x2"});
	}
	{
		TempDataset ds{"truncated"};
		const std::array<std::byte, 8> garbage{};
		ds.writeRawBytes("gt.raw", garbage);
		ds.writeManifest(manifestWithFrame("gt-dynamic-seq-v1", "gt.raw", "rgba32_sfloat", 2, 2));
		expectError(loadTrainingGtFrame(ds.path(), 0), {"KDXRAW01"});
	}
	{
		TempDataset ds{"nonfinite"};
		TrainingGtImage img = makeImage(2, 2, 0.0f);
		img.pixels[5] = std::numeric_limits<float>::quiet_NaN();
		ds.writeGtRaw("gt.raw", img);
		ds.writeManifest(manifestWithFrame("gt-dynamic-seq-v1", "gt.raw", "rgba32_sfloat", 2, 2));
		expectError(loadTrainingGtFrame(ds.path(), 0), {"非有限"});
	}
	{
		TempDataset ds{"missing_manifest"};
		expectError(loadTrainingGtFrame(ds.path(), 0), {"manifest"});
	}
}

TEST_CASE("training_dataset：GT 多帧窗口往返（start>0、多点 count、整窗顺序与像素一致）") {
	TempDataset ds{"window_valid"};
	const std::array<TrainingGtImage, 4> images{makeImage(4, 3, 1.0f), makeImage(4, 3, 2.5f),
		makeImage(4, 3, 5.0f), makeImage(4, 3, 9.25f)};
	for (size_t i = 0; i < images.size(); ++i)
		ds.writeGtRaw("gt_" + std::to_string(i) + ".raw", images[i]);
	nlohmann::json frames = nlohmann::json::array();
	for (size_t i = 0; i < images.size(); ++i)
		frames.push_back(gtFrameEntry("gt_" + std::to_string(i) + ".raw", 4, 3));
	ds.writeManifest(windowManifest(frames));

	// 整窗
	auto all = loadTrainingGtWindow(ds.path(), 0, 4);
	REQUIRE(all.has_value());
	REQUIRE(all->size() == 4u);
	for (size_t f = 0; f < images.size(); ++f) {
		CHECK((*all)[f].width == 4u);
		CHECK((*all)[f].height == 3u);
		REQUIRE((*all)[f].pixels.size() == images[f].pixels.size());
		for (size_t i = 0; i < images[f].pixels.size(); ++i)
			CHECK((*all)[f].pixels[i] == images[f].pixels[i]);
	}
	// start>0 子窗口 + 单帧窗口
	auto mid = loadTrainingGtWindow(ds.path(), 1, 2);
	REQUIRE(mid.has_value());
	REQUIRE(mid->size() == 2u);
	CHECK((*mid)[0].pixels[0] == images[1].pixels[0]);
	CHECK((*mid)[1].pixels[0] == images[2].pixels[0]);
	auto tail = loadTrainingGtWindow(ds.path(), 3, 1);
	REQUIRE(tail.has_value());
	REQUIRE(tail->size() == 1u);
	CHECK((*tail)[0].pixels[0] == images[3].pixels[0]);
}

TEST_CASE("training_dataset：窗口 count=0 / start 越界 / 窗口越界 / uint32 溢出拒绝") {
	TempDataset ds{"window_bounds"};
	for (uint32_t i = 0; i < 4u; ++i)
		ds.writeGtRaw("gt_" + std::to_string(i) + ".raw", makeImage(2, 2, 1.0f));
	nlohmann::json frames = nlohmann::json::array();
	for (uint32_t i = 0; i < 4u; ++i)
		frames.push_back(gtFrameEntry("gt_" + std::to_string(i) + ".raw", 2, 2));
	ds.writeManifest(windowManifest(frames));

	expectWindowError(loadTrainingGtWindow(ds.path(), 0, 0), {"count", "0"});
	expectWindowError(loadTrainingGtWindow(ds.path(), 4, 1), {"startFrame", "4", "frames"});
	expectWindowError(loadTrainingGtWindow(ds.path(), 2, 3),
		{"startFrame", "count", "frames", "2", "3"});
	// uint32 加法回绕：1 + 0xFFFFFFFF = 0（若用 32 位判断会误通过）
	expectWindowError(loadTrainingGtWindow(ds.path(), 1, 0xFFFFFFFFu),
		{"startFrame", "count", "frames"});
	// 缺 manifest（窗口入口同一份 manifest 装载）
	{
		TempDataset empty{"window_missing_manifest"};
		expectWindowError(loadTrainingGtWindow(empty.path(), 0, 1), {"manifest"});
	}
}

TEST_CASE("training_dataset：窗口内 GT 尺寸不一致 fail-fast 点名帧序号与尺寸") {
	TempDataset ds{"window_size_mismatch"};
	ds.writeGtRaw("gt_0.raw", makeImage(4, 3, 1.0f));
	ds.writeGtRaw("gt_1.raw", makeImage(4, 3, 2.0f));
	ds.writeGtRaw("gt_2.raw", makeImage(3, 2, 3.0f));
	ds.writeManifest(windowManifest(nlohmann::json::array({gtFrameEntry("gt_0.raw", 4, 3),
		gtFrameEntry("gt_1.raw", 4, 3), gtFrameEntry("gt_2.raw", 3, 2)})));
	// 单帧仍可读（不一致只在窗口内判）
	REQUIRE(loadTrainingGtFrame(ds.path(), 2).has_value());
	expectWindowError(loadTrainingGtWindow(ds.path(), 0, 3),
		{"尺寸不一致", "frames[2]", "3x2", "frames[0]", "4x3"});
	expectWindowError(loadTrainingGtWindow(ds.path(), 1, 2),
		{"尺寸不一致", "frames[2]", "3x2", "frames[1]", "4x3"});
}

TEST_CASE("training_dataset：输入帧四输入合法解码（half 位值→float 位对拍 + 通道布局）") {
	TempDataset ds{"inputs_valid"};
	const InputBits bits = makeInputBits();
	const nlohmann::json inputs = writeInputs(ds, 0, bits, 2, 2);
	ds.writeManifest(inputsManifest(inputs));
	auto loaded = loadTrainingInputFrame(ds.path(), 0);
	REQUIRE(loaded.has_value());

	// 尺寸/通道/像素数
	for (const auto* image : {&loaded->color, &loaded->sceneHdr, &loaded->velocity}) {
		CHECK(image->width == 2u);
		CHECK(image->height == 2u);
		CHECK(image->channels == 4u);
		REQUIRE(image->pixels.size() == 16u);
	}
	CHECK(loaded->depth.width == 2u);
	CHECK(loaded->depth.height == 2u);
	CHECK(loaded->depth.channels == 1u);
	REQUIRE(loaded->depth.pixels.size() == 4u);

	// 逐像素与既有 halfToFloat 位对拍（已知 half 位 → float 位）
	for (size_t i = 0; i < bits.color.size(); ++i)
		CHECK(std::bit_cast<uint32_t>(loaded->color.pixels[i])
			== std::bit_cast<uint32_t>(legacyHalfToFloat(bits.color[i])));
	for (size_t i = 0; i < bits.sceneHdr.size(); ++i)
		CHECK(std::bit_cast<uint32_t>(loaded->sceneHdr.pixels[i])
			== std::bit_cast<uint32_t>(legacyHalfToFloat(bits.sceneHdr[i])));
	for (size_t i = 0; i < bits.velocity.size(); ++i)
		CHECK(std::bit_cast<uint32_t>(loaded->velocity.pixels[i])
			== std::bit_cast<uint32_t>(legacyHalfToFloat(bits.velocity[i])));
	for (size_t i = 0; i < bits.depth.size(); ++i)
		CHECK(loaded->depth.pixels[i] == bits.depth[i]);

	// 已知值直读（独立于 legacy 实现的显式期望；含次正规/负零/负值/大值）
	CHECK(loaded->color.pixels[0] == 1.0f);
	CHECK(loaded->color.pixels[1] == -2.0f);
	CHECK(loaded->color.pixels[2] == 5.9604644775390625e-8f);      // 0x0001 最小次正规
	CHECK(loaded->color.pixels[3] == 0.0f);                        // -0.0 数值等于 0
	CHECK(std::signbit(loaded->color.pixels[3]));                  // 但符号位保留
	CHECK(loaded->color.pixels[4] == 65504.0f);                    // 0x7BFF half max
	CHECK(loaded->color.pixels[5] == 6.103515625e-5f);             // 0x0400 最小正规
	CHECK(loaded->color.pixels[6] == 0.5f);
	CHECK(loaded->color.pixels[7] == -1.0f);
	CHECK(loaded->color.pixels[8] == 1.5f);
	CHECK(loaded->color.pixels[10] == 6.0975551605224609375e-5f);  // 0x03FF 最大次正规
}

TEST_CASE("training_dataset：输入 manifest/对象/字段/格式/相对路径逐项拒绝") {
	TempDataset ds{"inputs_bad_manifest"};
	const InputBits bits = makeInputBits();
	nlohmann::json baseInputs = writeInputs(ds, 0, bits, 2, 2);

	// 缺 inputs 对象
	{
		nlohmann::json manifest = inputsManifest(baseInputs);
		manifest["frames"][0].erase("inputs");
		ds.writeManifest(manifest);
		expectInputError(loadTrainingInputFrame(ds.path(), 0), {"inputs", "缺"});
	}
	// 缺某个输入键（velocity）
	{
		nlohmann::json inputs = baseInputs;
		inputs.erase("velocity");
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"velocity", "inputs", "frames[0]"});
	}
	// 缺 file 字段
	{
		nlohmann::json inputs = baseInputs;
		inputs["color"].erase("file");
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "file"});
	}
	// manifest format 与期望不一致（color 期望 rgba16_sfloat）
	{
		nlohmann::json inputs = baseInputs;
		inputs["color"]["format"] = "rgba32_sfloat";
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "rgba32_sfloat", "rgba16_sfloat"});
	}
	// depth 期望 d32_sfloat
	{
		nlohmann::json inputs = baseInputs;
		inputs["depth"]["format"] = "rgba16_sfloat";
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.depth", "rgba16_sfloat", "d32_sfloat"});
	}
	// width/height 正整数校验
	{
		nlohmann::json inputs = baseInputs;
		inputs["depth"]["width"] = 0;
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.depth", "width", "0"});
	}
	{
		nlohmann::json inputs = baseInputs;
		inputs["scene_hdr"]["height"] = "180";
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.scene_hdr", "height", "integer"});
	}
	// file 相对路径：绝对路径与 `..` 均拒
	{
		nlohmann::json inputs = baseInputs;
		inputs["color"]["file"] = "/tmp/abs_color.bin";
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "相对路径"});
	}
	{
		nlohmann::json inputs = baseInputs;
		inputs["velocity"]["file"] = "../escape_velocity.bin";
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.velocity", "相对路径"});
	}
	// 帧下标越界（同一句 frame_index 消息）
	{
		ds.writeManifest(inputsManifest(baseInputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 1), {"frame_index", "越界"});
	}
	// 缺 manifest
	{
		TempDataset empty{"inputs_missing_manifest"};
		expectInputError(loadTrainingInputFrame(empty.path(), 0), {"manifest"});
	}
}

TEST_CASE("training_dataset：输入容器格式/尺寸/bytesPerPixel/manifest bytes 逐项拒绝") {
	TempDataset ds{"inputs_bad_container"};
	const InputBits bits = makeInputBits();
	nlohmann::json baseInputs = writeInputs(ds, 0, bits, 2, 2);
	const std::string colorPath = "frames/0000/inputs/color.bin";

	// 容器损坏（非 KDXRAW01）
	{
		const std::array<std::byte, 8> garbage{};
		ds.writeRawBytes(colorPath, garbage);
		ds.writeManifest(inputsManifest(baseInputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "KDXRAW01"});
	}
	// 容器格式与 manifest 声明不一致（manifest 说 rgba16，容器 tag 是 d32）
	{
		const std::vector<uint8_t> d32Raw
			= encodeRawImage(2, 2, "d32_sfloat", floatPayload(bits.depth));
		ds.writeEncoded(colorPath, d32Raw);
		ds.writeManifest(inputsManifest(baseInputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "容器格式", "d32_sfloat", "rgba16_sfloat"});
	}
	// 容器尺寸与 manifest 声明不一致（文件 3x2，manifest 2x2）
	{
		std::vector<uint16_t> big(3u * 2u * 4u, 0x3C00);
		const std::vector<uint8_t> raw
			= encodeRawImage(3, 2, "rgba16_sfloat", halfPayload(big));
		ds.writeEncoded(colorPath, raw);
		ds.writeManifest(inputsManifest(baseInputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "容器尺寸", "3x2", "2x2"});
	}
	// 容器 bytesPerPixel 与格式期望不一致（tag=rgba16_sfloat 但 bpp=4）
	{
		std::vector<uint8_t> payload(2u * 2u * 4u, 0);
		std::vector<uint8_t> raw = encodeRawImage(2, 2, "d32_sfloat", payload);
		std::memcpy(raw.data() + 24, "rgba16_sfloat", 13);
		raw[24 + 13] = '\0';
		const uint32_t tagLen = 13u;
		std::memcpy(raw.data() + 20, &tagLen, sizeof(tagLen));
		ds.writeEncoded(colorPath, raw);
		nlohmann::json inputs = baseInputs;
		inputs["color"].erase("bytes");
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "bytesPerPixel", "4", "8"});
	}
	// manifest bytes 与文件实际字节数不符
	{
		std::vector<uint16_t> small = bits.color;
		const std::vector<uint8_t> raw
			= encodeRawImage(2, 2, "rgba16_sfloat", halfPayload(small));
		ds.writeEncoded(colorPath, raw);
		nlohmann::json inputs = baseInputs;
		inputs["color"]["bytes"] = 999;
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "bytes", "999"});
	}
	// 四输入尺寸不一致（depth 3x2，其余 2x2）
	{
		std::vector<float> bigDepth(6, 0.5f);
		const std::vector<uint8_t> raw
			= encodeRawImage(3, 2, "d32_sfloat", floatPayload(bigDepth));
		ds.writeEncoded("frames/0000/inputs/depth.bin", raw);
		nlohmann::json inputs = baseInputs;
		inputs["depth"]["width"] = 3;
		inputs["depth"]["height"] = 2;
		inputs["depth"]["bytes"] = raw.size();
		// 恢复 color 为合法文件，隔离尺寸一致判据
		const std::vector<uint8_t> colorRaw
			= encodeRawImage(2, 2, "rgba16_sfloat", halfPayload(bits.color));
		ds.writeEncoded(colorPath, colorRaw);
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs", "尺寸不一致", "depth", "3x2", "color", "2x2"});
	}
}

TEST_CASE("training_dataset：manifest 帧数量（frameCount）与坏 manifest 共用校验") {
	TempDataset ds{"frame_count"};
	ds.writeManifest(windowManifest(nlohmann::json::array({
		nlohmann::json{{"gt", {{"file", "a.raw"}}}},
		nlohmann::json{{"gt", {{"file", "b.raw"}}}},
		nlohmann::json{{"gt", {{"file", "c.raw"}}}}})));
	auto count = trainingDatasetFrameCount(ds.path());
	REQUIRE(count.has_value());
	CHECK(*count == 3u);

	ds.writeManifest(nlohmann::json{{"schema", "gt-dynamic-seq-v2"},
		{"frames", nlohmann::json::array()}});
	auto badSchema = trainingDatasetFrameCount(ds.path());
	REQUIRE_FALSE(badSchema.has_value());
	CHECK(badSchema.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(badSchema.error().message.find("gt-dynamic-seq-v1") != std::string::npos);

	ds.writeManifest(nlohmann::json{{"schema", "gt-dynamic-seq-v1"}});
	auto missing = trainingDatasetFrameCount(ds.path());
	REQUIRE_FALSE(missing.has_value());
	CHECK(missing.error().message.find("frames") != std::string::npos);
}

TEST_CASE("training_dataset：输入 non-finite 值拒绝（half NaN/Inf 与 depth NaN）") {
	{
		TempDataset ds{"inputs_half_nan"};
		InputBits bits = makeInputBits();
		bits.color[2] = 0x7E00;  // half NaN
		const nlohmann::json inputs = writeInputs(ds, 0, bits, 2, 2);
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.color", "非有限"});
	}
	{
		TempDataset ds{"inputs_half_inf"};
		InputBits bits = makeInputBits();
		bits.velocity[0] = 0xFC00;  // -Inf
		const nlohmann::json inputs = writeInputs(ds, 0, bits, 2, 2);
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.velocity", "非有限"});
	}
	{
		TempDataset ds{"inputs_depth_nan"};
		InputBits bits = makeInputBits();
		bits.depth[1] = std::numeric_limits<float>::quiet_NaN();
		const nlohmann::json inputs = writeInputs(ds, 0, bits, 2, 2);
		ds.writeManifest(inputsManifest(inputs));
		expectInputError(loadTrainingInputFrame(ds.path(), 0),
			{"frames[0].inputs.depth", "非有限"});
	}
}

TEST_CASE("raw_image half↔float：全 65536 位模式对拍 + 已知值 + 编码溢出") {
	// 1) 全部 65536 个 half 位模式与既有 capture_sink_pixel halfToFloat 位对拍
	uint32_t mismatches = 0;
	for (uint32_t bits = 0; bits < 0x10000u; ++bits) {
		const float got = rawHalfToFloat(static_cast<uint16_t>(bits));
		const float ref = legacyHalfToFloat(static_cast<uint16_t>(bits));
		if (std::bit_cast<uint32_t>(got) != std::bit_cast<uint32_t>(ref))
			++mismatches;
	}
	CHECK(mismatches == 0);

	// 2) 已知位值（次正规/±0/规格化/最大/±Inf/NaN）
	CHECK(rawHalfToFloat(0x0000u) == 0.0f);
	CHECK(std::bit_cast<uint32_t>(rawHalfToFloat(0x8000u)) == 0x80000000u);  // -0.0
	CHECK(rawHalfToFloat(0x0001u) == 5.9604644775390625e-8f);                 // 2^-24
	CHECK(rawHalfToFloat(0x03FFu) == 6.0975551605224609375e-5f);              // 最大次正规
	CHECK(rawHalfToFloat(0x0400u) == 6.103515625e-5f);                        // 2^-14 最小正规
	CHECK(rawHalfToFloat(0x3C00u) == 1.0f);
	CHECK(rawHalfToFloat(0xC000u) == -2.0f);
	CHECK(rawHalfToFloat(0x7BFFu) == 65504.0f);
	CHECK(std::isinf(rawHalfToFloat(0x7C00u)));
	CHECK(rawHalfToFloat(0x7C00u) > 0.0f);
	CHECK(std::isinf(rawHalfToFloat(0xFC00u)));
	CHECK(rawHalfToFloat(0xFC00u) < 0.0f);
	CHECK(!std::isfinite(rawHalfToFloat(0x7E00u)));                           // NaN
	CHECK(!std::isfinite(rawHalfToFloat(0x7C01u)));                           // signaling NaN 位模式

	// 3) float→half 已知值 + 溢出/冲零 + 有限 half 往返
	CHECK(rawFloatToHalf(0.0f) == 0x0000u);
	CHECK(rawFloatToHalf(-0.0f) == 0x8000u);
	CHECK(rawFloatToHalf(1.0f) == 0x3C00u);
	CHECK(rawFloatToHalf(-2.0f) == 0xC000u);
	CHECK(rawFloatToHalf(0.5f) == 0x3800u);
	CHECK(rawFloatToHalf(65504.0f) == 0x7BFFu);
	CHECK(rawFloatToHalf(65536.0f) == 0x7C00u);   // 溢出 → +Inf
	CHECK(rawFloatToHalf(-1.0e10f) == 0xFC00u);   // 负溢出 → -Inf
	CHECK(rawFloatToHalf(5.9604644775390625e-8f) == 0x0001u);  // 2^-24 最小次正规
	CHECK(rawFloatToHalf(1.0e-9f) == 0x0000u);    // 远小于次正规 → 冲零
	uint32_t roundTripMismatch = 0;
	for (uint32_t bits = 0; bits < 0x10000u; ++bits) {
		if (((bits >> 10u) & 0x1Fu) == 31u)
			continue;  // 跳过 ±Inf/NaN（编码侧不保留 NaN 负载）
		const float value = rawHalfToFloat(static_cast<uint16_t>(bits));
		if (rawFloatToHalf(value) != static_cast<uint16_t>(bits))
			++roundTripMismatch;
	}
	CHECK(roundTripMismatch == 0);
}

}  // namespace Knodax
