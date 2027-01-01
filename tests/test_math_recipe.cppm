module;
#include <doctest/doctest.h>
#include <array>
#include <filesystem>
#include <string>
#include <string_view>

/**
 * test_math_recipe —— 阶段 3 P3 pass 级 MathRecipe 声明层与 rcas 目录契约
 * （纯 CPU，零设备；`just test`）。
 *
 * ## 被测契约
 *  1. MathRecipe 校验器正反锚：必填字段（id / forward / adjoint passState /
 *     sizeFrom / anchorPass）；workgroup 三轴 >=1；空清单拒绝；清单内重复（op / boundary /
 *     grad / param）；绑定重复；相位别名 phaseA/phaseB 必须成对（只画单相拒绝）；绑定枚举
 *     值域与 usage↔direction/kind 相容（buffer 只能 storageRead 输入、storageImageWrite
 *     只能输出、param 不作图边）；external 槽只能 sampleRead 输入且非相位边；
 *     adjoint 政策 manualEntry ⇔ entry 非空 / autoBwdThinWrapper ⇔ wrapperEntry 非空 /
 *     nonDiff 两者空；recipe 集合 id 唯一。
 *  2. decideRecipeMaterialize 决策表：backprop=false 优先拒绝；同名 pass 已在 = 幂等
 *     no-op；缺前置 = 拒绝；否则 append。
 *  3. rcas 目录数据：门牌 1 = rcas（vocabulary / find by name / by id / unknown 正反锚）；
 *     字段与手写 pass 契约一致（forward=upscale_rcas、adjoint=training_rcas_adjoint、
 *     16×16×1、sizeFrom=training_rcas_dinput、anchor=tonemap）；绑定顺序（external
 *     exposure 不画图边 + dloss + 双相位 internal_upscaled_1/2 + param_buffer 读 +
 *     dinput/dparams_partial 写）；7 个 mathOp 引用；5 个边界适配器 id（全过
 *     isValidBoundaryOpSpec + 唯一 + 锚在源码出现）；6 个固定梯度行 id；参数引用 sharpness；
 *     adjoint = autoBwdThinWrapper + trainingRcasFilter + sourceModule 存在。
 *  4. 视图引用全部在 math_view_catalog 存在（Image/Buffer 分 kind 查表）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1. 校验器放过空必填/空清单/重复项/相位单边/external 相位边 → 用例 1 红；
 *  M2. manualEntry ⇔ entry 或 auto ⇔ wrapperEntry 规则放松 → 用例 1 红；
 *  M3. decideRecipeMaterialize 顺序/结果改错 → 用例 2 红；
 *  M4. 目录 rcas 字段（pass state / workgroup / sizeFrom / anchor / binding 顺序 / op
 *      序列 / 边界 / 梯度行 / 参数 / adjoint）被改 → 用例 3 红；
 *  M5. 目录引用 catalog 不存在的视图 / 边界 id 重复或锚漂 / 门牌词表漂 → 用例 3/4 红。
 */
export module test_math_recipe;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import math_view_catalog;
import render_graph;
import pass_vocabulary;
import file_io;

namespace Knodax {
namespace {

/** 读仓库相对路径文本（机制同 test_math_view_catalog::readFile）。 */
bool readFile(const std::string& rel, std::string& out) {
	const std::filesystem::path root
		= std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
	if (auto text = file_io::readText(root / rel)) {
		out = std::move(*text);
		return true;
	}
	return false;
}

/** 构造一组合法的 recipe 绑定（覆盖 external / 双相位 / buffer 读 / image 写）。 */
struct ValidRecipeFixture {
	std::array<MathRecipeBinding, 5> bindings{};
	std::array<std::string_view, 2> ops{{"opA", "opB"}};
	std::array<std::string_view, 1> boundaries{{"b1"}};
	std::array<std::string_view, 1> grads{{"g1"}};
	std::array<std::string_view, 1> params{{"p1"}};
	MathRecipe recipe{};

