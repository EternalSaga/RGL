module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>             // 值类型与 glm::dot（import 不传递）
#include <glm/gtc/quaternion.hpp>  // glm::dquat
#include <filesystem>             // 文件入口用例的临时目录（STL_GMF_EXCEPTIONS 允许）
#include <fstream>                // 临时夹具写出
#include <numbers>                // std::numbers::pi（闭式角度期望值）

/**
 * test_vfx_descriptor —— VFX 运行时描述（vfx_descriptor，kdxbase，零设备）的解析/校验/采样判据。
 *
 * ## 被测
 *
 * `kdx/base/vfx_descriptor.cppm`（接口）+ 四个分区：`:values`（值形状）、`:emitters`
 * （发射器 schema）、`:document`（文档自洽性 + 三个入口）、`:sample`（采样数学）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * - 解析面：合法基线是**手写**的 Lua 文本，每个字段的期望值逐条写在用例里（0.25 / 180.0 /
 *   √0.5 …），不读配置文件、不抄解析器默认值；反向用例都建立在同一份基线上只改一处，
 *   失败可归因到那一个变更。
 * - 采样面：期望值 = 手算闭式解（线性中点 = 两端平均；90° 四元数 = (cos45°, 0, 0, sin45°)；
 *   170° → -170° 的中点 = ±180°），不调用被测函数来生成期望。
 *
 * ## 变异红线（改哪一行 → 哪条用例红）
 *
 * - M1 标量曲线端点不夹取（删首/末 key 早退 + 段参数不夹）→「标量/vec4 曲线采样」红；
 * - M2 slerp 不翻符号走长弧（删 `dot < 0` 分支）→「四元数最短弧 slerp」红；
 * - M3 yaw 不做最短路径（删 ±180 折返）→「yaw 最短路径插值」红；
 * - M4 未知键 lint 放行（`unknown key` 分支改成不返回）→ 全部「未知键拒绝」用例红；
 * - M5 删 budget ≥ burst 总和检查 →「budget 缺省/边界/上限与 burst 总和」红；
 * - M6 曲线乱序不拒（严格大于改成大于等于）→「曲线严格性」的重复 t 用例红；
 * - M7 轨迹时间越界不拒（删 checkKeyTime 的范围检查）→「track 字段完整性与时间序」红。
 */
export module test_vfx_descriptor;

import kdxstd;
import lua_config;
import vfx_descriptor;
import test_support;

namespace Knodax {
namespace {

/** 解析一段 Lua 源（chunk 名固定 "test"，错误消息断言据此对账）。 */
std::expected<VfxDescriptor, std::string> parseSource(std::string_view source) {
	return parseVfxDescriptor(source, "test");
}

/** 合法基线（导出产物形态：duration/markers/track 齐全；三种 space、两种 shape、各 curve）。 */
constexpr std::string_view kBaseline = R"(
return {
    format = 1,
    id = "base",
    mode = "oneshot",
    duration = 2.0,
    budget = { maxParticles = 300 },
    markers = { release = 0.25, hit = 1.0, ["end"] = 2.0, flash = 0.5 },
    events = {
        flash = { kind = "light_flash", space = "target", offset = { 0.0, 1.0, 0.0 },
                  color = { 1.0, 0.5, 0.25 }, intensity = 8.0, range = 6.0, duration = 0.18 },
    },
    emitters = {
        {
            id = "e0",
            space = "caster",
            shape = "billboard",
            material = "spark",
            emit = { rate = { { t = 0.0, v = 10.0 }, { t = 2.0, v = 0.0 } } },
            bursts = { { at = "release", count = 30 } },
            lifetime = 0.5,
            speed = 1.0,
            spread = { angle = 30.0, radius = 0.1 },
            overLife = {
                size = { { t = 0.0, v = 0.1 }, { t = 1.0, v = 0.01 } },
                color = { { t = 0.0, v = { 1.0, 1.0, 1.0, 1.0 } }, { t = 1.0, v = { 0.5, 0.5, 0.5, 0.0 } } },
            },
            track = {
                { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } },
                { t = 2.0, pos = { 1.0, 2.0, 3.0 }, rot = { 0.0, 0.0, 1.0, 1.0 }, scale = { 2.0, 2.0, 2.0 } },
            },
        },
        {
            id = "e1",
            space = "between",
            shape = "mesh",
            mesh = "proc:shard",
            material = "ice_crystal",
            bursts = { { at = "hit", count = 20 } },
            lifetime = 0.3,
            speed = 2.0,
            spread = { angle = 180.0, radius = 0.2 },
            overLife = {
                size = { { t = 0.0, v = 0.2 }, { t = 1.0, v = 0.0 } },
                color = { { t = 0.0, v = { 0.8, 0.9, 1.0, 1.0 } }, { t = 1.0, v = { 0.2, 0.4, 0.9, 0.0 } } },
            },
            track = {
                { t = 0.0, u = 0.0, offset = { 0.0, 0.0 }, scale = { 1.0, 1.0, 1.0 }, yaw_deg = 0.0 },
                { t = 2.0, u = 1.0, offset = { 1.0, 2.0 }, scale = { 2.0, 2.0, 2.0 }, yaw_deg = 90.0 },
            },
        },
        {
            id = "e2",
            space = "target",
            shape = "billboard",
            material = "smoke",
            bursts = { { at = 1.5, count = 5 } },
            lifetime = { { t = 0.0, v = 0.4 }, { t = 2.0, v = 0.0 } },
            speed = { { t = 0.0, v = 0.5 } },
            spread = { angle = 45.0, radius = 0.25, direction = { 0.0, 1.0, 0.0 } },
            gravity = { 0.0, 0.3, 0.0 },
            drag = 1.2,
            overLife = {
                size = { { t = 0.0, v = 0.25 }, { t = 1.0, v = 0.8 } },
                color = { { t = 0.0, v = { 0.4, 0.3, 0.2, 0.0 } }, { t = 1.0, v = { 0.1, 0.1, 0.1, 0.0 } } },
                spin = { { t = 0.0, v = 25.0 }, { t = 1.0, v = 70.0 } },
            },
            track = {
                { t = 0.0, pos = { 0.0, 1.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 2.0 }, scale = { 1.0, 1.0, 1.0 } },
            },
        },
    },
}
)";

/** 最小合法源（单发射器；深字段反向用例在它上面只改一处）。 */
constexpr std::string_view kMinimal = R"(
return {
    format = 1,
    id = "min",
    mode = "oneshot",
    duration = 2.0,
    markers = { release = 0.2, hit = 1.0 },
    emitters = {
        {
            id = "e",
            space = "caster",
            shape = "billboard",
            material = "spark",
            lifetime = 0.5,
            speed = 1.0,
            spread = { angle = 30.0, radius = 0.1 },
            overLife = {
                size = { { t = 0.0, v = 0.1 }, { t = 1.0, v = 0.01 } },
                color = { { t = 0.0, v = { 1.0, 1.0, 1.0, 1.0 } }, { t = 1.0, v = { 0.5, 0.5, 0.5, 0.0 } } },
            },
            track = { { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } },
        },
    },
}
)";

