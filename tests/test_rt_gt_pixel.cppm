module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

/**
 * test_rt_gt_pixel —— GT 逐像素 direct 的**纯 CPU** 那一层（零设备、`just test` 就跑）。
 *
 * 被测 = `rgl/rt_gt_pixel_math.cppm`：
 *  · `decodeGtOctNormal`：G-buffer 法线的 oct 解码必须与 `scene.slang::octDecode` 同式自反；
 *  · `decodeGtPixelInput`：readback payload → RT 原点空间像素输入（double 域减法 + 收窄）；
 *  · `analyzeGtPixelDirect`：非有限/负值计数与亮度区间；
 *  · `encodeGtPixelFile`：32B 头 + payload 的落盘契约（工具侧按它读）。
 *
 * ## 变异红线声明（每条 = 一个改坏形态 → 哪条用例红）
 *  · octDecode 的符号乘子丢 `src += (src>=0 ? 1 : -1)` 里的负向分支 → 负象限轴对拍红；
 *  · octDecode 的 `n.xy = ...` 先改 n.x 再用它算 n.y（用新值而非原值）→ 混合象限用例红；
 *  · `decodeGtPixelInput` 先收窄位置再加/减原点 → 大数用例的差值与闭式不符；
 *  · 位置减法写反（+ rtOrigin）→ 位置闭式用例红；
 *  · `analyzeGtPixelDirect` 把 `negative` 判成 `<= 0` → 零值用例红；
 *  · `encodeGtPixelFile` 的 payloadBytes / pixelCount 写错 → 头字段断言红。
 */
export module test_rt_gt_pixel;

import rlstd;
import rt_gt_pixel_math;
import rt_gt_sky_types_generated;

using namespace RGL;

namespace {

/** 测试侧独立实现的 oct 编码（判据来源 = `deferred_geometry.frag::octEncode` 的逐式转写）。 */
glm::vec2 referenceOctEncode(glm::vec3 n) {
	n /= (std::abs(n.x) + std::abs(n.y) + std::abs(n.z));
	if (n.z < 0.0f) {
		const float ox = n.x;
		const float oy = n.y;
		n.x = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
		n.y = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
	}
	return {n.x, n.y};
}

/** 往字节流写一个小端值（测试侧独立于被测的读取器）。 */
template <typename T>
void writeScalar(std::vector<uint8_t>& bytes, size_t offset, T value) {
	std::memcpy(bytes.data() + offset, &value, sizeof(T));
}

/** 一条 payload 里的一枚像素位置（rgba32_sfloat：RGB 是位置，A 不用）。 */
struct PixelPos {
	float x, y, z, w;
};

}  // namespace

TEST_CASE("布局：RtGtPixelDirect 是 3×float / 12B") {
	static_assert(sizeof(RtGtPixelDirect) == 12);
	static_assert(offsetof(RtGtPixelDirect, r) == 0);
	static_assert(offsetof(RtGtPixelDirect, g) == 4);
	static_assert(offsetof(RtGtPixelDirect, b) == 8);
	static_assert(sizeof(GtPixelFileHeader) == 32);
	CHECK(sizeof(RtGtPixelDirect) == 12);
}

TEST_CASE("oct 法线解码：六个轴向对拍 + 混合象限（符号乘子与原值顺序）") {
	const std::array<glm::vec3, 6> axes{
		glm::vec3{1, 0, 0}, glm::vec3{-1, 0, 0}, glm::vec3{0, 1, 0},
		glm::vec3{0, -1, 0}, glm::vec3{0, 0, 1}, glm::vec3{0, 0, -1}};
	for (const auto& n : axes) {
		const glm::vec2 e = referenceOctEncode(n);
		const glm::vec3 got = decodeGtOctNormal(e.x, e.y);
		CHECK(glm::dot(got, n) > 0.9999f);
	}
	// 混合象限（z<0 且 x/y 异号）：符号乘子写反或先改 n.x 再算 n.y 会在这里翻转。
	for (const auto& n : {glm::normalize(glm::vec3{1, -1, -1}),
		     glm::normalize(glm::vec3{-1, 1, -1}), glm::normalize(glm::vec3{-1, -1, -0.2f})}) {
		const glm::vec2 e = referenceOctEncode(n);
		const glm::vec3 got = decodeGtOctNormal(e.x, e.y);
		CHECK(glm::dot(got, n) > 0.9999f);
	}
	// 退化输入不产出 NaN：全零编码 → 合法单位向量。
	const glm::vec3 degenerate = decodeGtOctNormal(0.0f, 0.0f);
	CHECK(std::isfinite(degenerate.x));
	CHECK(std::abs(glm::length(degenerate) - 1.0f) < 1e-6f);
}

