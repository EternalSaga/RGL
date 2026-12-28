module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>             // 值类型与 glm::length（import 不传递）
#include <filesystem>             // loop 用例的临时目录（STL_GMF_EXCEPTIONS 允许）
#include <fstream>                // 读夹具 / 写临时副本
#include <limits>                 // 非法倍速（NaN）用例
#include <sstream>                // 读整份夹具文本

/**
 * test_vfx_runtime —— VFX 时间轴运行时（vfx_runtime，kdxscene，零设备）的判据。
 *
 * ## 被测
 *
 * `kdx/base/vfx_runtime.cppm`（接口）+ 两个分区：`:timeline`（区间积分 / burst 跨越 /
 * 仿射合成 / LUT 烘焙 / 枚举映射 / 种子）与 `:impl`（实例 / 槽位 / 表 / 每帧推进）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * - 发射计数：期望 = **测试内独立的数值积分**（中点法，对分段线性函数精确）+ 描述符里
 *   burst 的**精确和**，不调用运行时的积分函数；
 * - 变换：手算闭式（t=0.2 的 track 首 key 读自夹具：cast_spark pos=(0,1.16,0.26)、
 *   projectile u=0/offset.y=1.16；t=0.6 的 between 末 key u=1/offset.y=1.0），yaw 90° 的
 *   旋转手算 (x,y,z)→(z,y,−x)；
 * - LUT：对照 `evalVfxScalar` / `evalVfxVec4` 在 x=i/15 的读数（采样规则 = 公开契约本身）；
 * - 槽位/世代：结构不变量（区间不重叠、复用后世代递增）+ 两次运行的逐字段比较。
 *
 * 身份映射假设：新运行时上第一个实例的 emitter e 占表槽 e（槽分配器最小号优先）。用例先按
 * spreadAngleDeg/speed 自证该假设成立，再按下标对 LUT。
 *
 * ## 变异红线（改哪一行 → 哪条用例红）
 *
 * - M1 丢小数余数（`er.pending` 不累加 / 直接 `uint32_t(expected)`）：总发射数偏离闭式
 *   ⟹「固定 dt 总发射 = 闭式」与「变 dt 与固定 dt 同量」红。
 * - M2 burst 重复触发（判据从 `at > prev` 改成 `at >= prev`）：命中帧之后下一帧再发一次
 *   ⟹「burst 只在跨越帧发一次」红。
 * - M3 between 合成漏减渲染原点（`composeEmitterAffine` 的 `c3` 不减 `renderOrigin`）
 *   ⟹「between 在 release/hit 的世界变换」红（用例特意用非零原点）。
 * - M4 LUT x 错位（x 用 i/N 而不是 i/(N−1)）：末采样 x≠1 ⟹「LUT 与采样器逐点一致」红。
 * - M5 实例结束不换代（release 不递增 generation）：旧粒子世代仍匹配
 *   ⟹「复用后世代递增」红。
 * - M6 marker/事件重复触发（跨越判据边界松开，例如 `at >= prev`）：release/hit 重复
 *   ⟹「marker 跨越各恰好一次」红。
 * - M7 skip 不补发事件 / 从 0 重放 / 不立即回收：hit 缺、release 重复或活动数非零
 *   ⟹「skip 补发 hit 恰好一次且立即回收」红。
 * - M8 暂停不冻结有效 dt：暂停帧 dtSeconds≠0 或仍有发射/事件
 *   ⟹「暂停冻结展示时钟」红。
 * - M9 倍速未乘进有效 dt / 未写 output.dtSeconds：总发射与末端采样偏离
 *   ⟹「2× 与 1× 同效果时间一致」红。
 * - M10 light_flash 位置漏转 yaw / between 不按 u 插值 ⟹「闪光位置闭式」红。
 * - M11 stop/clear 走 skip 路径补发事件 ⟹「取消零事件」红。
 */

export module test_vfx_runtime;

import kdxstd;
import vfx_runtime;
import vfx_descriptor;
import vfx_particles_types_generated;
import vfx_pool_contract;

