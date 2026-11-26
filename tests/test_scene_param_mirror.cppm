module;
/**
 * test_scene_param_mirror —— S5 最后一刀：hot 参数 → 运行时镜像的唯一映射表
 *
 * 两条半边缺一不可：① 目录里每条 hot 参数都必须有映射（漏一条 = 启动期/测试红）；
 * ② 逐字段用**非默认**值写入并读回（默认值相等 = 假绿，映射写成 no-op 也会过）。
 */
#include <doctest/doctest.h>
export module test_scene_param_mirror;

import rlstd;
import render_graph_features;
import scene_param_mirror;
import scene_context;
import runtime_config;

namespace RGL {

TEST_CASE("S5 镜像 9：目录全部 hot 参数有映射，非默认值逐字段读回") {
	const auto catalog = builtinFeatureCatalog();
	size_t hotCount = 0;
	for (const auto& schema : catalog.nodeParams)
		for (const auto& param : schema.params)
			if (param.effect == RgParamEffect::hot) {
				++hotCount;
				CHECK(isHotParamMapped(schema.node, param.name));
			}
	CHECK(hotCount == 9);  // 目录新增 hot 参数而映射没加 → 上面必红；这里是数量锚点

	SceneEnv env;
	SsrTuning tuning;
	applyHotParam("aa", RgParamValue{.name = "temporal.feedback", .number = 0.027}, env, tuning);
	applyHotParam("aa", RgParamValue{.name = "temporal.jitter_scale", .number = 2.5}, env, tuning);
	applyHotParam("aa", RgParamValue{.name = "temporal.base_space", .boolean = false}, env, tuning);
	applyHotParam("aa", RgParamValue{.name = "temporal.reprojection", .boolean = false},
		env, tuning);
	applyHotParam("ao", RgParamValue{.name = "strength", .number = 0.37}, env, tuning);
	applyHotParam("ssr", RgParamValue{.name = "max_distance_radii", .number = 0.83}, env, tuning);
	applyHotParam("ssr", RgParamValue{.name = "thickness_px", .number = 17.0}, env, tuning);
	applyHotParam("ssr", RgParamValue{.name = "bias_px", .number = 0.21}, env, tuning);
	applyHotParam("ssr", RgParamValue{.name = "blur_scale", .number = 3.5}, env, tuning);

	CHECK(env.taaFeedback == doctest::Approx(0.027f));
	CHECK(env.taaJitterScale == doctest::Approx(2.5f));
	CHECK_FALSE(env.taaBaseSpace);
	CHECK_FALSE(env.taaReprojection);
	CHECK(env.aoStrength == doctest::Approx(0.37f));
	CHECK(tuning.maxDistanceRadii == doctest::Approx(0.83f));
	CHECK(tuning.thicknessPx == doctest::Approx(17.0f));
	CHECK(tuning.biasPx == doctest::Approx(0.21f));
	CHECK(tuning.blurScale == doctest::Approx(3.5f));
}

TEST_CASE("S5 镜像 9b：未知 hot 参数响亮拒绝，不静默 no-op") {
	SceneEnv env;
	SsrTuning tuning;
	CHECK_FALSE(isHotParamMapped("aa", "no.such.param"));
	CHECK_THROWS(applyHotParam("aa", RgParamValue{.name = "no.such.param", .number = 1.0},
		env, tuning));
	CHECK(env.taaFeedback == doctest::Approx(0.01f));  // 拒绝不改字段
}

}  // namespace RGL
