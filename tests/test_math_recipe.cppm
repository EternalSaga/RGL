module;
#include <doctest/doctest.h>
#include <array>
#include <string>
#include <string_view>

/**
 * test_math_recipe —— pass 级 MathRecipe 声明层与纯值校验器契约（纯 CPU，零设备）。
 *
 * ## 被测契约
 *  1. MathRecipe 校验器正反锚：必填字段（id / forward / primaryOutputBinding / adjoint）；
 *     mode 枚举；端口角色词表（graphView/paramBuffer/externalSlot/sampler）与相位
 *     （phase/edgePolicy/phaseRole/phaseGroup）语义；shaderBinding 覆盖唯一（单端口或紧邻同族
 *     phaseA/phaseB 对共享同一 binding 且 edgePolicy 一致）；primaryOutputBinding 恰命中一个
 *     输出端口；op 归属（边界/梯度/参数并集派生、去重排序）；adjoint 政策 manual ⇔ entry /
 *     auto ⇔ wrapperEntry / nonDiff；recipe 集合：id 唯一、adjointPassState 唯一。
 *  2. decideRecipeMaterialize 决策表。
 *
 * 目录/编译器相关契约（训练 recipe 目录与 recipe 编译结果）随训练自持目录迁入
 * tests/test_training_math_recipe.cppm（扩展注册后才可见），本文件保持 OFF 可编译。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1. 校验器放过空必填/空清单/重复项/角色语义 violation/phaseRole 缺省/覆盖重复 →
 *      用例 1 红；
 *  M2. adjoint 政策规则放松 → 用例 1 红；
 *  M3. decideRecipeMaterialize 顺序/结果改错 → 用例 1 决策表断言红。
 */
export module test_math_recipe;

import kdxstd;
import math_view;
import math_recipe;

namespace Knodax {
namespace {

/** 构造一组合法的新式 recipe 端口/op 与声明（正面夹具）。 */
struct ValidRecipeFixture {
	std::array<std::string_view, 1> opA_bounds{{"b1"}};
	std::array<std::string_view, 1> opB_grads{{"g1"}};
	std::array<std::string_view, 1> opB_params{{"p1"}};
	std::array<MathRecipeOp, 2> ops{};
	std::array<std::string_view, 1> portGrads{{"g1"}};
	std::array<MathRecipePort, 7> ports{};
	MathRecipe recipe{};

	ValidRecipeFixture() {
		ops[0] = MathRecipeOp{.name = "opA", .boundaryOpIds = opA_bounds};
		ops[1] = MathRecipeOp{.name = "opB", .gradManifestIds = opB_grads,
			.paramRefs = opB_params};
		ports[0] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "exposure"},
			.role = RecipePortRole::externalSlot,
			.externalSlot = RecipeExternalSlot::exposure,
			.shaderBinding = "g_a", .gradManifestIds = portGrads};
		ports[1] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "phase_1"},
			.phase = RecipeEdgePhase::phaseA,
			.phaseRole = RecipePhaseRole::current,
			.phaseGroup = RecipePhaseGroup::internalUpscaled,
			.shaderBinding = "g_b"};
		ports[2] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "phase_2"},
			.phase = RecipeEdgePhase::phaseB,
			.phaseRole = RecipePhaseRole::current,
			.phaseGroup = RecipePhaseGroup::internalUpscaled,
			.shaderBinding = "g_b"};
		ports[3] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::image,
				.viewName = kRecipeChainColorInputRole},
			.source = RecipeBindingSource::chainColorInput,
			.shaderBinding = "g_c"};
		ports[4] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::buffer, .viewName = "params"},
			.usage = RecipeEdgeUsage::storageRead,
			.role = RecipePortRole::paramBuffer,
			.shaderBinding = "g_d"};
		ports[5] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "out"},
			.usage = RecipeEdgeUsage::storageImageWrite,
			.direction = RecipeEdgeDirection::output,
			.shaderBinding = "g_e"};
		ports[6] = MathRecipePort{
			.edge = MathEdgeRef{.kind = MathResourceKind::image,
				.viewName = kRecipeSamplerRoleName},
			.role = RecipePortRole::sampler,
			.samplerRole = RecipeSamplerRole::linearClamp,
			.shaderBinding = "g_f"};
		recipe = MathRecipe{.id = "probe",
			.forwardPassState = "fwd_state",
			.mode = MathRecipeMode::autogradFunction,
			.primaryOutputBinding = "g_e",
			.ports = ports,
			.ops = ops,
			.adjoint = MathRecipeAdjoint{.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.adjointPassState = "adj_state",
				.wrapperEntry = "probeWrapper",
				.sourceModule = "kdx/shaders/upscale_math_rcas.slang",
				.note = "static wrapper"}};
	}
};

}  // namespace

