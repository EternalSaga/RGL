module;
/**
 * test_di_contact_shadow —— 《光栅直接光计划》阶段 3 批 3B（`di.raster` 不透明专用 Top-2
 * 点光 Hi-Z 屏幕空间近场接触阴影）的纯 CPU 判据。
 *
 * ## 钉什么
 *   (a) `diPointContactRange`：`min(lightDist*0.5, clamp(sceneRadius*0.004, 0.08, 0.35))`
 *       的闭式值、两端 clamp、lightDist 半距上限、场景半径/灯距尺度单调性、零值保护
 *       （`sceneRadius <= 0` 或 `lightDist <= 0` → 0，失效方向 = 不压暗）；
 *   (b) `diPointContactThickness`：`clamp(sceneRadius*0.0015, 0.03, 0.25)` 的闭式/两端/单调/零值保护；
 *   (c) `diSelectTop2ContactLights`：空列表、全非正分、单灯、多灯、同分按小下标确定性
 *       （两种遍历序结果相同）、忽略 `<= 0` 分数；
 *   (d) 源树接线（D7/D8 + binding 85）：`light.frag.slang` 声明 binding 85 `hiZTex`、
 *       `computeTop2PointContactShadows` 首行 `!diTileListActive()` 早退空槽、
 *       `transparent.frag.slang` 两处 `shadeLights` 均传 `noPointContactShadow()` 且不声明
 *       `hiZTex`（零屏幕空间自遮挡）；`shader_registry_impl.cppm` 存在 binding 85 映射。
 *
 * ## 期望值出处（不抄被测码）
 *   - 闭式公式 = `kdx/base/di_contact_shadow_math.cppm` 文件头 / `light.frag.slang`
 *     `tracePointContactShadowHiZ`（手算：R=10 → 0.04 被夹到 0.08；R=50 → 0.2；R=100 → 0.4 被夹到 0.35；
 *     thickness：R=10 → 0.015 夹到 0.03、R=100 → 0.15、R=1000 → 1.5 夹到 0.25）；
 *   - Top-2 同分规则 = 文档契约「得分相等时取 lightIndex 较小者」。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   M1 `diPointContactRange` 删 sceneRadius/lightDist <= 0 守卫、或 clamp 上下界写反、
 *      或漏 `lightDist*0.5` 上限 → 零值/两端/半距用例红；
 *   M2 `diPointContactThickness` 删零值守卫或换错常量 → 零值/闭式/夹取用例红；
 *   M3 `diSelectTop2ContactLights` 漏 score > 0 过滤、或同分改取大下标（`<` 改 `<=`/`>`）
 *      → 非正分过滤与同分两种遍历序断言红；
 *   M4 Top-2 插入时漏把旧 idx0 降到 idx1（直接覆盖）→ 多灯次高下标断言红；
 *   M5 `light.frag` 删 `!diTileListActive()` 早退或改读裸 `ndc*0.5+0.5` →
 *      (d) 源树断言红（前者）；后者由 `uvFromClip` 源树断言红；
 *   M6 `transparent.frag` 漏传 `noPointContactShadow()` 或声明 `hiZTex` → (d) D8 断言红。
 */
#include <doctest/doctest.h>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

export module test_di_contact_shadow;

import kdxstd;
import di_contact_shadow_math;

namespace Knodax {
namespace {

std::string readText(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in.good())
		return {};
	const auto size = static_cast<size_t>(in.tellg());
	in.seekg(0, std::ios::beg);
	std::string out(size, '\0');
	in.read(out.data(), static_cast<std::streamsize>(size));
	return out;
}

constexpr char kShaderDir[] = KDX_SHADER_SRC_DIR;
constexpr char kModuleDir[] = KDX_MODULE_SRC_DIR;

}  // namespace

