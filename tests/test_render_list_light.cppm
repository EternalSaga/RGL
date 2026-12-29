module;
/**
 * test_render_list_light —— fillLightData 落槽契约（P2-I I1：运行期数量，无固定槽上限）
 *
 * 为什么值得测：灯数组落槽是 CPU(ECS) → 灯 staging → GPU storage buffer 的交接点。
 * 契约核心 = **按 Light.index 落槽，不依赖 view 迭代序**（entt 迭代序无保证；一旦被
 * 改回"迭代序落槽"，前向头单灯与延迟灯数组会随 entity 增删悄悄换序——无报错、只画面错）。
 * P2-I I1 起前向/DI 数组是 std::vector，槽数 = max(实体数, 最大下标+1)：
 *   · 不再有 kMaxLights / kDiLightMaxLights 截断（8/12/16/32 盏都完整保留）；
 *   · 空出的槽回落**零辐亮度**的换算值（不是默认 Light{} 的 3×白）；
 *   · 1..N 顺序 index 下 lightCount = N，lightArray.size() = N。
 */
#include <doctest/doctest.h>
#include <initializer_list>
#include <cmath>
#include <vector>

export module test_render_list_light;
import kdxentt;
import kdxglm;

import kdxstd;
import test_support;
import render_list;            // fillLightData
import frame_draw_list;        // FrameDrawList / SceneFrameData
import scene_context;          // Light
import lights_types_generated; // GpuLight / kGpuLightStride

