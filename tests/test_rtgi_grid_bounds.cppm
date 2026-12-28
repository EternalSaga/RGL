module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

export module test_rtgi_grid_bounds;

import kdxstd;
import rtgi_grid_bounds;
import gltf_loader;   // Aabb3
import scene_config;  // SceneEntityDesc
import runtime_config;
import vkerror;

namespace Knodax {
namespace {

class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_gridbounds_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

TEST_CASE("rtgi_grid_bounds：transformAabb 旋转 + 平移手算三轴；不重算时逐位对") {
	Aabb3 local{glm::dvec3{-1.0, -2.0, -3.0}, glm::dvec3{1.0, 2.0, 3.0}};
	glm::dmat4 m{1.0};
	m = glm::translate(m, glm::dvec3{5.0, 6.0, 7.0});
	m = glm::rotate(m, glm::radians(90.0), glm::dvec3{0.0, 0.0, 1.0});
	const Aabb3 world = transformAabb(local, m);
	// 绕 Z +90°: (x,y) -> (-y,x)，再加平移 => x∈[3,7], y∈[5,7], z∈[4,10]。
	CHECK(near(world.min.x, 3.0));
	CHECK(near(world.min.y, 5.0));
	CHECK(near(world.min.z, 4.0));
	CHECK(near(world.max.x, 7.0));
	CHECK(near(world.max.y, 7.0));
	CHECK(near(world.max.z, 10.0));
}

TEST_CASE("deriveRtgiGridBounds：多实体并集 + 非单位 unitScale + 缺失文件只跳过并点名 + padding") {
	std::vector<SceneEntityDesc> entities(3);
	entities[0].type = "model";
	entities[0].file = "models/a.glb";
	entities[0].position = {10.0, 0.0, 0.0};
	entities[0].scale = 3.0f;  // rootTransformOf 里乘 unitScale 2.0 => 6
	entities[1].type = "model";
	entities[1].file = "models/b.glb";
	entities[1].position = {-5.0, 0.0, 0.0};
	entities[1].scale = 1.0f;
	entities[2].type = "model";
	entities[2].file = "models/missing.glb";

	RtgiGridAssetBounds a{.file = "models/a.glb",
		.aabb = Aabb3{glm::dvec3{0, 1, 0}, glm::dvec3{1, 2, 1}}, .unitScale = 2.0f};
	RtgiGridAssetBounds b{.file = "models/b.glb",
		.aabb = Aabb3{glm::dvec3{-1, -1, -1}, glm::dvec3{1, 1, 1}}, .unitScale = 1.0f};
	std::array<RtgiGridAssetBounds, 2> assets{a, b};
	const RtgiGridBoundsDerivation d
		= deriveRtgiGridBounds(entities, assets, 1.0);
	REQUIRE(d.derived());
	CHECK(d.contributingEntities == 2u);
	REQUIRE(d.missingFiles.size() == 1u);
	CHECK(d.missingFiles[0] == "models/missing.glb");
	CHECK(near(d.aabb.min.x, -7.0));
	CHECK(near(d.aabb.min.y, -2.0));
	CHECK(near(d.aabb.min.z, -2.0));
	CHECK(near(d.aabb.max.x, 17.0));
	CHECK(near(d.aabb.max.y, 13.0));
	CHECK(near(d.aabb.max.z, 7.0));
}

TEST_CASE("deriveRtgiGridBounds：退化平面资产靠保底厚度得到正体积；空实体 = 未推导") {
	SceneEntityDesc e;
	e.type = "model";
	e.file = "models/plane.glb";
	RtgiGridAssetBounds a{.file = "models/plane.glb",
		.aabb = Aabb3{glm::dvec3{0, 0, 0}, glm::dvec3{4, 0, 4}}, .unitScale = 1.0f};
	std::array<RtgiGridAssetBounds, 1> assets{a};
	const std::vector<SceneEntityDesc> one{e};
	const auto d = deriveRtgiGridBounds(one, assets, kRtgiGridBoundsPaddingMeters);
	REQUIRE(d.derived());
	CHECK(d.aabb.max.y - d.aabb.min.y > 0.0);
	CHECK(near(d.aabb.min.y, -kRtgiGridDegeneratePaddingMeters));
	CHECK(near(d.aabb.max.y, kRtgiGridDegeneratePaddingMeters));
	// 默认派生不外扩：非退化轴保持资产原值（避免首排探针被推出墙外/地板下）。
	CHECK(near(d.aabb.min.x, 0.0));
	CHECK(near(d.aabb.max.x, 4.0));

	const std::vector<SceneEntityDesc> none;
	const auto empty = deriveRtgiGridBounds(none, assets, 1.0);
	CHECK_FALSE(empty.derived());
	CHECK(empty.contributingEntities == 0u);
}

TEST_CASE("resolveRtgiGridBounds：explicit 原样覆盖（不 padding）/ 只写一枚 = 错误 / 派生 / 默认回落") {
	const std::vector<SceneEntityDesc> entities;
	const std::array<double, 3> dmin{-4.0, 0.5, -4.0};
	const std::array<double, 3> dmax{4.0, 4.5, 4.0};
	const std::array<double, 3> emin{1.0, 2.0, 3.0};
	const std::array<double, 3> emax{5.0, 6.0, 7.0};
	const std::array<uint32_t, 3> baseRes{16, 8, 16};

	const auto partial = resolveRtgiGridBounds(true, false, emin, dmax, entities, {}, baseRes);
	REQUIRE_FALSE(partial.has_value());
	CHECK(partial.error().find("成对") != std::string::npos);

	const auto exp = resolveRtgiGridBounds(true, true, emin, emax, entities, {}, baseRes);
	REQUIRE(exp.has_value());
	CHECK(exp->source == RtgiGridBoundsSource::Explicit);
	CHECK(exp->res == baseRes);
	CHECK(near(exp->aabb.min.x, 1.0));
	CHECK(near(exp->aabb.max.z, 7.0));

	const auto def = resolveRtgiGridBounds(false, false, dmin, dmax, entities, {}, baseRes);
	REQUIRE(def.has_value());
	CHECK(def->res == baseRes);
	CHECK(def->source == RtgiGridBoundsSource::RuntimeDefault);
	CHECK(near(def->aabb.min.y, 0.5));
	CHECK(near(def->aabb.max.y, 4.5));

	SceneEntityDesc e;
	e.type = "model";
	e.file = "models/a.glb";
	std::vector<SceneEntityDesc> withEntity{e};
	RtgiGridAssetBounds a{.file = "models/a.glb",
		.aabb = Aabb3{glm::dvec3{0, 0, 0}, glm::dvec3{1, 1, 1}}, .unitScale = 1.0f};
	std::array<RtgiGridAssetBounds, 1> assets{a};
	const auto derived = resolveRtgiGridBounds(false, false, dmin, dmax, withEntity, assets,
		baseRes);
	REQUIRE(derived.has_value());
	CHECK(derived->source == RtgiGridBoundsSource::Derived);
	CHECK(derived->contributingEntities == 1u);
	// 小场景：基础 res 是地板，不放大
	CHECK(derived->res == baseRes);
	// explicit 分支忽略实体：同一组实体在显式覆盖下仍原样使用显式 AABB
	const auto explicitWins = resolveRtgiGridBounds(true, true, emin, emax, withEntity, assets,
		baseRes);
	REQUIRE(explicitWins.has_value());
	CHECK(explicitWins->source == RtgiGridBoundsSource::Explicit);
	CHECK(explicitWins->res == baseRes);
	CHECK(near(explicitWins->aabb.min.x, 1.0));
}

TEST_CASE("deriveRtgiGridRes：室内按 1m 间距加密、外景预算封顶、显式 res 不缩") {
	// 外景实测尺度（无外扩，sidecar asset.aabb）：173.76 x 51.09 x 184.42 m -> 预算 16K 封顶。
	const Aabb3 exterior{glm::dvec3{-62.4582, -7.5619, -87.9370},
		glm::dvec3{111.3020, 43.5323, 96.4815}};
	const std::array<uint32_t, 3> base{16, 8, 16};
	const auto ext = deriveRtgiGridRes(exterior, base);
	CHECK(ext[0] == 37u);
	CHECK(ext[1] == 11u);
	CHECK(ext[2] == 39u);
	CHECK(static_cast<uint64_t>(ext[0]) * ext[1] * ext[2] <= kRtgiGridDerivedMaxProbes);
	// 室内实测尺度（无外扩，sidecar asset.aabb）：22.83 x 10.64 x 28.36 m -> 1m 目标格距。
	const Aabb3 interior{glm::dvec3{-2.95, 0.30, -20.35},
		glm::dvec3{19.88, 10.94, 8.01}};
	const auto inside = deriveRtgiGridRes(interior, base);
	CHECK(inside[0] == 24u);
	CHECK(inside[1] == 12u);
	CHECK(inside[2] == 30u);
	for (int a = 0; a < 3; ++a) {
		const double extent = interior.max[a] - interior.min[a];
		CHECK(extent / static_cast<double>(inside[a] - 1u) <= 1.0);
	}
	// 小场景/合成靶的 AABB 小于基础 res 需求：基础 res 是地板，不降采样。
	const Aabb3 small{glm::dvec3{0.0, 0.0, 0.0}, glm::dvec3{4.0, 2.0, 3.0}};
	CHECK(deriveRtgiGridRes(small, base) == base);
	// 配置里显式写更大的 res：派生不会把它缩回去。
	const std::array<uint32_t, 3> bigger{64, 24, 48};
	const auto kept = deriveRtgiGridRes(interior, bigger);
	CHECK(kept == bigger);
	// 显式 res 本身超预算时也不削减配置值（配置是用户显式选择）。
	const std::array<uint32_t, 3> huge{64, 32, 64};
	const auto userHuge = deriveRtgiGridRes(exterior, huge);
	CHECK(userHuge == huge);
}

TEST_CASE("deriveRtgiGridRes：自动放大受探针预算上限约束") {
	const Aabb3 giant{glm::dvec3{-500.0, -100.0, -500.0},
		glm::dvec3{500.0, 100.0, 500.0}};
	const std::array<uint32_t, 3> base{16, 8, 16};
	const auto res = deriveRtgiGridRes(giant, base);
	const uint64_t probes = static_cast<uint64_t>(res[0]) * res[1] * res[2];
	CHECK(probes <= kRtgiGridDerivedMaxProbes);
	for (int a = 0; a < 3; ++a)
		CHECK(res[a] >= base[a]);
}

TEST_CASE("runtime_config：rtgi.grid.aabb_min/aabb_max 成对存在性标志；只写一枚 = ConfigLoadFailed") {
	{
		TempLua f("none", "return { rtgi = { grid = { res = { 2, 2, 2 }, rays_per_probe = 1 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->rtgiGridAabbMinPresent);
		CHECK_FALSE(r->rtgiGridAabbMaxPresent);
	}
	{
		TempLua f("both", "return { rtgi = { grid = { aabb_min = { -1, -2, -3 }, "
			"aabb_max = { 4, 5, 6 }, res = { 2, 2, 2 }, rays_per_probe = 1 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiGridAabbMinPresent);
		CHECK(r->rtgiGridAabbMaxPresent);
		CHECK(r->rtgiGridAabbMin[2] == -3.0);
		CHECK(r->rtgiGridAabbMax[1] == 5.0);
	}
	{
		TempLua f("onlymin", "return { rtgi = { grid = { aabb_min = { -1, -2, -3 } } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find("aabb_min") != std::string::npos);
		CHECK(r.error().message.find("aabb_max") != std::string::npos);
	}
	{
		TempLua f("onlymax", "return { rtgi = { grid = { aabb_max = { 1, 2, 3 } } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	}
}

}  // namespace
}  // namespace Knodax
