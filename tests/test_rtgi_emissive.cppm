module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
export module test_rtgi_emissive;

/**
 * P2 自发光烘焙的纯 CPU 判据：发射面样本的面积分层/变换/确定性/拒绝面，以及 scene data
 * `reservedGi0.x` 消费门位。GPU 侧烘焙/渲染验收走 smoke/截图臂，不在本文件。
 *
 * 灯具 flux 按材质聚合（aggregateFixtureFluxByMaterial / formatFixtureFluxByMaterial）的
 * 变异红线：
 * - 排序由总 flux 降序改升序 / 不排序 → 「按总 flux 降序 + 占比之和」的次序断言红；
 * - 空材质名不归一成 `"<unnamed>"` → 同用例的占位符断言红；
 * - 占比分母改用灯具盏数（而非总 flux）→ 占比与手算闭式及占比之和 = 1 的断言红；
 * - 盏数 / 均值 flux 统计漏一者（如均值写总成 flux）→ 同用例逐字段断言红；
 * - 空输入不返回空表 → 「空输入」那条红。
 */
import kdxstd;
import rtgi_emissive_bake;  // buildEmissiveSamples / RtgiEmissiveSample
import rtgi_fixture_light;  // buildEmissiveFixtureLight / RtgiEmissiveFixtureLight
import model_types_generated;  // ModelVertex
import frame_draw_list;
import scene_context;
import scene_config;  // shouldExportEmissiveFixtureLights（纯烘焙模式防双计判据）
import render_list;  // fillRtgiParams

using namespace Knodax;

namespace {

ModelVertex pv(float x, float y, float z) {
	ModelVertex v{};
	v.position = glm::vec3{x, y, z};
	return v;
}

ModelVertex puv(float x, float y, float z, float u, float v) {
	ModelVertex out = pv(x, y, z);
	out.uv = glm::vec2{u, v};
	return out;
}

std::vector<ModelVertex> rect2x1() {
	return {pv(0, 0, 0), pv(2, 0, 0), pv(2, 1, 0),
		pv(0, 0, 0), pv(2, 1, 0), pv(0, 1, 0)};
}

/** UV 铺满 [0,1]² 的 2×1 矩形（uv 插值测试用；x∈[0,2], y∈[0,1]）。 */
std::vector<ModelVertex> rectUv() {
	return {puv(0, 0, 0, 0, 0), puv(2, 0, 0, 1, 0), puv(2, 1, 0, 1, 1),
		puv(0, 0, 0, 0, 0), puv(2, 1, 0, 1, 1), puv(0, 1, 0, 0, 1)};
}

}  // namespace

TEST_CASE("emissive samples：双三角矩形按面积分层，总通量面积 × 色保持") {
	const auto verts = rect2x1();
	const glm::vec3 color{1.0f, 0.68f, 0.34f};
	const auto samples = buildEmissiveSamples(verts, glm::dmat4(1.0), glm::dvec3(0.0),
		color, 4);
	REQUIRE(samples.size() == 4u);
	float totalArea = 0.0f;
	for (const auto& s : samples) {
		CHECK(s.area == doctest::Approx(0.5f));  // 矩形面积 2 / 4
		totalArea += s.area;
		CHECK(s.colorR == color.r);
		CHECK(s.colorG == color.g);
		CHECK(s.colorB == color.b);
		CHECK(s.posX >= 0.0f);
		CHECK(s.posX <= 2.0f);
		CHECK(s.posY >= 0.0f);
		CHECK(s.posY <= 1.0f);
		CHECK(s.posZ == doctest::Approx(0.0f));
		CHECK(s.normalX == doctest::Approx(0.0f));
		CHECK(s.normalY == doctest::Approx(0.0f));
		CHECK(s.normalZ == doctest::Approx(1.0f));
	}
	CHECK(totalArea == doctest::Approx(2.0f));
}