TEST_CASE("di_contact_shadow: diPointContactRange 闭式/夹取/单调/零值保护") {
	CHECK(kDiPointContactMaxLights == 2u);
	CHECK(kDiPointContactSteps == 8u);
	CHECK(kDiPointContactInvalidLight == 0xFFFFFFFFu);

	// 零值保护：灯距 <= 0 或场景半径 <= 0 返回 0（空场景不外推）。
	CHECK(diPointContactRange(0.0f, 1.0f) == 0.0f);
	CHECK(diPointContactRange(-5.0f, 1.0f) == 0.0f);
	CHECK(diPointContactRange(10.0f, 0.0f) == 0.0f);
	CHECK(diPointContactRange(10.0f, -1.0f) == 0.0f);
	CHECK(diPointContactRange(0.0f, 0.0f) == 0.0f);

	// 下界夹取：R=10 → 0.04 夹到 0.08；lightDist=1 → min(0.5, 0.08) = 0.08。
	CHECK(diPointContactRange(10.0f, 1.0f) == doctest::Approx(0.08f));
	// 半距上限：lightDist=0.1 → min(0.05, 0.08) = 0.05（灯很近时按一半距离收）。
	CHECK(diPointContactRange(10.0f, 0.1f) == doctest::Approx(0.05f));
	// 中段线性：R=50 → 0.2。
	CHECK(diPointContactRange(50.0f, 10.0f) == doctest::Approx(0.2f));
	// 上界夹取：R=100 → 0.4 夹到 0.35。
	CHECK(diPointContactRange(100.0f, 100.0f) == doctest::Approx(0.35f));
	// 场景半径单调（非减）：夹取前 20→30 严格递增。
	CHECK(diPointContactRange(30.0f, 100.0f) > diPointContactRange(20.0f, 100.0f));
	// 灯距单调（非减）：半距上限段递增，夹取段持平。
	CHECK(diPointContactRange(50.0f, 0.4f) > diPointContactRange(50.0f, 0.2f));
	CHECK(diPointContactRange(50.0f, 1.0f) == diPointContactRange(50.0f, 0.4f));
}

TEST_CASE("di_contact_shadow: diPointContactThickness 闭式/夹取/单调/零值保护") {
	CHECK(diPointContactThickness(0.0f) == 0.0f);
	CHECK(diPointContactThickness(-10.0f) == 0.0f);
	// 下界夹取：R=10 → 0.015 夹到 0.03。
	CHECK(diPointContactThickness(10.0f) == doctest::Approx(0.03f));
	// 中段线性：R=100 → 0.15。
	CHECK(diPointContactThickness(100.0f) == doctest::Approx(0.15f));
	// 上界夹取：R=1000 → 1.5 夹到 0.25。
	CHECK(diPointContactThickness(1000.0f) == doctest::Approx(0.25f));
	// 单调（非减）。
	CHECK(diPointContactThickness(50.0f) > diPointContactThickness(20.0f));
	CHECK(diPointContactThickness(200.0f) > diPointContactThickness(50.0f));
	CHECK(diPointContactThickness(500.0f) == diPointContactThickness(1000.0f));
}

TEST_CASE("di_contact_shadow: diSelectTop2ContactLights 空/单/多/同分/非正分") {
	const auto select = [](std::initializer_list<std::pair<uint32_t, float>> list) {
		const std::vector<std::pair<uint32_t, float>> v(list);
		return diSelectTop2ContactLights(v);
	};
	// 空列表。
	{
		const auto top = select({});
		CHECK(top.idx0 == kDiPointContactInvalidLight);
		CHECK(top.idx1 == kDiPointContactInvalidLight);
	}
	// 全非正分（0 与负值都被过滤）。
	{
		const auto top = select({{1u, 0.0f}, {2u, -0.5f}, {3u, 0.0f}});
		CHECK(top.idx0 == kDiPointContactInvalidLight);
		CHECK(top.idx1 == kDiPointContactInvalidLight);
	}
	// 单灯。
	{
		const auto top = select({{7u, 0.4f}, {8u, 0.0f}, {9u, -1.0f}});
		CHECK(top.idx0 == 7u);
		CHECK(top.idx1 == kDiPointContactInvalidLight);
	}
	// 多灯：最高 2 盏按分数降序（第 4 盏被忽略；非正分灯不占槽）。
	{
		const auto top = select({{1u, 0.5f}, {2u, 0.9f}, {3u, 0.7f}, {4u, 0.1f}, {5u, 0.0f}});
		CHECK(top.idx0 == 2u);
		CHECK(top.idx1 == 3u);
	}
	// 同分按小下标确定性：三种遍历序结果一致（idx0=2, idx1=5）。
	{
		const auto a = select({{5u, 0.8f}, {2u, 0.8f}, {9u, 0.8f}});
		const auto b = select({{9u, 0.8f}, {5u, 0.8f}, {2u, 0.8f}});
		const auto c = select({{2u, 0.8f}, {9u, 0.8f}, {5u, 0.8f}});
		for (const auto* top : {&a, &b, &c}) {
			CHECK(top->idx0 == 2u);
			CHECK(top->idx1 == 5u);
		}
	}
	// 最高分同分 + 次高分同分：两个槽都按小下标。
	{
		const auto top = select({{10u, 0.5f}, {4u, 0.5f}, {8u, 0.5f}, {1u, 0.2f}});
		CHECK(top.idx0 == 4u);
		CHECK(top.idx1 == 8u);
	}
}