namespace Knodax {
namespace {

using testing::expectNear;

constexpr glm::vec3 kEye{7.5f, -2.25f, 11.0f};
constexpr glm::dvec3 kZeroOrigin{0.0, 0.0, 0.0};

Light makeLight(uint32_t i) {
	Light L;
	L.index = i;
	L.direction = glm::vec3(0.5f + 0.2f * i, -1.0f, 0.1f * i);
	L.color = glm::vec3(0.2f + 0.1f * i, 0.5f, 0.9f - 0.05f * i);
	L.intensity = 2.0f + 0.5f * i;
	L.ambient = glm::vec3(0.01f * i, 0.02f, 0.03f);
	L.position = glm::vec3(1.0f * i, 2.0f * i + 1.0f, 3.0f * i);
	L.range = 5.0f + i;
	L.radius = 0.25f * i;
	L.type = i % 2u;
	return L;
}

GpuLight expectSlot(const Light& L) {
	GpuLight G;
	G.direction = glm::vec4(glm::normalize(L.direction), 0.0f);
	G.position = glm::vec4(glm::vec3(L.position), 0.0f);
	G.color = glm::vec4(L.color * L.intensity, 0.0f);
	G.params = glm::vec4(L.range, static_cast<float>(L.type), L.radius, 0.0f);
	return G;
}

void checkSlot(const GpuLight& got, const GpuLight& want, const char* what) {
	INFO(what);
	for (int k = 0; k < 4; ++k) {
		expectNear(got.direction[k], want.direction[k]);
		expectNear(got.position[k], want.position[k]);
		expectNear(got.color[k], want.color[k]);
		expectNear(got.params[k], want.params[k]);
	}
}

/** 零辐亮度占位灯的换算值（direction=(0,-1,0)、position=0、color=0、params=0）。 */
GpuLight zeroSlot() {
	GpuLight G;
	G.direction = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
	G.position = glm::vec4(0.0f);
	G.color = glm::vec4(0.0f);
	G.params = glm::vec4(0.0f);
	return G;
}

}  // namespace

TEST_CASE("fillLightData：乱序创建（2,0,1）仍按 Light.index 落槽，primary = index 0") {
	entt::registry rg;
	std::vector<Light> expect(3);
	for (const uint32_t idx : {2u, 0u, 1u}) {
		expect[idx] = makeLight(idx);
		rg.emplace<Light>(rg.create(), expect[idx]);
	}
	FrameDrawList list;
	const Light primary = fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
	CHECK(list.sceneData.lightCount == 3);
	REQUIRE(list.sceneData.lightArray.size() == 3);
	CHECK(primary.index == 0);
	CHECK(primary.direction == expect[0].direction);
	CHECK(primary.color == expect[0].color);
	CHECK(primary.intensity == expect[0].intensity);
	for (int k = 0; k < 3; ++k) {
		expectNear(list.sceneData.light.color[k], expect[0].color[k] * expect[0].intensity);
		expectNear(list.sceneData.light.direction[k], glm::normalize(expect[0].direction)[k]);
	}
	CHECK(list.sceneData.light.eyePos == kEye);
	CHECK(list.sceneData.light.ambient == expect[0].ambient);
	expectNear(glm::length(glm::vec3(list.sceneData.light.direction)), 1.0);
	for (uint32_t i = 0; i < 3; ++i)
		checkSlot(list.sceneData.lightArray[i], expectSlot(expect[i]),
			("lightArray[" + std::to_string(i) + "]").c_str());
}

TEST_CASE("fillLightData：无灯 entity → lightCount=0、两数组为空、头单灯 = 默认 Light{} 换算") {
	entt::registry rg;
	FrameDrawList list;
	const Light primary = fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
	const Light def{};
	CHECK(list.sceneData.lightCount == 0);
	CHECK(list.sceneData.lightArray.empty());
	CHECK(list.sceneData.diLightCount == 0);
	CHECK(list.sceneData.diLightArray.empty());
	CHECK(primary.direction == def.direction);
	CHECK(primary.color == def.color);
	CHECK(primary.intensity == def.intensity);
	CHECK(primary.ambient == def.ambient);
	for (int k = 0; k < 3; ++k) {
		expectNear(list.sceneData.light.direction[k], glm::normalize(def.direction)[k]);
		expectNear(list.sceneData.light.color[k], def.color[k] * def.intensity);
	}
	CHECK(list.sceneData.light.eyePos == kEye);
}

TEST_CASE("fillLightData：index 超过旧上限（12）不截断/不丢灯，空槽零辐亮度") {
	entt::registry rg;
	auto L = makeLight(12u);
	rg.emplace<Light>(rg.create(), L);
	FrameDrawList list;
	fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
	CHECK(list.sceneData.lightCount == 13u);
	REQUIRE(list.sceneData.lightArray.size() == 13u);
	REQUIRE(list.sceneData.diLightArray.size() == 13u);
	CHECK(list.sceneData.diLightCount == 13u);
	for (uint32_t i = 0; i < 12u; ++i)
		checkSlot(list.sceneData.lightArray[i], zeroSlot(),
			("hole lightArray[" + std::to_string(i) + "]").c_str());
	checkSlot(list.sceneData.lightArray[12], expectSlot(L), "lightArray[12]");
	checkSlot(list.sceneData.diLightArray[12], expectSlot(L), "diLightArray[12]");
}

TEST_CASE("fillLightData：8/16/32 盏点光全量保留（前向与 DI 均无固定槽截断）") {
	for (const uint32_t count : {8u, 16u, 32u}) {
		entt::registry rg;
		std::vector<Light> expect(count);
		for (uint32_t i = 0; i < count; ++i) {
			expect[i] = makeLight(i);
			rg.emplace<Light>(rg.create(), expect[i]);
		}
		FrameDrawList list;
		fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
		INFO("count=" << count);
		CHECK(list.sceneData.lightCount == count);
		CHECK(list.sceneData.diLightCount == count);
		REQUIRE(list.sceneData.lightArray.size() == count);
		REQUIRE(list.sceneData.diLightArray.size() == count);
		for (uint32_t i = 0; i < count; ++i) {
			checkSlot(list.sceneData.lightArray[i], expectSlot(expect[i]), "lightArray[i]");
			checkSlot(list.sceneData.diLightArray[i], expectSlot(expect[i]), "diLightArray[i]");
		}
	}
}

TEST_CASE("fillLightData：index 重复 → 后写覆盖先写（view 迭代序内），空槽回落零辐亮度") {
	entt::registry rg;
	Light v1 = makeLight(1u);
	v1.index = 0;
	Light v2 = makeLight(2u);
	v2.index = 0;
	Light last = makeLight(3u);
	last.index = 0;
	rg.emplace<Light>(rg.create(), v1);
	rg.emplace<Light>(rg.create(), v2);
	rg.emplace<Light>(rg.create(), last);
	Light expectLast{};
	rg.view<Light>().each([&](const Light& L) { expectLast = L; });
	CHECK(expectLast.index == 0);
	FrameDrawList list;
	const Light primary = fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
	CHECK(list.sceneData.lightCount == 3u);
	REQUIRE(list.sceneData.lightArray.size() == 3u);
	CHECK(primary.range == expectLast.range);
	CHECK(primary.direction == expectLast.direction);
	checkSlot(list.sceneData.lightArray[0], expectSlot(expectLast), "duplicate index slot 0");
	for (uint32_t i = 1u; i < 3u; ++i) {
		const GpuLight& g = list.sceneData.lightArray[i];
		CHECK(g.color == glm::vec4(0.0f));
		CHECK(g.params == glm::vec4(0.0f));
	}
	CHECK(v1.range != v2.range);
	CHECK(v2.range != last.range);
}

TEST_CASE("fillLightData：GpuLight.params = (range, type, radius, 0)（含点光 type=1）") {
	entt::registry rg;
	rg.emplace<Light>(rg.create(), makeLight(0u));
	rg.emplace<Light>(rg.create(), makeLight(1u));
	FrameDrawList list;
	fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
	REQUIRE(list.sceneData.lightArray.size() == 2u);
	CHECK(list.sceneData.lightArray[0].params == glm::vec4(5.0f, 0.0f, 0.0f, 0.0f));
	CHECK(list.sceneData.lightArray[1].params == glm::vec4(6.0f, 1.0f, 0.25f, 0.0f));
}

TEST_CASE("fillLightData：复用 FrameDrawList 32 → 3 收缩后无上帧残值（vector 尺寸与 count 同步）") {
	entt::registry rg32;
	for (uint32_t i = 0; i < 32u; ++i)
		rg32.emplace<Light>(rg32.create(), makeLight(i));
	FrameDrawList reused;
	fillLightData(rg32, glm::dvec3{kEye}, kZeroOrigin, reused);
	REQUIRE(reused.sceneData.lightCount == 32u);
	REQUIRE(reused.sceneData.diLightCount == 32u);
	CHECK(reused.sceneData.diLightArray[31].params.x != 0.0f);

	entt::registry rg3;
	for (uint32_t i = 0; i < 3u; ++i)
		rg3.emplace<Light>(rg3.create(), makeLight(i));
	fillLightData(rg3, glm::dvec3{kEye}, kZeroOrigin, reused);
	CHECK(reused.sceneData.lightCount == 3u);
	CHECK(reused.sceneData.diLightCount == 3u);
	REQUIRE(reused.sceneData.lightArray.size() == 3u);
	REQUIRE(reused.sceneData.diLightArray.size() == 3u);
	for (uint32_t i = 0; i < 3u; ++i) {
		checkSlot(reused.sceneData.lightArray[i], expectSlot(makeLight(i)), "reused lightArray");
		checkSlot(reused.sceneData.diLightArray[i], expectSlot(makeLight(i)), "reused diLightArray");
	}
}

TEST_CASE("fillLightData：pointLightsViaDi=true 前向数组保留全部灯，DI 数组只留点光（定向槽零辐亮度）") {
	entt::registry rg;
	Light sun = makeLight(0);
	sun.type = 0u;
	sun.intensity = 0.0f;
	Light p1 = makeLight(1);
	p1.type = 1u;
	p1.intensity = 2.0f;
	p1.range = 25.0f;
	Light p2 = makeLight(2);
	p2.type = 1u;
	p2.intensity = 3.0f;
	p2.range = 30.0f;
	for (const Light& L : {sun, p1, p2})
		rg.emplace<Light>(rg.create(), L);
	FrameDrawList list;
	fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list, /*pointLightsViaDi=*/true);
	CHECK(list.sceneData.lightCount == 3u);
	REQUIRE(list.sceneData.lightArray.size() == 3u);
	// 前向数组永远保留全部灯（定向 + 点光）：di.restir 由 shader 的 skipPointLights 门控点光。
	checkSlot(list.sceneData.lightArray[0], expectSlot(sun), "lightArray[0] (dir)");
	checkSlot(list.sceneData.lightArray[1], expectSlot(p1), "lightArray[1] (point)");
	checkSlot(list.sceneData.lightArray[2], expectSlot(p2), "lightArray[2] (point)");
	CHECK(list.sceneData.diLightCount == 3u);
	REQUIRE(list.sceneData.diLightArray.size() == 3u);
	// DI 数组只留点光：定向光槽必须零辐亮度（不与 CSM 定向光双计）。
	checkSlot(list.sceneData.diLightArray[0], zeroSlot(), "DI hole");
	checkSlot(list.sceneData.diLightArray[1], expectSlot(p1), "diLightArray[1] (point)");
	checkSlot(list.sceneData.diLightArray[2], expectSlot(p2), "diLightArray[2] (point)");
	// VFX 闪光灯在 pointLightsViaDi=true 下两份数组都追加（前向 = 全量灯，DI = 点光）。
	VfxFlashLights flashes;
	VfxFlashLight flash;
	flash.position = {1.0, 2.0, 3.0};
	flash.color = {1.0f, 0.5f, 0.25f};
	flash.intensity = 4.0f;
	flash.range = 6.0f;
	flash.duration = 0.2f;
	flash.remaining = 0.2f;
	flashes.lights.push_back(flash);
	rg.ctx().emplace<VfxFlashLights>(flashes);
	FrameDrawList flashList;
	fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, flashList, /*pointLightsViaDi=*/true);
	CHECK(flashList.sceneData.lightCount == 4u);
	CHECK(flashList.sceneData.diLightCount == 4u);
	REQUIRE(flashList.sceneData.lightArray.size() == 4u);
	REQUIRE(flashList.sceneData.diLightArray.size() == 4u);
	checkSlot(flashList.sceneData.lightArray[3], flashList.sceneData.diLightArray[3],
		"VFX flash 同槽前后向/DI 逐位同");
	CHECK(flashList.sceneData.lightArray[3].color.x == doctest::Approx(4.0f));
	CHECK(flashList.sceneData.lightArray[3].params.y == doctest::Approx(1.0f));
}