TEST_CASE("emissive samples：逐位确定；世界矩阵缩放 ×2 面积 ×4、减 RT 原点后才收窄") {
	const auto verts = rect2x1();
	const glm::dmat4 world = glm::translate(glm::dmat4(1.0), glm::dvec3{10.0, 20.0, 30.0})
		* glm::scale(glm::dmat4(1.0), glm::dvec3{2.0});
	const glm::dvec3 origin{10.0, 20.0, 30.0};
	const auto a = buildEmissiveSamples(verts, world, origin, glm::vec3{3.0f, 2.0f, 1.0f}, 8);
	const auto b = buildEmissiveSamples(verts, world, origin, glm::vec3{3.0f, 2.0f, 1.0f}, 8);
	REQUIRE(a.size() == 8u);
	REQUIRE(b.size() == a.size());
	for (size_t i = 0; i < a.size(); ++i) {
		CHECK(a[i].posX == b[i].posX);  // 逐位同（不是 Approx）
		CHECK(a[i].posY == b[i].posY);
		CHECK(a[i].posZ == b[i].posZ);
		CHECK(a[i].normalZ == b[i].normalZ);
		CHECK(a[i].area == doctest::Approx(1.0f));  // 8 / 8
		CHECK(a[i].posX >= 0.0f);
		CHECK(a[i].posX <= 4.0f);
		CHECK(a[i].posY >= 0.0f);
		CHECK(a[i].posY <= 2.0f);
		CHECK(a[i].posZ == doctest::Approx(0.0f));  // 绝对平移在减 rtOrigin 后抵消
	}
}

TEST_CASE("emissive samples：空/非三角/无自发光/零样本/退化 = 空（不产坏样本）") {
	const auto verts = rect2x1();
	const auto ident = glm::dmat4(1.0);
	const glm::dvec3 zero{0.0};
	CHECK(buildEmissiveSamples({}, ident, zero, glm::vec3{1.0f}, 4).empty());
	CHECK(buildEmissiveSamples(std::span<const ModelVertex>(verts).first(4), ident, zero,
		glm::vec3{1.0f}, 4).empty());
	CHECK(buildEmissiveSamples(verts, ident, zero, glm::vec3{0.0f}, 4).empty());
	CHECK(buildEmissiveSamples(verts, ident, zero, glm::vec3{1.0f}, 0).empty());
	const std::vector<ModelVertex> flat = {pv(0, 0, 0), pv(1, 0, 0), pv(2, 0, 0)};
	CHECK(buildEmissiveSamples(flat, ident, zero, glm::vec3{1.0f}, 4).empty());
}

TEST_CASE("emissive samples：emissiveTexture 双线性采样 sRGB→线性后乘因子；无纹理=白色回落") {
	const auto verts = rectUv();
	const glm::dmat4 ident = glm::dmat4(1.0);
	const glm::dvec3 zero{0.0};
	const glm::vec3 factor{2.0f, 1.0f, 0.5f};
	// 2×2 均匀 128 灰（sRGB）：每个样本应恰为 factor × linear(128/255)。
	std::vector<uint8_t> gray(2u * 2u * 4u);
	for (size_t i = 0; i < gray.size(); i += 4u) {
		gray[i] = 128u;
		gray[i + 1] = 128u;
		gray[i + 2] = 128u;
		gray[i + 3] = 255u;
	}
	const RtgiEmissiveTextureView grayView{gray.data(), 2u, 2u, false};
	const auto textured = buildEmissiveSamples(verts, ident, zero, factor, 8u, grayView);
	const auto plain = buildEmissiveSamples(verts, ident, zero, factor, 8u);
	REQUIRE(textured.size() == 8u);
	REQUIRE(plain.size() == 8u);
	const float lin128 = 0.2158605f;  // IEC 61966-2-1 逆 EOTF of 128/255
	for (size_t i = 0; i < textured.size(); ++i) {
		CHECK(textured[i].colorR == doctest::Approx(factor.r * lin128));
		CHECK(textured[i].colorG == doctest::Approx(factor.g * lin128));
		CHECK(textured[i].colorB == doctest::Approx(factor.b * lin128));
		// 阳性锚：纹理采样确实乘进来了（不是与无纹理路径同值）。
		CHECK(textured[i].colorR < plain[i].colorR);
		CHECK(textured[i].posX == plain[i].posX);
		CHECK(textured[i].area == doctest::Approx(plain[i].area));
	}
	// 空/坏纹理视图 = 白回落（与无纹理逐位同）。
	const RtgiEmissiveTextureView emptyView{};
	const auto fallback = buildEmissiveSamples(verts, ident, zero, factor, 8u, emptyView);
	REQUIRE(fallback.size() == plain.size());
	for (size_t i = 0; i < fallback.size(); ++i) {
		CHECK(fallback[i].colorR == plain[i].colorR);
		CHECK(fallback[i].colorG == plain[i].colorG);
		CHECK(fallback[i].colorB == plain[i].colorB);
	}
}

