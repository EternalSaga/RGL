module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>             // 值类型与 glm::length（import 不传递）
#include <filesystem>             // loop 用例的临时目录（STL_GMF_EXCEPTIONS 允许）
#include <fstream>                // 读夹具 / 写临时副本
#include <sstream>                // 读整份夹具文本

/**
 * test_vfx_runtime —— VFX 时间轴运行时（vfx_runtime，rlscene，零设备）的判据。
 *
 * ## 被测
 *
 * `rgl/scene/vfx_runtime.cppm`（接口）+ 两个分区：`:timeline`（区间积分 / burst 跨越 /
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
 */

export module test_vfx_runtime;

import rlstd;
import vfx_runtime;
import vfx_descriptor;
import vfx_particles_types_generated;
import vfx_pool_contract;

namespace RGL {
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
std::filesystem::path fixtureDir() { return std::filesystem::path{RGL_VFX_FIXTURE_DIR}; }

/** 把夹具文本里的 oneshot 换成 loop 的临时副本目录（真 loader 路径，只改一个值）。 */
std::filesystem::path makeLoopFixtureDir() {
	std::ifstream in{fixtureDir() / "fireball.rgl.lua"};
	REQUIRE(in.good());
	std::ostringstream text;
	text << in.rdbuf();
	std::string source = text.str();
	const std::string needle = "mode = \"oneshot\"";
	const auto at = source.find(needle);
	REQUIRE(at != std::string::npos);
	source.replace(at, needle.size(), "mode = \"loop\"");
	const std::filesystem::path dir = std::filesystem::temp_directory_path()
		/ "rgl_test_vfx_runtime_loop";
	std::filesystem::create_directories(dir);
	std::ofstream out{dir / "fireball.rgl.lua"};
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
	CHECK(bad.error().find("no_such_effect.rgl.lua") != std::string::npos);
	CHECK(runtime.activeInstanceCount() == 0);
	CHECK(runtime.findDescriptor("no_such_effect") == nullptr);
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

}  // namespace RGL