/** 在文本里替换唯一一处片段（找不到 = 夹具自身坏了，立即红）。 */
std::string replaceOnce(std::string_view base, std::string_view from, std::string_view to) {
	std::string out{base};
	const size_t pos = out.find(from);
	REQUIRE_MESSAGE(pos != std::string::npos, "fixture is missing the fragment to replace");
	out.replace(pos, from.size(), to);
	return out;
}

/** 解析成功并返回描述符；失败把错误带进断言消息。 */
VfxDescriptor accept(std::string_view source) {
	auto result = parseSource(source);
	REQUIRE_MESSAGE(result.has_value(), "expected valid vfx source, got: "
		<< (result.has_value() ? std::string{} : result.error()));
	return std::move(*result);
}

/** 必须拒绝且错误串含 needle（用例名只按 TEST_CASE 数，不按行数数）。 */
void expectReject(std::string_view source, std::string_view needle) {
	INFO("source = " << source);
	auto result = parseSource(source);
	REQUIRE_MESSAGE(!result.has_value(), "expected rejection, but source parsed");
	CHECK_MESSAGE(result.error().find(needle) != std::string::npos,
		"error = " << result.error() << " (want substring '" << needle << "')");
}

/** 基线必须先自证合法，再做「只改一处」的反向用例。 */
void requireBaseline() {
	auto result = parseSource(kBaseline);
	REQUIRE_MESSAGE(result.has_value(), "baseline must be valid: "
		<< (result.has_value() ? std::string{} : result.error()));
}

/** 最小源必须先自证合法。 */
void requireMinimal() {
	auto result = parseSource(kMinimal);
	REQUIRE_MESSAGE(result.has_value(), "minimal fixture must be valid: "
		<< (result.has_value() ? std::string{} : result.error()));
}

/** 逐分量近似（失败打印实际/期望，不信任黑箱）。 */
void expectVec(const glm::dvec2& actual, const glm::dvec2& expected, double tol = 1e-12) {
	for (int c = 0; c < 2; ++c)
		CHECK_MESSAGE(std::abs(actual[c] - expected[c]) <= tol, "component " << c
			<< ": actual=" << actual[c] << " expected=" << expected[c]);
}

void expectVec(const glm::dvec3& actual, const glm::dvec3& expected, double tol = 1e-12) {
	for (int c = 0; c < 3; ++c)
		CHECK_MESSAGE(std::abs(actual[c] - expected[c]) <= tol, "component " << c
			<< ": actual=" << actual[c] << " expected=" << expected[c]);
}

void expectVec(const glm::dvec4& actual, const glm::dvec4& expected, double tol = 1e-12) {
	for (int c = 0; c < 4; ++c)
		CHECK_MESSAGE(std::abs(actual[c] - expected[c]) <= tol, "component " << c
			<< ": actual=" << actual[c] << " expected=" << expected[c]);
}

/** 逐分量对四元数比较（先按点积对齐符号：q 与 -q 同一旋转）。 */
void expectQuat(const glm::dquat& actual, const glm::dquat& expected, double tol = 1e-12) {
	const double sign = glm::dot(actual, expected) < 0.0 ? -1.0 : 1.0;
	CHECK_MESSAGE(std::abs(actual.w - sign * expected.w) <= tol,
		"w: actual=" << actual.w << " expected=" << expected.w);
	CHECK_MESSAGE(std::abs(actual.x - sign * expected.x) <= tol,
		"x: actual=" << actual.x << " expected=" << expected.x);
	CHECK_MESSAGE(std::abs(actual.y - sign * expected.y) <= tol,
		"y: actual=" << actual.y << " expected=" << expected.y);
	CHECK_MESSAGE(std::abs(actual.z - sign * expected.z) <= tol,
		"z: actual=" << actual.z << " expected=" << expected.z);
}

}  // namespace

TEST_CASE("vfx_descriptor：合法导出产物逐字段解析（阳性锚点 + 缺省落地）") {
	const VfxDescriptor d = accept(kBaseline);
	CHECK(d.format == 1);
	CHECK(d.id == "base");
	CHECK(d.mode == VfxMode::OneShot);
	CHECK(d.maxParticles == 300);
	CHECK(d.duration == doctest::Approx(2.0));
	CHECK(d.markers.release == doctest::Approx(0.25));
	CHECK(d.markers.hit == doctest::Approx(1.0));
	CHECK(d.markers.end == doctest::Approx(2.0));

	REQUIRE(d.events.size() == 1u);
	const VfxEvent& flash = d.events.at("flash");
	CHECK(flash.name == "flash");
	CHECK(flash.kind == VfxEventKind::LightFlash);
	CHECK(flash.space == VfxSpace::Target);
	expectVec(flash.offset, glm::dvec3{0.0, 1.0, 0.0});
	expectVec(flash.color, glm::dvec3{1.0, 0.5, 0.25});
	CHECK(flash.intensity == doctest::Approx(8.0));
	CHECK(flash.range == doctest::Approx(6.0));
	CHECK(flash.duration == doctest::Approx(0.18));
	CHECK(flash.at == doctest::Approx(0.5));  // = markers.flash

	REQUIRE(d.emitters.size() == 3u);

	// e0：billboard / caster；blend/soft 省略 = spark 缺省（add / false）；数字 lifetime/speed 收成常量曲线。
	const VfxEmitter& e0 = d.emitters[0];
	CHECK(e0.id == "e0");
	CHECK(e0.space == VfxSpace::Caster);
	CHECK(e0.shape == VfxShape::Billboard);
	CHECK_FALSE(e0.mesh.has_value());
	CHECK(e0.material == VfxMaterial::Spark);
	CHECK(e0.blend == VfxBlend::Add);
	CHECK(e0.soft == false);
	REQUIRE(e0.emitRate.has_value());
	REQUIRE(e0.emitRate->keys.size() == 2u);
	CHECK(e0.emitRate->keys[0].t == doctest::Approx(0.0));
	CHECK(e0.emitRate->keys[0].v == doctest::Approx(10.0));
	CHECK(e0.emitRate->keys[1].t == doctest::Approx(2.0));
	CHECK(e0.emitRate->keys[1].v == doctest::Approx(0.0));
	REQUIRE(e0.bursts.size() == 1u);
	CHECK(e0.bursts[0].at == doctest::Approx(0.25));  // "release"
	CHECK(e0.bursts[0].count == 30);
	REQUIRE(e0.lifetime.keys.size() == 1u);  // number → 常量曲线
	CHECK(e0.lifetime.keys[0].v == doctest::Approx(0.5));
	REQUIRE(e0.speed.keys.size() == 1u);
	CHECK(e0.speed.keys[0].v == doctest::Approx(1.0));
	CHECK(e0.spread.angle == doctest::Approx(30.0));
	CHECK(e0.spread.radius == doctest::Approx(0.1));
	expectVec(e0.spread.direction, glm::dvec3{0.0, 0.0, 1.0});  // 缺省方向
	expectVec(e0.gravity, glm::dvec3{0.0});                       // 缺省重力
	CHECK(e0.drag == doctest::Approx(0.0));                       // 缺省阻力
	REQUIRE(e0.overLife.size.keys.size() == 2u);
	REQUIRE(e0.overLife.color.keys.size() == 2u);
	CHECK_FALSE(e0.overLife.spin.has_value());
	CHECK(e0.track.kind == VfxTrackKind::Transform);
	REQUIRE(e0.track.transform.size() == 2u);
	CHECK(e0.track.between.empty());
	expectVec(e0.track.transform[0].pos, glm::dvec3{0.0});
	expectQuat(e0.track.transform[0].rot, glm::dquat{1.0, 0.0, 0.0, 0.0});
	// rot {0,0,1,1} 归一化 = 90° 绕 Z：(√0.5, 0, 0, √0.5)
	expectQuat(e0.track.transform[1].rot,
		glm::dquat{std::sqrt(0.5), 0.0, 0.0, std::sqrt(0.5)});
	expectVec(e0.track.transform[1].scale, glm::dvec3{2.0});

	// e1：mesh / between；ice_crystal 缺省 blend=alpha、soft=false。
	const VfxEmitter& e1 = d.emitters[1];
	CHECK(e1.space == VfxSpace::Between);
	CHECK(e1.shape == VfxShape::Mesh);
	REQUIRE(e1.mesh.has_value());
	CHECK(*e1.mesh == "proc:shard");
	CHECK(e1.blend == VfxBlend::Alpha);
	CHECK(e1.soft == false);
	CHECK(e1.track.kind == VfxTrackKind::Between);
	CHECK(e1.track.transform.empty());
	REQUIRE(e1.track.between.size() == 2u);
	CHECK(e1.track.between[0].u == doctest::Approx(0.0));
	expectVec(e1.track.between[1].offset, glm::dvec2{1.0, 2.0});
	CHECK(e1.track.between[1].yawDeg == doctest::Approx(90.0));

	// e2：smoke 缺省 blend=alpha、soft=true；单 key 轨迹把 rot {0,0,0,2} 归一成单位。
	const VfxEmitter& e2 = d.emitters[2];
	CHECK(e2.space == VfxSpace::Target);
	CHECK(e2.material == VfxMaterial::Smoke);
	CHECK(e2.blend == VfxBlend::Alpha);
	CHECK(e2.soft == true);
	REQUIRE(e2.overLife.spin.has_value());
	REQUIRE(e2.track.transform.size() == 1u);
	expectQuat(e2.track.transform[0].rot, glm::dquat{1.0, 0.0, 0.0, 0.0});

	// 缺省档：无 budget、无 events、无 end、mode=loop、smoke 缺省。
	const VfxDescriptor loop = accept(R"(
return {
    format = 1, id = "loop_fx", mode = "loop", duration = 1.0,
    markers = { release = 0.1, hit = 0.9 },
    emitters = { { id = "e", space = "target", shape = "billboard", material = "smoke",
        lifetime = 0.2, speed = 0.0, spread = { angle = 0.0, radius = 0.0 },
        overLife = { size = { { t = 0.0, v = 0.1 } }, color = { { t = 0.0, v = { 1.0, 1.0, 1.0, 1.0 } } } },
        track = { { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } } } },
}
)");
	CHECK(loop.mode == VfxMode::Loop);
	CHECK(loop.maxParticles == 2048);  // 缺省
	CHECK(loop.markers.end == doctest::Approx(1.0));  // 缺省 = duration
	CHECK(loop.events.empty());
	CHECK(loop.emitters[0].blend == VfxBlend::Alpha);
	CHECK(loop.emitters[0].soft == true);
	CHECK_FALSE(loop.emitters[0].emitRate.has_value());
}