TEST_CASE("fillLightData：自发光灯具 ownerSlot 写进 GpuLight.params.w（点光阴影跳过自身实例）") {
	entt::registry rg;
	Light L = makeLight(0);
	L.type = 1u;
	L.ownerSlot = 123;
	rg.emplace<Light>(rg.create(), L);
	FrameDrawList list;
	fillLightData(rg, glm::dvec3{kEye}, kZeroOrigin, list);
	REQUIRE(list.sceneData.lightArray.size() == 1u);
	CHECK(list.sceneData.lightArray[0].params.w == doctest::Approx(124.0f));
	Light plain = makeLight(0);
	plain.type = 1u;  // ownerSlot 默认 -1 → params.w = 0
	entt::registry rg2;
	rg2.emplace<Light>(rg2.create(), plain);
	FrameDrawList list2;
	fillLightData(rg2, glm::dvec3{kEye}, kZeroOrigin, list2);
	REQUIRE(list2.sceneData.lightArray.size() == 1u);
	CHECK(list2.sceneData.lightArray[0].params.w == 0.0f);
}

TEST_CASE("fillLightData：hitDirectLightsEmpty = restir_init 消费灯数组无有效非灯具灯") {
	// 无灯 = 空数组 ⟹ 不算「空」（lightCount == 0 时不置位）。
	entt::registry none;
	FrameDrawList emptyList;
	fillLightData(none, glm::dvec3{kEye}, kZeroOrigin, emptyList);
	CHECK_FALSE(emptyList.hitDirectLightsEmpty);
	// 全部槽都是灯具点光（params.w > 0.5）⟹ 有效非灯具灯不存在 ⟹ true。
	entt::registry fixturesOnly;
	for (uint32_t i = 0; i < 2u; ++i) {
		Light L = makeLight(i);
		L.type = 1u;
		L.ownerSlot = static_cast<int32_t>(i);
		fixturesOnly.emplace<Light>(fixturesOnly.create(), L);
	}
	FrameDrawList fixtureList;
	fillLightData(fixturesOnly, glm::dvec3{kEye}, kZeroOrigin, fixtureList);
	CHECK(fixtureList.hitDirectLightsEmpty);
	// 零辐亮度非灯具灯（太阳 intensity=0 → color = 0）+ 灯具点光 ⟹ 仍无有效非灯具灯 ⟹ true。
	entt::registry dimSun;
	Light sun = makeLight(0);
	sun.type = 0u;
	sun.intensity = 0.0f;
	dimSun.emplace<Light>(dimSun.create(), sun);
	Light fixture = makeLight(1);
	fixture.type = 1u;
	fixture.ownerSlot = 0;
	dimSun.emplace<Light>(dimSun.create(), fixture);
	FrameDrawList dimList;
	fillLightData(dimSun, glm::dvec3{kEye}, kZeroOrigin, dimList);
	CHECK(dimList.hitDirectLightsEmpty);
	// 任一有效非灯具灯（普通点光或亮定向光）⟹ false。
	entt::registry plain;
	Light plainPoint = makeLight(1);
	plainPoint.type = 1u;
	plainPoint.ownerSlot = -1;
	plainPoint.intensity = 2.0f;
	plain.emplace<Light>(plain.create(), plainPoint);
	FrameDrawList plainList;
	fillLightData(plain, glm::dvec3{kEye}, kZeroOrigin, plainList);
	CHECK_FALSE(plainList.hitDirectLightsEmpty);
	entt::registry sunLit;
	Light litSun = makeLight(0);
	litSun.type = 0u;
	litSun.intensity = 1.0f;
	sunLit.emplace<Light>(sunLit.create(), litSun);
	FrameDrawList litList;
	fillLightData(sunLit, glm::dvec3{kEye}, kZeroOrigin, litList);
	CHECK_FALSE(litList.hitDirectLightsEmpty);
	// pointLightsViaDi=true：判据跟着**前向全量灯数组**走（与 restir_init 绑定的那份一致）。
	// 只有亮定向光时 DI 数组是全零洞（会被判空）但前向数组有太阳 ⟹ false。
	FrameDrawList diLitSun;
	fillLightData(sunLit, glm::dvec3{kEye}, kZeroOrigin, diLitSun, /*pointLightsViaDi=*/true);
	CHECK_FALSE(diLitSun.hitDirectLightsEmpty);
	// 灯具点光与亮定向光并存：前向数组有太阳 ⟹ false（只判 DI 数组的话只有灯具点光会错判 true）。
	entt::registry sunAndFixture;
	sunAndFixture.emplace<Light>(sunAndFixture.create(), litSun);
	Light diFixture = makeLight(1);
	diFixture.type = 1u;
	diFixture.ownerSlot = 0;
	sunAndFixture.emplace<Light>(sunAndFixture.create(), diFixture);
	FrameDrawList sunFixtureList;
	fillLightData(sunAndFixture, glm::dvec3{kEye}, kZeroOrigin, sunFixtureList,
		/*pointLightsViaDi=*/true);
	CHECK_FALSE(sunFixtureList.hitDirectLightsEmpty);
	// 反向用例：只有灯具点光时前向数组仍是灯具点光（无有效非灯具灯）⟹ true。
	FrameDrawList diFixturesOnly;
	fillLightData(fixturesOnly, glm::dvec3{kEye}, kZeroOrigin, diFixturesOnly,
		/*pointLightsViaDi=*/true);
	CHECK(diFixturesOnly.hitDirectLightsEmpty);
}

