module;
#include <doctest/doctest.h>
/**
 * 点光按帧绕圈的位置计算与场景档解析契约（docs/在飞帧_plan.md §3.2 的激励源）。
 *
 * 被测 = scene_context::lightOrbitPosition（纯数学）+ scene_config_profile 的 lights[i].orbit
 * 解析。位置是帧号的纯函数，与墙钟无关；场景档那边是新白名单，必须同时验
 * 「合法写法能读出来」和「写错就报错、direction 仍旧被拒」。
 *
 * 变异红线：把角度改成 dt 累积（或把 sin/cos 对调、半径漏乘）会让数学用例红；
 * 把 orbit 加进白名单时顺手放进 direction 会让反向用例红；删掉值域校验会让
 * radius=0 / degrees=0 那两条红。
 */
export module test_light_orbit;
import kdxglm;

import kdxstd;
import file_io;
import scene_config;
import scene_config_profile;
import scene_context;
import vkerror;

namespace Knodax {
namespace {

/** 与 test_scene_profile 同形的临时配置根：scene.lua 在根，场景档在 scenes/ 下。 */
class TempOrbitRoot {
  public:
	explicit TempOrbitRoot(std::string_view tag)
	: root_(std::filesystem::temp_directory_path() / ("kdx_orbit_" + std::string(tag))) {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
		std::filesystem::create_directories(root_ / "scenes", ec);
	}
	TempOrbitRoot(const TempOrbitRoot&) = delete;
	TempOrbitRoot& operator=(const TempOrbitRoot&) = delete;
	~TempOrbitRoot() {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
	}
	std::string scenePath() const { return (root_ / "scene.lua").string(); }
	std::string profilePath() const { return (root_ / "scenes" / "p.lua").string(); }
	void writeProfile(std::string_view body) const {
		(void)Knodax::file_io::writeText(profilePath(), std::string("--!role config scene\n") + std::string(body));
	}
	/** 直接读场景档（不经 scene.lua 的选择键），返回 lights[i] 的 orbit。 */
	std::expected<SceneProfile, Error> load() const { return loadSceneProfile(profilePath()); }

  private:
	std::filesystem::path root_;
};

void expectNear(double got, double want, double tol = 1e-9) {
	CHECK(std::abs(got - want) <= tol);
}

}  // namespace

// ── ① 位置是帧号的纯函数：0 帧、整圈、90° 三个锚 ─────────────────────────────
TEST_CASE("light_orbit：frame 0 / 整圈 / 90 度的位置锚") {
	const LightOrbit orbit{.center = glm::dvec3{1.0, 2.0, -3.0},
		.radius = 1.6, .degreesPerFrame = 6.0f};
	// frame 0 = center + (radius, 0, 0)
	const glm::dvec3 p0 = lightOrbitPosition(orbit, 0u);
	expectNear(p0.x, 1.0 + 1.6);
	expectNear(p0.y, 2.0);
	expectNear(p0.z, -3.0);

	// 360/6 = 60 帧回到起点（double 域算三角函数，落回误差 < 1e-9）
	const glm::dvec3 p60 = lightOrbitPosition(orbit, 60u);
	expectNear(p60.x, p0.x);
	expectNear(p60.y, p0.y);
	expectNear(p60.z, p0.z);

	// 15 帧 × 6° = 90° ⟹ 圆心 +Z 方向（x 回到圆心）
	const glm::dvec3 p15 = lightOrbitPosition(orbit, 15u);
	expectNear(p15.x, 1.0);
	expectNear(p15.y, 2.0);
	expectNear(p15.z, -3.0 + 1.6);

	// 同一帧号重复调用逐位相同（无内部累积状态）
	CHECK(lightOrbitPosition(orbit, 37u) == lightOrbitPosition(orbit, 37u));
}

// ── ② 合法 orbit 场景档：字段读出来，center 缺省取 position ───────────────────
TEST_CASE("light_orbit：场景档合法 orbit 能读出 center/radius/degrees_per_frame") {
	TempOrbitRoot t("valid");
	t.writeProfile(R"lua(
return {
  entities = { { type = "proc_ground" } },
  lights = {
    { type = 1, position = { 0, 1.2, 0 }, color = { 1.0, 0.9, 0.8 },
      intensity = 8.0, range = 12.0,
      orbit = { center = { 1.0, 2.0, -3.0 }, radius = 1.6, degrees_per_frame = 6.0 } },
    { type = 1, position = { 5, 1, 7 },
      orbit = { radius = 0.5, degrees_per_frame = -3.0 } },
  },
  spin = false,
}
)lua");
	auto profile = t.load();
	REQUIRE(profile.has_value());
	REQUIRE(profile->pointLights.size() == 2);

	const Light& a = profile->pointLights[0];
	REQUIRE(a.orbit.has_value());
	expectNear(a.orbit->center.x, 1.0);
	expectNear(a.orbit->center.y, 2.0);
	expectNear(a.orbit->center.z, -3.0);
	CHECK(a.orbit->radius == doctest::Approx(1.6));
	CHECK(a.orbit->degreesPerFrame == doctest::Approx(6.0f));
	// 有 orbit 的灯用 orbit 参数算位置，不用配置里那份静态 position
	expectNear(lightOrbitPosition(*a.orbit, 0u).x, 1.0 + 1.6);

	const Light& b = profile->pointLights[1];
	REQUIRE(b.orbit.has_value());
	// center 缺省 = 该灯的 position
	expectNear(b.orbit->center.x, 5.0);
	expectNear(b.orbit->center.y, 1.0);
	expectNear(b.orbit->center.z, 7.0);
	CHECK(b.orbit->radius == doctest::Approx(0.5));
	CHECK(b.orbit->degreesPerFrame == doctest::Approx(-3.0f));

	// 没写 orbit 的灯 = nullopt（出厂逐位不变）
	TempOrbitRoot t2("no_orbit");
	t2.writeProfile(R"lua(return { entities = { { type = "proc_ground" } },
		lights = { { type = 1, position = { 1, 2, 3 } } } })lua");
	auto plain = t2.load();
	REQUIRE(plain.has_value());
	REQUIRE(plain->pointLights.size() == 1);
	CHECK_FALSE(plain->pointLights[0].orbit.has_value());
}