TEST_CASE("vfx_descriptor：budget 缺省/边界/上限与 burst 总和") {
	requireBaseline();
	using namespace std::string_view_literals;
	// 显式值、缺省、硬上限边界。
	CHECK(accept(kBaseline).maxParticles == 300);
	CHECK(accept(replaceOnce(kBaseline, "budget = { maxParticles = 300 },", ""))
		.maxParticles == 2048);
	CHECK(accept(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = 8192"))
		.maxParticles == 8192);
	// burst 总和 = 30 + 20 + 5 = 55：恰好相等接受，少 1 拒绝。
	CHECK(accept(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = 55"))
		.maxParticles == 55);
	expectReject(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = 54"), "55");
	expectReject(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = 8193"), "8192");
	expectReject(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = 0"), "maxParticles");
	expectReject(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = -1"), "maxParticles");
	expectReject(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = 12.5"), "integer");
	expectReject(replaceOnce(kBaseline, "maxParticles = 300", "maxParticles = \"300\""), "integer");
	expectReject(replaceOnce(kBaseline, "budget = { maxParticles = 300 }", "budget = 5"), "budget");
	expectReject(replaceOnce(kBaseline, "budget = { maxParticles = 300 }",
		"budget = { maxParticles = 300, extra = 1 }"), "extra");
}

TEST_CASE("vfx_descriptor：顶层必填键与非法枚举/未知键拒绝") {
	requireBaseline();
	requireMinimal();
	// 必填段逐条删除。
	expectReject(replaceOnce(kMinimal, "format = 1,", ""), "format");
	expectReject(replaceOnce(kMinimal, "id = \"min\",", ""), "id");
	expectReject(replaceOnce(kMinimal, "mode = \"oneshot\",", ""), "mode");
	expectReject(replaceOnce(kMinimal, "duration = 2.0,", ""), "duration");
	expectReject(replaceOnce(kMinimal, "markers = { release = 0.2, hit = 1.0 },", ""), "markers");
	// 非表格源（缺 emitters）。
	expectReject("return { format = 1, id = 'x', mode = 'oneshot', duration = 1.0, "
		"markers = { release = 0.0, hit = 1.0 } }", "emitters");
	// format 必须是整数 1。
	expectReject(replaceOnce(kMinimal, "format = 1,", "format = 2,"), "must be 1");
	expectReject(replaceOnce(kMinimal, "format = 1,", "format = 1.5,"), "integer");
	expectReject(replaceOnce(kMinimal, "format = 1,", "format = \"1\","), "integer");
	// id 非空字符串。
	expectReject(replaceOnce(kMinimal, "id = \"min\",", "id = \"\","), "non-empty");
	expectReject(replaceOnce(kMinimal, "id = \"min\",", "id = 7,"), "string");
	// mode 闭集合。
	expectReject(replaceOnce(kMinimal, "mode = \"oneshot\",", "mode = \"once\","), "once");
	// duration 有限且 > 0。
	expectReject(replaceOnce(kMinimal, "duration = 2.0,", "duration = 0.0,"), "duration");
	expectReject(replaceOnce(kMinimal, "duration = 2.0,", "duration = -1.0,"), "duration");
	expectReject(replaceOnce(kMinimal, "duration = 2.0,", "duration = 0 / 0,"), "finite");
	expectReject(replaceOnce(kMinimal, "duration = 2.0,", "duration = 1 / 0,"), "finite");
	// 未知顶层键。
	expectReject(replaceOnce(kMinimal, "format = 1,", "format = 1, bogus = 2,"), "bogus");
}

TEST_CASE("vfx_descriptor：markers 与 events 的一致性与值域") {
	requireBaseline();
	// release / hit 必填。
	expectReject(replaceOnce(kBaseline, "release = 0.25, ", ""), "release");
	expectReject(replaceOnce(kBaseline, "hit = 1.0, ", ""), "hit");
	// 越界 / 非有限 / 类型错。
	expectReject(replaceOnce(kBaseline, "release = 0.25", "release = -0.1"), "release");
	expectReject(replaceOnce(kBaseline, "release = 0.25", "release = 2.5"), "release");
	expectReject(replaceOnce(kBaseline, "release = 0.25", "release = 0 / 0"), "finite");
	expectReject(replaceOnce(kBaseline, "release = 0.25", "release = \"x\""), "number");
	expectReject(replaceOnce(kBaseline, "[\"end\"] = 2.0", "[\"end\"] = 2.5"), "end");
	// end 省略 = duration；显式给出只要求落在范围内。
	CHECK(accept(kMinimal).markers.end == doctest::Approx(2.0));
	CHECK(accept(replaceOnce(kBaseline, "[\"end\"] = 2.0", "[\"end\"] = 1.5")).markers.end
		== doctest::Approx(1.5));
	// marker ↔ events 双向一致。
	expectReject(replaceOnce(kBaseline, "flash = 0.5", "flash = 0.5, boom = 0.6"), "boom");
	expectReject(replaceOnce(kBaseline, "events = {", "events = { boom = { kind = \"light_flash\", "
		"space = \"caster\", offset = { 0.0, 0.0, 0.0 }, color = { 1.0, 1.0, 1.0 }, "
		"intensity = 1.0, range = 1.0, duration = 0.1 },"), "boom");
	// events 可缺省（最小源没有 events）。
	CHECK(accept(kMinimal).events.empty());
	// events 段与事件字段。
	expectReject(replaceOnce(kMinimal, "markers = { release = 0.2, hit = 1.0 },",
		"markers = { release = 0.2, hit = 1.0 }, events = 5,"), "events");
	expectReject(replaceOnce(kBaseline, "intensity = 8.0,", "intensity = 8.0, foo = 1,"), "foo");
	expectReject(replaceOnce(kBaseline, "kind = \"light_flash\"", "kind = \"spark_flash\""),
		"spark_flash");
	expectReject(replaceOnce(kBaseline, "space = \"target\", offset", "space = \"world\", offset"),
		"world");
	expectReject(replaceOnce(kBaseline, "offset = { 0.0, 1.0, 0.0 }", "offset = { 0.0, 1.0 }"),
		"3");
	expectReject(replaceOnce(kBaseline, "color = { 1.0, 0.5, 0.25 }",
		"color = { 1.0, -0.5, 0.25 }"), "color");
	expectReject(replaceOnce(kBaseline, "intensity = 8.0", "intensity = -1.0"), "intensity");
	expectReject(replaceOnce(kBaseline, "range = 6.0", "range = 0.0"), "range");
	expectReject(replaceOnce(kBaseline, "duration = 0.18", "duration = 0.0"), "duration");
}

TEST_CASE("vfx_descriptor：emitter 结构、交叉字段与未知键拒绝") {
	requireMinimal();
	// 数组形态。
	expectReject(replaceOnce(kMinimal, "emitters = {", "emitters = { named = 1,"), "array");
	expectReject("return { format = 1, id = 'x', mode = 'oneshot', duration = 1.0, "
		"markers = { release = 0.0, hit = 1.0 }, emitters = {} }", "at least one");
	expectReject("return { format = 1, id = 'x', mode = 'oneshot', duration = 1.0, "
		"markers = { release = 0.0, hit = 1.0 }, emitters = { 5 } }", "table");
	// id 唯一非空。
	expectReject(replaceOnce(kBaseline, "id = \"e1\",", "id = \"e0\","), "duplicate");
	expectReject(replaceOnce(kMinimal, "id = \"e\",", "id = \"\","), "non-empty");
	// 枚举与交叉字段。
	expectReject(replaceOnce(kMinimal, "space = \"caster\",", "space = \"world\","), "world");
	expectReject(replaceOnce(kMinimal, "shape = \"billboard\",", "shape = \"ribbon\","),
		"ribbon");
	expectReject(replaceOnce(kMinimal, "material = \"spark\",", "material = \"plasma\","),
		"plasma");
	expectReject(replaceOnce(kMinimal, "shape = \"billboard\",", "shape = \"mesh\","), "mesh");
	expectReject(replaceOnce(kMinimal, "shape = \"billboard\",",
		"shape = \"mesh\", mesh = \"proc:cone\","), "proc:cone");
	expectReject(replaceOnce(kMinimal, "shape = \"billboard\",",
		"shape = \"billboard\", mesh = \"proc:shard\","), "only allowed");
	// blend / soft：未知值拒绝；显式值覆盖材质缺省。
	expectReject(replaceOnce(kMinimal, "material = \"spark\",",
		"material = \"spark\", blend = \"multiply\","), "multiply");
	expectReject(replaceOnce(kMinimal, "material = \"spark\",",
		"material = \"spark\", soft = 1,"), "boolean");
	const VfxEmitter overridden = accept(replaceOnce(kMinimal, "material = \"spark\",",
		"material = \"spark\", blend = \"alpha\", soft = true,")).emitters[0];
	CHECK(overridden.blend == VfxBlend::Alpha);
	CHECK(overridden.soft == true);
	// 未知 emitter 键。
	expectReject(replaceOnce(kMinimal, "material = \"spark\",",
		"material = \"spark\", bogus = 1,"), "bogus");
	// 必填块。
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,", ""), "lifetime");
	expectReject(replaceOnce(kMinimal, "speed = 1.0,", ""), "speed");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },", ""), "spread");
	// 没有 overLife 整段的源（overLife 必填）。
	expectReject(R"(
return {
    format = 1, id = "x", mode = "oneshot", duration = 1.0,
    markers = { release = 0.0, hit = 1.0 },
    emitters = {
        {
            id = "e", space = "caster", shape = "billboard", material = "spark",
            lifetime = 0.1, speed = 0.0, spread = { angle = 0.0, radius = 0.0 },
            track = { { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 },
                        scale = { 1.0, 1.0, 1.0 } } },
        },
    },
}
)", "overLife");
	expectReject(replaceOnce(kMinimal,
		"track = { { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } },", ""),
		"track");
}

TEST_CASE("vfx_descriptor：spread/emit/bursts/overLife 值域拒绝") {
	requireMinimal();
	// spread。
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 }",
		"spread = { angle = 30.0, radius = 0.1, foo = 1 }"), "foo");
	expectReject(replaceOnce(kMinimal, "angle = 30.0", "angle = 181.0"), "181");
	expectReject(replaceOnce(kMinimal, "angle = 30.0", "angle = -1.0"), "angle");
	expectReject(replaceOnce(kMinimal, "radius = 0.1", "radius = -0.1"), "radius");
	expectReject(replaceOnce(kMinimal, "radius = 0.1",
		"radius = 0.1, direction = { 0.0, 0.0, 0.0 }"), "non-zero");
	expectReject(replaceOnce(kMinimal, "radius = 0.1", "radius = 0.1, direction = { 0.0, 1.0 }"),
		"3");
	// gravity / drag。
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, gravity = { 0.0, 0.0 },"), "3");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, drag = -0.5,"), "drag");
	// lifetime / speed 非负。
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,", "lifetime = -0.5,"), "lifetime");
	expectReject(replaceOnce(kMinimal, "speed = 1.0,", "speed = -1.0,"), "speed");
	CHECK(accept(replaceOnce(kMinimal, "lifetime = 0.5,", "lifetime = 0.0,"))
		.emitters[0].lifetime.keys[0].v == doctest::Approx(0.0));  // 0 允许
	// emit。
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, emit = { rate = { { t = 0.0, v = 1.0 } }, foo = 1 },"),
		"foo");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, emit = { },"), "rate");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, emit = { rate = { { t = 0.0, v = -1.0 } } },"),
		"rate");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, emit = { rate = { { t = 2.5, v = 1.0 } } },"),
		"2.5");
	// bursts。
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, bursts = 5,"), "bursts");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, bursts = { { at = 0.5, count = 1, foo = 2 } },"),
		"foo");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, bursts = { { at = 0.5, count = 0 } },"), "count");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, bursts = { { at = 0.5, count = 1.5 } },"),
		"integer");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, bursts = { { at = \"nope\", count = 1 } },"),
		"nope");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, bursts = { { at = 2.5, count = 1 } },"), "2.5");
	expectReject(replaceOnce(kMinimal, "spread = { angle = 30.0, radius = 0.1 },",
		"spread = { angle = 30.0, radius = 0.1 }, "
		"bursts = { { at = 1.5, count = 1 }, { at = 0.5, count = 1 } },"), "out of order");
	// overLife。
	expectReject(replaceOnce(kMinimal,
		"size = { { t = 0.0, v = 0.1 }, { t = 1.0, v = 0.01 } },", ""), "size");
	expectReject(replaceOnce(kMinimal,
		"color = { { t = 0.0, v = { 1.0, 1.0, 1.0, 1.0 } }, { t = 1.0, v = { 0.5, 0.5, 0.5, 0.0 } } },",
		""), "color");
	expectReject(replaceOnce(kMinimal, "overLife = {", "overLife = { foo = 1,"), "foo");
	expectReject(replaceOnce(kMinimal, "v = 0.1 },", "v = -0.1 },"), "size");
	expectReject(replaceOnce(kMinimal, "{ 1.0, 1.0, 1.0, 1.0 }", "{ -1.0, 1.0, 1.0, 1.0 }"),
		"rgb");
	expectReject(replaceOnce(kMinimal, "{ 0.5, 0.5, 0.5, 0.0 }", "{ 0.5, 0.5, 0.5, 1.5 }"), "1.5");
	expectReject(replaceOnce(kMinimal, "{ t = 1.0, v = 0.01 }", "{ t = 1.5, v = 0.01 }"),
		"1.5");
}

