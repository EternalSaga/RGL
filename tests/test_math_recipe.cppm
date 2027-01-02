module;
#include <doctest/doctest.h>
#include <array>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

/**
 * test_math_recipe —— 阶段 3 P3 + 阶段 4 P4-A/P4-B1 pass 级 MathRecipe 声明层、
 * 反射执行元数据与纯值图编译器契约（纯 CPU，零设备；`just test`）。
 *
 * ## 被测契约
 *  1. MathRecipe 校验器正反锚：必填字段（id / forward / primaryOutputBinding / adjoint）；
 *     mode 枚举；端口角色词表（graphView/paramBuffer/externalSlot/sampler）与相位
 *     （phase/edgePolicy/phaseRole/phaseGroup）语义；shaderBinding 覆盖唯一（单端口或紧邻同族
 *     phaseA/phaseB 对共享同一 binding 且 edgePolicy 一致）；primaryOutputBinding 恰命中一个
 *     输出端口；op 归属（边界/梯度/参数并集派生、去重排序）；adjoint 政策 manual ⇔ entry /
 *     auto ⇔ wrapperEntry / nonDiff；recipe 集合：id 唯一、adjointPassState 唯一；
 *     loss/reduction 声明校验器正反锚。
 *  2. decideRecipeMaterialize 决策表。
 *  3. catalog 5 条 recipe：门牌/vocabulary/find/unknown；端口声明形状逐项（shaderBinding /
 *     角色 / 相位对 / edgePolicy / primary output）；派生边界/梯度/参数并集与预期逐项一致；
 *     所有非动态视图在 catalog 存在；BoundaryOpSpec 注册表 24 条全被 op/端口并集引用 + 源码
 *     锚；3 对历史边 edgePolicy=historyDetach（共 6 条）；loss/reduction 声明 3 条 + 锚。
 *  4. compiler 正反锚：全部 5 条按图视图 + catalog 编译 → 逆拓扑序 rcas → accum →
 *     accum_lr → instability → reactivity；每条的 workgroup（反射）、entry、SPV、binding 表
 *     （反射序、号、角色、相位奇偶选择）、push 字段来源表、sizeFrom、图边顺序/edgePolicy、
 *     派生前置与锚点逐项一致；负锚：缺导数入口、缺 binding、缺生产者、成环、缺元数据、
 *     工作组分轴非法。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1. 校验器放过空必填/空清单/重复项/角色语义 violation/phaseRole 缺省/覆盖重复 →
 *      用例 1 红；
 *  M2. adjoint 政策规则放松 → 用例 1 红；
 *  M3. decideRecipeMaterialize 顺序/结果改错 → 用例 2 红；
 *  M4. 目录任一 recipe 端口/op 归属/primaryOutput 被改 → 用例 3 红；
 *  M5. 目录引用不存在视图 / 边界 id 重复或锚漂 / 门牌词表漂 / 动态绑定换名 → 用例 3 红；
 *  M6. 编译器 workgroup/entry/binding 号/角色/相位选择/push 来源/sizeFrom/顺序错 → 用例 4 红。
 */
export module test_math_recipe;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import math_recipe_compiler;
import math_view_catalog;
import render_graph;
import pass_vocabulary;
import training_pass_states;
import upscale_types;
import upscale_push_context;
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

/** 清单里是否有某 id。 */
bool containsId(std::span<const std::string_view> ids, std::string_view id) {
	for (std::string_view item : ids)
		if (item == id)
			return true;
	return false;
}

/** 物理化所有目录 recipe 的端口，构造一份足以编译全部目录 recipe 的纯值图视图。 */
struct CatalogGraphView {
	std::vector<std::string> attachmentNames;
	std::vector<std::string> passNames;
	std::vector<MathRecipeGraphAttachment> attachments;
	std::vector<std::string_view> passes;
	std::string chainColor = "ao_applied";

	CatalogGraphView() {
		attachmentNames.push_back(chainColor);
		for (const MathRecipeDecl& decl : mathRecipeDecls()) {
			for (const MathRecipePort& port : decl.recipe.ports) {
				if (port.role == RecipePortRole::externalSlot
					|| port.role == RecipePortRole::sampler)
					continue;
				if (port.role == RecipePortRole::graphView
					&& port.source == RecipeBindingSource::chainColorInput)
					continue;
				std::string physical;
				if (const ImageViewDecl* image = findImageViewDecl(port.edge.viewName))
					physical = image->spec.name;
				else if (const BufferViewDecl* buffer = findBufferViewDecl(port.edge.viewName))
					physical = buffer->spec.name;
				else
					physical = port.edge.viewName;
				if (std::ranges::find(attachmentNames, physical) == attachmentNames.end())
					attachmentNames.push_back(physical);
			}
			passNames.push_back(std::string{decl.recipe.forwardPassState});
			passNames.push_back(std::string{decl.recipe.adjoint.adjointPassState});
		}
		passNames.push_back(std::string{mathRecipeAdjointAnchorPass()});
		attachments.reserve(attachmentNames.size());
		for (const std::string& name : attachmentNames) {
			MathResourceKind kind = MathResourceKind::image;
			if (findBufferViewDecl(name) != nullptr || name == kUpscaleParamBufferName)
				kind = MathResourceKind::buffer;
			const RgComputeExtentBase base = (name == kTrainingRcasDinputName
				|| name == kTrainingAccumPartialName)
				? RgComputeExtentBase::swapchain : RgComputeExtentBase::render;
			attachments.push_back(MathRecipeGraphAttachment{
				.name = name, .kind = kind, .extentBase = base});
		}
		passes.reserve(passNames.size());
		for (const std::string& name : passNames)
			passes.push_back(name);
	}

