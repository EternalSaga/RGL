module;
#include <doctest/doctest.h>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>

/**
 * test_training_dataset —— `gt-dynamic-seq-v1` GT 帧读取/校验判据（kdxbase，零设备）。
 *
 * ## 被测
 * `loadTrainingGtFrame(datasetDir, frameIndex)`：manifest schema/帧索引/字段校验 +
 * KDXRAW01 容器（格式、尺寸、payload 字节、非有限 fail-fast）。
 *
 * ## 变异红线
 *  M1 schema 不比对 → 「schema 不符」红；
 *  M2 frameIndex 不查界 → 「越界」红；
 *  M3 格式不查 → 「格式不符」红；
 *  M4 尺寸与 manifest 不比对 → 「尺寸不符」红；
 *  M5 非有限值不拒 → 「NaN/Inf」红。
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

/** 临时数据集目录（manifest + raw GT；析构递归删除）。 */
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

	void writeGtRaw(std::string_view name, const TrainingGtImage& img) {
		std::vector<uint8_t> payload(img.pixels.size() * sizeof(float));
		std::memcpy(payload.data(), img.pixels.data(), payload.size());
		const std::vector<uint8_t> encoded
			= encodeRawImage(img.width, img.height, "rgba32_sfloat", payload);
		REQUIRE_MESSAGE(file_io::writeBytes(dir_ / name,
			std::span<const std::byte>(reinterpret_cast<const std::byte*>(encoded.data()),
				encoded.size())), "写 GT KDXRAW01 失败");
	}

	void writeRawBytes(std::string_view name, std::span<const std::byte> bytes) {
		REQUIRE_MESSAGE(file_io::writeBytes(dir_ / name, bytes), "写原始字节失败");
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

}  // namespace Knodax