TEST_CASE("emissive samples：非均匀贴图产生明暗样本；clamp vs repeat 采样边界可区分") {
	const auto verts = rectUv();
	const glm::dmat4 ident = glm::dmat4(1.0);
	const glm::dvec3 zero{0.0};
	const glm::vec3 factor{1.0f, 1.0f, 1.0f};
	// 2×1：左黑右白（sRGB）。UV 铺满 → 样本必须同时有暗与亮，不能退化成均值常数。
	std::vector<uint8_t> half{0u, 0u, 0u, 255u, 255u, 255u, 255u, 255u};
	const RtgiEmissiveTextureView halfView{half.data(), 2u, 1u, true};
	const auto s = buildEmissiveSamples(verts, ident, zero, factor, 16u, halfView);
	REQUIRE(s.size() == 16u);
	float mn = 1e9f, mx = -1.0f;
	for (const auto& e : s) {
		mn = std::min(mn, e.colorR);
		mx = std::max(mx, e.colorR);
	}
	CHECK(mn < 0.05f);   // 黑侧样本
	CHECK(mx > 0.90f);   // 白侧样本
	CHECK(mx - mn > 0.80f);
	// 采样确定性：同输入再跑逐位同值。
	const auto again = buildEmissiveSamples(verts, ident, zero, factor, 16u, halfView);
	REQUIRE(again.size() == s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		CHECK(s[i].colorR == again[i].colorR);
		CHECK(s[i].posX == again[i].posX);
	}
	// clamp：UV 在 [1,2] 区间（超出右边界）被钳在右列白像素；repeat 会环绕到左黑，
	// 因此 clamp 全亮而 repeat 同时含暗——两种语义在数值上可区分。
	std::vector<ModelVertex> over = {puv(0, 0, 0, 1, 0), puv(2, 0, 0, 2, 0), puv(2, 1, 0, 2, 1),
		puv(0, 0, 0, 1, 0), puv(2, 1, 0, 2, 1), puv(0, 1, 0, 1, 1)};
	const RtgiEmissiveTextureView clampV{half.data(), 2u, 1u, true};
	const RtgiEmissiveTextureView repeatV{half.data(), 2u, 1u, false};
	const auto clamped = buildEmissiveSamples(over, ident, zero, factor, 16u, clampV);
	const auto repeated = buildEmissiveSamples(over, ident, zero, factor, 16u, repeatV);
	REQUIRE(clamped.size() == 16u);
	REQUIRE(repeated.size() == 16u);
	float repMin = 1e9f;
	for (const auto& e : clamped)
		CHECK(e.colorR > 0.9f);  // clamp 全取右列白
	for (const auto& e : repeated)
		repMin = std::min(repMin, e.colorR);
	CHECK(repMin < 0.5f);  // repeat 绕回左列黑（clamp 全白，两者可区分）
}

