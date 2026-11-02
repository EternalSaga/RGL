module;
#include <doctest/doctest.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

/**
 * test_raw_image —— 原始回读容器（rgl/raw_image.cppm，rlbase）的字节契约
 *
 * 被测 = encodeRawImage / parseRawImageHeader / rawSliceOffsets + 唯一附件名单。
 * 这条通路的产出是**判据本体**（AO 离散台阶、G-buffer 几何的原始字节），所以两件事
 * 必须在这里钉死，而不是靠实机跑一遍看文件大小：
 *
 *  1. 头布局与 encode/parse 互逆：任何一侧偏移漂了，引擎写出的 `.bin` 会被工具静默读成
 *     错位数据（大小仍然"对"，因为 payload 长度是自洽的）——这正是本项目反复踩的假绿。
 *  2. staging 偏移排布：`VkBufferImageCopy::bufferOffset` 的对齐要求被违反时，校验层报错
 *     之前字节就已经拷到错位置了。排布是纯算术，必须逐格断言。
 *
 * ## 期望值出处（独立于被测实现）
 *  - 头偏移 0/8/12/16/20/24/48/56 与 64 字节总长 = 任务契约里写死的布局，不读被测码。
 *  - `256` 对齐下的偏移 0/256/512 = 手算（每件都恰好是 256 边界）。
 *  - payload 长度 = width×height×bpp 的手算（4×3×1、4×3×4、4×3×16）。
 *
 * ## 变异声明（实测：改坏 raw_image.cppm / frame_capture 的排布后 `just test` 变红）
 *  - 头偏移漂 1 字节（width ↔ height 交换）→ 红（round-trip 逐字段）
 *  - parse 不查 magic / 不查 tag NUL / 不查 payloadBytes → 各红 1 条反向用例
 *  - encode 对未知 tag 静默取 4 → 红（CHECK_THROWS_AS）
 *  - rawSliceOffsets 不做对齐（逐件紧排）→ 红（偏移 256 断言）
 *  - 名单与 kAoName / kGBufferAttachments 脱钩 → 红（下面两条常量绑定用例）
 */
export module test_raw_image;

import rlstd;
import raw_image;
import frame_capture;  // rawSliceOffsets（staging 偏移排布纯函数）
import gbuffer_contract;
import render_graph;  // kAoName