	ValidRecipeFixture() {
		bindings[0] = MathRecipeBinding{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "exposure"},
			.usage = RecipeEdgeUsage::sampleRead,
			.direction = RecipeEdgeDirection::input,
			.external = true};
		bindings[1] = MathRecipeBinding{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "phase_a"},
			.usage = RecipeEdgeUsage::sampleRead,
			.direction = RecipeEdgeDirection::input,
			.phase = RecipeEdgePhase::phaseA};
		bindings[2] = MathRecipeBinding{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "phase_b"},
			.usage = RecipeEdgeUsage::sampleRead,
			.direction = RecipeEdgeDirection::input,
			.phase = RecipeEdgePhase::phaseB};
		bindings[3] = MathRecipeBinding{
			.edge = MathEdgeRef{.kind = MathResourceKind::buffer, .viewName = "params"},
			.usage = RecipeEdgeUsage::storageRead,
			.direction = RecipeEdgeDirection::input};
		bindings[4] = MathRecipeBinding{
			.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = "out"},
			.usage = RecipeEdgeUsage::storageImageWrite,
			.direction = RecipeEdgeDirection::output};
		recipe = MathRecipe{.id = "probe",
			.forwardPassState = "fwd_state",
			.adjointPassState = "adj_state",
			.workgroup = {8u, 8u, 1u},
			.adjointSizeFrom = "out",
			.adjointAnchorPass = "tonemap",
			.bindings = bindings,
			.mathOps = ops,
			.boundaryOpIds = boundaries,
			.gradManifestIds = grads,
			.paramRefs = params,
			.adjoint = MathRecipeAdjoint{.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.wrapperEntry = "probeWrapper",
				.sourceModule = "kdx/shaders/upscale_math_rcas.slang",
				.note = "static wrapper"}};
	}
};

}  // namespace

TEST_CASE("MathRecipe 校验器：阳性对照 + 必填/唯一/枚举/相位成对/adjoint 政策正反锚") {
	ValidRecipeFixture f;
	CHECK(isValidMathRecipe(f.recipe));
	CHECK(isValidMathRecipeBinding(f.recipe.bindings[0]));
	CHECK(isValidMathRecipeAdjoint(f.recipe.adjoint));
	const std::array<MathRecipe, 1> one{f.recipe};
	CHECK(isValidMathRecipeSet(one));

	// 必填字段为空 → 拒。
	{
		MathRecipe r = f.recipe;
		r.id = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.forwardPassState = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.adjointPassState = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.adjointSizeFrom = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.adjointAnchorPass = "";
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.workgroup = {8u, 0u, 1u};
		CHECK_FALSE(isValidMathRecipe(r));
	}
	// 空清单 → 拒。
	{
		MathRecipe r = f.recipe;
		r.bindings = {};
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.mathOps = {};
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.boundaryOpIds = {};
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.gradManifestIds = {};
		CHECK_FALSE(isValidMathRecipe(r));
	}
	// 清单内重复 → 拒（paramRefs 允许空但非空项亦不得重复/为空）。
	{
		MathRecipe r = f.recipe;
		const std::array<std::string_view, 2> dupOps{{"opA", "opA"}};
		r.mathOps = dupOps;
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		const std::array<std::string_view, 2> dupBounds{{"b1", "b1"}};
		r.boundaryOpIds = dupBounds;
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		const std::array<std::string_view, 2> dupGrads{{"g1", "g1"}};
		r.gradManifestIds = dupGrads;
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		const std::array<std::string_view, 2> dupParams{{"p1", "p1"}};
		r.paramRefs = dupParams;
		CHECK_FALSE(isValidMathRecipe(r));
		r = f.recipe;
		r.paramRefs = {};
		CHECK(isValidMathRecipe(r));  // 无参数 recipe 合法
	}
	// 绑定重复 / 相位单边 / external 与 usage/direction 约束 → 正反锚。
	{
		std::array<MathRecipeBinding, 6> dupBindings = {{f.bindings[0], f.bindings[1],
			f.bindings[2], f.bindings[3], f.bindings[4], f.bindings[4]}};
		MathRecipe r = f.recipe;
		r.bindings = dupBindings;
		CHECK_FALSE(isValidMathRecipe(r));

		// 只加 phaseA（删 phaseB）：双边不成对 → 拒。
		std::array<MathRecipeBinding, 4> singlePhase{{
			f.bindings[0], f.bindings[1], f.bindings[3], f.bindings[4]}};
		r = f.recipe;
		r.bindings = singlePhase;
		CHECK_FALSE(isValidMathRecipe(r));

		MathRecipeBinding bad = f.bindings[1];
		bad.phase = RecipeEdgePhase::single;
		bad.external = true;  // external 带 phase 值（先单相）→ external 合法...
		bad.phase = RecipeEdgePhase::phaseA;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // external 不能是相位边
		bad = f.bindings[0];
		bad.direction = RecipeEdgeDirection::output;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // external 只能输入
		bad = f.bindings[3];
		bad.usage = RecipeEdgeUsage::sampleRead;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // buffer 不能 sampleRead
		bad = f.bindings[4];
		bad.usage = RecipeEdgeUsage::sampleRead;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // 输出不能 sampleRead
		bad = f.bindings[3];
		bad.usage = RecipeEdgeUsage::storageImageWrite;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // buffer 不能 storageImageWrite
		bad = f.bindings[1];
		bad.usage = RecipeEdgeUsage::storageRead;
		bad.phase = RecipeEdgePhase::single;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // 相位边只能 image sampleRead
		bad = f.bindings[1];
		bad.edge.kind = MathResourceKind::param;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // param 不作图边
		bad = f.bindings[3];
		bad.edge.viewName = "";
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // 空 viewName
		bad = f.bindings[0];
		bad.edge.sliceMask = 0u;
		bad.edge.viewName = "img";
		bad.external = false;
		CHECK_FALSE(isValidMathRecipeBinding(bad));  // image sliceMask 0
	}
	// adjoint 政策 manual ⇔ entry / auto ⇔ wrapperEntry / nonDiff 两者空。
	{
		MathRecipeAdjoint a = f.recipe.adjoint;
		a.kind = RecipeAdjointKind::manualEntry;
		CHECK_FALSE(isValidMathRecipeAdjoint(a));  // entry 空
		a.entry = "manualAdj";
		a.wrapperEntry = "";
		CHECK(isValidMathRecipeAdjoint(a));
		a.wrapperEntry = "stillSet";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));
		a = f.recipe.adjoint;
		a.wrapperEntry = "";
		CHECK_FALSE(isValidMathRecipeAdjoint(a));  // auto 缺 wrapperEntry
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
	}
	// 集合 id 重复 → 拒。
	{
		const std::array<MathRecipe, 2> dup{f.recipe, f.recipe};
		CHECK_FALSE(isValidMathRecipeSet(dup));
	}
	// decideRecipeMaterialize 决策表（幂等/拒绝面）。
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

