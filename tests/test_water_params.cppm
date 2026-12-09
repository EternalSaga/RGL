module;
/**
 * test_water_params —— 水面 v0 的纯 CPU 判据：参数填值 + plan 落图。
 *
 * 被测两半：
 *  ① `fillWaterParams`（render_list:scene_tail）：WaterTuning 十五枚 → scene data 六个 vec4，
 *     水位减渲染原点；默认值唯一真相源 = WaterTuning 成员初始化器。
 *  ② `planWater`（render_graph_feature_compiler:plans_water）：append water_out +
 *     tonemap 前插 compute pass + redirect；v0 与 TAA/SSR/ao_apply 互斥。
 *
 * 变异红线（哪条让我红）：
 *  - 任一 vec4 字段串位 / 水位不减 origin / 颜色分量顺序错 → ① 红；
 *  - plan 漏发 append/insert/redirect、锚点选错、把 tonemap 的输入从别的图 redirect →
 *    ② 的图事实 CHECK 红；
 *  - activeFeatures 里出现 aa.taa/ssr/ao_apply 但 plan 仍接受 → 负例红；
 *  - 给 water 加 TAA/SSR 后处理链支持而没同步这条负例 → 负例红（刻意的 v0 边界）。
 */
#include <doctest/doctest.h>
#include <glm/glm.hpp>
export module test_water_params;

import rlstd;
import frame_draw_list;
import render_list;
import runtime_config;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;
import scene_data_water;

namespace RGL {
namespace {

/** 在 desc 里找附件（找不到 = nullptr）。 */
const RgAttachmentDesc* findAttachment(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/** 在 desc 里找 pass（找不到 = nullptr）。 */
const RgPassDesc* findPass(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** 某 pass 有没有读某附件的 sampleRead 边。 */
bool hasSampleRead(const RgPassDesc& pass, std::string_view attachment) {
	for (const auto& input : pass.inputs)
		if (input.attachment == attachment && input.usage == RgUsage::sampleRead)
			return true;
	return false;
}

}  // namespace

TEST_CASE("水面 v0：fillWaterParams 六个 vec4 逐字段 + 水位减渲染原点") {
	FrameDrawList out;
	WaterTuning tuning;
	tuning.level = 2.5f;
	tuning.waveScale = 1.7f;
	tuning.waveSpeed = 0.9f;
	tuning.normalStrength = 0.33f;
	tuning.refraction = 0.007f;
	tuning.absorptionDistance = 1.4f;
	tuning.foamDepth = 0.21f;
	tuning.foamStrength = 0.44f;
	tuning.absorptionColor = {0.11, 0.22, 0.33};
	tuning.shallowColor = {0.12, 0.34, 0.45};
	tuning.deepColor = {0.02, 0.06, 0.09};
	tuning.reflectionColor = {0.51, 0.62, 0.73};
	tuning.f0 = 0.035f;
	tuning.depthScale = 5.5f;
	const glm::dvec3 origin{0.0, 1.25, 0.0};
	fillWaterParams(out, tuning, origin);

	// 水位 = 世界 Y − 渲染原点 Y；其余配置直传。
	CHECK(out.sceneData.waterView.x == 1.25f);
	CHECK(out.sceneData.waterView.y == 1.7f);
	CHECK(out.sceneData.waterView.z == 0.9f);
	CHECK(out.sceneData.waterView.w == 0.33f);
	CHECK(out.sceneData.waterOptics.x == 0.007f);
	CHECK(out.sceneData.waterOptics.y == 1.4f);
	CHECK(out.sceneData.waterOptics.z == 0.21f);
	CHECK(out.sceneData.waterOptics.w == 0.44f);
	CHECK(out.sceneData.waterShallow.x == 0.12f);
	CHECK(out.sceneData.waterShallow.y == 0.34f);
	CHECK(out.sceneData.waterShallow.z == 0.45f);
	CHECK(out.sceneData.waterShallow.w == 0.035f);
	CHECK(out.sceneData.waterDeep.x == 0.02f);
	CHECK(out.sceneData.waterDeep.y == 0.06f);
	CHECK(out.sceneData.waterDeep.z == 0.09f);
	CHECK(out.sceneData.waterDeep.w == 5.5f);
	CHECK(out.sceneData.waterAbsorption.x == 0.11f);
	CHECK(out.sceneData.waterAbsorption.y == 0.22f);
	CHECK(out.sceneData.waterAbsorption.z == 0.33f);
	CHECK(out.sceneData.waterAbsorption.w == 0.0f);
	CHECK(out.sceneData.waterReflection.x == 0.51f);
	CHECK(out.sceneData.waterReflection.y == 0.62f);
	CHECK(out.sceneData.waterReflection.z == 0.73f);
	CHECK(out.sceneData.waterReflection.w == 0.0f);
}

TEST_CASE("水面 v0：planWater 落图（water_out + compute pass + tonemap redirect）") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	std::vector<std::string> features{"water"};
	const RgPlanInput input{.activeFeatures = features};
	const RgFeaturePlan plan = planWater(base, input);
	CHECK_FALSE(plan.refusal.refused());
	CHECK(plan.ops.size() >= 3);  // 可能多一条 patchStoreOp

	RgGraphDesc desc = base;
	const RgRefusal applied = applyFeaturePlan(desc, plan);
	CHECK_FALSE(applied.refused());

	const auto* waterOut = findAttachment(desc, kWaterOutName);
	REQUIRE(waterOut != nullptr);
	CHECK(waterOut->kind == RgAttachmentKind::offscreen);
	CHECK(waterOut->format == std::string{kWaterOutFormat});
	CHECK(waterOut->storageImage);

	const auto* waterPass = findPass(desc, "water");
	REQUIRE(waterPass != nullptr);
	CHECK(waterPass->kind == RgPassKind::compute);
	CHECK(waterPass->state == std::string{kWaterState});
	CHECK(waterPass->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(waterPass->compute.sizeFrom == std::string{kWaterOutName});
	CHECK(hasSampleRead(*waterPass, kSceneHdrName));
	CHECK(hasSampleRead(*waterPass, kDepthName));

	const auto* tonemap = findPass(desc, "tonemap");
	REQUIRE(tonemap != nullptr);
	CHECK(hasSampleRead(*tonemap, kWaterOutName));

	// 图本身能编译（water pass 的 storageImageWrite / sampleRead 组合合法）。
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("水面 v0：与 TAA/SSR/ao_apply 互斥（v0 形状边界）") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	for (const char* other : {"aa.taa", "aa.fsr", "ssr", "ao_apply"}) {
		std::vector<std::string> features{"water", other};
		const RgPlanInput input{.activeFeatures = features};
		const RgFeaturePlan plan = planWater(base, input);
		CHECK(plan.refusal.refused());
		CHECK(plan.refusal.code == RgRefusalCode::invalidEdit);
		CHECK(plan.ops.empty());
	}
}

TEST_CASE("水面 v0：默认关时图里没有 water pass/附件") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	CHECK(findAttachment(base, kWaterOutName) == nullptr);
	CHECK(findPass(base, "water") == nullptr);
	CHECK(findPass(base, "tonemap") != nullptr);
}

}  // namespace RGL