TEST_CASE("emissive fixture light：图元发光几何导出点光位置/通量/色度/半径（真实灯具，非手写灯位）") {
	const auto verts = rect2x1();
	const glm::dmat4 world = glm::translate(glm::dmat4(1.0), glm::dvec3{10.0, 20.0, 30.0});
	const glm::vec3 color{1.0f, 0.5f, 0.25f};
	const float lum = 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
	const auto fx = buildEmissiveFixtureLight(verts, world, color, 16u);
	REQUIRE(fx.has_value());
	// 2×1 矩形质心 (1, 0.5, 0) 经平移 → (11, 20.5, 30)；总发光亮度面积积分 = 2 × lum。
	// 离散面积采样估计（非解析质心）：落在 2×1 矩形质心附近 2% 内。
	CHECK(fx->position.x == doctest::Approx(11.0).epsilon(0.02));
	CHECK(fx->position.y == doctest::Approx(20.5).epsilon(0.02));
	CHECK(fx->position.z == doctest::Approx(30.0).epsilon(1e-4));
	CHECK(fx->flux == doctest::Approx(2.0f * lum));
	CHECK(fx->chroma.r == doctest::Approx(color.r / lum));
	CHECK(fx->chroma.g == doctest::Approx(color.g / lum));
	CHECK(fx->chroma.b == doctest::Approx(color.b / lum));
	CHECK(fx->chroma.r * 0.2126f + fx->chroma.g * 0.7152f + fx->chroma.b * 0.0722f
		== doctest::Approx(1.0f));
	CHECK(fx->radius > 0.3f);  // 2×1 面光源的亮度加权 RMS 散布
	// 确定性 + 零/空输入拒绝。
	const auto again = buildEmissiveFixtureLight(verts, world, color, 16u);
	REQUIRE(again.has_value());
	CHECK(again->position.x == fx->position.x);
	CHECK(again->flux == fx->flux);
	CHECK_FALSE(buildEmissiveFixtureLight(verts, world, glm::vec3{0.0f}, 16u).has_value());
	CHECK_FALSE(buildEmissiveFixtureLight({}, world, color, 16u).has_value());
	// 半黑半白自发光贴图：亮度面积通量取半，色度仍为白（由实际发光像素决定）。
	std::vector<uint8_t> half{0u, 0u, 0u, 255u, 255u, 255u, 255u, 255u};
	const RtgiEmissiveTextureView view{half.data(), 2u, 1u, true};
	const auto textured = buildEmissiveFixtureLight(rectUv(), glm::dmat4(1.0), glm::vec3{1.0f},
		64u, view);
	REQUIRE(textured.has_value());
	CHECK(textured->flux < 1.2f);
	CHECK(textured->flux > 0.8f);
}

TEST_CASE("自发光灯具 flux 按材质聚合：总 flux 降序、盏数/均值/占比闭式、空名占位与格式化") {
	// 手算闭式期望（独立于实现）：壁灯 3 盏 10/20/30 → 总 60、均值 20、占比 60%；
	// 吊灯 1 盏 40 → 总 40、均值 40、占比 40%；空名 2 盏 0/0 → 占比 0、均值 0。
	// 总通量 = 100。排序必须是 壁灯(60) > 吊灯(40) > <unnamed>(0)。
	const std::vector<RtgiFixtureFluxRecord> records{
		{"Chandelier", 40.0f}, {"WallSconce", 10.0f}, {"", 0.0f},
		{"WallSconce", 20.0f}, {"", 0.0f}, {"WallSconce", 30.0f},
	};
	const auto groups = aggregateFixtureFluxByMaterial(records);
	REQUIRE(groups.size() == 3u);
	CHECK(groups[0].material == "WallSconce");
	CHECK(groups[0].count == 3u);
	CHECK(groups[0].totalFlux == doctest::Approx(60.0));
	CHECK(groups[0].meanFlux == doctest::Approx(20.0));
	CHECK(groups[0].share == doctest::Approx(0.6));
	CHECK(groups[1].material == "Chandelier");
	CHECK(groups[1].count == 1u);
	CHECK(groups[1].totalFlux == doctest::Approx(40.0));
	CHECK(groups[1].meanFlux == doctest::Approx(40.0));
	CHECK(groups[1].share == doctest::Approx(0.4));
	CHECK(groups[2].material == "<unnamed>");
	CHECK(groups[2].count == 2u);
	CHECK(groups[2].totalFlux == doctest::Approx(0.0));
	CHECK(groups[2].meanFlux == doctest::Approx(0.0));
	CHECK(groups[2].share == doctest::Approx(0.0));
	double shareSum = 0.0;
	for (const auto& g : groups)
		shareSum += g.share;
	CHECK(shareSum == doctest::Approx(1.0));
	// 降序单调（非仅首尾两枚）
	for (size_t i = 1; i < groups.size(); ++i)
		CHECK(groups[i - 1].totalFlux >= groups[i].totalFlux);
	// 格式化行含名称、盏数与占比%（启动日志一眼可见倒挂）
	const std::string text = formatFixtureFluxByMaterial(groups);
	CHECK(text.find("WallSconce") != std::string::npos);
	CHECK(text.find("60.00%") != std::string::npos);
	CHECK(text.find("40.00%") != std::string::npos);
	CHECK(text.find("<unnamed>") != std::string::npos);
	CHECK(text.find("WallSconce") < text.find("Chandelier"));
}