TEST_CASE("灯元素契约常量：GpuLight stride 64 与 kGpuLightStride 同值") {
	CHECK(kGpuLightStride == 64u);
	CHECK(sizeof(GpuLight) == 64u);
	CHECK(sizeof(GpuLight) == kGpuLightStride);
}

TEST_CASE("vfx 闪光灯数据面：容量上限 / 线性衰减 / 到期移除 / 暂停冻结 / 超限记账") {
	VfxFlashLight base;
	base.position = {1.0, 2.0, 3.0};
	base.color = {0.5f, 0.25f, 0.1f};
	base.intensity = 8.0f;
	base.range = 6.0f;
	base.duration = 0.2f;
	base.remaining = 0.2f;
	CHECK(vfxFlashLightIntensity(base) == doctest::Approx(8.0f));
	base.remaining = 0.1f;
	CHECK(vfxFlashLightIntensity(base) == doctest::Approx(4.0f));
	base.remaining = 0.0f;
	CHECK(vfxFlashLightIntensity(base) == doctest::Approx(0.0f));

	VfxFlashLights lights;
	VfxFlashLight a = base;
	a.remaining = 0.2f;
	VfxFlashLight b = base;
	b.remaining = 0.05f;
	REQUIRE(addVfxFlashLight(lights, a));
	REQUIRE(addVfxFlashLight(lights, b));
	CHECK(lights.lights.size() == 2u);
	CHECK(lights.dropped == 0u);
	// dt = 0（暂停）不衰减。
	advanceVfxFlashLights(lights, 0.0);
	CHECK(lights.lights.size() == 2u);
	CHECK(lights.lights[0].remaining == doctest::Approx(0.2f));
	CHECK(lights.lights[1].remaining == doctest::Approx(0.05f));
	// 推进 0.05：b 到期移除，a 剩 0.15，顺序保留。
	advanceVfxFlashLights(lights, 0.05);
	REQUIRE(lights.lights.size() == 1u);
	CHECK(lights.lights[0].remaining == doctest::Approx(0.15f));
	CHECK(vfxFlashLightIntensity(lights.lights[0]) == doctest::Approx(6.0f));
	// 到期后清空。
	advanceVfxFlashLights(lights, 1.0);
	CHECK(lights.lights.empty());

	// 超容量：不越界、返回 false、记账 +1。
	VfxFlashLights full;
	for (uint32_t i = 0; i < kVfxMaxFlashLights; ++i)
		REQUIRE(addVfxFlashLight(full, base));
	CHECK(full.lights.size() == kVfxMaxFlashLights);
	CHECK_FALSE(addVfxFlashLight(full, base));
	CHECK(full.lights.size() == kVfxMaxFlashLights);
	CHECK(full.dropped == 1u);
}

