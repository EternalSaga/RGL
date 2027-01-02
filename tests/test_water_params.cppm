module;
/**
 * test_water_params —— 水面 v0 的纯 CPU 判据：参数填值 + plan 落图 + 后处理同链。
 *
 * 被测两半：
 *  ① `fillWaterParams`（render_list:scene_tail）：WaterTuning 参数 + 掩码形状 → scene data
 *     十六个 vec4（P1-E2 起），水位/形状坐标减渲染原点；默认值唯一真相源 = WaterTuning
 *     成员初始化器。
 *  ② `planWater`（render_graph_feature_compiler:plans_water）：append water_out +
 *     tonemap 前插 compute pass + redirect。P1-E1 起水面读 **tonemap 当前色输入**
 *     （scene_hdr / ssr_applied / taa_out / ao_applied），与 TAA/FSR/SSR/ao_apply 同链，
 *     次序由目录 `water.after` 承担；本文件直接按链序应用各 plan 后核对图事实。
 *
 * 变异红线（哪条让我红）：
 *  - 任一 vec4 字段串位 / 水位不减 origin / 颜色分量顺序错 → ① 红；
 *  - plan 漏发 append/insert/redirect、锚点选错、把 tonemap 的输入从别的图 redirect →
 *    ② 的图事实 CHECK 红；
 *  - 水面硬写 scene_hdr（不读链头）→ 「water 读链头附件 / 不读 scene_hdr」两条 CHECK 红；
 *  - 水面插到后处理之前（次序回退）→ 「water 在 X 之后、tonemap 之前」红；
 *  - 删掉 tonemap / depth / 色输入的形状拒绝 → 对应拒绝码用例红。
 */
#include <doctest/doctest.h>
export module test_water_params;
import kdxglm;

import kdxstd;
import frame_draw_list;
import render_list;
import runtime_config;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;
import scene_data_water;

namespace Knodax {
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

/** 某 pass 的下标（不在图里 = npos）。 */
size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return std::string_view::npos;
}

/** 某 pass 有没有读某附件的 sampleRead 边。 */
bool hasSampleRead(const RgPassDesc& pass, std::string_view attachment) {
	for (const auto& input : pass.inputs)
		if (input.attachment == attachment && input.usage == RgUsage::sampleRead)
			return true;
	return false;
}

/**
 * 把某特性的 C++ plan 落到图上（测试夹具）。
 * `aa.fsr` 的生产 owner 是 Lua（阶段 3A）；本文件测水面与链头次序，直接用 C++ oracle
 * `planUpscaleOwn` 落图（与生产 Lua plan 形状等价，由 test_upscale_plan_lua 钉住）。
 */
void adoptCppPlan(RgGraphDesc& desc, const RgPlanInput& input, std::string_view feature) {
	const RgFeaturePlanFn fn =
		feature == "aa.fsr" ? RgFeaturePlanFn{planUpscaleOwn} : featurePlanFunction(feature);
	REQUIRE_MESSAGE(static_cast<bool>(fn), "静态表里没有 plan：" << feature);
	const RgRefusal applied = applyFeaturePlan(desc, fn(desc, input));
	REQUIRE_MESSAGE(!applied.refused(), applied.message);
}

}  // namespace

TEST_CASE("水面 v0：fillWaterParams 六个基础 vec4 逐字段 + 水位减渲染原点") {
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
	tuning.roughness = 0.14f;
	tuning.reflectionGain = 6.5f;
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
	CHECK(out.sceneData.waterAbsorption.w == 6.5f);
	CHECK(out.sceneData.waterReflection.x == 0.51f);
	CHECK(out.sceneData.waterReflection.y == 0.62f);
	CHECK(out.sceneData.waterReflection.z == 0.73f);
	CHECK(out.sceneData.waterReflection.w == 0.14f);
}