TEST_CASE("di_contact_shadow: 源树接线（binding 85 / diTileListActive 早退 / D8 透明不消费）") {
	const std::string light = readText(std::filesystem::path{kShaderDir} / "light.frag.slang");
	const std::string transparent
		= readText(std::filesystem::path{kShaderDir} / "transparent.frag.slang");
	const std::string pbr = readText(std::filesystem::path{kShaderDir} / "pbr.slang");
	const std::string impl = readText(std::filesystem::path{kModuleDir} / "frame/shader_registry_impl.cppm");
	REQUIRE_MESSAGE(!light.empty(), "读不到 light.frag.slang");
	REQUIRE_MESSAGE(!transparent.empty(), "读不到 transparent.frag.slang");
	REQUIRE_MESSAGE(!pbr.empty(), "读不到 pbr.slang");
	REQUIRE_MESSAGE(!impl.empty(), "读不到 shader_registry_impl.cppm");

	// binding 85 hiZTex 声明在 light.frag，且 trace 用共享 hi_z （Load mip0 .x = 深度）。
	CHECK(light.find("[[vk::binding(85, 0)]] Texture2D<float2> hiZTex;") != std::string::npos);
	CHECK(light.find("hiZTex.Load(int3(px, 0)).x") != std::string::npos);
	CHECK(light.find("uvFromClip(clip)") != std::string::npos);
	// D7/旁路：!diTileListActive() 首行早退 noPointContactShadow()。
	const auto topAt = light.find("PointContactShadowSlot computeTop2PointContactShadows(");
	REQUIRE(topAt != std::string::npos);
	const auto earlyAt = light.find("if (!diTileListActive())", topAt);
	REQUIRE(earlyAt != std::string::npos);
	CHECK(light.find("return noPointContactShadow();", earlyAt) != std::string::npos);

	// pbr：点光分支乘 contactSlot 两槽（同分/双槽）。
	CHECK(pbr.find("if (i == contactSlot.lightIdx0)") != std::string::npos);
	CHECK(pbr.find("else if (i == contactSlot.lightIdx1)") != std::string::npos);
	CHECK(pbr.find("lightShadow *= contactSlot.vis0;") != std::string::npos);
	CHECK(pbr.find("lightShadow *= contactSlot.vis1;") != std::string::npos);

	// D8：透明段两处 shadeLights 都传 noPointContactShadow()，且不声明 hiZTex。
	CHECK(transparent.find("hiZTex") == std::string::npos);
	{
		size_t calls = 0;
		for (auto at = transparent.find("shadeLights("); at != std::string::npos;
			at = transparent.find("shadeLights(", at + 1)) {
			// shadeLights 调用后至分号前必须出现 noPointContactShadow()。
			const auto semi = transparent.find(';', at);
			REQUIRE(semi != std::string::npos);
			CHECK(transparent.substr(at, semi - at).find("noPointContactShadow()")
				!= std::string::npos);
			++calls;
		}
		CHECK(calls == 2u);
	}

	// 装配：binding 85 进 light 条目映射。
	CHECK(impl.find(".binding = 85") != std::string::npos);
}

}  // namespace Knodax