TEST_CASE("MathRecipe 校验器：端口/角色/相位/shaderBinding 覆盖/归属派生/集合正反锚") {
	ValidRecipeFixture f;
	CHECK(isValidMathRecipe(f.recipe));
	CHECK(isValidMathRecipePort(f.recipe.ports[0]));
	CHECK(isValidMathRecipePort(f.recipe.ports[1]));
	CHECK(isValidMathRecipePort(f.recipe.ports[6]));
	CHECK(isValidMathRecipeOp(f.recipe.ops[0]));
	CHECK(isValidMathRecipeAdjoint(f.recipe.adjoint));
	const std::array<MathRecipe, 1> one{f.recipe};
	CHECK(isValidMathRecipeSet(one));
	CHECK(mathRecipeBoundaryOpIds(f.recipe).size() == 1u);
	CHECK(mathRecipeBoundaryOpIds(f.recipe)[0] == "b1");
	CHECK(mathRecipeGradManifestIds(f.recipe).size() == 1u);
	CHECK(mathRecipeGradManifestIds(f.recipe)[0] == "g1");
	CHECK(mathRecipeParamRefs(f.recipe).size() == 1u);
	CHECK(mathRecipeParamRefs(f.recipe)[0] == "p1");

	// 必填字段为空 / 枚举越界 → 拒。
	{
		MathRecipe r = f.recipe;
		r.id = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.forwardPassState = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.primaryOutputBinding = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.mode = static_cast<MathRecipeMode>(99);
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.ports = {};
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.ops = {};
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.adjoint.adjointPassState = "";
		CHECK_FALSE(isValidMathRecipe(r));
	}
	// 重复 op 名 / 归属清单重复或空项 → 拒。
	{
		MathRecipe r = f.recipe;
		const std::array<MathRecipeOp, 2> dupOps{{
			{.name = "opA"}, {.name = "opA"}}};
		r.ops = dupOps;
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		const std::array<std::string_view, 2> dupList{{"g1", "g1"}};
		MathRecipeOp badOp{.name = "opA", .boundaryOpIds = dupList};
		CHECK_FALSE(isValidMathRecipeOp(badOp));
		const std::array<std::string_view, 1> emptyItem{{""}};
		badOp = MathRecipeOp{.name = "opA", .boundaryOpIds = emptyItem};
		CHECK_FALSE(isValidMathRecipeOp(badOp));
	}
	// 显式边策略（edgePolicy）：正例（相位对两端 historyDetach）+ 反例（越界/输出/非历史角色/
	// 非 sampleRead/两端不一致）。
	{
		MathRecipe r = f.recipe;
		std::array<MathRecipePort, 7> hist{f.ports};
		hist[1].edgePolicy = RecipeEdgePolicy::historyDetach;
		hist[2].edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK(isValidMathRecipePort(hist[1]));
		CHECK(isValidMathRecipePort(hist[2]));
		r.ports = hist;
		CHECK(isValidMathRecipe(r));
		// 相位对两端 policy 必须一致（端口本身合法，配对级判定拒）。
		std::array<MathRecipePort, 7> mismatch{f.ports};
		mismatch[1].edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK(isValidMathRecipePort(mismatch[1]));
		r.ports = mismatch;
		CHECK_FALSE(isValidMathRecipe(r));
		// 越界枚举值。
		MathRecipePort badPolicy = f.ports[1];
		badPolicy.edgePolicy = static_cast<RecipeEdgePolicy>(200);
		CHECK_FALSE(isValidMathRecipePort(badPolicy));
		// 输出边 / 非相位单边 / paramBuffer / externalSlot / sampler 不得 historyDetach。
		MathRecipePort badOut = f.ports[5];
		badOut.edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK_FALSE(isValidMathRecipePort(badOut));
		MathRecipePort badSingle = f.ports[1];
		badSingle.phase = RecipeEdgePhase::single;
		badSingle.edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK_FALSE(isValidMathRecipePort(badSingle));
		MathRecipePort badParam = f.ports[4];
		badParam.edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK_FALSE(isValidMathRecipePort(badParam));
		MathRecipePort badExternal = f.ports[0];
		badExternal.edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK_FALSE(isValidMathRecipePort(badExternal));
		MathRecipePort badSampler = f.ports[6];
		badSampler.edgePolicy = RecipeEdgePolicy::historyDetach;
		CHECK_FALSE(isValidMathRecipePort(badSampler));
	}
	// 端口角色/相位语义反锚。
	{
		MathRecipePort bad = f.ports[0];
		bad.samplerRole = RecipeSamplerRole::linearClamp;  // externalSlot 不得带 samplerRole
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[0];
		bad.externalSlot = RecipeExternalSlot::none;
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[1];
		bad.phaseRole = RecipePhaseRole::none;  // 相位边必须 phaseRole 非 none
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[1];
		bad.phaseGroup = RecipePhaseGroup::none;
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[3];
		bad.edge.viewName = "some_scene_attachment";  // chainColorInput 必须用角色占位名
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[4];
		bad.edge.kind = MathResourceKind::image;  // paramBuffer 必须 buffer
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[6];
		bad.edge.viewName = "not_a_role";  // sampler 必须用角色占位名
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[6];
		bad.samplerRole = RecipeSamplerRole::none;
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[5];
		bad.shaderBinding = "";
		CHECK_FALSE(isValidMathRecipePort(bad));
		bad = f.ports[1];
		bad.edge.sliceMask = 0u;
		CHECK_FALSE(isValidMathRecipePort(bad));
	}
	// shaderBinding 覆盖唯一 / 相位族配对 / 重复边。
	{
		MathRecipe r = f.recipe;
		// 相位对的 phaseB shaderBinding 不同 → 两个单端口都处于 phase != single → 拒。
		std::array<MathRecipePort, 7> split{f.ports};
		split[2].shaderBinding = "g_b2";
		r.ports = split;
		CHECK_FALSE(isValidMathRecipe(r));
		// phaseRole 不一致 → 拒。
		std::array<MathRecipePort, 7> roleMismatch{f.ports};
		roleMismatch[2].phaseRole = RecipePhaseRole::opposite;
		r.ports = roleMismatch;
		CHECK_FALSE(isValidMathRecipe(r));
		// phaseGroup 不一致 → 拒。
		std::array<MathRecipePort, 7> groupMismatch{f.ports};
		groupMismatch[2].phaseGroup = RecipePhaseGroup::accumulation;
		r.ports = groupMismatch;
		CHECK_FALSE(isValidMathRecipe(r));
		// 同一 shaderBinding 被两个非相位端口覆盖 → 拒。
		std::array<MathRecipePort, 7> dupCoverage{f.ports};
		dupCoverage[3].shaderBinding = "g_a";
		r.ports = dupCoverage;
		CHECK_FALSE(isValidMathRecipe(r));
		// 同一 (direction, usage, viewName) 重复 → 拒。
		std::array<MathRecipePort, 8> dupView{{
			f.ports[0], f.ports[1], f.ports[2], f.ports[3], f.ports[4], f.ports[5],
			f.ports[6], f.ports[3]}};
		dupView[7].shaderBinding = "g_dup";
		r.ports = dupView;
		CHECK_FALSE(isValidMathRecipe(r));
		// 串族：phaseA=phase_1 配 phaseB=other_2 → 拒。
		std::array<MathRecipePort, 7> mixed{f.ports};
		mixed[2].edge.viewName = "other_2";
		r.ports = mixed;
		CHECK_FALSE(isValidMathRecipe(r));
		// 交错：相位对不紧邻 → 拒。
		std::array<MathRecipePort, 7> interleaved{f.ports};
		interleaved[2] = f.ports[4];
		interleaved[4] = f.ports[2];
		r.ports = interleaved;
		CHECK_FALSE(isValidMathRecipe(r));
	}
	// primaryOutputBinding 必须恰命中输出端口。
	{
		MathRecipe r = f.recipe;
		r.primaryOutputBinding = "g_nonexistent";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.primaryOutputBinding = "g_b";  // 输入端口
		CHECK_FALSE(isValidMathRecipe(r));
	}
	// adjoint 政策 manual ⇔ entry / auto ⇔ wrapperEntry / nonDiff 两者空。
	{
		MathRecipeAdjoint a = f.recipe.adjoint;
		a.kind = RecipeAdjointKind::manualEntry;
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a.entry = "manualAdj";
		a.wrapperEntry = "";
		CHECK(isValidMathRecipeAdjoint(a));
		a.wrapperEntry = "stillSet";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a = f.recipe.adjoint;
		a.wrapperEntry = "";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a.entry = "illegalEntry";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a = f.recipe.adjoint;
		a.kind = RecipeAdjointKind::nonDiff;
		a.wrapperEntry = "";
		CHECK(isValidMathRecipeAdjoint(a));
		a.entry = "illegal";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a = f.recipe.adjoint;
		a.sourceModule = "";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a = f.recipe.adjoint;
		a.note = "";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a = f.recipe.adjoint;
		a.kind = static_cast<RecipeAdjointKind>(99);
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		// autogradFunction 模式不允许 nonDiff adjoint。
		MathRecipe r = f.recipe;
		r.adjoint.kind = RecipeAdjointKind::nonDiff;
		r.adjoint.wrapperEntry = "";
		CHECK_FALSE(isValidMathRecipe(r));
	}
	// 集合级：id 重复 / 伴随 pass 重复 → 拒；同前向两伴随（不同 pass）→ 合法。
	{
		const std::array<MathRecipe, 2> dup{f.recipe, f.recipe};
		CHECK_FALSE(isValidMathRecipeSet(dup));
		MathRecipe second = f.recipe;
		second.id = "probe2";
		const std::array<MathRecipe, 2> sameAdjoint{f.recipe, second};
		CHECK_FALSE(isValidMathRecipeSet(sameAdjoint));
		second.adjoint.adjointPassState = "adj_state_lr";
		const std::array<MathRecipe, 2> twoAdjoints{f.recipe, second};
		CHECK(isValidMathRecipeSet(twoAdjoints));
	}
	// decideRecipeMaterialize 决策表。
	CHECK(decideRecipeMaterialize(false, false, true)
		== RecipeMaterializeAction::refuseNotBackprop);
	CHECK(decideRecipeMaterialize(false, true, true)
		== RecipeMaterializeAction::refuseNotBackprop);
	CHECK(decideRecipeMaterialize(true, true, false)
		== RecipeMaterializeAction::noopAlreadyPresent);
	CHECK(decideRecipeMaterialize(true, true, true)
		== RecipeMaterializeAction::noopAlreadyPresent);
	CHECK(decideRecipeMaterialize(true, false, false)
		== RecipeMaterializeAction::refuseMissingPrerequisite);
	CHECK(decideRecipeMaterialize(true, false, true) == RecipeMaterializeAction::append);
}

}  // namespace Knodax