TEST_CASE("math_recipe_catalog：rcas 目录数据与手写 pass 契约对账 + 边界注册表正反锚") {
	const auto decls = mathRecipeDecls();
	REQUIRE(decls.size() == 1u);
	CHECK(decls[0].recipe.id == "rcas");
	CHECK(static_cast<uint32_t>(decls[0].id) == 1u);
	const MathRecipeDecl* byName = findMathRecipeDecl("rcas");
	REQUIRE(byName != nullptr);
	CHECK(byName == &decls[0]);
	CHECK(findMathRecipeDecl("no_such_recipe") == nullptr);
	CHECK(mathRecipeDeclById(RecipeId{1}) == &decls[0]);
	CHECK(mathRecipeDeclById(RecipeId{0}) == nullptr);
	CHECK(mathRecipeDeclById(RecipeId{2}) == nullptr);
	const auto vocab = mathRecipeIdVocabulary();
	REQUIRE(vocab.size() == 1u);
	CHECK(vocab[0].first == "rcas");
	CHECK(mathRecipeDeclById(vocab[0].second) == &decls[0]);

	const MathRecipe& r = decls[0].recipe;
	CHECK(isValidMathRecipe(r));
	for (const MathRecipeDecl& decl : mathRecipeDecls())
		CHECK(isValidMathRecipe(decl.recipe));
	CHECK(r.forwardPassState == kUpscaleRcasState);
	CHECK(r.adjointPassState == kTrainingRcasAdjointState);
	CHECK(r.workgroup == std::array<uint16_t, 3>{{16u, 16u, 1u}});
	CHECK(r.adjointSizeFrom == kTrainingRcasDinputName);
	CHECK(r.adjointAnchorPass == kTonemapState);

	// 绑定顺序：external exposure（不画图边）+ dloss + 双相位 internal_upscaled_1/2 +
	// param_buffer 读 + dinput/dparams_partial 写（顺序 = materializer 画边顺序）。
	REQUIRE(r.bindings.size() == 7u);
	CHECK(r.bindings[0].external);
	CHECK(r.bindings[0].edge.viewName == kUpscaleDefaultExposureName);
	CHECK(r.bindings[1].edge.viewName == kTrainingDlossName);
	CHECK(r.bindings[1].direction == RecipeEdgeDirection::input);
	CHECK(r.bindings[1].usage == RecipeEdgeUsage::sampleRead);
	CHECK(r.bindings[2].edge.viewName == kUpscaleInternalUpscaled1Name);
	CHECK(r.bindings[2].phase == RecipeEdgePhase::phaseA);
	CHECK(r.bindings[3].edge.viewName == kUpscaleInternalUpscaled2Name);
	CHECK(r.bindings[3].phase == RecipeEdgePhase::phaseB);
	CHECK(r.bindings[4].edge.kind == MathResourceKind::buffer);
	CHECK(r.bindings[4].edge.viewName == kUpscaleParamBufferName);
	CHECK(r.bindings[4].usage == RecipeEdgeUsage::storageRead);
	CHECK(r.bindings[5].edge.viewName == kTrainingRcasDinputName);
	CHECK(r.bindings[5].direction == RecipeEdgeDirection::output);
	CHECK(r.bindings[5].usage == RecipeEdgeUsage::storageImageWrite);
	CHECK(r.bindings[6].edge.viewName == kTrainingDparamsPartialName);
	CHECK(r.bindings[6].direction == RecipeEdgeDirection::output);
	// 所有绑定视图必须在 math_view_catalog 存在（kind 对应）。
	for (const MathRecipeBinding& binding : r.bindings) {
		if (binding.edge.kind == MathResourceKind::image)
			CHECK_MESSAGE(findImageViewDecl(binding.edge.viewName) != nullptr,
				"recipe 视图不在 catalog: " << binding.edge.viewName);
		else if (binding.edge.kind == MathResourceKind::buffer)
			CHECK_MESSAGE(findBufferViewDecl(binding.edge.viewName) != nullptr,
				"recipe buffer 不在 catalog: " << binding.edge.viewName);
	}
	CHECK(findImageViewDecl(r.adjointSizeFrom) != nullptr);

	// op 序列（7 个 rcas 纯数学叶子，顺序 = 数学依赖序）。
	const std::array<std::string_view, 7> kExpectedOps{{
		"upscaleApproxReciprocalDeriv", "upscaleRcasLuma2", "upscaleRcasNoiseResidual",
		"upscaleRcasNoiseFactor", "upscaleRcasRingLobe", "upscaleRcasResolve",
		"upscaleRcasFilterColors"}};
	REQUIRE(r.mathOps.size() == kExpectedOps.size());
	for (size_t i = 0; i < kExpectedOps.size(); ++i)
		CHECK(r.mathOps[i] == kExpectedOps[i]);

	// 边界适配器：5 条（recipe 引用与注册表一致）+ 全过校验器 + 锚在源码出现。
	const auto boundaries = boundaryOpDecls();
	REQUIRE(boundaries.size() == 5u);
	REQUIRE(r.boundaryOpIds.size() == boundaries.size());
	for (const BoundaryOpSpec& spec : boundaries) {
		CHECK(isValidBoundaryOpSpec(spec));
		CHECK(findBoundaryOpDecl(spec.id) == &spec);
		bool referenced = false;
		for (std::string_view id : r.boundaryOpIds)
			if (id == spec.id)
				referenced = true;
		CHECK_MESSAGE(referenced, "边界声明未被 recipe 引用: " << spec.id);
		std::string source;
		REQUIRE_MESSAGE(readFile(std::string{spec.sourceFile}, source),
			"读不到边界 op 源码 " << spec.sourceFile);
		CHECK_MESSAGE(source.find(std::string{spec.sourceAnchor}) != std::string::npos,
			"边界 op 锚漂: " << spec.id);
	}
	CHECK(findBoundaryOpDecl("no_such_boundary") == nullptr);

	// 固定梯度 manifest 行 id 引用恰 = grad_51..55 + grad_58。
	const std::array<std::string_view, 6> kExpectedGradIds{{
		"grad_51", "grad_52", "grad_53", "grad_54", "grad_55", "grad_58"}};
	REQUIRE(r.gradManifestIds.size() == kExpectedGradIds.size());
	for (size_t i = 0; i < kExpectedGradIds.size(); ++i)
		CHECK(r.gradManifestIds[i] == kExpectedGradIds[i]);

	// 参数引用与 adjoint 政策/入口。
	REQUIRE(r.paramRefs.size() == 1u);
	CHECK(r.paramRefs[0] == "sharpness");
	CHECK(r.adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper);
	CHECK(r.adjoint.entry.empty());
	CHECK(r.adjoint.wrapperEntry == "trainingRcasFilter");
	CHECK(r.adjoint.sourceModule == "kdx/shaders/training_rcas_adjoint.comp.slang");
	CHECK_FALSE(r.adjoint.note.empty());
	std::string adjSource;
	REQUIRE_MESSAGE(readFile(std::string{r.adjoint.sourceModule}, adjSource),
		"读不到伴随 shader 源码 " << r.adjoint.sourceModule);
	CHECK(adjSource.find(std::string{r.adjoint.wrapperEntry}) != std::string::npos);
}

}  // namespace Knodax