TEST_CASE("fillLightData：VfxFlashLights 追加为额外点光（相对原点/衰减/DI 分家/空表不变）") {
	const glm::dvec3 origin{10.0, 0.0, 20.0};
	auto addSceneLights = [](entt::registry& rg) {
		Light sun = makeLight(0u);
		sun.type = 0u;
		sun.intensity = 1.0f;
		Light point = makeLight(1u);
		point.type = 1u;
		point.intensity = 2.0f;
		point.range = 25.0f;
		rg.emplace<Light>(rg.create(), sun);
		rg.emplace<Light>(rg.create(), point);
	};

	entt::registry rg;
	addSceneLights(rg);
	VfxFlashLights flashes;
	VfxFlashLight flash;
	flash.position = {12.0, 3.0, 24.0};  // 相对 origin = (2,3,4)
	flash.color = {1.0f, 0.5f, 0.25f};
	flash.intensity = 8.0f;
	flash.range = 6.0f;
	flash.duration = 0.2f;
	flash.remaining = 0.1f;  // 半衰 → 有效强度 4.0
	flashes.lights.push_back(flash);
	rg.ctx().emplace<VfxFlashLights>(flashes);

	FrameDrawList list;
	fillLightData(rg, glm::dvec3{kEye}, origin, list);
	CHECK(list.sceneData.lightCount == 3u);
	CHECK(list.sceneData.diLightCount == 3u);
	REQUIRE(list.sceneData.lightArray.size() == 3u);
	REQUIRE(list.sceneData.diLightArray.size() == 3u);
	const GpuLight& fg = list.sceneData.lightArray[2];
	CHECK(fg.position.x == doctest::Approx(2.0f));
	CHECK(fg.position.y == doctest::Approx(3.0f));
	CHECK(fg.position.z == doctest::Approx(4.0f));
	CHECK(fg.color.x == doctest::Approx(4.0f));
	CHECK(fg.color.y == doctest::Approx(2.0f));
	CHECK(fg.color.z == doctest::Approx(1.0f));
	CHECK(fg.params.x == doctest::Approx(6.0f));
	CHECK(fg.params.y == doctest::Approx(1.0f));  // 点光
	CHECK(fg.params.z == doctest::Approx(0.0f));  // 无发光体半径
	CHECK(fg.direction.x == doctest::Approx(0.0f));
	CHECK(fg.direction.y == doctest::Approx(-1.0f));
	CHECK(fg.direction.z == doctest::Approx(0.0f));
	// DI 数组同槽同值。
	const GpuLight& dg = list.sceneData.diLightArray[2];
	CHECK(dg.position.x == doctest::Approx(2.0f));
	CHECK(dg.position.y == doctest::Approx(3.0f));
	CHECK(dg.position.z == doctest::Approx(4.0f));
	CHECK(dg.color.x == doctest::Approx(4.0f));
	CHECK(dg.params.y == doctest::Approx(1.0f));

	// pointLightsViaDi=true：前向数组仍是全量灯（含点光 + 闪光），DI 数组同槽也含闪光。
	FrameDrawList diList;
	fillLightData(rg, glm::dvec3{kEye}, origin, diList, /*pointLightsViaDi=*/true);
	CHECK(diList.sceneData.lightCount == 3u);
	CHECK(diList.sceneData.diLightCount == 3u);
	REQUIRE(diList.sceneData.lightArray.size() == 3u);
	REQUIRE(diList.sceneData.diLightArray.size() == 3u);
	CHECK(diList.sceneData.lightArray[2].color.x == doctest::Approx(4.0f));
	CHECK(diList.sceneData.lightArray[2].params.x == doctest::Approx(6.0f));
	CHECK(diList.sceneData.diLightArray[2].color.x == doctest::Approx(4.0f));
	CHECK(diList.sceneData.diLightArray[2].params.x == doctest::Approx(6.0f));

	// 无 ctx 键（vfx 门关）与空 VfxFlashLights 表输出一致（逐槽）。
	entt::registry off;
	addSceneLights(off);
	entt::registry emptyCtx;
	addSceneLights(emptyCtx);
	emptyCtx.ctx().emplace<VfxFlashLights>();
	FrameDrawList offList;
	FrameDrawList emptyList;
	fillLightData(off, glm::dvec3{kEye}, origin, offList);
	fillLightData(emptyCtx, glm::dvec3{kEye}, origin, emptyList);
	CHECK(emptyList.sceneData.lightCount == offList.sceneData.lightCount);
	CHECK(emptyList.sceneData.diLightCount == offList.sceneData.diLightCount);
	REQUIRE(emptyList.sceneData.lightArray.size() == offList.sceneData.lightArray.size());
	for (size_t i = 0; i < offList.sceneData.lightArray.size(); ++i)
		checkSlot(emptyList.sceneData.lightArray[i], offList.sceneData.lightArray[i],
			"empty flashes lightArray");
	for (size_t i = 0; i < offList.sceneData.diLightArray.size(); ++i)
		checkSlot(emptyList.sceneData.diLightArray[i], offList.sceneData.diLightArray[i],
			"empty flashes diLightArray");

	// 无场景灯时闪光也能单独进表（nLights = 0 分支）。
	entt::registry onlyFlash;
	onlyFlash.ctx().emplace<VfxFlashLights>(flashes);
	FrameDrawList flashList;
	fillLightData(onlyFlash, glm::dvec3{kEye}, origin, flashList);
	CHECK(flashList.sceneData.lightCount == 1u);
	CHECK(flashList.sceneData.diLightCount == 1u);
	REQUIRE(flashList.sceneData.lightArray.size() == 1u);
	CHECK(flashList.sceneData.lightArray[0].position.x == doctest::Approx(2.0f));
	CHECK(flashList.sceneData.lightArray[0].color.x == doctest::Approx(4.0f));
}

}  // namespace Knodax