TEST_CASE("vfx_descriptor：track 字段完整性与时间序") {
	requireMinimal();
	constexpr std::string_view kTrackLine =
		"track = { { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } },";
	// 形态。
	expectReject(replaceOnce(kMinimal, kTrackLine, ""), "track");
	expectReject(replaceOnce(kMinimal, kTrackLine, "track = {},"), "at least 1");
	expectReject(replaceOnce(kMinimal, kTrackLine, "track = 5,"), "array");
	expectReject(replaceOnce(kMinimal,
		"rot = { 0.0, 0.0, 0.0, 1.0 }", "rot = { 0.0, 0.0, 0.0, 1.0 }, foo = 1"), "foo");
	// 字段完整。
	expectReject(replaceOnce(kMinimal, "pos = { 0.0, 0.0, 0.0 }, ", ""), "pos");
	expectReject(replaceOnce(kMinimal, "rot = { 0.0, 0.0, 0.0, 1.0 }, ", ""), "rot");
	expectReject(replaceOnce(kMinimal, "scale = { 1.0, 1.0, 1.0 } } },", "} },"), "scale");
	// 值域。
	expectReject(replaceOnce(kMinimal, "rot = { 0.0, 0.0, 0.0, 1.0 }", "rot = { 0.0, 0.0, 0.0, 0.0 }"),
		"non-zero");
	expectReject(replaceOnce(kMinimal, "scale = { 1.0, 1.0, 1.0 }", "scale = { 1.0, -1.0, 1.0 }"),
		"scale");
	// 时间序 / 越界。
	expectReject(replaceOnce(kMinimal, "t = 0.0, pos", "t = -0.5, pos"), "-0.5");
	expectReject(replaceOnce(kMinimal, kTrackLine,
		"track = { { t = 0.5, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } }, "
		"{ t = 2.5, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } },"),
		"2.5");
	expectReject(replaceOnce(kMinimal, kTrackLine,
		"track = { { t = 0.5, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } }, "
		"{ t = 0.5, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } },"),
		"strictly greater");
	// between 档：字段集互斥、u ∈ [0,1]。
	const std::string betweenBase = replaceOnce(kMinimal, "space = \"caster\",", "space = \"between\",");
	const std::string betweenKey =
		"{ t = 0.0, u = 0.0, offset = { 0.0, 0.0 }, scale = { 1.0, 1.0, 1.0 }, yaw_deg = 0.0 }";
	const std::string betweenTrack = replaceOnce(betweenBase, kTrackLine,
		"track = { " + betweenKey + " },");
	CHECK(accept(betweenTrack).emitters[0].track.kind == VfxTrackKind::Between);
	expectReject(replaceOnce(betweenTrack, "u = 0.0", "u = 1.5"), "u");
	expectReject(replaceOnce(betweenTrack, "yaw_deg = 0.0", ""), "yaw_deg");
	expectReject(replaceOnce(betweenTrack, "offset = { 0.0, 0.0 }, ", ""), "offset");
	expectReject(replaceOnce(betweenTrack, "scale = { 1.0, 1.0, 1.0 }, ", ""), "scale");
	expectReject(replaceOnce(betweenTrack, "u = 0.0", "u = 0.0, pos = { 0.0, 0.0, 0.0 }"), "pos");
	expectReject(replaceOnce(betweenTrack, "u = 0.0", "u = 0.0, rot = { 0.0, 0.0, 0.0, 1.0 }"), "rot");
}

