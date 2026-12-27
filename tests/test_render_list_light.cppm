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
#include <entt/entt.hpp>
#include <glm/glm.hpp>

export module test_render_list_light;

import rlstd;
import test_support;
import render_list;            // fillLightData
import frame_draw_list;        // FrameDrawList / SceneFrameData
import scene_context;          // Light
import lights_types_generated; // GpuLight / kGpuLightStride

namespace RGL {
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

TEST_CASE("fillLightData：pointLightsViaDi=true 按类型分家，被跳过的槽必须是零辐亮度") {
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
	checkSlot(list.sceneData.lightArray[0], expectSlot(sun), "lightArray[0] (dir)");
	for (uint32_t i = 1u; i < 3u; ++i) {
		checkSlot(list.sceneData.lightArray[i], zeroSlot(), "forward hole");
	}
	CHECK(list.sceneData.diLightCount == 3u);
	REQUIRE(list.sceneData.diLightArray.size() == 3u);
	checkSlot(list.sceneData.diLightArray[0], zeroSlot(), "DI hole");
	checkSlot(list.sceneData.diLightArray[1], expectSlot(p1), "diLightArray[1] (point)");
	checkSlot(list.sceneData.diLightArray[2], expectSlot(p2), "diLightArray[2] (point)");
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

TEST_CASE("灯元素契约常量：GpuLight stride 64 与 kGpuLightStride 同值") {
	CHECK(kGpuLightStride == 64u);
	CHECK(sizeof(GpuLight) == 64u);
	CHECK(sizeof(GpuLight) == kGpuLightStride);
}

}  // namespace RGL
