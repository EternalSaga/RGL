module;
/**
 * test_scene_param_mirror —— S5 最后一刀：hot 参数 → 运行时镜像的唯一映射表
 *
 * 两条半边缺一不可：① 目录里每条 hot 参数都必须有映射（漏一条 = 启动期/测试红）；
 * ② 逐字段用**非默认**值写入并读回（默认值相等 = 假绿，映射写成 no-op 也会过）。
 */
#include <doctest/doctest.h>
export module test_scene_param_mirror;

import kdxstd;
import render_graph_features;
import scene_param_mirror;
import scene_context;
import runtime_config;

namespace Knodax {

TEST_CASE("S5 镜像：目录全部 hot 参数有映射，非默认值逐字段读回") {
	const auto catalog = builtinFeatureCatalog();
	size_t hotCount = 0;
	for (const auto& schema : catalog.nodeParams)
		for (const auto& param : schema.params)
			if (param.effect == RgParamEffect::hot) {
				++hotCount;
				CHECK(isHotParamMapped(schema.node, param.name));
			}
	CHECK(hotCount == 19);  // 目录新增 hot 参数而映射没加 → 上面必红；这里是数量锚点

	SceneEnv env;
	SsrTuning tuning;
	WaterTuning water;
	applyHotParam("aa", RgParamValue{.name = "temporal.feedback", .number = 0.027}, env, tuning,
		water);
	applyHotParam("aa", RgParamValue{.name = "temporal.jitter_scale", .number = 2.5}, env, tuning,
		water);
	applyHotParam("aa", RgParamValue{.name = "temporal.base_space", .boolean = false}, env, tuning,
		water);
	applyHotParam("aa", RgParamValue{.name = "temporal.reprojection", .boolean = false},
		env, tuning, water);
	applyHotParam("ao", RgParamValue{.name = "strength", .number = 0.37}, env, tuning, water);
	applyHotParam("ssr", RgParamValue{.name = "max_distance_radii", .number = 0.83}, env, tuning,
		water);
	applyHotParam("ssr", RgParamValue{.name = "thickness_px", .number = 17.0}, env, tuning, water);
	applyHotParam("ssr", RgParamValue{.name = "bias_px", .number = 0.21}, env, tuning, water);
	applyHotParam("ssr", RgParamValue{.name = "blur_scale", .number = 3.5}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "level", .number = 1.75}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "waveScale", .number = 2.5}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "waveSpeed", .number = 3.5}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "normalStrength", .number = 0.75}, env, tuning,
		water);
	applyHotParam("water", RgParamValue{.name = "refraction", .number = 0.05}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "absorptionDistance", .number = 2.25}, env, tuning,
		water);
	applyHotParam("water", RgParamValue{.name = "f0", .number = 0.11}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "depthScale", .number = 5.5}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "foamDepth", .number = 0.45}, env, tuning, water);
	applyHotParam("water", RgParamValue{.name = "foamStrength", .number = 0.85}, env, tuning,
		water);

	CHECK(env.taaFeedback == doctest::Approx(0.027f));
	CHECK(env.taaJitterScale == doctest::Approx(2.5f));
	CHECK_FALSE(env.taaBaseSpace);
	CHECK_FALSE(env.taaReprojection);
	CHECK(env.aoStrength == doctest::Approx(0.37f));
	CHECK(tuning.maxDistanceRadii == doctest::Approx(0.83f));
	CHECK(tuning.thicknessPx == doctest::Approx(17.0f));
	CHECK(tuning.biasPx == doctest::Approx(0.21f));
	CHECK(tuning.blurScale == doctest::Approx(3.5f));
	CHECK(water.level == doctest::Approx(1.75f));
	CHECK(water.waveScale == doctest::Approx(2.5f));
	CHECK(water.waveSpeed == doctest::Approx(3.5f));
	CHECK(water.normalStrength == doctest::Approx(0.75f));
	CHECK(water.refraction == doctest::Approx(0.05f));
	CHECK(water.absorptionDistance == doctest::Approx(2.25f));
	CHECK(water.f0 == doctest::Approx(0.11f));
	CHECK(water.depthScale == doctest::Approx(5.5f));
	CHECK(water.foamDepth == doctest::Approx(0.45f));
	CHECK(water.foamStrength == doctest::Approx(0.85f));
}

TEST_CASE("S5 镜像 9b：未知 hot 参数响亮拒绝，不静默 no-op") {
	SceneEnv env;
	SsrTuning tuning;
	WaterTuning water;
	CHECK_FALSE(isHotParamMapped("aa", "no.such.param"));
	CHECK_THROWS(applyHotParam("aa", RgParamValue{.name = "no.such.param", .number = 1.0},
		env, tuning, water));
	CHECK(env.taaFeedback == doctest::Approx(0.01f));  // 拒绝不改字段
}

TEST_CASE("MaterialEpoch 生产者：water 值变化才 bump，非材质与同值不误触") {
	SceneEnv env;
	SsrTuning tuning;
	WaterTuning water;
	MaterialEpoch epoch;
	CHECK(epoch.value == 0u);

	// water.* 改变水面外观 ⟹ 值变了才 bump（返回 changed=true）。
	CHECK(applyHotParam("water", RgParamValue{.name = "level", .number = 1.75}, env, tuning,
		water, &epoch));
	CHECK(water.level == doctest::Approx(1.75f));
	CHECK(epoch.value == 1u);

	// 同值重复 apply：字段不动、修订号不推进（不误触）。
	CHECK_FALSE(applyHotParam("water", RgParamValue{.name = "level", .number = 1.75}, env,
		tuning, water, &epoch));
	CHECK(epoch.value == 1u);

	// 非材质外观参数（ao/ssr/aa）值变了也不推进材质修订号。
	CHECK(applyHotParam("ao", RgParamValue{.name = "strength", .number = 0.37}, env, tuning,
		water, &epoch));
	CHECK(epoch.value == 1u);
	CHECK(applyHotParam("ssr", RgParamValue{.name = "bias_px", .number = 0.21}, env, tuning,
		water, &epoch));
	CHECK(epoch.value == 1u);

	// water 的另一枚：从默认值出发同值不 bump，变了 bump。
	water.f0 = 0.02f;
	CHECK_FALSE(applyHotParam("water", RgParamValue{.name = "f0", .number = 0.02}, env, tuning,
		water, &epoch));
	CHECK(epoch.value == 1u);
	CHECK(applyHotParam("water", RgParamValue{.name = "f0", .number = 0.11}, env, tuning,
		water, &epoch));
	CHECK(epoch.value == 2u);
}

}  // namespace Knodax