namespace {

/** 往字节缓冲写一个小端 u64。 */
void putU64(std::vector<uint8_t>& bytes, size_t offset, uint64_t value) {
	std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

/** 构造一张合法 payload（内容有规律，便于逐字节对拍）。 */
std::vector<uint8_t> makePayload(size_t n, uint8_t seed) {
	std::vector<uint8_t> out(n);
	for (size_t i = 0; i < n; ++i)
		out[i] = static_cast<uint8_t>(seed + i * 7u);
	return out;
}

}  // namespace

TEST_CASE("raw_image: 三种 bpp 的容器 round-trip（头逐字段 + payload 逐字节）") {
	struct Case {
		const char* tag;
		uint32_t w;
		uint32_t h;
		uint32_t bpp;
	};
	const Case cases[] = {
		{"r8_unorm", 4, 3, 1},
		{"rg16_snorm", 4, 3, 4},
		{"rgba32_sfloat", 4, 3, 16},
	};
	for (const auto& c : cases) {
		CAPTURE(c.tag);
		const auto payload = makePayload(static_cast<size_t>(c.w) * c.h * c.bpp, 3);
		const auto encoded = RGL::encodeRawImage(c.w, c.h, c.tag, payload);
		CHECK(encoded.size() == RGL::kRawImageHeaderBytes + payload.size());

		const auto header = RGL::parseRawImageHeader(encoded);
		REQUIRE(header.has_value());
		CHECK(header->width == c.w);
		CHECK(header->height == c.h);
		CHECK(header->bytesPerPixel == c.bpp);
		CHECK(header->formatTag == c.tag);
		CHECK(header->payloadBytes == payload.size());
		// payload 从第 64 字节起逐字节相同（行紧凑、无行距）
		CHECK(std::memcmp(encoded.data() + RGL::kRawImageHeaderBytes, payload.data(),
			payload.size()) == 0);
	}
}

TEST_CASE("raw_image: 坏 magic / 截断头 一律 nullopt") {
	const auto payload = makePayload(4, 1);
	auto encoded = RGL::encodeRawImage(2, 2, "r8_unorm", payload);

	auto badMagic = encoded;
	badMagic[0] = 'X';
	CHECK_FALSE(RGL::parseRawImageHeader(badMagic).has_value());

	const std::span<const uint8_t> truncated(encoded.data(), RGL::kRawImageHeaderBytes - 1);
	CHECK_FALSE(RGL::parseRawImageHeader(truncated).has_value());
}

TEST_CASE("raw_image: payloadBytes 与 w*h*bpp 不符 → nullopt（不信任磁盘头）") {
	auto encoded = RGL::encodeRawImage(2, 2, "r8_unorm", makePayload(4, 1));
	// 把 payloadBytes 改成少 1（仍在 64 位算术范围内），长度检查会先失败；先验证字段级
	putU64(encoded, 48, 3);
	CHECK_FALSE(RGL::parseRawImageHeader(encoded).has_value());
}

TEST_CASE("raw_image: bytes.size() 多一字节 / 少一字节 → nullopt") {
	auto encoded = RGL::encodeRawImage(2, 2, "r8_unorm", makePayload(4, 1));
	auto plusOne = encoded;
	plusOne.push_back(0);
	CHECK_FALSE(RGL::parseRawImageHeader(plusOne).has_value());
	auto minusOne = encoded;
	minusOne.pop_back();
	CHECK_FALSE(RGL::parseRawImageHeader(minusOne).has_value());
}

TEST_CASE("raw_image: formatTag 不以 NUL 结尾 → nullopt") {
	auto encoded = RGL::encodeRawImage(2, 2, "r8_unorm", makePayload(4, 1));
	// tagLen = 8（"r8_unorm"），把第 8 个字符（原 NUL）改成非零
	encoded[24 + 8] = 'X';
	CHECK_FALSE(RGL::parseRawImageHeader(encoded).has_value());
}

TEST_CASE("raw_image: 未知格式 tag 编码抛 std::invalid_argument（不猜 bpp）") {
	const auto payload = makePayload(4, 1);
	CHECK_THROWS_AS(RGL::encodeRawImage(2, 2, "rgba16_float_guess", payload),
		std::invalid_argument);
	// tag 过长（>= 24）同样抛——不是截断后继续写
	const std::string longTag(24, 'a');
	CHECK_THROWS_AS(RGL::encodeRawImage(2, 2, longTag, payload), std::invalid_argument);
}

TEST_CASE("raw_image: encode 的 payload 长度不符抛 std::invalid_argument") {
	// r8_unorm 2×2 需要 4 字节；给 3 字节必须抛，而不是写出长度撒谎的头
	CHECK_THROWS_AS(RGL::encodeRawImage(2, 2, "r8_unorm", makePayload(3, 1)),
		std::invalid_argument);
}

TEST_CASE("rawSliceOffsets: 空输入 → 空") {
	const std::vector<uint64_t> sizes;
	CHECK(RGL::rawSliceOffsets(sizes).empty());
}

TEST_CASE("rawSliceOffsets: 单件从 0 起") {
	const std::vector<uint64_t> sizes{100};
	const auto offsets = RGL::rawSliceOffsets(sizes);
	REQUIRE(offsets.size() == 1);
	CHECK(offsets[0] == 0);
}

TEST_CASE("rawSliceOffsets: 三件按 256 对齐且互不重叠") {
	// 每件 100 字节：0 / 256 / 512（第二件末尾 356 → 对齐到 512）
	const std::vector<uint64_t> sizes{100, 100, 100};
	const auto offsets = RGL::rawSliceOffsets(sizes);
	REQUIRE(offsets.size() == 3);
	CHECK(offsets[0] == 0);
	CHECK(offsets[1] == 256);
	CHECK(offsets[2] == 512);
	for (size_t i = 1; i < sizes.size(); ++i) {
		CHECK(offsets[i] >= offsets[i - 1] + sizes[i - 1]);          // 不重叠
		CHECK(offsets[i] % 256 == 0);                                // 对齐
	}
	// 总长 = 末件末尾再对齐（调用方由此算 staging 容量）
	const uint64_t total = ((offsets.back() + sizes.back() + 255) / 256) * 256;
	CHECK(total == 768);
}

TEST_CASE("rawSliceOffsets: 恰好落在对齐边界时不再多空一格") {
	const std::vector<uint64_t> sizes{256, 16, 240};
	const auto offsets = RGL::rawSliceOffsets(sizes);
	REQUIRE(offsets.size() == 3);
	CHECK(offsets[0] == 0);
	CHECK(offsets[1] == 256);  // 第一件恰好 256 → 不跳到 512
	CHECK(offsets[2] == 512);  // 256 + 16 = 272 → 对齐到 512
}

TEST_CASE("raw_image 名单与引擎常量绑定（改名 = 这里红）") {
	CHECK(RGL::kRawReadbackAttachments.size() == 3);
	CHECK(RGL::kRawReadbackAttachments[0] == RGL::kAoName);
	CHECK(RGL::kRawReadbackAttachments[1] == "gbuffer_position");
	CHECK(RGL::kRawReadbackAttachments[2] == "gbuffer_normal");
	// 后两者确实在 G-buffer 契约表里（格式串也对上；表改名/换格式 = 红）
	auto findAttachment = [](std::string_view name) {
		for (const auto& gb : RGL::kGBufferAttachments)
			if (gb.name == name)
				return gb.format;
		return std::string_view{};
	};
	CHECK(findAttachment(RGL::kRawReadbackAttachments[1]) == "rgba32_sfloat");
	CHECK(findAttachment(RGL::kRawReadbackAttachments[2]) == "rg16_snorm");
}