TEST_CASE("vfx_descriptor：曲线严格性（空/乱序/重复/越界/未知键/非有限）") {
	requireMinimal();
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,", "lifetime = {},"), "at least 1");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,", "lifetime = \"x\","), "curve");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 0.0 } },"), "v");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 0.0, v = 1.0, foo = 2 } },"), "foo");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 0.5, v = 1.0 }, { t = 0.5, v = 2.0 } },"), "strictly greater");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 0.5, v = 1.0 }, { t = 0.4, v = 2.0 } },"), "strictly greater");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 2.5, v = 1.0 } },"), "2.5");
	expectReject(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 0.0, v = 0 / 0 } },"), "finite");
	expectReject(replaceOnce(kMinimal,
		"{ t = 0.0, v = { 1.0, 1.0, 1.0, 1.0 } }", "{ t = 0.0, v = { 1.0, 1.0, 1.0 } }"), "4");
	// 单 key = 常量曲线，合法。
	const VfxEmitter constant = accept(replaceOnce(kMinimal, "lifetime = 0.5,",
		"lifetime = { { t = 1.0, v = 0.5 } },")).emitters[0];
	REQUIRE(constant.lifetime.keys.size() == 1u);
	CHECK(constant.lifetime.keys[0].t == doctest::Approx(1.0));
	CHECK(constant.lifetime.keys[0].v == doctest::Approx(0.5));
}