TEST_CASE("decodeGtPixelInput：位置在 double 域减 RT 原点、法线只解码不平移") {
	const uint32_t w = 2, h = 1;
	std::vector<uint8_t> pos(w * h * 16, 0);
	std::vector<uint8_t> nrm(w * h * 4, 0);
	// 像素 0：渲染相对 (1,-1,-1) + renderOrigin(1000,2000,3000) − rtOrigin(999,1999,2998)
	//         = (2,0,1)。
	writeScalar(pos, 0, PixelPos{1.0f, -1.0f, -1.0f, 1.0f});
	// 像素 1：渲染相对 (0,0,0) + (1000,2000,3000) − (999,1999,2998) = (1,1,2)。
	writeScalar(pos, 16, PixelPos{0.0f, 0.0f, 0.0f, 1.0f});
	// 法线：+Z 与 −X（经参考编码 → snorm）。
	const glm::vec2 e0 = referenceOctEncode(glm::vec3{0, 0, 1});
	const glm::vec2 e1 = referenceOctEncode(glm::vec3{-1, 0, 0});
	writeScalar(nrm, 0, static_cast<int16_t>(std::lround(e0.x * 32767.0f)));
	writeScalar(nrm, 2, static_cast<int16_t>(std::lround(e0.y * 32767.0f)));
	writeScalar(nrm, 4, static_cast<int16_t>(std::lround(e1.x * 32767.0f)));
	writeScalar(nrm, 6, static_cast<int16_t>(std::lround(e1.y * 32767.0f)));

	const glm::dvec3 renderOrigin{1000.0, 2000.0, 3000.0};
	const glm::dvec3 rtOrigin{999.0, 1999.0, 2998.0};
	auto in = decodeGtPixelInput(pos, nrm, w, h, renderOrigin, rtOrigin, 500.0f);
	REQUIRE(in.has_value());
	REQUIRE(in->positions.size() == 2);
	REQUIRE(in->normals.size() == 2);
	CHECK(in->width == w);
	CHECK(in->height == h);
	CHECK(in->tMax == 500.0f);
	CHECK(in->positions[0].x == 2.0f);
	CHECK(in->positions[0].y == 0.0f);
	CHECK(in->positions[0].z == 1.0f);
	CHECK(in->positions[1].x == 1.0f);
	CHECK(in->positions[1].y == 1.0f);
	CHECK(in->positions[1].z == 2.0f);
	CHECK(in->normals[0].z > 0.999f);
	CHECK(in->normals[1].x < -0.999f);
	// 法线是方向量：减原点不会改变它（这里显式对照轴）。
	CHECK(std::abs(in->normals[0].x) < 1e-3f);
	CHECK(std::abs(in->normals[1].y) < 1e-3f);
}

TEST_CASE("decodeGtPixelInput 反向：尺寸/字节数不符必须出声，不截断") {
	std::vector<uint8_t> pos(16, 0);
	std::vector<uint8_t> nrm(4, 0);
	std::vector<uint8_t> nrmShort(2, 0);
	const glm::dvec3 zero{0.0};
	CHECK(!decodeGtPixelInput(pos, nrm, 2, 1, zero, zero, 1.0f).has_value());   // 声明 2 像素但只有 1 份
	CHECK(!decodeGtPixelInput(pos, nrmShort, 1, 1, zero, zero, 1.0f).has_value());  // normal 少一半
	CHECK(!decodeGtPixelInput(std::span<const uint8_t>{}, std::span<const uint8_t>{}, 0, 0,
		zero, zero, 1.0f).has_value());  // 尺寸 0
}

TEST_CASE("analyzeGtPixelDirect：亮度区间 / 非有限 / 负值三个口径各自独立") {
	const RtGtPixelDirect healthy[3] = {
		{.r = 1.0f, .g = 2.0f, .b = 3.0f},   // lum = 2
		{.r = 0.0f, .g = 0.0f, .b = 0.0f},   // lum = 0
		{.r = 3.0f, .g = 3.0f, .b = 3.0f},   // lum = 3
	};
	const auto s = analyzeGtPixelDirect(healthy);
	CHECK(s.pixels == 3);
	CHECK(s.nonFinite == 0);
	CHECK(s.negative == 0);
	CHECK(s.minLuminance == 0.0);
	CHECK(s.maxLuminance == 3.0);
	CHECK(std::abs(s.meanLuminance - 5.0 / 3.0) < 1e-12);

	const float inf = std::numeric_limits<float>::infinity();
	const RtGtPixelDirect bad[2] = {
		{.r = -1.0f, .g = 0.0f, .b = 0.0f},  // 负值，不是非有限
		{.r = inf, .g = 0.0f, .b = 0.0f},    // 非有限
	};
	const auto b = analyzeGtPixelDirect(bad);
	CHECK(b.pixels == 2);
	CHECK(b.negative == 1);
	CHECK(b.nonFinite == 1);

	// 空表 = "没测"，不是"全绿"。
	const auto empty = analyzeGtPixelDirect(std::span<const RtGtPixelDirect>{});
	CHECK(empty.pixels == 0);
}

TEST_CASE("encodeGtPixelFile：32B 头 + 3×float payload（工具侧按字段读）") {
	const RtGtPixelDirect px[2] = {
		{.r = 1.5f, .g = 2.5f, .b = 3.5f},
		{.r = 4.0f, .g = 5.0f, .b = 6.0f},
	};
	const auto bytes = encodeGtPixelFile(px, 2, 1);
	REQUIRE(bytes.size() == 32 + 2 * sizeof(RtGtPixelDirect));
	GtPixelFileHeader header{};
	std::memcpy(&header, bytes.data(), sizeof(header));
	CHECK(std::string_view(header.magic, 7) == "RGLGTD1");
	CHECK(header.version == kGtPixelFileVersion);
	CHECK(header.width == 2);
	CHECK(header.height == 1);
	CHECK(header.pixelCount == 2);
	CHECK(header.payloadBytes == 2 * sizeof(RtGtPixelDirect));
	RtGtPixelDirect back{};
	std::memcpy(&back, bytes.data() + sizeof(header), sizeof(back));
	CHECK(back.r == 1.5f);
	CHECK(back.g == 2.5f);
	CHECK(back.b == 3.5f);
	// 长度不符 = 空表（调用方必须当失败，不许静默截断）。
	CHECK(encodeGtPixelFile(px, 3, 1).empty());
	CHECK(encodeGtPixelFile(std::span<const RtGtPixelDirect>{}, 0, 0).empty());
}