	MathRecipeGraphView view() {
		return MathRecipeGraphView{.attachments = attachments, .passes = passes,
			.chainColorInput = chainColor};
	}
};

/** 目录全部 recipe 的 MathRecipe 连续表（compiler 输入）。 */
std::vector<MathRecipe> allCatalogRecipes() {
	std::vector<MathRecipe> out;
	for (const MathRecipeDecl& decl : mathRecipeDecls())
		out.push_back(decl.recipe);
	return out;
}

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

TEST_CASE("math_recipe_catalog：5 条新式声明数据/派生归属/边界注册表正反锚") {
	const auto decls = mathRecipeDecls();
	REQUIRE(decls.size() == 5u);
	const std::array<std::string_view, 5> kIds{{"rcas", "reactivity", "instability",
		"accum", "accum_lr"}};
	for (size_t i = 0; i < kIds.size(); ++i) {
		CHECK(decls[i].recipe.id == kIds[i]);
		CHECK(static_cast<uint32_t>(decls[i].id) == i + 1u);
		CHECK(isValidMathRecipe(decls[i].recipe));
		const MathRecipeDecl* byName = findMathRecipeDecl(kIds[i]);
		REQUIRE(byName != nullptr);
		CHECK(byName == &decls[i]);
		CHECK(mathRecipeDeclById(decls[i].id) == &decls[i]);
		CHECK(mathRecipeDeclById(RecipeId{static_cast<uint32_t>(i + 1u)}) == &decls[i]);
		CHECK(decls[i].recipe.mode == MathRecipeMode::autogradFunction);
	}
	CHECK(findMathRecipeDecl("no_such_recipe") == nullptr);
	CHECK(mathRecipeDeclById(RecipeId{0}) == nullptr);
	CHECK(mathRecipeDeclById(RecipeId{6}) == nullptr);
	std::vector<MathRecipe> allRecipes = allCatalogRecipes();
	CHECK(isValidMathRecipeSet(allRecipes));

	// ── rcas（门牌 1）端口/归属/内核身份逐项 ──
	{
		const MathRecipe& r = decls[0].recipe;
		CHECK(r.forwardPassState == kUpscaleRcasState);
		CHECK(r.primaryOutputBinding == "g_dAdjoint");
		CHECK(r.adjoint.adjointPassState == kTrainingRcasAdjointState);
		REQUIRE(r.ports.size() == 7u);
		CHECK(r.ports[0].role == RecipePortRole::externalSlot);
		CHECK(r.ports[0].externalSlot == RecipeExternalSlot::exposure);
		CHECK(r.ports[0].shaderBinding == "g_inputExposure");
		CHECK(r.ports[0].edge.viewName == kUpscaleDefaultExposureName);
		CHECK(r.ports[1].shaderBinding == "g_dloss");
		CHECK(r.ports[1].edge.viewName == kTrainingDlossName);
		CHECK(r.ports[2].shaderBinding == "g_rcasInput");
		CHECK(r.ports[2].phase == RecipeEdgePhase::phaseA);
		CHECK(r.ports[2].phaseRole == RecipePhaseRole::current);
		CHECK(r.ports[2].phaseGroup == RecipePhaseGroup::internalUpscaled);
		CHECK(r.ports[3].shaderBinding == "g_rcasInput");
		CHECK(r.ports[3].phase == RecipeEdgePhase::phaseB);
		CHECK(r.ports[4].role == RecipePortRole::paramBuffer);
		CHECK(r.ports[4].shaderBinding == "g_trainableParams");
		CHECK(r.ports[5].direction == RecipeEdgeDirection::output);
		CHECK(r.ports[5].shaderBinding == "g_dAdjoint");
		CHECK(r.ports[6].shaderBinding == "g_dparamsPartial");
		const std::array<std::string_view, 7> kExpectedOps{{
			"upscaleApproxReciprocalDeriv", "upscaleRcasLuma2", "upscaleRcasNoiseResidual",
			"upscaleRcasNoiseFactor", "upscaleRcasRingLobe", "upscaleRcasResolve",
			"upscaleRcasFilterColors"}};
		REQUIRE(r.ops.size() == kExpectedOps.size());
		for (size_t i = 0; i < kExpectedOps.size(); ++i)
			CHECK(r.ops[i].name == kExpectedOps[i]);
		const auto grads = mathRecipeGradManifestIds(r);
		const std::array<std::string_view, 6> kExpectedGradIds{{
			"grad_51", "grad_52", "grad_53", "grad_54", "grad_55", "grad_58"}};
		REQUIRE(grads.size() == kExpectedGradIds.size());
		for (size_t i = 0; i < kExpectedGradIds.size(); ++i)
			CHECK(grads[i] == kExpectedGradIds[i]);
		const auto params = mathRecipeParamRefs(r);
		REQUIRE(params.size() == 1u);
		CHECK(params[0] == "sharpness");
		CHECK(r.adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper);
		CHECK(r.adjoint.wrapperEntry == "trainingRcasFilter");
		CHECK(r.adjoint.sourceModule == "kdx/shaders/training_rcas_adjoint.comp.slang");
	}
	// ── reactivity（门牌 2，pass5）──
	{
		const MathRecipe& r = decls[1].recipe;
		CHECK(r.forwardPassState == kUpscalePrepareReactivityState);
		CHECK(r.primaryOutputBinding == "g_reactivityPartial");
		CHECK(r.adjoint.adjointPassState == kTrainingReactivityAdjointState);
		REQUIRE(r.ports.size() == 12u);
		CHECK(r.ports[0].externalSlot == RecipeExternalSlot::reactivityMask);
		CHECK(r.ports[0].shaderBinding == "g_inputReactiveMask");
		CHECK(r.ports[1].shaderBinding == "g_accumDmask");
		CHECK(r.ports[2].shaderBinding == "g_instabilityDmask");
		CHECK(r.ports[7].phase == RecipeEdgePhase::phaseA);
		CHECK(r.ports[7].phaseGroup == RecipePhaseGroup::accumulation);
		CHECK(r.ports[7].shaderBinding == "g_accumulationSrv");
		CHECK(r.ports[8].phase == RecipeEdgePhase::phaseB);
		CHECK(r.ports[9].role == RecipePortRole::paramBuffer);
		CHECK(r.ports[10].shaderBinding == "g_reactivityPartial");
		CHECK(r.ports[11].role == RecipePortRole::sampler);
		CHECK(r.ports[11].samplerRole == RecipeSamplerRole::linearClamp);
		const auto grads = mathRecipeGradManifestIds(r);
		REQUIRE(grads.size() == 11u);
		CHECK(grads.front() == "grad_20");
		CHECK(grads[9] == "grad_29");
		CHECK(grads[10] == "grad_58");
		const auto params = mathRecipeParamRefs(r);
		const std::array<std::string_view, 4> kParams{{
			"accumulation_added_per_frame", "min_disocclusion_accumulation",
			"reactiveness_scale", "shading_change_scale"}};
		REQUIRE(params.size() == kParams.size());
		for (size_t i = 0; i < kParams.size(); ++i)
			CHECK(params[i] == kParams[i]);
		CHECK(r.adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper);
		CHECK(r.adjoint.wrapperEntry == "trainingReactivityReplay");
	}
	// ── instability（门牌 3，pass6）──
	{
		const MathRecipe& r = decls[2].recipe;
		CHECK(r.forwardPassState == kUpscaleLumaInstabilityState);
		CHECK(r.primaryOutputBinding == "g_dmask");
		CHECK(r.adjoint.adjointPassState == kTrainingInstabilityAdjointState);
		REQUIRE(r.ports.size() == 10u);
		CHECK(r.ports[0].externalSlot == RecipeExternalSlot::exposure);
		CHECK(r.ports[4].phaseGroup == RecipePhaseGroup::lumaHistory);
		CHECK(r.ports[6].phaseGroup == RecipePhaseGroup::currentLuma);
		CHECK(r.ports[4].phaseRole == RecipePhaseRole::current);
		CHECK(r.ports[6].phaseRole == RecipePhaseRole::current);
		CHECK(r.ports[8].direction == RecipeEdgeDirection::output);
		CHECK(r.ports[9].role == RecipePortRole::sampler);
		CHECK(mathRecipeParamRefs(r).empty());
		const auto grads = mathRecipeGradManifestIds(r);
		const std::array<std::string_view, 5> kGrads{{
			"grad_30", "grad_31", "grad_32", "grad_33", "grad_58"}};
		REQUIRE(grads.size() == kGrads.size());
		for (size_t i = 0; i < kGrads.size(); ++i)
			CHECK(grads[i] == kGrads[i]);
	}
	// ── accum（门牌 4，pass7 HR）──
	{
		const MathRecipe& r = decls[3].recipe;
		CHECK(r.forwardPassState == kUpscaleAccumulateSharpenState);
		CHECK(r.primaryOutputBinding == "g_accumPartial");
		CHECK(r.adjoint.adjointPassState == kTrainingAccumAdjointState);
		REQUIRE(r.ports.size() == 14u);
		CHECK(r.ports[6].source == RecipeBindingSource::chainColorInput);
		CHECK(r.ports[6].edge.viewName == kRecipeChainColorInputRole);
		CHECK(r.ports[6].shaderBinding == "g_inputColor");
		CHECK(r.ports[7].phase == RecipeEdgePhase::phaseA);
		CHECK(r.ports[7].phaseRole == RecipePhaseRole::opposite);
		CHECK(r.ports[7].phaseGroup == RecipePhaseGroup::internalUpscaled);
		CHECK(r.ports[7].shaderBinding == "g_historyInternal");
		CHECK(r.ports[8].phase == RecipeEdgePhase::phaseB);
		CHECK(r.ports[8].phaseRole == RecipePhaseRole::opposite);
		CHECK(r.ports[9].role == RecipePortRole::paramBuffer);
		CHECK(r.ports[13].role == RecipePortRole::sampler);
		const auto grads = mathRecipeGradManifestIds(r);
		REQUIRE(grads.size() == 18u);
		CHECK(grads.front() == "grad_34");
		CHECK(grads[16] == "grad_50");
		CHECK(grads[17] == "grad_58");
		const auto params = mathRecipeParamRefs(r);
		REQUIRE(params.size() == 1u);
		CHECK(params[0] == "velocity_factor");
		CHECK(r.adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper);
		CHECK(r.adjoint.wrapperEntry == "trainingAccumReplay");
	}
	// ── accum_lr（门牌 5）：manualEntry + primaryOutput g_dmask ──
	{
		const MathRecipe& r = decls[4].recipe;
		CHECK(r.forwardPassState == kUpscaleAccumulateSharpenState);
		CHECK(r.primaryOutputBinding == "g_dmask");
		CHECK(r.adjoint.adjointPassState == kTrainingAccumLrAdjointState);
		REQUIRE(r.ports.size() == 4u);
		CHECK(r.ports[0].shaderBinding == "g_dmaskLocal");
		CHECK(r.ports[1].shaderBinding == "g_dlumaLocal");
		CHECK(r.ports[2].shaderBinding == "g_dmask");
		CHECK(r.ports[2].direction == RecipeEdgeDirection::output);
		CHECK(r.ports[3].shaderBinding == "g_dluma");
		const std::array<std::string_view, 2> kGrads{{"grad_46", "grad_56"}};
		const auto grads = mathRecipeGradManifestIds(r);
		REQUIRE(grads.size() == kGrads.size());
		for (size_t i = 0; i < kGrads.size(); ++i)
			CHECK(grads[i] == kGrads[i]);
		CHECK(mathRecipeParamRefs(r).empty());
		CHECK(r.adjoint.kind == RecipeAdjointKind::manualEntry);
		CHECK(r.adjoint.entry == "main");
		CHECK(r.adjoint.wrapperEntry.empty());
		CHECK(r.adjoint.sourceModule == "kdx/shaders/training_accum_lr_adjoint.comp.slang");
	}

	// 所有非动态绑定视图在 catalog 存在（kind 对应；sampler 角色占位名除外）。
	for (const MathRecipeDecl& decl : decls) {
		const MathRecipe& r = decl.recipe;
		for (const MathRecipePort& port : r.ports) {
			if (port.role == RecipePortRole::sampler) {
				CHECK(port.edge.viewName == kRecipeSamplerRoleName);
				continue;
			}
			if (port.source == RecipeBindingSource::chainColorInput) {
				CHECK(port.edge.viewName == kRecipeChainColorInputRole);
				continue;
			}
			if (port.edge.kind == MathResourceKind::image)
				CHECK_MESSAGE(findImageViewDecl(port.edge.viewName) != nullptr,
					decl.recipe.id << " 端口视图不在 catalog: " << port.edge.viewName);
			else if (port.edge.kind == MathResourceKind::buffer)
				CHECK_MESSAGE(findBufferViewDecl(port.edge.viewName) != nullptr,
					decl.recipe.id << " 端口 buffer 不在 catalog: " << port.edge.viewName);
		}
		CHECK(!r.adjoint.note.empty());
		std::string adjSource;
		REQUIRE_MESSAGE(readFile(std::string{r.adjoint.sourceModule}, adjSource),
			"读不到伴随 shader 源码 " << r.adjoint.sourceModule);
		const std::string_view symbol = r.adjoint.kind == RecipeAdjointKind::manualEntry
			? r.adjoint.entry : r.adjoint.wrapperEntry;
		CHECK_MESSAGE(adjSource.find(std::string{symbol}) != std::string::npos,
			r.id << " 伴随入口符号不在源码里: " << symbol);
	}

	// 边界适配器注册表 24 条：全过校验器 + 唯一 + 被 op/端口归属并集引用 + 锚在源码。
	const auto boundaries = boundaryOpDecls();
	REQUIRE(boundaries.size() == 24u);
	for (const BoundaryOpSpec& spec : boundaries) {
		CHECK(isValidBoundaryOpSpec(spec));
		CHECK(findBoundaryOpDecl(spec.id) == &spec);
		int refCount = 0;
		for (const MathRecipeDecl& decl : decls)
			if (containsId(mathRecipeBoundaryOpIds(decl.recipe), spec.id))
				++refCount;
		CHECK_MESSAGE(refCount >= 1, "边界声明未被任何 recipe 引用: " << spec.id);
		std::string source;
		REQUIRE_MESSAGE(readFile(std::string{spec.sourceFile}, source),
			"读不到边界 op 源码 " << spec.sourceFile);
		CHECK_MESSAGE(source.find(std::string{spec.sourceAnchor}) != std::string::npos,
			"边界 op 锚漂: " << spec.id);
	}
	CHECK(findBoundaryOpDecl("no_such_boundary") == nullptr);
	CHECK(containsId(mathRecipeBoundaryOpIds(decls[0].recipe), "rcas.store_ste"));
	CHECK(containsId(mathRecipeBoundaryOpIds(decls[3].recipe), "accum.history_detach"));
	CHECK(containsId(mathRecipeBoundaryOpIds(decls[4].recipe), "transpose.bilinear_weight"));
	CHECK(containsId(mathRecipeBoundaryOpIds(decls[1].recipe), "reactivity.history_detach"));
	CHECK(containsId(mathRecipeBoundaryOpIds(decls[2].recipe), "instability.history_detach"));

	// edgePolicy：6 条历史读边（3 对 phaseA+B）全标 historyDetach，其余端口全 normal。
	{
		int historyDetachCount = 0;
		int historyDetachBoundaries = 0;
		for (const BoundaryOpSpec& spec : boundaries)
			if (spec.kind == BoundaryOpKind::historyDetach)
				++historyDetachBoundaries;
		CHECK(historyDetachBoundaries == 3);
		for (const MathRecipeDecl& decl : decls) {
			const MathRecipe& r = decl.recipe;
			for (const MathRecipePort& port : r.ports) {
				const bool isPolicy = port.edgePolicy == RecipeEdgePolicy::historyDetach;
				if (isPolicy) {
					++historyDetachCount;
					CHECK(port.direction == RecipeEdgeDirection::input);
					CHECK(port.usage == RecipeEdgeUsage::sampleRead);
					CHECK(port.edge.kind == MathResourceKind::image);
					CHECK(port.phase != RecipeEdgePhase::single);
				} else {
					CHECK(port.edgePolicy == RecipeEdgePolicy::normal);
				}
			}
		}
		CHECK(historyDetachCount == 6);
		for (size_t i : {7u, 8u}) {
			CHECK(decls[3].recipe.ports[i].edgePolicy == RecipeEdgePolicy::historyDetach);
			CHECK(decls[1].recipe.ports[i].edgePolicy == RecipeEdgePolicy::historyDetach);
		}
		for (size_t i : {4u, 5u})
			CHECK(decls[2].recipe.ports[i].edgePolicy == RecipeEdgePolicy::historyDetach);
		// 不标：rcas g_rcasInput（同帧可微数据）、instability g_currentLuma（当前帧 luma）。
		for (size_t i : {2u, 3u})
			CHECK(decls[0].recipe.ports[i].edgePolicy == RecipeEdgePolicy::normal);
		for (size_t i : {6u, 7u})
			CHECK(decls[2].recipe.ports[i].edgePolicy == RecipeEdgePolicy::normal);
	}

	// loss/reduction 声明保留：3 条（loss / lossReduce / dparamsReduce）+ 源码锚存在。
	{
		const auto reductions = mathReductionOpDecls();
		REQUIRE(reductions.size() == 3u);
		CHECK(isValidMathReductionOpSet(reductions));
		const std::array<std::string_view, 3> kStates{{
			kTrainingLossState, kTrainingLossReduceState, kTrainingDparamsReduceState}};
		const std::array<MathReductionOpRole, 3> kRoles{{
			MathReductionOpRole::loss, MathReductionOpRole::lossReduce,
			MathReductionOpRole::dparamsReduce}};
		for (size_t i = 0; i < reductions.size(); ++i) {
			CHECK(reductions[i].passState == kStates[i]);
			CHECK(reductions[i].role == kRoles[i]);
			CHECK(isValidMathReductionOpSpec(reductions[i]));
			CHECK(findMathReductionOpDecl(kStates[i]) == &reductions[i]);
			CHECK(!reductions[i].note.empty());
			std::string source;
			REQUIRE_MESSAGE(readFile(std::string{reductions[i].sourceFile}, source),
				"读不到归约 op 源码 " << reductions[i].sourceFile);
			CHECK_MESSAGE(source.find(std::string{reductions[i].sourceAnchor}) != std::string::npos,
				"归约 op 锚漂: " << reductions[i].passState);
		}
		CHECK(findMathReductionOpDecl("no_such_reduction") == nullptr);
		// 校验器反锚：空字段 / 越界 role / 重复 passState / 空集合。
		MathReductionOpSpec bad = reductions[0];
		bad.passState = {};
		CHECK_FALSE(isValidMathReductionOpSpec(bad));
		bad = reductions[0];
		bad.sourceFile = {};
		CHECK_FALSE(isValidMathReductionOpSpec(bad));
		bad = reductions[0];
		bad.sourceAnchor = {};
		CHECK_FALSE(isValidMathReductionOpSpec(bad));
		bad = reductions[0];
		bad.note = {};
		CHECK_FALSE(isValidMathReductionOpSpec(bad));
		bad = reductions[0];
		bad.role = static_cast<MathReductionOpRole>(99);
		CHECK_FALSE(isValidMathReductionOpSpec(bad));
		const std::array<MathReductionOpSpec, 2> dupReduction{{
			reductions[0], reductions[0]}};
		CHECK_FALSE(isValidMathReductionOpSet(dupReduction));
		CHECK_FALSE(isValidMathReductionOpSet(std::span<const MathReductionOpSpec>{}));
	}
}