TEST_CASE("vfx_descriptor：错误消息点名路径与键值") {
	requireBaseline();
	auto parseFail = [](std::string_view source) {
		auto result = parseSource(source);
		REQUIRE_FALSE(result.has_value());
		return result.error();
	};
	const std::string unknownTop = parseFail(replaceOnce(kBaseline, "format = 1,",
		"format = 1, bogus = 2,"));
	CHECK(unknownTop.starts_with("test: "));
	CHECK(unknownTop.find("bogus") != std::string::npos);
	const std::string badAngle = parseFail(replaceOnce(kBaseline, "angle = 30.0", "angle = 181.0"));
	CHECK(badAngle.find("emitters[0].spread") != std::string::npos);
	CHECK(badAngle.find("181") != std::string::npos);
	const std::string badBudget = parseFail(replaceOnce(kBaseline, "maxParticles = 300",
		"maxParticles = 40"));
	CHECK(badBudget.find("budget.maxParticles") != std::string::npos);
	CHECK(badBudget.find("40") != std::string::npos);
	CHECK(badBudget.find("55") != std::string::npos);
	const std::string badMarker = parseFail(replaceOnce(kBaseline, "release = 0.25",
		"release = 2.5"));
	CHECK(badMarker.find("markers.release") != std::string::npos);
	CHECK(badMarker.find("2.5") != std::string::npos);
	const std::string dupId = parseFail(replaceOnce(kBaseline, "id = \"e1\",", "id = \"e0\","));
	CHECK(dupId.find("emitters[1].id") != std::string::npos);
	CHECK(dupId.find("e0") != std::string::npos);
}

TEST_CASE("vfx_descriptor：标量/vec4 曲线采样（端点夹取 + 段内线性）") {
	VfxScalarCurve curve;
	curve.keys = {{0.0, 10.0}, {2.0, 30.0}, {4.0, 0.0}};
	// 阳性锚点先回读自证：夹具是我以为的那三个 key。
	REQUIRE(curve.keys.size() == 3u);
	CHECK(curve.keys[1].t == 2.0);
	CHECK(curve.keys[1].v == 30.0);
	CHECK(evalVfxScalar(curve, -1.0) == doctest::Approx(10.0));  // 端点夹取（不外推）
	CHECK(evalVfxScalar(curve, 0.0) == doctest::Approx(10.0));
	CHECK(evalVfxScalar(curve, 1.0) == doctest::Approx(20.0));   // 段内中点
	CHECK(evalVfxScalar(curve, 2.0) == doctest::Approx(30.0));
	CHECK(evalVfxScalar(curve, 3.0) == doctest::Approx(15.0));   // 30 → 0 的中点
	CHECK(evalVfxScalar(curve, 4.0) == doctest::Approx(0.0));
	CHECK(evalVfxScalar(curve, 9.0) == doctest::Approx(0.0));    // 末 key 之后夹取

	VfxScalarCurve single;
	single.keys = {{1.5, 7.0}};
	CHECK(evalVfxScalar(single, -3.0) == doctest::Approx(7.0));
	CHECK(evalVfxScalar(single, 99.0) == doctest::Approx(7.0));

	VfxVec4Curve colors;
	colors.keys = {{0.0, {10.0, 20.0, 30.0, 40.0}}, {2.0, {30.0, 20.0, 10.0, 0.0}}};
	REQUIRE(colors.keys.size() == 2u);
	CHECK(colors.keys[1].v.w == 0.0);
	expectVec(evalVfxVec4(colors, -1.0), glm::dvec4{10.0, 20.0, 30.0, 40.0});
	expectVec(evalVfxVec4(colors, 1.0), glm::dvec4{20.0, 20.0, 20.0, 20.0});
	expectVec(evalVfxVec4(colors, 5.0), glm::dvec4{30.0, 20.0, 10.0, 0.0});
}

TEST_CASE("vfx_descriptor：时间采样 clamp vs loop vs overLife") {
	constexpr double kDuration = 1.2;
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, -1.0, kDuration, false)
		== doctest::Approx(0.0));
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, 0.5, kDuration, false)
		== doctest::Approx(0.5));
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, 2.0, kDuration, false)
		== doctest::Approx(1.2));  // oneshot 保留端点
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, 2.5, kDuration, true)
		== doctest::Approx(0.1));  // 2.5 - 2×1.2
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, -0.1, kDuration, true)
		== doctest::Approx(1.1));  // 负数回卷
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, 1.2, kDuration, true)
		== doctest::Approx(0.0));  // 恰在时长上 = 回卷到 0
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, 0.5, 0.0, false)
		== doctest::Approx(0.0));  // 无时长兜底
	CHECK(vfxSampleTime(VfxTimeDomain::EffectTime, 0.5, -1.0, true)
		== doctest::Approx(0.0));
	// overLife 恒夹 [0,1]，与 loop 无关。
	CHECK(vfxSampleTime(VfxTimeDomain::OverLife, -3.0, kDuration, false)
		== doctest::Approx(0.0));
	CHECK(vfxSampleTime(VfxTimeDomain::OverLife, 0.25, kDuration, false)
		== doctest::Approx(0.25));
	CHECK(vfxSampleTime(VfxTimeDomain::OverLife, 7.0, kDuration, false)
		== doctest::Approx(1.0));
	CHECK(vfxSampleTime(VfxTimeDomain::OverLife, 7.0, kDuration, true)
		== doctest::Approx(1.0));
}

TEST_CASE("vfx_descriptor：四元数最短弧 slerp（q 与 -q 等价、跨 ±180）") {
	const glm::dquat identity{1.0, 0.0, 0.0, 0.0};
	const glm::dquat q180z{0.0, 0.0, 0.0, 1.0};  // 180° 绕 Z
	// 阳性锚点：输入确实是单位四元数。
	REQUIRE(std::abs(glm::dot(identity, identity) - 1.0) < 1e-15);
	REQUIRE(std::abs(glm::dot(q180z, q180z) - 1.0) < 1e-15);
	// 0° → 180° 的中点 = 90°：(cos45, 0, 0, sin45)。
	expectQuat(vfxSlerp(identity, q180z, 0.5),
		glm::dquat{std::sqrt(0.5), 0.0, 0.0, std::sqrt(0.5)});
	// q 与 -q 是同一旋转：非 180° 间隔时把终点取反，插值结果不变（不翻符号会绕远路）。
	const glm::dquat q90z{std::sqrt(0.5), 0.0, 0.0, std::sqrt(0.5)};
	expectQuat(vfxSlerp(identity, q90z, 0.5), glm::dquat{std::cos(std::numbers::pi / 8.0), 0.0,
		0.0, std::sin(std::numbers::pi / 8.0)});
	expectQuat(vfxSlerp(identity, -q90z, 0.5), vfxSlerp(identity, q90z, 0.5));
	// 跨 ±180：170° → -170° 的中点是 180°（绕 Y），不是 0°。
	const double half170 = 85.0 * std::numbers::pi / 180.0;
	const glm::dquat q170{std::cos(half170), 0.0, std::sin(half170), 0.0};
	const glm::dquat qMinus170{std::cos(half170), 0.0, -std::sin(half170), 0.0};
	expectQuat(vfxSlerp(q170, qMinus170, 0.5), glm::dquat{0.0, 0.0, 1.0, 0.0});
	expectQuat(vfxSlerp(q170, -qMinus170, 0.5), vfxSlerp(q170, qMinus170, 0.5));
	// 非单位输入先归一化。
	expectQuat(vfxSlerp(2.0 * identity, 3.0 * q180z, 0.5),
		glm::dquat{std::sqrt(0.5), 0.0, 0.0, std::sqrt(0.5)});
	// 零四元数兜底 = 单位（不把 NaN 带出去）。
	expectQuat(vfxSlerp(glm::dquat{0.0, 0.0, 0.0, 0.0}, identity, 0.5), identity);
	// 端点。
	expectQuat(vfxSlerp(identity, q180z, 0.0), identity);
	expectQuat(vfxSlerp(identity, q180z, 1.0), q180z);
}