TEST_CASE("水面 E2：fillWaterParams 掩码——形状减渲染原点、半径分槽、扫描数 = 末有效槽 + 1") {
	// 判据来源 = 实读 render_list_scene_tail::fillWaterParams 的掩码段。
	//
	// 变异红线声明：
	//   ① 形状坐标不减 origin.xz（或错减 y）→ 坐标断言红；
	//   ② 半径 0..3 与 4..6 串槽（maskRadii / maskRadii2 写反）→ 半径断言红；
	//   ③ 空槽也算进扫描数（或末有效槽不算）→ maskParams.x 红；
	//   ④ 软边宽度写错槽位 → maskParams.y 红。
	FrameDrawList out;
	WaterTuning tuning;
	tuning.maskShapes[0]
		= WaterMaskShape{.ax = 1.0f, .az = 2.0f, .bx = 3.0f, .bz = 4.0f, .radius = 2.5f};
	tuning.maskShapes[3] = WaterMaskShape{.radius = 0.0f};  // 中间空槽
	tuning.maskShapes[5]
		= WaterMaskShape{.ax = -3.0f, .az = 4.0f, .bx = 5.0f, .bz = 6.0f, .radius = 1.5f};
	tuning.maskShapes[6] = WaterMaskShape{.radius = 0.0f};  // 尾空槽
	tuning.maskFeather = 0.25f;
	const glm::dvec3 origin{10.0, 1.25, -4.0};
	fillWaterParams(out, tuning, origin);

	// 形状 0：世界 (1,2)→(3,4) 在 origin (10,·,−4) 下 = (−9,6)→(−7,8)；半径不进形状。
	CHECK(out.sceneData.waterMaskShapes[0].x == -9.0f);
	CHECK(out.sceneData.waterMaskShapes[0].y == 6.0f);
	CHECK(out.sceneData.waterMaskShapes[0].z == -7.0f);
	CHECK(out.sceneData.waterMaskShapes[0].w == 8.0f);
	// 形状 5：世界 (−3,4)→(5,6) → (−13,8)→(−5,10)。
	CHECK(out.sceneData.waterMaskShapes[5].x == -13.0f);
	CHECK(out.sceneData.waterMaskShapes[5].y == 8.0f);
	CHECK(out.sceneData.waterMaskShapes[5].z == -5.0f);
	CHECK(out.sceneData.waterMaskShapes[5].w == 10.0f);
	// 半径：0..3 在 maskRadii，4..6 在 maskRadii2。
	CHECK(out.sceneData.waterMaskRadii.x == 2.5f);
	CHECK(out.sceneData.waterMaskRadii.w == 0.0f);   // 形状 3 = 空
	CHECK(out.sceneData.waterMaskRadii2.y == 1.5f);  // 形状 5
	CHECK(out.sceneData.waterMaskRadii2.z == 0.0f);  // 形状 6 = 空
	// 扫描数 = 末有效槽 5 + 1；软边进 y。
	CHECK(out.sceneData.waterMaskParams.x == 6.0f);
	CHECK(out.sceneData.waterMaskParams.y == 0.25f);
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
	const auto* waterHist = findAttachment(desc, kWaterHistName);
	REQUIRE(waterHist != nullptr);
	CHECK(waterHist->kind == RgAttachmentKind::offscreen);
	CHECK(waterHist->format == std::string{kWaterOutFormat});
	CHECK(waterHist->history);
	CHECK_FALSE(waterHist->storageImage);

	const auto* waterPass = findPass(desc, "water");
	REQUIRE(waterPass != nullptr);
	CHECK(waterPass->kind == RgPassKind::compute);
	CHECK(waterPass->state == std::string{kWaterState});
	CHECK(waterPass->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(waterPass->compute.sizeFrom == std::string{kWaterOutName});
	CHECK(hasSampleRead(*waterPass, kSceneHdrName));  // 无后处理时链头 = scene_hdr
	CHECK(hasSampleRead(*waterPass, kDepthName));
	CHECK(hasSampleRead(*waterPass, kWaterHistName));
	// 帧末 commit blit：water_out → water_hist（历史只读在下一帧，本帧写者在 pass 尾部）。
	const auto* waterCommit = findPass(desc, kWaterCommitPassName);
	REQUIRE(waterCommit != nullptr);
	CHECK(waterCommit->kind == RgPassKind::blit);
	bool commitReadsOut = false;
	for (const RgPassAttachment& in : waterCommit->inputs)
		commitReadsOut |= in.attachment == std::string{kWaterOutName}
			&& in.usage == RgUsage::transferRead;
	bool commitWritesHist = false;
	for (const RgPassAttachment& out : waterCommit->outputs)
		commitWritesHist |= out.attachment == std::string{kWaterHistName}
			&& out.usage == RgUsage::transferWrite;
	CHECK(commitReadsOut);
	CHECK(commitWritesHist);

	const auto* tonemap = findPass(desc, "tonemap");
	REQUIRE(tonemap != nullptr);
	CHECK(hasSampleRead(*tonemap, kWaterOutName));
	CHECK_FALSE(hasSampleRead(*tonemap, kSceneHdrName));  // redirect 是替换，不是追加

	// 图本身能编译（water pass 的 storageImageWrite / sampleRead 组合合法）。
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("水面 v0：与 TAA/SSR/ao_apply/FSR 同链，读链头色输入、插在它们之后") {
	struct Row {
		const char* feature;     ///< 同开的特性 id（进 activeFeatures）
		const char* planId;      ///< 要落图的 C++ plan；nullptr = 不在水面之前落图（aa.fsr 阶段 1 起排在水面之后）
		const char* witnessPass; ///< 该特性落图后的见证 pass；nullptr = 水面之前无见证 pass
		std::string_view expectedInput;  ///< 水面 pass 应读的链头附件
	};
	const Row rows[] = {
		{"aa.taa", "aa.taa", "taa", kTaaOutName},
		{"ssr", "ssr", "ssr", kSsrAppliedName},
		{"ao_apply", "ao_apply", "ao_apply", kAoAppliedName},
		// 阶段 1：aa.fsr 排在水面**之后**（读 water_out），因此不改变水面读到的链头。
		{"aa.fsr", nullptr, nullptr, kSceneHdrName},
	};
	for (const Row& row : rows) {
		INFO("water + " << row.feature);
		RgGraphDesc desc = deferredRenderGraphDesc();
		std::vector<std::string> features{"water", row.feature};
		const RgPlanInput input{.activeFeatures = features};
		if (row.planId)
			adoptCppPlan(desc, input, row.planId);
		const RgFeaturePlan plan = planWater(desc, input);
		CHECK_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
		const RgRefusal applied = applyFeaturePlan(desc, plan);
		REQUIRE_MESSAGE(!applied.refused(), applied.message);

		const auto* waterPass = findPass(desc, "water");
		const auto* tonemap = findPass(desc, "tonemap");
		REQUIRE(waterPass != nullptr);
		REQUIRE(tonemap != nullptr);
		CHECK(hasSampleRead(*waterPass, row.expectedInput));
		if (std::string_view{row.expectedInput} != kSceneHdrName)
			CHECK_FALSE(hasSampleRead(*waterPass, kSceneHdrName));  // 不许硬写 scene_hdr
		CHECK(hasSampleRead(*tonemap, kWaterOutName));
		if (row.witnessPass) {
			const size_t witnessAt = passIndex(desc, row.witnessPass);
			const size_t waterAt = passIndex(desc, "water");
			const size_t tonemapAt = passIndex(desc, "tonemap");
			REQUIRE(witnessAt != std::string_view::npos);
			REQUIRE(waterAt != std::string_view::npos);
			REQUIRE(tonemapAt != std::string_view::npos);
			CHECK(witnessAt < waterAt);
			CHECK(waterAt < tonemapAt);
		}
		CHECK(compileRenderGraph(desc).has_value());
	}
}

TEST_CASE("阶段 3：water → 自家 upscale 链（prepare_inputs 读链头 water_out；tonemap 读 upscale_out）") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const std::vector<std::string> features{"water", "aa.fsr", "velocity"};
	const RgPlanInput input{.activeFeatures = features};
	adoptCppPlan(desc, input, "velocity");
	const RgRefusal waterApplied = applyFeaturePlan(desc, planWater(desc, input));
	REQUIRE_MESSAGE(!waterApplied.refused(), waterApplied.message);
	adoptCppPlan(desc, input, "aa.fsr");

	const auto* water = findPass(desc, "water");
	const auto* upscale = findPass(desc, kUpscalePrepareInputsState);
	const auto* rcas = findPass(desc, kUpscaleRcasState);
	const auto* tonemap = findPass(desc, "tonemap");
	REQUIRE(water != nullptr);
	REQUIRE(upscale != nullptr);
	REQUIRE(rcas != nullptr);
	REQUIRE(tonemap != nullptr);
	CHECK(findPass(desc, kUpscalePassName) == nullptr);  // 默认不再走 vendor 单节点
	CHECK(hasSampleRead(*water, kSceneHdrName));
	CHECK(hasSampleRead(*upscale, kWaterOutName));
	CHECK(hasSampleRead(*tonemap, kUpscaleOutName));
	CHECK_FALSE(hasSampleRead(*tonemap, kWaterOutName));
	CHECK(passIndex(desc, "water") < passIndex(desc, kUpscalePrepareInputsState));
	CHECK(passIndex(desc, kUpscalePrepareInputsState) < passIndex(desc, kUpscaleRcasState));
	CHECK(passIndex(desc, kUpscaleRcasState) < passIndex(desc, "tonemap"));
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("水面 v0：TAA+SSR 全链的落图次序（ssr → taa → water → tonemap）") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	std::vector<std::string> features{"water", "ssr", "aa.taa"};
	const RgPlanInput input{.activeFeatures = features};
	adoptCppPlan(desc, input, "ssr");
	adoptCppPlan(desc, input, "aa.taa");
	const RgRefusal waterApplied = applyFeaturePlan(desc, planWater(desc, input));
	REQUIRE_MESSAGE(!waterApplied.refused(), waterApplied.message);

	const size_t traceAt = passIndex(desc, "ssr_trace");
	const size_t transparentAt = passIndex(desc, "transparent");
	const size_t ssrAt = passIndex(desc, "ssr");
	const size_t taaAt = passIndex(desc, "taa");
	const size_t waterAt = passIndex(desc, "water");
	const size_t tonemapAt = passIndex(desc, "tonemap");
	REQUIRE(traceAt != std::string_view::npos);
	REQUIRE(transparentAt != std::string_view::npos);
	REQUIRE(ssrAt != std::string_view::npos);
	REQUIRE(taaAt != std::string_view::npos);
	REQUIRE(waterAt != std::string_view::npos);
	REQUIRE(tonemapAt != std::string_view::npos);
	// D1 的 trace 位置（透明段之前）+ E1 的链尾位置各钉一条。
	CHECK(traceAt < transparentAt);
	CHECK(transparentAt < ssrAt);
	CHECK(ssrAt < taaAt);
	CHECK(taaAt < waterAt);
	CHECK(waterAt < tonemapAt);

	const auto* waterPass = findPass(desc, "water");
	REQUIRE(waterPass != nullptr);
	CHECK(hasSampleRead(*waterPass, kTaaOutName));
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("水面 v0：缺 tonemap / depth / 色输入仍是结构化拒绝") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	const RgPlanInput input{};
	{  // 缺 tonemap = missingAnchor
		RgGraphDesc desc = base;
		std::erase_if(desc.passes, [](const RgPassDesc& p) { return p.name == "tonemap"; });
		const RgFeaturePlan plan = planWater(desc, input);
		CHECK(plan.refusal.code == RgRefusalCode::missingAnchor);
		CHECK(plan.ops.empty());
	}
	{  // 缺 depth 附件 = missingRole
		RgGraphDesc desc = base;
		std::erase_if(desc.attachments,
			[](const RgAttachmentDesc& a) { return a.name == std::string{kDepthName}; });
		const RgFeaturePlan plan = planWater(desc, input);
		CHECK(plan.refusal.code == RgRefusalCode::missingRole);
		CHECK(plan.refusal.anchor == std::string{kDepthName});
		CHECK(plan.ops.empty());
	}
	{  // tonemap 没有 sampleRead 色输入 = missingRole（ao 也是色附件，一并摘掉）
		RgGraphDesc desc = base;
		for (RgPassDesc& pass : desc.passes) {
			if (pass.name != "tonemap")
				continue;
			std::erase_if(pass.inputs, [](const RgPassAttachment& in) {
				return in.usage == RgUsage::sampleRead;
			});
		}
		const RgFeaturePlan plan = planWater(desc, input);
		CHECK(plan.refusal.code == RgRefusalCode::missingRole);
		CHECK(plan.ops.empty());
	}
}

TEST_CASE("水面 v0：没有透明段的图仍能落图（depth 前驱退回几何段）") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	std::erase_if(desc.passes,
		[](const RgPassDesc& p) { return p.drawSource == "transparent"; });
	const RgFeaturePlan plan = planWater(desc, RgPlanInput{});
	CHECK_FALSE(plan.refusal.refused());
	const RgRefusal applied = applyFeaturePlan(desc, plan);
	REQUIRE_MESSAGE(!applied.refused(), applied.message);
	CHECK(findPass(desc, "water") != nullptr);
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("水面 v0：默认关时图里没有 water pass/附件") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	CHECK(findAttachment(base, kWaterOutName) == nullptr);
	CHECK(findAttachment(base, kWaterHistName) == nullptr);
	CHECK(findPass(base, "water") == nullptr);
	CHECK(findPass(base, kWaterCommitPassName) == nullptr);
	CHECK(findPass(base, "tonemap") != nullptr);
}

}  // namespace Knodax