TEST_CASE("自发光灯具 flux 按材质聚合：空输入 = 空表 + 空正文；全零通量不产 NaN 占比") {
	CHECK(aggregateFixtureFluxByMaterial({}).empty());
	CHECK(formatFixtureFluxByMaterial({}).empty());
	const std::vector<RtgiFixtureFluxRecord> zero{{"Dark", 0.0f}, {"Dark", 0.0f}, {"", 0.0f}};
	const auto groups = aggregateFixtureFluxByMaterial(zero);
	REQUIRE(groups.size() == 2u);
	for (const auto& g : groups) {
		CHECK(g.share == 0.0);
		CHECK(g.meanFlux == 0.0);
		CHECK(std::isfinite(g.share));
	}
	CHECK(groups[0].material == "<unnamed>");  // 同总 flux 平局按材质名字典序（'<' < 'D'）
	CHECK(groups[1].material == "Dark");
}

TEST_CASE("rtgi.emissive_bake：scene data reservedGi0.x = 消费门，默认 +0") {
	FrameDrawList off;
	RtgiGridTuning t{};
	fillRtgiParams(off, t, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(off.sceneData.reservedGi0 == glm::vec4{0.0f});
	CHECK_FALSE(std::signbit(off.sceneData.reservedGi0.x));
	FrameDrawList on;
	t.emissiveBakeConsume = true;
	fillRtgiParams(on, t, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(on.sceneData.reservedGi0 == glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
}

TEST_CASE("rtgi.emissive：纯烘焙模式（rtgi.realtime=false）不导出自发光灯具点光（判定口径真值表）") {
	// 纯函数真值表：唯一判据 = scene 档开 && realtime 开。纯烘焙模式自发光已并入体场 F_k，
	// 再导出点光会与体场 1..k 弹射双计主表面 0 弹射 ⟹ (true, false) 必须为 false。
	CHECK_FALSE(shouldExportEmissiveFixtureLights(true, false));
	CHECK(shouldExportEmissiveFixtureLights(true, true));
	CHECK_FALSE(shouldExportEmissiveFixtureLights(false, true));
	CHECK_FALSE(shouldExportEmissiveFixtureLights(false, false));
	// 反向锚点：只把 realtime 打开就改变结论（判据不是恒 false）。
	CHECK(shouldExportEmissiveFixtureLights(true, true) != shouldExportEmissiveFixtureLights(true, false));
}

TEST_CASE("rtgi.emissive：缓存命中独立自发光场重装判据（外景实时档才重装，室内/纯烘焙跳过）") {
	// 唯一判据 = cacheHit && realtime && !emissiveFixtureLights && bake门 && 有样本。
	// 外景实时档（realtime=true 且不导灯具点光）命中缓存必须重装 binding 64..72（冷热逐位一致）。
	CHECK(needStandaloneEmissiveOnCacheHit(true, true, false, true, true));
	// 逐项单翻转 → 全部 false（反向锚点：任一条件都不是冗余项，也不是恒 false）。
	CHECK_FALSE(needStandaloneEmissiveOnCacheHit(false, true, false, true, true));  // 冷烘
	CHECK_FALSE(needStandaloneEmissiveOnCacheHit(true, false, false, true, true));  // 纯烘焙
	CHECK_FALSE(needStandaloneEmissiveOnCacheHit(true, true, true, true, true));    // 室内（y=1）
	CHECK_FALSE(needStandaloneEmissiveOnCacheHit(true, true, false, false, true));  // 烘焙门关
	CHECK_FALSE(needStandaloneEmissiveOnCacheHit(true, true, false, true, false));  // 无样本
	// 全假也不得为真
	CHECK_FALSE(needStandaloneEmissiveOnCacheHit(false, false, true, false, false));
	// 反向锚点：只把"缓存命中"从 false 翻回 true 就改变结论（判据不是恒 false）。
	CHECK(needStandaloneEmissiveOnCacheHit(true, true, false, true, true)
		!= needStandaloneEmissiveOnCacheHit(false, true, false, true, true));
}

TEST_CASE("rtgi.emissive：reservedGi0.y = 主表面抑制位（仅当烘焙可消费且灯具点光导出）") {
	// 烘焙门关（x=0）⟹ 即使场景开 emissive_fixture_lights，y 也必须为 0（主表面门本来就关）。
	FrameDrawList bakeOff;
	RtgiGridTuning bakeOffT{};
	bakeOffT.emissiveFixtureLights = true;
	fillRtgiParams(bakeOff, bakeOffT, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(bakeOff.sceneData.reservedGi0 == glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	// 灯具点光门关（emissive_fixture_lights=false）⟹ 无真实点光可双计，y=0（旧行为逐位不变）。
	FrameDrawList fixtureOff;
	RtgiGridTuning fixtureOffT{};
	fixtureOffT.emissiveBakeConsume = true;
	fillRtgiParams(fixtureOff, fixtureOffT, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(fixtureOff.sceneData.reservedGi0 == glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
	// 两者同时为真 ⟹ 主表面抑制位亮起（x=1 仍保留给次级 GI 弹射的自发光场消费门）。
	FrameDrawList both;
	RtgiGridTuning bothT{};
	bothT.emissiveBakeConsume = true;
	bothT.emissiveFixtureLights = true;
	fillRtgiParams(both, bothT, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(both.sceneData.reservedGi0 == glm::vec4{1.0f, 1.0f, 0.0f, 0.0f});
	CHECK_FALSE(std::signbit(both.sceneData.reservedGi0.y));
}

TEST_CASE("rtgi.emissive：reservedGi0.w = 自发光场已并入主体体场位（默认 0）") {
	FrameDrawList off;
	RtgiGridTuning t{};
	t.emissiveBakeConsume = true;
	fillRtgiParams(off, t, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(off.sceneData.reservedGi0 == glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
	FrameDrawList on;
	t.volumeIncludesEmissive = true;
	fillRtgiParams(on, t, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(on.sceneData.reservedGi0 == glm::vec4{1.0f, 0.0f, 0.0f, 1.0f});
	CHECK_FALSE(std::signbit(on.sceneData.reservedGi0.w));
}

TEST_CASE("rtgi：reservedGi0.z = 命中面对接灯数组无有效非灯具灯（默认 0）") {
	FrameDrawList off;
	RtgiGridTuning t{};
	fillRtgiParams(off, t, glm::dvec3(0.0), glm::dvec3(0.0), false);
	CHECK(off.sceneData.reservedGi0 == glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	FrameDrawList on;
	fillRtgiParams(on, t, glm::dvec3(0.0), glm::dvec3(0.0), false, /*hitDirectLightsEmpty=*/true);
	CHECK(on.sceneData.reservedGi0 == glm::vec4{0.0f, 0.0f, 1.0f, 0.0f});
	CHECK_FALSE(std::signbit(on.sceneData.reservedGi0.z));
}