TEST_CASE("vfx_descriptor：yaw 最短路径插值") {
	CHECK(vfxLerpYawDeg(170.0, -170.0, 0.5) == doctest::Approx(180.0));  // 跨 ±180 不绕远路
	CHECK(vfxLerpYawDeg(10.0, 350.0, 0.5) == doctest::Approx(0.0));
	CHECK(vfxLerpYawDeg(350.0, 10.0, 0.25) == doctest::Approx(355.0));
	CHECK(vfxLerpYawDeg(-30.0, 90.0, 0.5) == doctest::Approx(30.0));
	CHECK(vfxLerpYawDeg(0.0, 180.0, 0.5) == doctest::Approx(90.0));  // 恰 180 取正向
	CHECK(vfxLerpYawDeg(45.0, 135.0, 0.0) == doctest::Approx(45.0));
	CHECK(vfxLerpYawDeg(45.0, 135.0, 1.0) == doctest::Approx(135.0));
}

TEST_CASE("vfx_descriptor：轨迹采样逐分量（transform/between、loop 回卷夹首 key）") {
	VfxTrack track;
	track.kind = VfxTrackKind::Transform;
	track.transform = {
		VfxTransformKey{0.0, glm::dvec3{0.0}, glm::dquat{1.0, 0.0, 0.0, 0.0}, glm::dvec3{1.0}},
		VfxTransformKey{2.0, glm::dvec3{2.0, 4.0, 6.0}, glm::dquat{0.0, 0.0, 0.0, 1.0},
			glm::dvec3{3.0}},
	};
	// 阳性锚点先回读自证。
	REQUIRE(track.transform.size() == 2u);
	REQUIRE(track.transform[1].t == 2.0);
	REQUIRE(track.transform[1].pos.y == 4.0);
	const VfxTransformSample mid = sampleVfxTransformTrack(track, 1.0, 2.0, false);
	expectVec(mid.pos, glm::dvec3{1.0, 2.0, 3.0});
	expectQuat(mid.rot, glm::dquat{std::sqrt(0.5), 0.0, 0.0, std::sqrt(0.5)});
	expectVec(mid.scale, glm::dvec3{2.0});
	// oneshot 夹取两端。
	expectVec(sampleVfxTransformTrack(track, -1.0, 2.0, false).pos, glm::dvec3{0.0});
	expectVec(sampleVfxTransformTrack(track, 5.0, 2.0, false).pos, glm::dvec3{2.0, 4.0, 6.0});
	// loop 回卷：3.0 → 1.0，与上面的中点逐位同。
	const VfxTransformSample wrapped = sampleVfxTransformTrack(track, 3.0, 2.0, true);
	expectVec(wrapped.pos, mid.pos);
	expectQuat(wrapped.rot, mid.rot);
	expectVec(wrapped.scale, mid.scale);
	// loop 回卷后 track 不覆盖 0 点：夹到首 key（不是外推/回绕到末 key）。
	VfxTrack late;
	late.kind = VfxTrackKind::Transform;
	late.transform = {
		VfxTransformKey{1.0, glm::dvec3{10.0, 0.0, 0.0}, glm::dquat{1.0, 0.0, 0.0, 0.0},
			glm::dvec3{1.0}},
		VfxTransformKey{2.0, glm::dvec3{20.0, 0.0, 0.0}, glm::dquat{1.0, 0.0, 0.0, 0.0},
			glm::dvec3{1.0}},
	};
	expectVec(sampleVfxTransformTrack(late, 0.5, 2.0, true).pos, glm::dvec3{10.0, 0.0, 0.0});

	// between 档：u/offset/scale 线性，yaw 最短路径。
	VfxTrack between;
	between.kind = VfxTrackKind::Between;
	between.between = {
		VfxBetweenKey{0.0, 0.0, glm::dvec2{0.0}, glm::dvec3{1.0}, 170.0},
		VfxBetweenKey{2.0, 1.0, glm::dvec2{4.0, 2.0}, glm::dvec3{3.0}, -170.0},
	};
	REQUIRE(between.between.size() == 2u);
	REQUIRE(between.between[1].yawDeg == -170.0);
	const VfxBetweenSample bMid = sampleVfxBetweenTrack(between, 1.0, 2.0, false);
	CHECK(bMid.u == doctest::Approx(0.5));
	expectVec(bMid.offset, glm::dvec2{2.0, 1.0});
	expectVec(bMid.scale, glm::dvec3{2.0});
	CHECK(bMid.yawDeg == doctest::Approx(180.0));  // 170 → -170 的中点
	// oneshot 末端。
	const VfxBetweenSample bEnd = sampleVfxBetweenTrack(between, 5.0, 2.0, false);
	CHECK(bEnd.u == doctest::Approx(1.0));
	expectVec(bEnd.offset, glm::dvec2{4.0, 2.0});
	CHECK(bEnd.yawDeg == doctest::Approx(-170.0));
	// loop 回卷：2.5 → 0.5（alpha 0.25）：u=.25 / offset(1,.5) / scale 1.5 / yaw 175。
	const VfxBetweenSample bWrapped = sampleVfxBetweenTrack(between, 2.5, 2.0, true);
	CHECK(bWrapped.u == doctest::Approx(0.25));
	expectVec(bWrapped.offset, glm::dvec2{1.0, 0.5});
	expectVec(bWrapped.scale, glm::dvec3{1.5});
	CHECK(bWrapped.yawDeg == doctest::Approx(175.0));
}

TEST_CASE("vfx_descriptor：文件入口 id 对账与读失败点名") {
	const std::filesystem::path dir =
		std::filesystem::temp_directory_path() / "kdx_vfx_descriptor_test";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir);
	constexpr std::string_view kSource = R"(