// ── ③ 反向用例：未知键 / 非表 / 值域 / 类型不对 ───────────────────────────────
TEST_CASE("light_orbit：场景档非法 orbit 逐条报错并点名 lights[i]") {
	struct BadCase {
		const char* tag;
		const char* body;
		const char* needle;
	};
	const BadCase bad[] = {
		{"unknown", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = { radius = 1, degrees_per_frame = 6, oops = 1 } } } })lua", "oops"},
		{"not_table", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = 5 } } })lua", "须为表"},
		{"zero_radius", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = { radius = 0, degrees_per_frame = 6 } } } })lua", "radius"},
		{"neg_radius", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = { radius = -1, degrees_per_frame = 6 } } } })lua", "radius"},
		{"zero_degrees", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = { radius = 1, degrees_per_frame = 0 } } } })lua", "degrees_per_frame"},
		{"bad_center", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = { center = 7, radius = 1, degrees_per_frame = 6 } } } })lua", "center"},
	};
	for (const auto& b : bad) {
		INFO("tag=" << b.tag);
		TempOrbitRoot t(b.tag);
		t.writeProfile(std::string(b.body) + "\n");
		auto r = t.load();
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find("lights[1]") != std::string::npos);
		CHECK(r.error().message.find(b.needle) != std::string::npos);
	}
}

// ── ④ 反向用例：direction 依旧不被接受（加 orbit 白名单时不许顺手放进来）────
TEST_CASE("light_orbit：direction 仍被拒（点光不用方向量）") {
	TempOrbitRoot t("direction");
	t.writeProfile(R"lua(return { entities = { { type = "proc_ground" } },
		lights = { { type = 1, direction = { 0, -1, 0 } } } })lua");
	auto r = t.load();
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(r.error().message.find("lights[1]") != std::string::npos);
	CHECK(r.error().message.find("direction") != std::string::npos);
}

// ── ⑤ 跳变激励：位置是帧号的纯函数 + 场景档解析 + 与 orbit 互斥 ────────────────
TEST_CASE("light_step：帧号到点才换位置，之前用原位置") {
	const LightStep step{.position = glm::dvec3{0.0, 1.0, 2.0}, .frameIndex = 96u};
	const glm::dvec3 base{1.0, 1.0, 0.0};
	// 跳变前：原位置（95 帧与 0 帧同）
	CHECK(lightSteppedPosition(base, step, 0u) == base);
	CHECK(lightSteppedPosition(base, step, 95u) == base);
	// 跳变当帧起：新位置，且此后不再变
	CHECK(lightSteppedPosition(base, step, 96u) == step.position);
	CHECK(lightSteppedPosition(base, step, 5000u) == step.position);
}