namespace Knodax {
namespace {

/** 锚点：caster 原点 + yaw、target 缺省在 (+3,0,+4)。 */
VfxAnchors makeAnchors(glm::dvec3 caster = glm::dvec3{0.0},
	glm::dvec3 target = glm::dvec3{3.0, 0.0, 4.0}, double casterYawDeg = 0.0) {
	return VfxAnchors{
		.caster = VfxAnchor{.position = caster, .yawDeg = casterYawDeg},
		.target = VfxAnchor{.position = target, .yawDeg = 0.0},
	};
}

/** 推一帧并返回输出（span 有效期到下次 update ⟹ 用例逐帧消费）。 */
const VfxFrameOutput& step(VfxRuntime& runtime, double dt,
	glm::dvec3 origin = glm::dvec3{0.0}) {
	runtime.update(VfxFrameUpdate{.dtSeconds = dt, .renderOrigin = origin});
	return runtime.output();
}

/** 本帧生成粒子总数。 */
uint64_t frameTotal(const VfxFrameOutput& out) {
	uint64_t total = 0;
	for (const VfxSpawnCommand& cmd : out.spawnCommands)
		total += cmd.count;
	return total;
}

/** 每帧都核对的结构不变量（容量红线）。 */
void checkCaps(const VfxFrameOutput& out) {
	CHECK(out.spawnCommands.size() <= kVfxMaxSpawnCommands);
	CHECK(out.emitterCount <= kVfxMaxEmitters);
	CHECK(out.lutValidCount <= kVfxLutMaxKeys);
	CHECK(out.emitters.size() == out.emitterCount);
	CHECK(out.lut.size() == out.lutValidCount);
	for (const VfxSpawnCommand& cmd : out.spawnCommands) {
		CHECK(cmd.count > 0);
		CHECK(cmd.dstSlotBase + cmd.count <= kVfxMaxParticles);
		CHECK(cmd.emitterIndex < out.emitterCount);
	}
}

/**
 * 测试内独立的 rate 积分 oracle：中点法，对分段线性函数**精确**（不调用运行时的积分）。
 * @param curve rate 曲线
 * @param t0    起点
 * @param t1    终点
 * @return 积分值
 */
double numericIntegral(const VfxScalarCurve& curve, double t0, double t1) {
	constexpr int kSteps = 20000;
	const double h = (t1 - t0) / static_cast<double>(kSteps);
	double sum = 0.0;
	for (int i = 0; i < kSteps; ++i)
		sum += evalVfxScalar(curve, t0 + (static_cast<double>(i) + 0.5) * h);
	return sum * h;
}

/** 一份描述符一个周期的期望发射数（rate 积分 + burst 和）。 */
double expectedPerCycle(const VfxDescriptor& descriptor) {
	double total = 0.0;
	for (const VfxEmitter& emitter : descriptor.emitters) {
		if (emitter.emitRate)
			total += numericIntegral(*emitter.emitRate, 0.0, descriptor.duration);
		for (const VfxBurst& burst : emitter.bursts)
			total += static_cast<double>(burst.count);
	}
	return total;
}

/** 夹具目录。 */
std::filesystem::path fixtureDir() { return std::filesystem::path{KDX_VFX_FIXTURE_DIR}; }

/** 统计某 marker 事件条数。 */
size_t countMarker(const VfxEvents& events, std::string_view name) {
	size_t n = 0;
	for (const VfxMarkerEvent& m : events.markers)
		if (m.marker == name)
			++n;
	return n;
}

/** 按 marker 名查一条 light_flash 事件（缺失 = nullptr）。 */
const VfxLightFlashEvent* findFlash(const VfxEvents& events, std::string_view marker) {
	for (const VfxLightFlashEvent& f : events.lightFlashes)
		if (f.marker == marker)
			return &f;
	return nullptr;
}

/** 临时 flash 探针夹具：三枚 light_flash（caster/target/between）各一枚事件。 */
std::filesystem::path makeFlashProbeFixtureDir() {
	const std::filesystem::path dir = std::filesystem::temp_directory_path()
		/ "kdx_test_vfx_runtime_flash_probe";
	std::filesystem::create_directories(dir);
	std::ofstream out{dir / "flash_probe.kdx.lua"};
	REQUIRE(out.good());
	out << R"(return {
    format = 1,
    id = "flash_probe",
    mode = "oneshot",
    duration = 1.0,
    budget = { maxParticles = 32 },
    markers = {
        release = 0.1,
        hit = 0.5,
        ["end"] = 1.0,
        caster_flash = 0.2,
        target_flash = 0.4,
        path_flash = 0.6,
    },
    events = {
        caster_flash = { kind = "light_flash", space = "caster", offset = { 1.0, 0.0, 0.0 },
                         color = { 1.0, 0.0, 0.0 }, intensity = 1.0, range = 2.0, duration = 0.1 },
        target_flash = { kind = "light_flash", space = "target", offset = { 0.0, 1.0, 2.0 },
                         color = { 0.0, 1.0, 0.0 }, intensity = 2.0, range = 3.0, duration = 0.2 },
        path_flash = { kind = "light_flash", space = "between", offset = { 0.0, 0.0, 0.0 },
                       color = { 0.0, 0.0, 1.0 }, intensity = 3.0, range = 4.0, duration = 0.3 },
    },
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
	return dir;
}

/** 把夹具文本里的 oneshot 换成 loop 的临时副本目录（真 loader 路径，只改一个值）。 */
std::filesystem::path makeLoopFixtureDir() {
	std::ifstream in{fixtureDir() / "fireball.kdx.lua"};
	REQUIRE(in.good());
	std::ostringstream text;
	text << in.rdbuf();
	std::string source = text.str();
	const std::string needle = "mode = \"oneshot\"";
	const auto at = source.find(needle);
	REQUIRE(at != std::string::npos);
	source.replace(at, needle.size(), "mode = \"loop\"");
	const std::filesystem::path dir = std::filesystem::temp_directory_path()
		/ "kdx_test_vfx_runtime_loop";
	std::filesystem::create_directories(dir);
	std::ofstream out{dir / "fireball.kdx.lua"};
	REQUIRE(out.good());
	out << source;
	return dir;
}

}  // namespace

TEST_CASE("vfx_runtime：真夹具装载 + 固定 dt 总发射 = 闭式（不多不少）") {
	VfxRuntime runtime{fixtureDir().string()};
	const auto handle = runtime.play("fireball", makeAnchors());
	REQUIRE_MESSAGE(handle.has_value(),
		"fireball 必须能起播放：" << (handle.has_value() ? std::string{} : handle.error()));
	const VfxDescriptor* descriptor = runtime.findDescriptor("fireball");
	REQUIRE(descriptor != nullptr);
	CHECK(descriptor->id == "fireball");
	uint64_t total = 0;
	for (int frame = 0; frame < 72; ++frame) {  // 72 × 1/60 = 1.2 s = duration
		const VfxFrameOutput& out = step(runtime, 1.0 / 60.0);
		checkCaps(out);
		total += frameTotal(out);
	}
	const double expected = expectedPerCycle(*descriptor);
	// 每 emitter 的小数余数最多吞掉 <1 颗 ⟹ 容差 = emitter 数。
	const double slack = static_cast<double>(descriptor->emitters.size());
	CHECK(static_cast<double>(total) >= expected - slack);
	CHECK(static_cast<double>(total) <= expected + slack);
	CHECK(*handle > 0);
}

TEST_CASE("vfx_runtime：变 dt（细步）与固定 dt 的总发射同量（余数不丢不多）") {
	VfxRuntime fixed{fixtureDir().string()};
	VfxRuntime varying{fixtureDir().string()};
	REQUIRE(fixed.play("fireball", makeAnchors()).has_value());
	REQUIRE(varying.play("fireball", makeAnchors()).has_value());
	uint64_t totalVarying = 0;
	constexpr double kDts[] = {0.003, 0.011, 0.0007, 0.02, 0.004};
	double elapsed = 0.0;
	size_t i = 0;
	while (elapsed < 1.2 - 1e-12) {
		const double dt = std::min(kDts[i % std::size(kDts)], 1.2 - elapsed);
		totalVarying += frameTotal(step(varying, dt));
		elapsed += dt;
		++i;
	}
	uint64_t totalFixed = 0;
	for (int frame = 0; frame < 72; ++frame)
		totalFixed += frameTotal(step(fixed, 1.0 / 60.0));
	// 两侧各带 <emitter 数 的余数误差；互相比较容差取 20（远小于任何一条 rate 的总量级）。
	CHECK(totalVarying + 20 >= totalFixed);
	CHECK(totalVarying <= totalFixed + 20);
}

TEST_CASE("vfx_runtime：burst 只在跨越帧发一次（命中点 140+12）") {
	VfxRuntime runtime{fixtureDir().string()};
	REQUIRE(runtime.play("fireball", makeAnchors()).has_value());
	uint64_t hitFrameTotal = 0;
	uint64_t nextFrameTotal = 0;
	bool sawBurstCommand = false;
	for (int frame = 0; frame < 72; ++frame) {
		const VfxFrameOutput& out = step(runtime, 0.1);
		if (frame == 5) {  // 时间窗 (0.5, 0.6] 跨过 hit = 0.6
			hitFrameTotal = frameTotal(out);
			for (const VfxSpawnCommand& cmd : out.spawnCommands)
				if (cmd.count == 140)
					sawBurstCommand = true;
		}
		if (frame == 6)
			nextFrameTotal = frameTotal(out);
	}
	CHECK(sawBurstCommand);       // impact_burst 一次发满 140
	CHECK(hitFrameTotal >= 152);   // 140 + 12 + 当帧 rate
	CHECK(nextFrameTotal < 152);   // 不重复触发（变异 M2：下一帧会再发 152）
}

TEST_CASE("vfx_runtime：between 在飞行段的两次世界变换（减渲染原点）") {
	VfxRuntime runtime{fixtureDir().string()};
	const glm::dvec3 origin{10.0, 0.0, 20.0};
	REQUIRE(runtime.play("fireball", makeAnchors()).has_value());
	// 前向 = target − caster = (3,0,4) ⟹ 水平 yaw 的 cos/sin = 4/5 / 3/5：
	// 基列 c0 = (cos,0,−sin) = (0.8,0,−0.6)、c2 = (sin,0,cos) = (0.6,0,0.8)。
	// t=0.3 的 between key（夹具读数）：u=0.25、offset=(0,1.28875) ⟹
	// caster + (3,0,4)×0.25 + (0,1.28875,0) = (0.75, 1.28875, 1.0)。
	const VfxFrameOutput& first = step(runtime, 0.3, origin);
	uint32_t firstMatches = 0;
	for (const VfxSpawnCommand& cmd : first.spawnCommands) {
		if (std::abs(cmd.c3.x + 9.25) > 1e-4 || std::abs(cmd.c3.y - 1.28875) > 1e-4
			|| std::abs(cmd.c3.z + 19.0) > 1e-4)
			continue;
		++firstMatches;
		CHECK(cmd.c3.w == doctest::Approx(1.0));
		CHECK(cmd.c0.x == doctest::Approx(0.8));
		CHECK(cmd.c0.z == doctest::Approx(-0.6));
		CHECK(cmd.c1.y == doctest::Approx(1.0));
		CHECK(cmd.c2.x == doctest::Approx(0.6));
		CHECK(cmd.c2.z == doctest::Approx(0.8));
	}
	CHECK(firstMatches == 1);
	// t=0.5 的 key：u=0.75、offset=(0,1.20875) ⟹ (2.25, 1.20875, 3.0) − origin。
	const VfxFrameOutput& second = step(runtime, 0.2, origin);
	uint32_t secondMatches = 0;
	for (const VfxSpawnCommand& cmd : second.spawnCommands) {
		if (std::abs(cmd.c3.x + 7.75) > 1e-4 || std::abs(cmd.c3.y - 1.20875) > 1e-4
			|| std::abs(cmd.c3.z + 17.0) > 1e-4)
			continue;
		++secondMatches;
	}
	CHECK(secondMatches == 1);
}

TEST_CASE("vfx_runtime：caster 发射器按锚点 yaw 旋转 + 本地轨迹平移") {
	VfxRuntime runtime{fixtureDir().string()};
	const glm::dvec3 origin{1.0, 2.0, 3.0};
	REQUIRE(runtime.play("fireball", makeAnchors({0.0, 0.0, 0.0}, {3.0, 0.0, 4.0}, 90.0))
		.has_value());
	const VfxFrameOutput& out = step(runtime, 0.2, origin);
	// cast_spark 在 t=0.2 的 track key = pos(0,1.16,0.26)、rot=identity、scale=1（夹具读数）。
	// yaw 90°：(x,y,z) → (z,y,−x) ⟹ world = (0.26,1.16,0) − origin = (−0.74,−0.84,−3)。
	uint32_t matches = 0;
	for (const VfxSpawnCommand& cmd : out.spawnCommands) {
		if (std::abs(cmd.c3.x + 0.74) > 1e-4 || std::abs(cmd.c3.y + 0.84) > 1e-4
			|| std::abs(cmd.c3.z + 3.0) > 1e-4)
			continue;
		++matches;
		CHECK(cmd.c0.x == doctest::Approx(0.0).epsilon(1e-5));
		CHECK(cmd.c0.z == doctest::Approx(-1.0));
		CHECK(cmd.c1.y == doctest::Approx(1.0));
		CHECK(cmd.c2.x == doctest::Approx(1.0));
		CHECK(cmd.c2.z == doctest::Approx(0.0).epsilon(1e-5));
	}
	CHECK(matches == 1);
}

TEST_CASE("vfx_runtime：LUT 与采样器逐点一致（端点/中点/x 单调）") {
	VfxRuntime runtime{fixtureDir().string()};
	REQUIRE(runtime.play("fireball", makeAnchors()).has_value());
	const VfxDescriptor* descriptor = runtime.findDescriptor("fireball");
	REQUIRE(descriptor != nullptr);
	const VfxFrameOutput& out = step(runtime, 0.1);
	REQUIRE(out.emitterCount >= descriptor->emitters.size());
	for (size_t e = 0; e < descriptor->emitters.size(); ++e) {
		const VfxEmitterGpu& entry = out.emitters[e];
		// 身份映射自证：表槽 e 的 spread 角度与描述符同序（分配器最小号优先）。
		CHECK(entry.spreadAngleDeg
			== doctest::Approx(static_cast<float>(descriptor->emitters[e].spread.angle)));
		CHECK(entry.sizeLutCount == kVfxLutSamples);
		CHECK(entry.colorLutCount == kVfxLutSamples);
		CHECK(entry.spinLutCount
			== (descriptor->emitters[e].overLife.spin ? kVfxLutSamples : 0u));
		CHECK(entry.baseSize == doctest::Approx(1.0f));
		CHECK(entry.pad0 == 0u);
		for (uint32_t i = 0; i < kVfxLutSamples; ++i) {
			const double x = static_cast<double>(i) / static_cast<double>(kVfxLutSamples - 1u);
			const VfxLutKey& sizeKey = out.lut[entry.sizeLutOffset + i];
			CHECK(sizeKey.x == doctest::Approx(static_cast<float>(x)));
			CHECK(sizeKey.v.x == doctest::Approx(static_cast<float>(
				evalVfxScalar(descriptor->emitters[e].overLife.size, x))));
			const VfxLutKey& colorKey = out.lut[entry.colorLutOffset + i];
			const glm::dvec4 color = evalVfxVec4(descriptor->emitters[e].overLife.color, x);
			CHECK(colorKey.v.x == doctest::Approx(static_cast<float>(color.x)));
			CHECK(colorKey.v.y == doctest::Approx(static_cast<float>(color.y)));
			CHECK(colorKey.v.z == doctest::Approx(static_cast<float>(color.z)));
			CHECK(colorKey.v.w == doctest::Approx(static_cast<float>(color.w)));
			if (entry.spinLutCount == kVfxLutSamples)
				CHECK(out.lut[entry.spinLutOffset + i].v.x == doctest::Approx(
					static_cast<float>(evalVfxScalar(
						*descriptor->emitters[e].overLife.spin, x))));
		}
		// 端点/中点：x 序列恰好覆盖 [0,1]（变异 M4：i/N 时末点 ≠ 1）。
		CHECK(out.lut[entry.sizeLutOffset].x == doctest::Approx(0.0f));
		CHECK(out.lut[entry.sizeLutOffset + kVfxLutSamples - 1u].x == doctest::Approx(1.0f));
	}
}

TEST_CASE("vfx_runtime：材质/形状/标志位映射到 shader 常量（ice_spike 的 mesh 档）") {
	VfxRuntime runtime{fixtureDir().string()};
	REQUIRE(runtime.play("ice_spike", makeAnchors()).has_value());
	const VfxDescriptor* descriptor = runtime.findDescriptor("ice_spike");
	REQUIRE(descriptor != nullptr);
	const VfxFrameOutput& out = step(runtime, 0.1);
	for (size_t e = 0; e < descriptor->emitters.size(); ++e) {
		const VfxEmitter& src = descriptor->emitters[e];
		const VfxEmitterGpu& entry = out.emitters[e];
		CHECK(entry.shape == (src.shape == VfxShape::Mesh ? kVfxShapeShard
			: kVfxShapeBillboard));
		if (src.material == VfxMaterial::IceCrystal)
			CHECK(entry.material == kVfxMaterialIceCrystal);
		if (src.material == VfxMaterial::FrostMist)
			CHECK(entry.material == kVfxMaterialFrostMist);
		const uint32_t expectedFlags = (src.soft ? kVfxEmitterFlagSoft : 0u)
			| (src.blend == VfxBlend::Alpha ? kVfxEmitterFlagAlphaBlend : 0u);
		CHECK(entry.flags == expectedFlags);
	}
}

TEST_CASE("vfx_runtime：实例区间不重叠；结束后复用且世代递增") {
	VfxRuntime runtime{fixtureDir().string()};
	const auto h0 = runtime.play("fireball", makeAnchors());
	const auto h1 = runtime.play("fireball", makeAnchors());
	REQUIRE(h0.has_value());
	REQUIRE(h1.has_value());
	const VfxFrameOutput& first = step(runtime, 1.0 / 60.0);
	REQUIRE(first.drawBatches.size() == 2);
	CHECK(first.drawBatches[0].taskBase == 0);
	CHECK(first.drawBatches[0].particleCount == 1200);
	CHECK(first.drawBatches[1].taskBase == 1200);
	CHECK(first.drawBatches[1].particleCount == 1200);
	const uint32_t generationBefore = first.emitters[0].generation;
	CHECK(runtime.stop(*h0));
	CHECK_FALSE(runtime.isPlaying(*h0));
	// 回收即换代：旧粒子即使还带 alive 位也与 emitter 表失配（draw 不再画它们）。
	const VfxFrameOutput& afterStop = step(runtime, 1.0 / 60.0);
	CHECK(afterStop.emitters[0].generation != generationBefore);
	const auto h2 = runtime.play("fireball", makeAnchors());
	REQUIRE(h2.has_value());
	const VfxFrameOutput& second = step(runtime, 1.0 / 60.0);
	REQUIRE(second.drawBatches.size() == 2);
	// 实例序 = 播放序：h1 仍在 1200 起，h2 复用空出的 [0,1200)。
	CHECK(second.drawBatches[0].taskBase == 1200);
	CHECK(second.drawBatches[1].taskBase == 0);
	// 回收一次 + 复用一次 = 恰好 +2（变异 M5：release 不换代则只 +1）。
	CHECK(second.emitters[0].generation == generationBefore + 2);
}

TEST_CASE("vfx_runtime：同输入序列 → 同输出（逐字段）") {
	VfxRuntime a{fixtureDir().string()};
	VfxRuntime b{fixtureDir().string()};
	REQUIRE(a.play("fireball", makeAnchors()).has_value());
	REQUIRE(b.play("fireball", makeAnchors()).has_value());
	for (int frame = 0; frame < 30; ++frame) {
		const VfxFrameOutput& oa = step(a, 0.017, {1.0, 0.0, 2.0});
		const std::vector<VfxSpawnCommand> copyA{oa.spawnCommands.begin(),
			oa.spawnCommands.end()};
		const uint32_t emitterCountA = oa.emitterCount;
		const VfxFrameOutput& ob = step(b, 0.017, {1.0, 0.0, 2.0});
		REQUIRE(copyA.size() == ob.spawnCommands.size());
		for (size_t i = 0; i < copyA.size(); ++i) {
			CHECK(copyA[i].dstSlotBase == ob.spawnCommands[i].dstSlotBase);
			CHECK(copyA[i].count == ob.spawnCommands[i].count);
			CHECK(copyA[i].emitterIndex == ob.spawnCommands[i].emitterIndex);
			CHECK(copyA[i].seed == ob.spawnCommands[i].seed);
			CHECK(copyA[i].c3.x == doctest::Approx(ob.spawnCommands[i].c3.x));
			CHECK(copyA[i].c3.y == doctest::Approx(ob.spawnCommands[i].c3.y));
			CHECK(copyA[i].c3.z == doctest::Approx(ob.spawnCommands[i].c3.z));
		}
		REQUIRE(emitterCountA == ob.emitterCount);
		for (uint32_t slot = 0; slot < emitterCountA; ++slot) {
			CHECK(oa.emitters[slot].generation == ob.emitters[slot].generation);
			CHECK(oa.emitters[slot].speed == ob.emitters[slot].speed);
			CHECK(oa.emitters[slot].flags == ob.emitters[slot].flags);
		}
	}
}

TEST_CASE("vfx_runtime：oneshot 到时长后自动回收") {
	VfxRuntime runtime{fixtureDir().string()};
	const auto handle = runtime.play("fireball", makeAnchors());
	REQUIRE(handle.has_value());
	for (int frame = 0; frame < 73; ++frame)
		step(runtime, 1.0 / 60.0);
	CHECK(runtime.activeInstanceCount() == 0);
	CHECK_FALSE(runtime.isPlaying(*handle));
	const VfxFrameOutput& out = step(runtime, 1.0 / 60.0);
	CHECK(out.drawBatches.empty());
	CHECK(out.spawnCommands.empty());
}

TEST_CASE("vfx_runtime：loop 按 duration 回卷（两圈 = 两倍发射）") {
	const std::filesystem::path dir = makeLoopFixtureDir();
	VfxRuntime runtime{dir.string()};
	const auto handle = runtime.play("fireball", makeAnchors());
	REQUIRE(handle.has_value());
	const VfxDescriptor* descriptor = runtime.findDescriptor("fireball");
	REQUIRE(descriptor != nullptr);
	CHECK(descriptor->mode == VfxMode::Loop);
	uint64_t total = 0;
	for (int frame = 0; frame < 144; ++frame)  // 144 × 1/60 = 2.4 s = 两圈
		total += frameTotal(step(runtime, 1.0 / 60.0));
	const double expected = 2.0 * expectedPerCycle(*descriptor);
	CHECK(runtime.isPlaying(*handle));  // loop 不结束
	CHECK(std::abs(static_cast<double>(total) - expected)
		<= 2.0 * static_cast<double>(descriptor->emitters.size()) + 1.0);
	std::filesystem::remove_all(dir);
}

TEST_CASE("vfx_runtime：未知 id 显式报错（点名 id 与路径），不静默回落") {
	VfxRuntime runtime{fixtureDir().string()};
	const auto bad = runtime.play("no_such_effect", makeAnchors());
	REQUIRE_FALSE(bad.has_value());
	CHECK(bad.error().find("no_such_effect") != std::string::npos);
	CHECK(bad.error().find("no_such_effect.kdx.lua") != std::string::npos);
	CHECK(runtime.activeInstanceCount() == 0);
	CHECK(runtime.findDescriptor("no_such_effect") == nullptr);
}

TEST_CASE("vfx_runtime：marker 跨越各恰好一次 + light_flash 事件内容（drain 即清空）") {
	VfxRuntime runtime{fixtureDir().string()};
	REQUIRE(runtime.play("fireball", makeAnchors()).has_value());
	for (int frame = 0; frame < 14; ++frame)
		step(runtime, 0.1);  // 1.4 s > duration 1.2 s
	const VfxEvents events = runtime.drainEvents();
	REQUIRE(events.markers.size() == 3u);
	CHECK(countMarker(events, "release") == 1);
	CHECK(countMarker(events, "hit") == 1);
	CHECK(countMarker(events, "end") == 1);
	CHECK(events.markers[0].marker == "release");
	CHECK(events.markers[0].atSeconds == doctest::Approx(0.2));
	CHECK(events.markers[0].position.x == doctest::Approx(0.0));  // release = caster (0,0,0)
	CHECK(events.markers[0].position.z == doctest::Approx(0.0));
	CHECK(events.markers[1].marker == "hit");
	CHECK(events.markers[1].atSeconds == doctest::Approx(0.6));
	CHECK(events.markers[1].position.x == doctest::Approx(3.0));  // hit = target (3,0,4)
	CHECK(events.markers[1].position.z == doctest::Approx(4.0));
	CHECK(events.markers[2].marker == "end");
	CHECK(events.markers[2].atSeconds == doctest::Approx(1.2));
	CHECK(events.markers[2].position.x == doctest::Approx(3.0));  // end = target
	REQUIRE(events.lightFlashes.size() == 1u);
	const VfxLightFlashEvent& flash = events.lightFlashes.front();
	CHECK(flash.marker == "hit");
	CHECK(flash.id == "fireball");
	// 夹具：target 锚点 (3,0,4) + offset (0,1,0)（yaw 0）= (3,1,4)。
	CHECK(flash.position.x == doctest::Approx(3.0));
	CHECK(flash.position.y == doctest::Approx(1.0));
	CHECK(flash.position.z == doctest::Approx(4.0));
	CHECK(flash.color.x == doctest::Approx(1.0));
	CHECK(flash.color.y == doctest::Approx(0.55));
	CHECK(flash.color.z == doctest::Approx(0.25));
	CHECK(flash.intensity == doctest::Approx(8.0));
	CHECK(flash.range == doctest::Approx(6.0));
	CHECK(flash.duration == doctest::Approx(0.18));
	// drain 取走即清空。
	const VfxEvents second = runtime.drainEvents();
	CHECK(second.markers.empty());
	CHECK(second.lightFlashes.empty());
}

TEST_CASE("vfx_runtime：暂停冻结展示时钟（dt=0、零发射零事件），恢复后总发射不变") {
	VfxRuntime pausedRt{fixtureDir().string()};
	VfxRuntime refRt{fixtureDir().string()};
	REQUIRE(pausedRt.play("fireball", makeAnchors()).has_value());
	REQUIRE(refRt.play("fireball", makeAnchors()).has_value());
	uint64_t pausedTotal = 0;
	uint64_t refTotal = 0;
	for (int i = 0; i < 3; ++i) {  // t = 0.3：release(0.2) 已跨越
		pausedTotal += frameTotal(step(pausedRt, 0.1));
		refTotal += frameTotal(step(refRt, 0.1));
	}
	const VfxEvents beforePause = pausedRt.drainEvents();
	CHECK(countMarker(beforePause, "release") == 1);
	CHECK(beforePause.lightFlashes.empty());
	pausedRt.setPaused(true);
	CHECK(pausedRt.paused());
	for (int i = 0; i < 10; ++i) {
		const VfxFrameOutput& out = step(pausedRt, 0.1);
		CHECK(out.dtSeconds == 0.0f);
		CHECK(out.spawnCommands.empty());
	}
	const VfxEvents duringPause = pausedRt.drainEvents();
	CHECK(duringPause.markers.empty());
	CHECK(duringPause.lightFlashes.empty());
	CHECK(pausedRt.activeInstanceCount() == 1);
	CHECK(pausedRt.isPlaying(1));  // 首实例句柄 = 1（构造后第一次 play）
	pausedRt.setPaused(false);
	CHECK_FALSE(pausedRt.paused());
	for (int i = 0; i < 12; ++i) {
		pausedTotal += frameTotal(step(pausedRt, 0.1));
		refTotal += frameTotal(step(refRt, 0.1));
	}
	// 暂停帧零有效时间 ⟹ 与不暂停的参考运行总发射逐颗一致。
	CHECK(pausedTotal == refTotal);
	const VfxEvents afterPause = pausedRt.drainEvents();
	CHECK(countMarker(afterPause, "release") == 0);  // 暂停前已发过，不重发
	CHECK(countMarker(afterPause, "hit") == 1);
	CHECK(countMarker(afterPause, "end") == 1);
	CHECK(afterPause.lightFlashes.size() == 1u);
}

TEST_CASE("vfx_runtime：倍速时钟（2× 与 1× 同效果时间一致；非法倍速拒绝）") {
	VfxRuntime slow{fixtureDir().string()};
	VfxRuntime fast{fixtureDir().string()};
	REQUIRE(slow.play("fireball", makeAnchors()).has_value());
	REQUIRE(fast.play("fireball", makeAnchors()).has_value());
	const auto badNeg = fast.setTimeScale(-0.5);
	REQUIRE_FALSE(badNeg.has_value());
	CHECK(badNeg.error().find("time scale") != std::string::npos);
	const auto badNan = fast.setTimeScale(std::numeric_limits<double>::quiet_NaN());
	REQUIRE_FALSE(badNan.has_value());
	CHECK(badNan.error().find("time scale") != std::string::npos);
	CHECK(fast.timeScale() == doctest::Approx(1.0));  // 非法值不夹取、不改旧值
	REQUIRE(fast.setTimeScale(2.0).has_value());
	CHECK(fast.timeScale() == doctest::Approx(2.0));

	uint64_t slowTotal = 0;
	uint64_t fastTotal = 0;
	// 两侧有效展示 dt 都是 0.1（slow 1×0.1；fast 2×0.05），12 帧 = 1.2 s = duration。
	for (int i = 0; i < 12; ++i) {
		slowTotal += frameTotal(step(slow, 0.1));
		const VfxFrameOutput& out = step(fast, 0.05);
		CHECK(out.dtSeconds == doctest::Approx(0.1f).epsilon(1e-5));
		fastTotal += frameTotal(out);
	}
	CHECK(fastTotal == slowTotal);
	const VfxFrameOutput& slowEnd = slow.output();
	const VfxFrameOutput& fastEnd = fast.output();
	REQUIRE(slowEnd.emitterCount == fastEnd.emitterCount);
	for (uint32_t slot = 0; slot < slowEnd.emitterCount; ++slot) {
		CHECK(slowEnd.emitters[slot].speed == doctest::Approx(fastEnd.emitters[slot].speed));
		CHECK(slowEnd.emitters[slot].lifetime
			== doctest::Approx(fastEnd.emitters[slot].lifetime));
	}
	const VfxEvents slowEvents = slow.drainEvents();
	const VfxEvents fastEvents = fast.drainEvents();
	for (const char* name : {"release", "hit", "end"}) {
		CHECK(countMarker(slowEvents, name) == 1);
		CHECK(countMarker(fastEvents, name) == 1);
	}
	CHECK(slowEvents.lightFlashes.size() == 1u);
	CHECK(fastEvents.lightFlashes.size() == 1u);

	// 倍速 0 = 冻结（允许值，与暂停等价但不改 paused 标志）。
	VfxRuntime zero{fixtureDir().string()};
	REQUIRE(zero.play("fireball", makeAnchors()).has_value());
	REQUIRE(zero.setTimeScale(0.0).has_value());
	const VfxFrameOutput& frozen = step(zero, 0.1);
	CHECK(frozen.dtSeconds == 0.0f);
	CHECK(frozen.spawnCommands.empty());
	CHECK(zero.drainEvents().markers.empty());
	CHECK(zero.activeInstanceCount() == 1);
}

TEST_CASE("vfx_runtime：skip 补发未跨越事件后立即回收；loop skip 不发事件") {
	VfxRuntime runtime{fixtureDir().string()};
	const auto handle = runtime.play("fireball", makeAnchors());
	REQUIRE(handle.has_value());
	step(runtime, 0.1);
	step(runtime, 0.1);  // t = 0.2：release 已跨越
	const VfxEvents before = runtime.drainEvents();
	CHECK(countMarker(before, "release") == 1);
	CHECK(countMarker(before, "hit") == 0);
	CHECK(runtime.skip(*handle));
	CHECK(runtime.activeInstanceCount() == 0);
	CHECK_FALSE(runtime.isPlaying(*handle));
	CHECK_FALSE(runtime.skip(*handle));  // 已回收，旧句柄不复活
	const VfxEvents after = runtime.drainEvents();
	CHECK(countMarker(after, "release") == 0);  // 已跨越的不重发
	CHECK(countMarker(after, "hit") == 1);
	CHECK(countMarker(after, "end") == 1);
	REQUIRE(after.lightFlashes.size() == 1u);
	CHECK(after.lightFlashes[0].marker == "hit");
	CHECK(after.lightFlashes[0].position.x == doctest::Approx(3.0));
	CHECK(after.lightFlashes[0].position.y == doctest::Approx(1.0));
	CHECK(after.lightFlashes[0].position.z == doctest::Approx(4.0));
	const VfxFrameOutput& out = step(runtime, 0.1);
	CHECK(out.drawBatches.empty());
	CHECK(out.spawnCommands.empty());

	// loop：skip = stop，节点事件不发（不补发 hit）。
	const std::filesystem::path dir = makeLoopFixtureDir();
	VfxRuntime loopRt{dir.string()};
	const auto loopHandle = loopRt.play("fireball", makeAnchors());
	REQUIRE(loopHandle.has_value());
	step(loopRt, 0.1);  // 先取走正常 update 产生的事件，只盯 skip 自身是否补发
	(void)loopRt.drainEvents();
	CHECK(loopRt.skip(*loopHandle));
	CHECK(loopRt.activeInstanceCount() == 0);
	const VfxEvents loopEvents = loopRt.drainEvents();
	CHECK(loopEvents.markers.empty());
	CHECK(loopEvents.lightFlashes.empty());
	std::filesystem::remove_all(dir);
}

TEST_CASE("vfx_runtime：stop/clear 不补发事件（取消零事件）") {
	VfxRuntime runtime{fixtureDir().string()};
	const auto handle = runtime.play("fireball", makeAnchors());
	REQUIRE(handle.has_value());
	step(runtime, 0.1);  // 未到 release
	CHECK(runtime.stop(*handle));
	step(runtime, 0.1);
	const VfxEvents stopped = runtime.drainEvents();
	CHECK(stopped.markers.empty());
	CHECK(stopped.lightFlashes.empty());
	// stop 不吞已经生成的事件。
	const auto h2 = runtime.play("fireball", makeAnchors());
	REQUIRE(h2.has_value());
	step(runtime, 0.3);  // release 已发
	CHECK(runtime.stop(*h2));
	const VfxEvents kept = runtime.drainEvents();
	CHECK(countMarker(kept, "release") == 1);
	CHECK(countMarker(kept, "hit") == 0);
	CHECK(kept.lightFlashes.empty());
	// clear 也清掉未取事件。
	const auto h3 = runtime.play("fireball", makeAnchors());
	REQUIRE(h3.has_value());
	step(runtime, 0.3);
	runtime.clear();
	const VfxEvents cleared = runtime.drainEvents();
	CHECK(cleared.markers.empty());
	CHECK(cleared.lightFlashes.empty());
	CHECK(runtime.activeInstanceCount() == 0);
}

TEST_CASE("vfx_runtime：light_flash 世界位置 = 锚点 + yaw 旋转 offset（between 沿连线插值）") {
	const std::filesystem::path dir = makeFlashProbeFixtureDir();
	VfxRuntime runtime{dir.string()};
	VfxAnchors anchors;
	anchors.caster = VfxAnchor{.position = {1.0, 2.0, 3.0}, .yawDeg = 90.0};
	anchors.target = VfxAnchor{.position = {1.0, 2.0, 7.0}, .yawDeg = 90.0};
	REQUIRE(runtime.play("flash_probe", anchors).has_value());
	for (int i = 0; i < 7; ++i)
		step(runtime, 0.1);  // 0.7 s：三枚事件（0.2/0.4/0.6）全过
	const VfxEvents events = runtime.drainEvents();
	REQUIRE(events.lightFlashes.size() == 3u);
	const VfxLightFlashEvent* caster = findFlash(events, "caster_flash");
	const VfxLightFlashEvent* target = findFlash(events, "target_flash");
	const VfxLightFlashEvent* path = findFlash(events, "path_flash");
	REQUIRE(caster != nullptr);
	REQUIRE(target != nullptr);
	REQUIRE(path != nullptr);
	// yaw 90°：(x,y,z) → (z,y,−x)。
	// caster (1,2,3) + rot(1,0,0) = (1,2,3) + (0,0,-1) = (1,2,2)。
	CHECK(caster->position.x == doctest::Approx(1.0));
	CHECK(caster->position.y == doctest::Approx(2.0));
	CHECK(caster->position.z == doctest::Approx(2.0));
	// target (1,2,7) + rot(0,1,2) = (1,2,7) + (2,1,0) = (3,3,7)。
	CHECK(target->position.x == doctest::Approx(3.0));
	CHECK(target->position.y == doctest::Approx(3.0));
	CHECK(target->position.z == doctest::Approx(7.0));
	// between at=0.6 u=0.6：caster + (target−caster)×0.6 = (1,2,5.4)。
	CHECK(path->position.x == doctest::Approx(1.0));
	CHECK(path->position.y == doctest::Approx(2.0));
	CHECK(path->position.z == doctest::Approx(5.4));
	// 字段原样带出。
	CHECK(target->color.y == doctest::Approx(1.0));
	CHECK(target->intensity == doctest::Approx(2.0));
	CHECK(target->range == doctest::Approx(3.0));
	CHECK(target->duration == doctest::Approx(0.2));
	std::filesystem::remove_all(dir);
}

TEST_CASE("vfx_runtime：loop 每周期重复 marker 与 light_flash") {
	const std::filesystem::path dir = makeLoopFixtureDir();
	VfxRuntime runtime{dir.string()};
	const auto handle = runtime.play("fireball", makeAnchors());
	REQUIRE(handle.has_value());
	for (int frame = 0; frame < 144; ++frame)  // 2.4 s = 两圈
		step(runtime, 1.0 / 60.0);
	const VfxEvents events = runtime.drainEvents();
	CHECK(countMarker(events, "release") == 2);
	CHECK(countMarker(events, "hit") == 2);
	CHECK(countMarker(events, "end") == 2);
	CHECK(events.lightFlashes.size() == 2u);
	CHECK(runtime.isPlaying(*handle));
	std::filesystem::remove_all(dir);
}

TEST_CASE("vfx_runtime：粒子池耗尽显式拒绝（不越界、不静默；区间互不重叠）") {
	VfxRuntime runtime{fixtureDir().string()};
	uint32_t played = 0;
	while (true) {
		const auto handle = runtime.play("fireball", makeAnchors());
		if (!handle.has_value()) {
			CHECK(handle.error().find("粒子池耗尽") != std::string::npos);
			break;
		}
		++played;
		REQUIRE(played < 100);  // 防死循环（容量回归时这里先红）
	}
	CHECK(played == kVfxMaxParticles / 1200);
	const VfxFrameOutput& out = step(runtime, 1.0 / 60.0);
	checkCaps(out);
	std::vector<VfxDrawBatch> batches{out.drawBatches.begin(), out.drawBatches.end()};
	std::sort(batches.begin(), batches.end(),
		[](const VfxDrawBatch& a, const VfxDrawBatch& b) { return a.taskBase < b.taskBase; });
	REQUIRE(batches.size() == played);
	for (size_t i = 1; i < batches.size(); ++i)
		CHECK(batches[i - 1].taskBase + batches[i - 1].particleCount <= batches[i].taskBase);
}

}  // namespace Knodax