return {
    format = 1, id = "demo", mode = "oneshot", duration = 1.0,
    markers = { release = 0.0, hit = 1.0 },
    emitters = { { id = "e", space = "caster", shape = "billboard", material = "spark",
        lifetime = 0.1, speed = 0.0, spread = { angle = 0.0, radius = 0.0 },
        overLife = { size = { { t = 0.0, v = 0.1 } }, color = { { t = 0.0, v = { 1.0, 1.0, 1.0, 1.0 } } } },
        track = { { t = 0.0, pos = { 0.0, 0.0, 0.0 }, rot = { 0.0, 0.0, 0.0, 1.0 }, scale = { 1.0, 1.0, 1.0 } } } } },
}
)";
	const auto writeFile = [&dir](std::string_view name, std::string_view text) {
		std::ofstream out{dir / std::string(name)};
		out << text;
	};
	writeFile("demo.kdx.lua", kSource);
	const auto ok = loadVfxDescriptorFile((dir / "demo.kdx.lua").string());
	REQUIRE(ok.has_value());
	CHECK(ok->id == "demo");
	// id 与文件名基名不一致：点名两边。
	writeFile("other.kdx.lua", kSource);
	const auto mismatch = loadVfxDescriptorFile((dir / "other.kdx.lua").string());
	REQUIRE_FALSE(mismatch.has_value());
	CHECK(mismatch.error().find("other") != std::string::npos);
	CHECK(mismatch.error().find("demo") != std::string::npos);
	// 文件不存在：点名路径。
	const auto missing = loadVfxDescriptorFile((dir / "missing.kdx.lua").string());
	REQUIRE_FALSE(missing.has_value());
	CHECK(missing.error().find("missing.kdx.lua") != std::string::npos);
	std::filesystem::remove_all(dir);
}

TEST_CASE("vfx_descriptor：真导出产物夹具（fireball / ice_spike）装载与关键读数") {
	const std::filesystem::path dir{KDX_VFX_FIXTURE_DIR};
	// fireball：5 个 emitter；markers 0.2/0.6/1.2；projectile 是 between、13 个 track key。
	const auto fireball = loadVfxDescriptorFile((dir / "fireball.kdx.lua").string());
	REQUIRE_MESSAGE(fireball.has_value(), "fireball fixture must load: "
		<< (fireball.has_value() ? std::string{} : fireball.error()));
	CHECK(fireball->id == "fireball");
	CHECK(fireball->mode == VfxMode::OneShot);
	CHECK(fireball->duration == doctest::Approx(1.2));
	CHECK(fireball->maxParticles == 1200);
	CHECK(fireball->markers.release == doctest::Approx(0.2));
	CHECK(fireball->markers.hit == doctest::Approx(0.6));
	CHECK(fireball->markers.end == doctest::Approx(1.2));
	REQUIRE(fireball->emitters.size() == 5u);
	CHECK(fireball->emitters[0].id == "cast_spark");
	CHECK(fireball->emitters[1].id == "projectile");
	CHECK(fireball->emitters[2].id == "impact_burst");
	CHECK(fireball->emitters[3].id == "impact_core");
	CHECK(fireball->emitters[4].id == "impact_smoke");
	REQUIRE(fireball->emitters[1].space == VfxSpace::Between);
	CHECK(fireball->emitters[1].track.kind == VfxTrackKind::Between);
	REQUIRE(fireball->emitters[1].track.between.size() == 13u);
	CHECK(fireball->emitters[1].track.between.front().t
		== doctest::Approx(0.2).epsilon(1e-4));
	CHECK(fireball->emitters[1].track.between.front().u == doctest::Approx(0.0));
	CHECK(fireball->emitters[1].track.between.back().t
		== doctest::Approx(0.6).epsilon(1e-4));
	CHECK(fireball->emitters[1].track.between.back().u == doctest::Approx(1.0));
	// 抛物线弧：起 1.16 → 末 1.00（中段应高于两端）。
	CHECK(fireball->emitters[1].track.between.front().offset.y == doctest::Approx(1.16));
	CHECK(fireball->emitters[1].track.between.back().offset.y == doctest::Approx(1.0));
	double peakOffsetY = 0.0;
	for (const VfxBetweenKey& key : fireball->emitters[1].track.between)
		peakOffsetY = key.offset.y > peakOffsetY ? key.offset.y : peakOffsetY;
	CHECK(peakOffsetY > 1.30);
	CHECK(peakOffsetY < 1.32);
	CHECK(fireball->emitters[0].track.transform.size() == 7u);
	CHECK(fireball->emitters[2].track.transform.size() == 1u);
	CHECK(fireball->emitters[3].track.transform.size() == 1u);
	CHECK(fireball->emitters[4].track.transform.size() == 6u);
	REQUIRE(fireball->events.contains("hit"));
	CHECK(fireball->events.at("hit").kind == VfxEventKind::LightFlash);
	CHECK(fireball->events.at("hit").space == VfxSpace::Target);
	CHECK(fireball->events.at("hit").range == doctest::Approx(6.0));
	CHECK(fireball->events.at("hit").at == doctest::Approx(0.6));  // = markers.hit
	// 真产物采样：release(0.2) 时 projectile 还在 u=0；hit(0.6) 时到达 u=1。
	const VfxBetweenSample atRelease = sampleVfxBetweenTrack(fireball->emitters[1].track,
		fireball->markers.release, fireball->duration, false);
	CHECK(atRelease.u == doctest::Approx(0.0));
	CHECK(atRelease.offset.y == doctest::Approx(1.16));
	const VfxBetweenSample atHit = sampleVfxBetweenTrack(fireball->emitters[1].track,
		fireball->markers.hit, fireball->duration, false);
	CHECK(atHit.u == doctest::Approx(1.0));
	CHECK(atHit.offset.y == doctest::Approx(1.0));

	// ice_spike：5 个 emitter；markers 0.2/0.5/1.0；mesh 档 + 缺省 blend/soft 落地。
	const auto ice = loadVfxDescriptorFile((dir / "ice_spike.kdx.lua").string());
	REQUIRE_MESSAGE(ice.has_value(), "ice_spike fixture must load: "
		<< (ice.has_value() ? std::string{} : ice.error()));
	CHECK(ice->id == "ice_spike");
	CHECK(ice->duration == doctest::Approx(1.0));
	CHECK(ice->markers.release == doctest::Approx(0.2));
	CHECK(ice->markers.hit == doctest::Approx(0.5));
	CHECK(ice->markers.end == doctest::Approx(1.0));
	REQUIRE(ice->emitters.size() == 5u);
	CHECK(ice->emitters[0].id == "frost_gather");
	CHECK(ice->emitters[1].id == "ice_shards");
	CHECK(ice->emitters[1].shape == VfxShape::Mesh);
	CHECK(ice->emitters[1].mesh.has_value());
	CHECK(ice->emitters[1].material == VfxMaterial::IceCrystal);
	CHECK(ice->emitters[1].blend == VfxBlend::Alpha);
	CHECK(ice->emitters[1].soft == false);
	CHECK(ice->emitters[3].id == "frost_burst");
	CHECK(ice->emitters[3].material == VfxMaterial::FrostMist);
	CHECK(ice->emitters[3].soft == true);
	CHECK(ice->emitters[4].id == "frost_mist");
	CHECK(ice->emitters[4].emitRate.has_value());
	CHECK(ice->emitters[4].lifetime.keys.size() == 5u);
	CHECK(ice->emitters[4].lifetime.keys.front().v == doctest::Approx(0.45));
	CHECK(ice->emitters[4].lifetime.keys.back().v == doctest::Approx(0.0));
	CHECK(ice->emitters[4].track.transform.size() == 2u);
	REQUIRE(ice->events.contains("hit"));
	CHECK(ice->events.at("hit").kind == VfxEventKind::LightFlash);
	CHECK(ice->events.at("hit").at == doctest::Approx(0.5));  // = markers.hit
}

}  // namespace Knodax