TEST_CASE("light_step：场景档 step 解析与非法用法") {
	// 合法：frame + position 都写了
	{
		TempOrbitRoot t("step_ok");
		t.writeProfile(R"lua(return { entities = { { type = "proc_ground" } },
			lights = { { type = 1, position = { 1, 1, 0 },
				step = { frame = 96, position = { 0, 1, 2 } } } } })lua");
		auto r = t.load();
		REQUIRE(r.has_value());
		REQUIRE(r->pointLights.size() == 1u);
		REQUIRE(r->pointLights[0].step.has_value());
		CHECK(r->pointLights[0].step->frameIndex == 96u);
		expectNear(r->pointLights[0].step->position.z, 2.0);
		CHECK_FALSE(r->pointLights[0].orbit.has_value());
	}
	struct BadCase {
		const char* tag;
		const char* body;
		const char* needle;
	};
	const BadCase bad[] = {
		{"step_unknown", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, step = { frame = 1, position = { 0, 1, 0 }, oops = 1 } } } })lua", "oops"},
		{"step_not_table", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, step = 3 } } })lua", "须为表"},
		{"step_no_frame", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, step = { position = { 0, 1, 0 } } } } })lua", "frame"},
		{"step_no_position", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, step = { frame = 1 } } } })lua", "position"},
		{"step_bad_position", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, step = { frame = 1, position = 9 } } } })lua", "position"},
		{"step_and_orbit", R"lua(return { entities = { { type = "proc_ground" } }, lights = {
			{ type = 1, orbit = { radius = 1, degrees_per_frame = 6 },
			  step = { frame = 1, position = { 0, 1, 0 } } } } })lua", "互斥"},
	};
	for (const auto& b : bad) {
		INFO("tag=" << b.tag);
		TempOrbitRoot t(b.tag);
		t.writeProfile(std::string(b.body) + "\n");
		auto r = t.load();
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find("lights[1]") != std::string::npos);
		CHECK(r.error().message.find(b.needle) != std::string::npos);
	}
}

// ── ⑥ 非均匀角速度：wobble=0 与旧式逐位相同；wobble>0 时快慢相位的弧长拉开 ──────
TEST_CASE("light_orbit：wobble 的零档与快慢相位") {
	const glm::dvec3 center{0.0, 1.2, 0.0};
	const double radius = 1.6;
	// 零档：θ = φ，与「直接取 6°·帧号」的旧式逐位相同
	{
		const LightOrbit flat{.center = center, .radius = radius, .degreesPerFrame = 6.0f};
		for (uint32_t k : {0u, 1u, 7u, 60u, 137u}) {
			const double a = glm::radians(6.0 * static_cast<double>(k));
			const glm::dvec3 want = center
				+ radius * glm::dvec3{std::cos(a), 0.0, std::sin(a)};
			const glm::dvec3 got = lightOrbitPosition(flat, k);
			expectNear(got.x, want.x);
			expectNear(got.z, want.z);
		}
	}
	// 非均匀：φ=2πm 处是快相位（角速度 1+w），相邻帧弧长明显大于 φ=π(2m+1) 的慢相位
	{
		const LightOrbit swing{.center = center, .radius = radius, .degreesPerFrame = 6.0f,
			.wobble = 0.9f};
		// base = 6°·k；k=60 时 base = 360° = 2π（快相位，cos=1 ⟹ θ' = 1.9×）
		const double fastStep = glm::length(lightOrbitPosition(swing, 61u)
			- lightOrbitPosition(swing, 60u));
		// k=30 时 base = 180°（慢相位，cos=-1 ⟹ θ' = 0.1×）
		const double slowStep = glm::length(lightOrbitPosition(swing, 31u)
			- lightOrbitPosition(swing, 30u));
		CHECK(fastStep > 3.0 * slowStep);
		// 同一圆上：半径恒为 radius（非均匀只改速度，不改轨迹）
		CHECK(std::abs(glm::length(lightOrbitPosition(swing, 47u) - center) - radius) < 1e-9);
	}
}

TEST_CASE("light_orbit：wobble 的合法域 [0,1)") {
	// 合法值能读出来
	{
		TempOrbitRoot t("wob_ok");
		t.writeProfile(R"lua(return { entities = { { type = "proc_ground" } },
			lights = { { type = 1, orbit = { radius = 1, degrees_per_frame = 6, wobble = 0.5 } } } })lua");
		auto r = t.load();
		REQUIRE(r.has_value());
		REQUIRE(r->pointLights[0].orbit.has_value());
		expectNear(r->pointLights[0].orbit->wobble, 0.5, 1e-6);
	}
	// 1 与负数都被拒（1 = 有些相位角速度为 0 = 灯停住，那是另一回事）
	for (const char* bad : {"1.0", "-0.1", "1.5"}) {
		INFO("wobble=" << bad);
		TempOrbitRoot t(std::string("wob_") + bad);
		t.writeProfile(std::string(R"lua(return { entities = { { type = "proc_ground" } },
			lights = { { type = 1, orbit = { radius = 1, degrees_per_frame = 6, wobble = )lua")
			+ bad + " } } } }");
		auto r = t.load();
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find("wobble") != std::string::npos);
	}
}

}  // namespace Knodax