TEST_CASE("MathRecipe 编译器：5 条 recipe 纯推导执行描述 + 逆拓扑 + 反射/push 元数据正反锚") {
	CatalogGraphView graphFixture;
	auto catalog = allCatalogRecipes();
	auto graph = graphFixture.view();

	for (const MathRecipe& r : catalog)
		for (const MathRecipePort& p : r.ports)
			REQUIRE_MESSAGE(p.shaderBinding.size() < 100u,
				"bad port shaderBinding in " << r.id << " len=" << p.shaderBinding.size());
	const MathRecipeBackwardPlan plan = compileMathRecipeBackwardPlan(catalog, graph);
	REQUIRE_MESSAGE(plan.ok, plan.refusal.message);
	const std::array<std::string_view, 5> kOrder{{
		"rcas", "accum", "accum_lr", "instability", "reactivity"}};
	REQUIRE(plan.orderedRecipeIds.size() == kOrder.size());
	for (size_t i = 0; i < kOrder.size(); ++i)
		CHECK(plan.orderedRecipeIds[i] == kOrder[i]);
	REQUIRE(plan.descs.size() == 5u);
	for (const RgComputeExecutionDesc& d : plan.descs) {
		CHECK(d.entry == "main");
		CHECK(d.anchorPass == kTonemapState);
		CHECK(d.pushSize > 0u);
		CHECK(!d.pushFields.empty());
		for (const RgComputePushFieldSource& f : d.pushFields) {
			CHECK((f.sourceKind == UpscalePushSourceKind::dispatchWidth
				|| f.sourceKind == UpscalePushSourceKind::dispatchHeight
				|| f.sourceKind == UpscalePushSourceKind::frameConstant));
			CHECK(!f.sourceKey.empty());
			if (f.sourceKind == UpscalePushSourceKind::frameConstant) {
				const UpscaleCanonicalPushField* canonical
					= findUpscaleCanonicalPushField(f.sourceKey);
				REQUIRE(canonical != nullptr);
				CHECK(f.frameOffset == canonical->offset);
				CHECK(f.size == canonical->size);
			} else {
				CHECK(f.frameOffset == 0u);
			}
		}
		std::string pushError;
		CHECK_MESSAGE(validateRecipePushPlan(d, sizeof(UpscaleConstants), pushError),
			d.recipeId << ": " << pushError);
		UpscaleConstants constants{};
		constants.renderSize[0] = 320;
		constants.renderSize[1] = 180;
		constants.upscaleSize[0] = 640;
		constants.upscaleSize[1] = 360;
		constants.deltaPreExposure = 1.0f;
		const std::span<const uint8_t> constantBytes{
			reinterpret_cast<const uint8_t*>(&constants), sizeof(constants)};
		std::vector<uint8_t> packed(d.pushSize, uint8_t{0xAA});
		CHECK_MESSAGE(packRecipePushBytes(d, constantBytes, 320u, 180u, packed, pushError),
			d.recipeId << ": " << pushError);
		// width/height 字段写进反射偏移。
		for (const RgComputePushFieldSource& f : d.pushFields) {
			if (f.sourceKind == UpscalePushSourceKind::dispatchWidth) {
				uint32_t got = 0u;
				std::memcpy(&got, packed.data() + f.offset, sizeof(got));
				CHECK(got == 320u);
			}
			if (f.sourceKind == UpscalePushSourceKind::dispatchHeight) {
				uint32_t got = 0u;
				std::memcpy(&got, packed.data() + f.offset, sizeof(got));
				CHECK(got == 180u);
			}
		}
		// 反锚：类型不符 / 未知来源 / 写越界 / 字段 size 不符 → 硬拒绝。
		{
			RgComputeExecutionDesc bad = d;
			bool changed = false;
			for (RgComputePushFieldSource& f : bad.pushFields)
				if (f.sourceKind == UpscalePushSourceKind::frameConstant) {
					f.typeKind = ComputePushFieldKind::Other;
					changed = true;
					break;
				}
			if (!changed)
				bad.pushFields[0].typeKind = ComputePushFieldKind::Other;
			CHECK_FALSE(validateRecipePushPlan(bad, sizeof(UpscaleConstants), pushError));
		}
		{
			RgComputeExecutionDesc bad = d;
			bad.pushFields[0].sourceKind = static_cast<UpscalePushSourceKind>(99);
			CHECK_FALSE(validateRecipePushPlan(bad, sizeof(UpscaleConstants), pushError));
		}
		{
			RgComputeExecutionDesc bad = d;
			bad.pushSize = 1u;
			CHECK_FALSE(validateRecipePushPlan(bad, sizeof(UpscaleConstants), pushError));
			std::vector<uint8_t> wrong(2u, uint8_t{0});
			CHECK_FALSE(packRecipePushBytes(bad, constantBytes, 1u, 1u, wrong, pushError));
		}
		{
			RgComputeExecutionDesc bad = d;
			bool changed = false;
			for (RgComputePushFieldSource& f : bad.pushFields)
				if (f.sourceKind == UpscalePushSourceKind::frameConstant) {
					f.frameOffset = static_cast<uint32_t>(sizeof(UpscaleConstants));
					changed = true;
					break;
				}
			if (changed)
				CHECK_FALSE(validateRecipePushPlan(bad, sizeof(UpscaleConstants), pushError));
		}
	}
	// rcas
	{
		const RgComputeExecutionDesc& d = plan.descs[0];
		CHECK(d.passState == kTrainingRcasAdjointState);
		CHECK(d.shaderKey == "training_rcas_adjoint.comp.slang");
		CHECK(d.spvPath == "generated_shaders/training_rcas_adjoint.comp.spv");
		CHECK(d.workgroup == std::array<uint32_t, 3>{{16u, 16u, 1u}});
		CHECK(d.sizeFromAttachment == kTrainingRcasDinputName);
		CHECK(d.pushSize == 8u);
		CHECK(d.primaryExtentBase == RgComputeExtentBase::swapchain);
		CHECK(d.prerequisitePassStates.empty());
		REQUIRE(d.bindings.size() == 6u);
		for (size_t i = 0; i < d.bindings.size(); ++i)
			CHECK(d.bindings[i].binding == i);
		CHECK(d.bindings[0].role == RgComputeBindingRole::externalSlot);
		CHECK(d.bindings[0].externalSlot == RecipeExternalSlot::exposure);
		CHECK(d.bindings[1].role == RgComputeBindingRole::phasePair);
		CHECK(d.bindings[1].phaseViewEven == kUpscaleInternalUpscaled2Name);
		CHECK(d.bindings[1].phaseViewOdd == kUpscaleInternalUpscaled1Name);
		CHECK(d.bindings[2].role == RgComputeBindingRole::graphAttachment);
		CHECK(d.bindings[3].role == RgComputeBindingRole::graphAttachment);
		CHECK(d.bindings[5].role == RgComputeBindingRole::paramBuffer);
		REQUIRE(d.pushFields.size() == 2u);
		CHECK(d.pushFields[0].name == "width");
		CHECK(d.pushFields[0].sourceKey == "dispatch.width");
		CHECK(d.pushFields[1].name == "height");
		CHECK(d.pushFields[1].sourceKey == "dispatch.height");
		REQUIRE(d.edges.size() == 6u);
		CHECK(d.edges[0].attachment == kTrainingDlossName);
		CHECK(d.edges[1].attachment == kUpscaleInternalUpscaled1Name);
		CHECK(d.edges[2].attachment == kUpscaleInternalUpscaled2Name);
		CHECK(d.edges[3].attachment == kUpscaleParamBufferName);
		CHECK(d.edges[3].usage == RecipeEdgeUsage::storageRead);
		CHECK(d.edges[4].attachment == kTrainingRcasDinputName);
		CHECK(d.edges[5].attachment == kTrainingDparamsPartialName);
		for (const RgRecipeEdgeDesc& edge : d.edges)
			CHECK(edge.edgePolicy == RecipeEdgePolicy::normal);
	}
	// accum
	{
		const RgComputeExecutionDesc& d = plan.descs[1];
		CHECK(d.passState == kTrainingAccumAdjointState);
		CHECK(d.workgroup == std::array<uint32_t, 3>{{16u, 16u, 1u}});
		CHECK(d.sizeFromAttachment == kTrainingAccumPartialName);
		CHECK(d.pushSize == 68u);
		CHECK(d.primaryExtentBase == RgComputeExtentBase::swapchain);
		REQUIRE(d.prerequisitePassStates.size() == 1u);
		CHECK(d.prerequisitePassStates[0] == kTrainingRcasAdjointState);
		REQUIRE(d.bindings.size() == 13u);
		const RgComputeBindingDesc* history = nullptr;
		for (const RgComputeBindingDesc& b : d.bindings)
			if (b.name == "g_historyInternal")
				history = &b;
		REQUIRE(history != nullptr);
		CHECK(history->role == RgComputeBindingRole::phasePair);
		CHECK(history->phaseRole == RecipePhaseRole::opposite);
		CHECK(history->phaseViewEven == kUpscaleInternalUpscaled1Name);
		CHECK(history->phaseViewOdd == kUpscaleInternalUpscaled2Name);
		REQUIRE(d.pushFields.size() == 11u);
		CHECK(d.pushFields[2].name == "renderSize");
		CHECK(d.pushFields[2].sourceKind == UpscalePushSourceKind::frameConstant);
		CHECK(d.pushFields[2].sourceKey == "renderSize");
		REQUIRE(d.edges.size() == 12u);
		CHECK(d.edges[0].attachment == kTrainingRcasDinputName);
		CHECK(d.edges[5].attachment == graphFixture.chainColor);
		CHECK(d.edges[6].attachment == kUpscaleInternalUpscaled1Name);
		CHECK(d.edges[7].attachment == kUpscaleInternalUpscaled2Name);
		CHECK(d.edges[8].attachment == kUpscaleParamBufferName);
		CHECK(d.edges[9].attachment == kTrainingAccumPartialName);
		CHECK(d.edges[10].attachment == kTrainingAccumDmaskLocalName);
		CHECK(d.edges[11].attachment == kTrainingAccumDlumaLocalName);
		for (size_t i = 0; i < d.edges.size(); ++i)
			CHECK(d.edges[i].edgePolicy == ((i == 6u || i == 7u)
				? RecipeEdgePolicy::historyDetach : RecipeEdgePolicy::normal));
	}
	// accum_lr
	{
		const RgComputeExecutionDesc& d = plan.descs[2];
		CHECK(d.passState == kTrainingAccumLrAdjointState);
		CHECK(d.workgroup == std::array<uint32_t, 3>{{8u, 8u, 1u}});
		CHECK(d.sizeFromAttachment == kTrainingAccumDmaskName);
		CHECK(d.pushSize == 40u);
		CHECK(d.primaryExtentBase == RgComputeExtentBase::render);
		REQUIRE(d.prerequisitePassStates.size() == 1u);
		CHECK(d.prerequisitePassStates[0] == kTrainingAccumAdjointState);
		REQUIRE(d.bindings.size() == 4u);
		CHECK(d.bindings[0].name == "g_dmaskLocal");
		CHECK(d.bindings[2].role == RgComputeBindingRole::graphAttachment);
		CHECK(d.bindings[2].writable);
		REQUIRE(d.edges.size() == 4u);
		CHECK(d.edges[0].attachment == kTrainingAccumDmaskLocalName);
		CHECK(d.edges[1].attachment == kTrainingAccumDlumaLocalName);
		CHECK(d.edges[2].attachment == kTrainingAccumDmaskName);
		CHECK(d.edges[3].attachment == kTrainingAccumDlumaName);
		for (const RgRecipeEdgeDesc& edge : d.edges)
			CHECK(edge.edgePolicy == RecipeEdgePolicy::normal);
	}
	// instability
	{
		const RgComputeExecutionDesc& d = plan.descs[3];
		CHECK(d.passState == kTrainingInstabilityAdjointState);
		CHECK(d.workgroup == std::array<uint32_t, 3>{{8u, 8u, 1u}});
		CHECK(d.sizeFromAttachment == kTrainingInstabilityDmaskName);
		CHECK(d.pushSize == 52u);
		CHECK(d.primaryExtentBase == RgComputeExtentBase::render);
		REQUIRE(d.prerequisitePassStates.size() == 1u);
		CHECK(d.prerequisitePassStates[0] == kTrainingAccumLrAdjointState);
		REQUIRE(d.bindings.size() == 8u);
		CHECK(d.bindings[7].role == RgComputeBindingRole::sampler);
		const RgComputeBindingDesc* lumaHistory = nullptr;
		for (const RgComputeBindingDesc& b : d.bindings)
			if (b.name == "g_lumaHistorySrv")
				lumaHistory = &b;
		REQUIRE(lumaHistory != nullptr);
		CHECK(lumaHistory->phaseViewEven == kUpscaleLumaHistory1Name);
		CHECK(lumaHistory->phaseViewOdd == kUpscaleLumaHistory2Name);
		REQUIRE(d.pushFields.size() == 8u);
		REQUIRE(d.edges.size() == 8u);
		for (size_t i = 0; i < d.edges.size(); ++i)
			CHECK(d.edges[i].edgePolicy == ((i == 3u || i == 4u)
				? RecipeEdgePolicy::historyDetach : RecipeEdgePolicy::normal));
	}
	// reactivity
	{
		const RgComputeExecutionDesc& d = plan.descs[4];
		CHECK(d.passState == kTrainingReactivityAdjointState);
		CHECK(d.workgroup == std::array<uint32_t, 3>{{16u, 16u, 1u}});
		CHECK(d.sizeFromAttachment == kTrainingReactivityPartialName);
		CHECK(d.pushSize == 60u);
		CHECK(d.primaryExtentBase == RgComputeExtentBase::render);
		REQUIRE(d.prerequisitePassStates.size() == 2u);
		CHECK(d.prerequisitePassStates[0] == kTrainingAccumLrAdjointState);
		CHECK(d.prerequisitePassStates[1] == kTrainingInstabilityAdjointState);
		REQUIRE(d.bindings.size() == 11u);
		const RgComputeBindingDesc* accum = nullptr;
		for (const RgComputeBindingDesc& b : d.bindings)
			if (b.name == "g_accumulationSrv")
				accum = &b;
		REQUIRE(accum != nullptr);
		CHECK(accum->phaseViewEven == kUpscaleAccumulation1Name);
		CHECK(accum->phaseViewOdd == kUpscaleAccumulation2Name);
		CHECK(d.bindings[8].role == RgComputeBindingRole::sampler);
		CHECK(d.bindings[9].role == RgComputeBindingRole::paramBuffer);
		REQUIRE(d.pushFields.size() == 8u);
		REQUIRE(d.edges.size() == 10u);
		CHECK(d.edges[0].attachment == kTrainingAccumDmaskName);
		CHECK(d.edges[1].attachment == kTrainingInstabilityDmaskName);
		CHECK(d.edges[6].attachment == kUpscaleAccumulation1Name);
		CHECK(d.edges[7].attachment == kUpscaleAccumulation2Name);
		CHECK(d.edges[8].attachment == kUpscaleParamBufferName);
		CHECK(d.edges[9].attachment == kTrainingReactivityPartialName);
		for (size_t i = 0; i < d.edges.size(); ++i)
			CHECK(d.edges[i].edgePolicy == ((i == 6u || i == 7u)
				? RecipeEdgePolicy::historyDetach : RecipeEdgePolicy::normal));
	}

	// 负锚 1：缺导数入口（auto 模式 wrapperEntry 为空）→ missingDerivativeEntry。
	{
		MathRecipe bad = catalog[0];
		bad.adjoint.wrapperEntry = "";
		const MathRecipeCompileResult r = compileMathRecipeAdjoint(bad, catalog, graph);
		CHECK_FALSE(r.ok);
		CHECK(r.refusal.code == MathRecipeCompileError::missingDerivativeEntry);
	}
	// 负锚 2：端口 shaderBinding 改成 shader 不存在的名字 → missingBinding。
	{
		MathRecipe bad = catalog[0];
		std::array<MathRecipePort, 7> ports{};
		for (size_t i = 0; i < ports.size(); ++i)
			ports[i] = bad.ports[i];
		ports[1].shaderBinding = "g_noSuchBinding";
		bad.ports = ports;
		const MathRecipeCompileResult r = compileMathRecipeAdjoint(bad, catalog, graph);
		CHECK_FALSE(r.ok);
		CHECK(r.refusal.code == MathRecipeCompileError::missingBinding);
	}
	// 负锚 3：缺反射元数据（不存在的伴随 shader 模块）→ invalidRecipe 或 reflectionMissing。
	{
		MathRecipe bad = catalog[0];
		bad.adjoint.sourceModule = "kdx/shaders/no_such_adjoint.comp.slang";
		const MathRecipeCompileResult r = compileMathRecipeAdjoint(bad, catalog, graph);
		CHECK_FALSE(r.ok);
		CHECK((r.refusal.code == MathRecipeCompileError::reflectionMissing
			|| r.refusal.code == MathRecipeCompileError::missingBinding));
	}
	// 负锚 4：端口依赖成环（accum 消费 accum_lr 的 dmask 输出）→ dependencyCycle。
	{
		std::vector<MathRecipe> cyclic = catalog;
		std::array<MathRecipePort, 14> accumPorts{};
		for (size_t i = 0; i < accumPorts.size(); ++i)
			accumPorts[i] = cyclic[3].ports[i];
		accumPorts[1].edge.viewName = kTrainingAccumDmaskName;
		cyclic[3].ports = accumPorts;
		const MathRecipeBackwardPlan p = compileMathRecipeBackwardPlan(cyclic, graph);
		CHECK_FALSE(p.ok);
		CHECK(p.refusal.code == MathRecipeCompileError::dependencyCycle);
		CHECK(p.descs.empty());
	}
	// 负锚 5：缺生产者（输入视图在图视图里没有、也没有 recipe 产出）→ missingProducer。
	{
		std::vector<MathRecipe> missing = catalog;
		std::array<MathRecipePort, 4> lrPorts{};
		for (size_t i = 0; i < lrPorts.size(); ++i)
			lrPorts[i] = missing[4].ports[i];
		lrPorts[1].edge.viewName = kTrainingGtName;  // catalog 有、图视图无、无 recipe 产出
		missing[4].ports = lrPorts;
		const MathRecipeBackwardPlan p = compileMathRecipeBackwardPlan(missing, graph);
		CHECK_FALSE(p.ok);
		CHECK(p.refusal.code == MathRecipeCompileError::missingProducer);
		CHECK(p.descs.empty());
	}
	// 负锚 6：缺主输出标注 → 声明校验拒（invalidRecipe）。
	{
		MathRecipe bad = catalog[0];
		bad.primaryOutputBinding = "";
		const MathRecipeCompileResult r = compileMathRecipeAdjoint(bad, catalog, graph);
		CHECK_FALSE(r.ok);
		CHECK(r.refusal.code == MathRecipeCompileError::invalidRecipe);
	}
}

}  // namespace Knodax
