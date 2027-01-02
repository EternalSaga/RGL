module;
#include <doctest/doctest.h>
/**
 * test_lua_graph_plan —— S1 spike：Lua 显式 typed builder 产出的 `RgFeaturePlan`
 * 与手写 C++ plan 逐位等价（`git:docs/Lua渲染图_提议 §7 S1`）。
 *
 * ## 被测
 *
 * `kdx/scene/lua_plan/lua_graph_plan.cppm`（接口）+ `lua_graph_plan_impl.cppm`（FFI 面 / builder）。
 * 判据分四组：
 *  ① **正向等价**：同一份编辑（append water_out + insert compute water before tonemap +
 *    两条 sampleRead 输入 + storageImageWrite 输出 + redirect tonemap 的场景色输入）
 *    分别由 C++ plan 与 Lua plan 落到 `deferredRenderGraphDesc()` 的副本上 ⟹ 活动图摘要 /
 *    附件表摘要逐位相同、diff 三段为空、两边都能过 compileRenderGraph；
 *  ② **确定性**：同一脚本求值两次，ops 逐字段相同且落图哈希相同；
 *  ③ **负例**：未知 usage → `invalidEdit`；未知锚点 → `applyFeaturePlan` 的
 *    `missingAnchor`；语法错误 / `error("x")` → 消息带文件与行号；
 *  ④ **指令预算**：`while true do end` 的 plan 返回 `invalidEdit`，进程不挂。
 *
 * 纯 CPU：不建 VkDevice、不启动引擎。变异红线：builder 少发一条 op、ops 顺序换了、
 * usage 词表抄错、预算没设 ⟹ 对应组必红。多 feature provider 组另有两条：
 * 「resolve 只认首个 feature」「失败 load 清空/覆盖全部 host」⟹ 对应用例必红。
 */
export module test_lua_graph_plan;

import kdxstd;
import file_io;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_runtime_plan;  // builtinRuntimeResourcePlan（rg.entry 的独立见证）
import pass_vocabulary;  // P3 recipe base：kUpscaleRcasState / kTonemapState
#if KDX_TRAINING_ENABLED
import training_pass_states;  // P4-B2 recipe 反向 pass state（训练自持）
import training_graph_attachments;  // Stage 5：训练附件名常量（自 render_graph_contracts 迁出）
import training_graph_extension;  // 训练扩展注册（其 onRegister 登记 recipe/view 目录）
import training_config;
import subsystem_identity;
#endif
import render_graph_editor_service;  // rgActiveGraphHash / rgAttachmentTableHash / rgDiffGraphs
import scene_context;  // shadowPassName（shadow pass 名单一来源）
import lua_graph_plan;
import lua_graph_plan_builder;  // P4-B2：GraphPlan materialize_recipe_adjoints 直接单测
import math_view;  // ViewSpecId / 数学视图类型
import lua_plan_provider;  // W2b：生产 water_plan.lua 的 provider
import lua_roles_generated;  // kLuaRolePlanRender / kLuaRolePlanBase / kLuaRolePlanStylized
import vkerror;  // Error（compileRenderGraph 的 expected 失败侧）

namespace Knodax {
namespace {

/** 临时 Lua 档（仓库外；析构删除）。 */
class TempLuaFile {
  public:
	TempLuaFile(std::string_view tag, std::string_view body,
		std::string_view role = "plan render")
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_lua_graph_" + std::string{tag} + ".lua")) {
		std::string text{body};
		if (!role.empty())
			text = "--!role " + std::string(role) + "\n" + text;
		(void)Knodax::file_io::writeText(path_, text);
	}
	TempLuaFile(const TempLuaFile&) = delete;
	TempLuaFile& operator=(const TempLuaFile&) = delete;
	~TempLuaFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 从 desc 现取某 pass 的场景色输入（独立于 Lua 侧实现，供 C++ plan 用）。 */
std::string colorInputOf(const RgGraphDesc& desc, std::string_view passName) {
	for (const auto& pass : desc.passes) {
		if (pass.name != passName)
			continue;
		for (const auto& in : pass.inputs) {
			if (in.usage != RgUsage::sampleRead)
				continue;
			const auto attachment = std::ranges::find_if(desc.attachments,
				[&](const RgAttachmentDesc& a) { return a.name == in.attachment; });
			if (attachment == desc.attachments.end())
				continue;
			if (attachment->kind == RgAttachmentKind::offscreen
				|| attachment->kind == RgAttachmentKind::swapchain)
				return in.attachment;
		}
	}
	return {};
}

/** 手写 C++ 等价 plan（与下面的 Lua 脚本逐字段同形）。 */
RgFeaturePlan cppWaterPlan(const RgGraphDesc& base) {
	RgFeaturePlan plan;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = "water_out",
			.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat",
			.storageImage = true}});
	RgPassDesc water{.name = "water", .kind = RgPassKind::compute,
		.state = "rtgi_denoise_pack"};
	water.inputs = {
		RgPassAttachment{.attachment = "scene_hdr", .usage = RgUsage::sampleRead,
			.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
		RgPassAttachment{.attachment = "depth", .usage = RgUsage::sampleRead,
			.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store}};
	water.outputs = {RgPassAttachment{.attachment = "water_out",
		.usage = RgUsage::storageImageWrite}};
	water.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
		.dispatch = RgComputeDispatch::imageExtent, .sizeFrom = "water_out"};
	plan.ops.push_back(
		RgEditOp{.kind = RgEditOpKind::insertPassBefore, .pass = std::move(water),
			.anchor = "tonemap"});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = "tonemap", .fromAttachment = colorInputOf(base, "tonemap"),
		.toAttachment = "water_out", .usage = RgUsage::sampleRead});
	return plan;
}

/** 与 cppWaterPlan 同一份编辑的 Lua 写法（对象模型 + 类型化枚举 + 链式 setter）。 */
constexpr std::string_view kWaterScript = R"lua(
local function plan()
  local g = graph_new()
  local att = g:new_attachment("water_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
  att:storage_image(true)
  g:append(att)
  local pass = g:new_pass("water", rg.pass.compute)
  pass:state("rtgi_denoise_pack"):workgroup(8, 8, 1):size_from("water_out")
  pass:input("scene_hdr", rg.usage.sampleRead):input("depth", rg.usage.sampleRead)
  pass:output("water_out", rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
  g:insert_before(pass, "tonemap")
  local old = g:color_input("tonemap")
  g:redirect_input("tonemap", old, "water_out", rg.usage.sampleRead)
end
return { plan = plan }
)lua";

/** 生产 water_plan.lua 的源树路径（测试 target 有 KDX_MODULE_SRC_DIR）。 */
std::string waterPlanPath() {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/water_plan.lua";
#else
	return "kdx/data/plans/water_plan.lua";
#endif
}

/** 生产 base plan `builtin_deferred.lua` 的源树路径。 */
std::string builtinDeferredPlanPath() {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/base/builtin_deferred.lua";
#else
	return "kdx/data/plans/base/builtin_deferred.lua";
#endif
}

/** base plan 的 shadow 参数块（与装配层 render_graph_base_plan 同一组名字/单一来源值）。 */
std::vector<RgParamValue> shadowPlanParams() {
	const uint32_t cascades = kActiveShadowCascades;
	const uint32_t columns = shadowAtlasColumns(cascades);
	const uint32_t tileSize = shadowTileSize(columns);
	return {
		RgParamValue{.name = "shadow.cascades", .number = static_cast<double>(cascades)},
		RgParamValue{.name = "shadow.mapSize", .number = static_cast<double>(kShadowMapSize)},
		RgParamValue{.name = "shadow.columns", .number = static_cast<double>(columns)},
		RgParamValue{.name = "shadow.tileSize", .number = static_cast<double>(tileSize)},
		RgParamValue{.name = "shadow.format", .text = std::string{kShadowMapFormat}},
		RgParamValue{.name = "shadow.attachment", .text = std::string{kShadowMapName}},
		RgParamValue{.name = "shadow.pass", .text = std::string{shadowPassName()}},
	};
}

/** 两张图的**逐字段**比较（含 pass/附件/边上 clear.*；摘要不算 clear，不能只比 hash）。 */
void checkSameGraphFields(const RgGraphDesc& a, const RgGraphDesc& b) {
	REQUIRE_MESSAGE(a.attachments.size() == b.attachments.size(), "attachments size");
	for (size_t i = 0; i < a.attachments.size(); ++i)
		visitAttachmentFields(a.attachments[i], b.attachments[i],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "attachments[" << i << "]." << field);
			});
	REQUIRE_MESSAGE(a.passes.size() == b.passes.size(), "passes size");
	for (size_t i = 0; i < a.passes.size(); ++i) {
		visitPassFields(a.passes[i], b.passes[i],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "passes[" << i << "]." << field);
			});
		REQUIRE_MESSAGE(a.passes[i].outputs.size() == b.passes[i].outputs.size(),
			"passes[" << i << "] outputs size");
		for (size_t j = 0; j < a.passes[i].outputs.size(); ++j)
			visitPassAttachmentFields(a.passes[i].outputs[j], b.passes[i].outputs[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "passes[" << i << "].outputs[" << j << "]." << field);
				});
		REQUIRE_MESSAGE(a.passes[i].inputs.size() == b.passes[i].inputs.size(),
			"passes[" << i << "] inputs size");
		for (size_t j = 0; j < a.passes[i].inputs.size(); ++j)
			visitPassAttachmentFields(a.passes[i].inputs[j], b.passes[i].inputs[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "passes[" << i << "].inputs[" << j << "]." << field);
				});
	}
}

/** 一条 op 逐字段相同（清单 = 主接口 :model 的三枚访问器；标量字段手工列全）。 */
void checkSameOp(const RgEditOp& a, const RgEditOp& b, size_t i) {
	CHECK_MESSAGE(a.kind == b.kind, "op[" << i << "] kind");
	visitAttachmentFields(a.attachment, b.attachment,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "op[" << i << "] attachment." << field);
		});
	visitPassFields(a.pass, b.pass,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "op[" << i << "] pass." << field);
		});
	REQUIRE_MESSAGE(a.pass.outputs.size() == b.pass.outputs.size(),
		"op[" << i << "] outputs size");
	for (size_t j = 0; j < a.pass.outputs.size(); ++j)
		visitPassAttachmentFields(a.pass.outputs[j], b.pass.outputs[j],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "op[" << i << "] outputs[" << j << "]." << field);
			});
	REQUIRE_MESSAGE(a.pass.inputs.size() == b.pass.inputs.size(),
		"op[" << i << "] inputs size");
	for (size_t j = 0; j < a.pass.inputs.size(); ++j)
		visitPassAttachmentFields(a.pass.inputs[j], b.pass.inputs[j],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "op[" << i << "] inputs[" << j << "]." << field);
			});
	CHECK_MESSAGE(a.anchor == b.anchor, "op[" << i << "] anchor");
	CHECK_MESSAGE(a.targetPass == b.targetPass, "op[" << i << "] targetPass");
	CHECK_MESSAGE(a.fromAttachment == b.fromAttachment, "op[" << i << "] fromAttachment");
	CHECK_MESSAGE(a.toAttachment == b.toAttachment, "op[" << i << "] toAttachment");
	CHECK_MESSAGE(a.usage == b.usage, "op[" << i << "] usage");
}

/** diff 三段 + 名字增删 + 两枚摘要全部无差异。 */
void checkNoDiff(const RgGraphDiff& diff) {
	CHECK(diff.appearedPasses.empty());
	CHECK(diff.disappearedPasses.empty());
	CHECK(diff.appearedAttachments.empty());
	CHECK(diff.disappearedAttachments.empty());
	CHECK(diff.redirectChanges.empty());
	CHECK(diff.storeOpChanges.empty());
	CHECK(diff.reservedChanges.empty());
	CHECK(diff.activeGraphHashBefore == diff.activeGraphHashAfter);
	CHECK(diff.attachmentTableHashBefore == diff.attachmentTableHashAfter);
}

}  // namespace

TEST_CASE("W2b LuaPlanProvider：生产 water_plan.lua 与 C++ planWater 落图逐位等价") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	LuaPlanProvider provider;
	std::string error;
	REQUIRE(provider.load("water", waterPlanPath(), error));
	std::vector<std::string> features{"water"};
	const RgPlanInput input{.activeFeatures = features};
	const auto planFn = provider.resolve("water");
	REQUIRE(planFn);
	const RgFeaturePlan luaPlan = planFn(base, input);
	const RgFeaturePlan cppPlan = planWater(base, input);
	CHECK_MESSAGE(!luaPlan.refusal.refused(), luaPlan.refusal.message);
	CHECK_MESSAGE(!cppPlan.refusal.refused(), cppPlan.refusal.message);

	RgGraphDesc luaGraph = base;
	RgGraphDesc cppGraph = base;
	const RgRefusal luaApply = applyFeaturePlan(luaGraph, luaPlan);
	CHECK_MESSAGE(!luaApply.refused(), luaApply.message);
	CHECK_FALSE(applyFeaturePlan(cppGraph, cppPlan).refused());
	CHECK(rgActiveGraphHash(luaGraph) == rgActiveGraphHash(cppGraph));
	CHECK(rgAttachmentTableHash(luaGraph) == rgAttachmentTableHash(cppGraph));
	checkNoDiff(rgDiffGraphs(luaGraph, cppGraph, "lua", "cpp"));

	// 幂等：同一份 plan 在已应用的图上再跑 = 空 ops、不拒绝（与 C++ oracle 同形）。
	const RgFeaturePlan luaSecond = planFn(luaGraph, input);
	const RgFeaturePlan cppSecond = planWater(luaGraph, input);
	CHECK_MESSAGE(!luaSecond.refusal.refused(), luaSecond.refusal.message);
	CHECK_FALSE(cppSecond.refusal.refused());
	CHECK(luaSecond.ops.empty());
	CHECK(cppSecond.ops.empty());

	// P1-E1：不再互斥。生产脚本对 TAA/SSR/ao_apply/FSR 同链必须接受（次序由目录
	// `water.after` + checkAdoptionOrder 承担，不在 plan 里判）。
	for (const char* chained : {"aa.taa", "aa.fsr", "ssr", "ao_apply"}) {
		std::vector<std::string> together{"water", chained};
		const RgPlanInput chainedInput{.activeFeatures = together};
		const RgFeaturePlan chainedPlan = planFn(base, chainedInput);
		CHECK_MESSAGE(!chainedPlan.refusal.refused(),
			chained << "：" << chainedPlan.refusal.message);
	}

	// W3：参数面接通后，shader 会静默吞掉的组合在图解析期拒绝；正常值不改变落图。
	std::vector<RgParamValue> badFoam{
		{.name = "foamDepth", .number = 0.0},
		{.name = "foamStrength", .number = 1.0}};
	const RgFeaturePlan badFoamPlan =
		planFn(base, RgPlanInput{.params = badFoam, .activeFeatures = features});
	CHECK(badFoamPlan.refusal.refused());
	CHECK(badFoamPlan.refusal.code == RgRefusalCode::invalidEdit);

	std::vector<RgParamValue> badAbsorption{{.name = "absorptionDistance", .number = -1.0}};
	CHECK(planFn(base, RgPlanInput{.params = badAbsorption, .activeFeatures = features})
			.refusal.refused());

	std::vector<RgParamValue> goodParams{
		{.name = "foamDepth", .number = 0.2},
		{.name = "foamStrength", .number = 0.3},
		{.name = "absorptionDistance", .number = 1.0}};
	CHECK_FALSE(planFn(base, RgPlanInput{.params = goodParams, .activeFeatures = features})
			.refusal.refused());
}

TEST_CASE("P1-E1 water_plan.lua：TAA 之后的图读 taa_out（与 C++ oracle 逐位等价）") {
	// 后处理链上的图：先落 aa.taa（它把 tonemap 的色输入改道到 taa_out），再跑水面 plan。
	// 判据 = 水面 pass 读 taa_out（不是硬写 scene_hdr）+ 两版 plan 落图逐位相同。
	// 变异红线：水面写死 scene_hdr → 输入断言红；两版 op 形状漂了 → 哈希/diff 红。
	const RgGraphDesc base = deferredRenderGraphDesc();
	const RgFeaturePlanFn taaFn = featurePlanFunction("aa.taa");
	REQUIRE(static_cast<bool>(taaFn));
	RgGraphDesc chained = base;
	const RgRefusal taaApplied = applyFeaturePlan(chained, taaFn(chained, RgPlanInput{}));
	REQUIRE_MESSAGE(!taaApplied.refused(), taaApplied.message);

	LuaPlanProvider provider;
	std::string error;
	REQUIRE(provider.load("water", waterPlanPath(), error));
	const auto planFn = provider.resolve("water");
	REQUIRE(planFn);
	const RgPlanInput input{};
	const RgFeaturePlan luaPlan = planFn(chained, input);
	const RgFeaturePlan cppPlan = planWater(chained, input);
	CHECK_MESSAGE(!luaPlan.refusal.refused(), luaPlan.refusal.message);
	CHECK_MESSAGE(!cppPlan.refusal.refused(), cppPlan.refusal.message);

	RgGraphDesc luaGraph = chained;
	RgGraphDesc cppGraph = chained;
	CHECK_FALSE(applyFeaturePlan(luaGraph, luaPlan).refused());
	CHECK_FALSE(applyFeaturePlan(cppGraph, cppPlan).refused());
	CHECK(rgActiveGraphHash(luaGraph) == rgActiveGraphHash(cppGraph));
	CHECK(rgAttachmentTableHash(luaGraph) == rgAttachmentTableHash(cppGraph));
	checkNoDiff(rgDiffGraphs(luaGraph, cppGraph, "lua", "cpp"));

	const auto water = std::ranges::find_if(luaGraph.passes,
		[](const RgPassDesc& p) { return p.name == "water"; });
	REQUIRE(water != luaGraph.passes.end());
	const bool readsTaa = std::ranges::any_of(water->inputs, [](const RgPassAttachment& in) {
		return in.attachment == std::string{kTaaOutName} && in.usage == RgUsage::sampleRead;
	});
	const bool readsHdr = std::ranges::any_of(water->inputs, [](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneHdrName} && in.usage == RgUsage::sampleRead;
	});
	CHECK(readsTaa);
	CHECK_FALSE(readsHdr);
	CHECK(compileRenderGraph(luaGraph).has_value());
}

TEST_CASE("S3 Lua graph plan：builtin_deferred.lua 从空图复现内建 deferred 图（逐字段含 clear）") {
	// 生产 base plan = `kdx/data/plans/base/builtin_deferred.lua`（role plan base）。
	// 判据 = 与 C++ 测试 oracle `deferredRenderGraphDesc()` 逐字段（含 clear.color/depth）/
	// 图摘要/附件表摘要完全一致、diff 为空、编译通过；另验带 shadow 参数的形态与
	// `deferredRenderGraphDesc() + buildShadowBasePasses()` 逐字段一致。
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(builtinDeferredPlanPath(), kLuaRolePlanBase, error), error);

	auto evaluateAndCompare = [&](const RgPlanInput& input, const RgGraphDesc& expected) {
		const RgFeaturePlan plan = host.evaluate(RgGraphDesc{}, input, error);
		REQUIRE_MESSAGE(error.empty(), error);
		REQUIRE_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
		RgGraphDesc actual;
		const RgRefusal applied = applyFeaturePlan(actual, plan);
		REQUIRE_MESSAGE(!applied.refused(), applied.message);
		CHECK(rgActiveGraphHash(actual) == rgActiveGraphHash(expected));
		CHECK(rgAttachmentTableHash(actual) == rgAttachmentTableHash(expected));
		checkNoDiff(rgDiffGraphs(actual, expected, "lua", "builtin"));
		checkSameGraphFields(actual, expected);
		const auto compiled = compileRenderGraph(actual);
		const std::string compileError = compiled ? std::string{} : compiled.error().message;
		CHECK_MESSAGE(compiled.has_value(), compileError);
	};

	// ① 无 shadow 参数（S3 表达力基线）：与 deferredRenderGraphDesc() 逐字段等价。
	evaluateAndCompare(RgPlanInput{}, deferredRenderGraphDesc());

	// ② 生产形态（assembly 注入 shadow 参数）：等价于 oracle + buildShadowBasePasses。
	RgGraphDesc shadowOracle = deferredRenderGraphDesc();
	buildShadowBasePasses(shadowOracle, kShadowMapSize);
	const std::vector<RgParamValue> params = shadowPlanParams();
	evaluateAndCompare(RgPlanInput{.params = params}, shadowOracle);
}

TEST_CASE("P1 Lua graph plan：g:backprop() 暴露给脚本（正反分支可观测）") {
	TempLuaFile script{"backprop_branch", R"lua(
local function plan()
  local g = graph_new()
  if g:backprop() then
    local a = g:new_attachment("bp_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
    g:append(a)
  end
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgGraphDesc empty;
	const RgFeaturePlan off = host.evaluate(empty, RgPlanInput{.backprop = false}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	REQUIRE_MESSAGE(!off.refusal.refused(), off.refusal.message);
	CHECK(off.ops.empty());  // 默认推断 = false（零反向节点/附件）

	const RgFeaturePlan on = host.evaluate(empty, RgPlanInput{.backprop = true}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	REQUIRE_MESSAGE(!on.refusal.refused(), on.refusal.message);
	REQUIRE(on.ops.size() == 1);
	CHECK(on.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(on.ops[0].attachment.name == "bp_out");
}

TEST_CASE("S4 Lua graph plan：ao_apply 特性 plan 与 C++ plan 逐位等价") {
	// 第一个真实特性 plan 的 Lua 版：角色查询（swapchain 消费点 / 它的色输入）走
	// plan 视角，不写死 tonemap；与 C++ planAoApply 落图逐位对拍，并核对 TAA 互斥的
	// 拒绝面。
	TempLuaFile script{"ao_apply", R"lua(
local function plan()
  local g = graph_new()
  if g:has_pass(rg.name.taa) then
    g:refuse(rg.refusal.orderConflict, "AO 施加点只能有一个（TAA 已在图里）")
    return
  end
  local consumer = g:swapchain_color_consumer()
  if consumer == nil then
    g:refuse(rg.refusal.missingRole, "图里没有写 swapchain 且读色附件的 pass")
    return
  end
  local color = g:color_input(consumer)
  if color == nil then
    g:refuse(rg.refusal.missingRole, "swapchain 消费者没有 sampleRead 色输入")
    return
  end
  local att = g:new_attachment(rg.name.ao_applied, rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
  g:append(att)
  local p = g:new_pass(rg.name.ao_apply, rg.pass.drawLight)
  p:state(rg.state.ao_apply)
  p:output(rg.name.ao_applied, rg.usage.colorWrite, rg.load.clear, rg.store.store)
  p:input(color, rg.usage.sampleRead)
  p:input(rg.name.ao, rg.usage.sampleRead)
  g:insert_before(p, consumer)
  g:redirect_input(consumer, color, rg.name.ao_applied, rg.usage.sampleRead)
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);

	const RgGraphDesc base = deferredRenderGraphDesc();
	const RgFeaturePlan luaPlan = host.evaluate(base, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	const RgFeaturePlanFn cppPlanFn = featurePlanFunction("ao_apply");
	REQUIRE(cppPlanFn);
	const RgFeaturePlan cppPlan = cppPlanFn(base, RgPlanInput{});
	CHECK_MESSAGE(!luaPlan.refusal.refused(), luaPlan.refusal.message);
	CHECK_MESSAGE(!cppPlan.refusal.refused(), cppPlan.refusal.message);

	RgGraphDesc luaGraph = base;
	RgGraphDesc cppGraph = base;
	const RgRefusal luaApplied = applyFeaturePlan(luaGraph, luaPlan);
	CHECK_MESSAGE(!luaApplied.refused(), luaApplied.message);
	CHECK_FALSE(applyFeaturePlan(cppGraph, cppPlan).refused());
	CHECK(rgActiveGraphHash(luaGraph) == rgActiveGraphHash(cppGraph));
	CHECK(rgAttachmentTableHash(luaGraph) == rgAttachmentTableHash(cppGraph));
	checkNoDiff(rgDiffGraphs(luaGraph, cppGraph, "lua", "cpp"));

	// 拒绝面：图里已有 taa pass 时，两边都必须 orderConflict 而不是各写一张图。
	RgGraphDesc withTaa = base;
	withTaa.passes.push_back(
		RgPassDesc{.name = "taa", .kind = RgPassKind::drawLight, .state = "taa"});
	const RgFeaturePlan luaBlocked = host.evaluate(withTaa, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	const RgFeaturePlan cppBlocked = cppPlanFn(withTaa, RgPlanInput{});
	CHECK(luaBlocked.refusal.code == RgRefusalCode::orderConflict);
	CHECK(cppBlocked.refusal.code == RgRefusalCode::orderConflict);

	const auto compiled = compileRenderGraph(luaGraph);
	const std::string compileError = compiled ? std::string{} : compiled.error().message;
	CHECK_MESSAGE(compiled.has_value(), compileError);
}

TEST_CASE("S1 Lua graph plan：显式 builder 与手写 C++ plan 落图逐位等价") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile script{"water", kWaterScript};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);

	auto cppGraph = base;
	CHECK_FALSE(applyFeaturePlan(cppGraph, cppWaterPlan(base)).refused());

	const RgFeaturePlan luaPlan = host.evaluate(base, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK_FALSE(luaPlan.refusal.refused());
	auto luaGraph = base;
	CHECK_FALSE(applyFeaturePlan(luaGraph, luaPlan).refused());

	// 逐位：图摘要 / 附件表摘要 / diff 三段。
	CHECK(rgActiveGraphHash(cppGraph) == rgActiveGraphHash(luaGraph));
	CHECK(rgAttachmentTableHash(cppGraph) == rgAttachmentTableHash(luaGraph));
	checkNoDiff(rgDiffGraphs(cppGraph, luaGraph, "s", "s"));
	// 与 base 相比确实改了图（防止"两边都没落"也判绿）。
	CHECK(rgActiveGraphHash(cppGraph) != rgActiveGraphHash(base));

	const auto cppCompiled = compileRenderGraph(cppGraph);
	const auto luaCompiled = compileRenderGraph(luaGraph);
	const std::string cppError = cppCompiled ? std::string{} : cppCompiled.error().message;
	const std::string luaError = luaCompiled ? std::string{} : luaCompiled.error().message;
	CHECK_MESSAGE(cppCompiled.has_value(), cppError);
	CHECK_MESSAGE(luaCompiled.has_value(), luaError);
}

TEST_CASE("S1 Lua graph plan：同一脚本两次求值 ops 逐字段相同、落图哈希相同") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile script{"determinism", kWaterScript};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);

	const RgFeaturePlan first = host.evaluate(base, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	const RgFeaturePlan second = host.evaluate(base, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK_FALSE(first.refusal.refused());
	CHECK_FALSE(second.refusal.refused());
	// 固定序：附件 → pass → 改道（三条）。
	REQUIRE(first.ops.size() == 3);
	REQUIRE(second.ops.size() == first.ops.size());
	for (size_t i = 0; i < first.ops.size(); ++i)
		checkSameOp(first.ops[i], second.ops[i], i);

	auto a = base;
	auto b = base;
	CHECK_FALSE(applyFeaturePlan(a, first).refused());
	CHECK_FALSE(applyFeaturePlan(b, second).refused());
	CHECK(rgActiveGraphHash(a) == rgActiveGraphHash(b));
	CHECK(rgAttachmentTableHash(a) == rgAttachmentTableHash(b));
}

TEST_CASE("Lua graph plan：本 plan 待插入的 pass 对查询可见，patch 排在 insert 之后") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile script{"pending_view", R"lua(
local function plan()
  local g = graph_new()
  local p = g:new_pass("probe_pass", rg.pass.compute)
  p:input(rg.name.scene_hdr, rg.usage.sampleRead)
  p:output(rg.name.depth, rg.usage.depthWrite, rg.load.load, rg.store.dontCare)
  g:insert_before(p, rg.name.tonemap)
  if not g:has_pass("probe_pass") then
    g:refuse(rg.refusal.invalidEdit, "has_pass 看不到本 plan 的 pass")
    return
  end
  if g:color_input("probe_pass") ~= rg.name.scene_hdr then
    g:refuse(rg.refusal.invalidEdit, "color_input 看不到本 plan 的 pass")
    return
  end
  if not g:patch_depth_store(rg.name.tonemap) then
    g:refuse(rg.refusal.invalidEdit, "patch_depth_store 没找到 depth 写者")
  end
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(base, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
	REQUIRE(plan.ops.size() == 2);
	CHECK(plan.ops[0].kind == RgEditOpKind::insertPassBefore);
	CHECK(plan.ops[0].pass.name == "probe_pass");
	CHECK(plan.ops[1].kind == RgEditOpKind::patchStoreOp);
	CHECK(plan.ops[1].targetPass == "probe_pass");
	CHECK(plan.ops[1].targetAttachment == "depth");
}

TEST_CASE("S1 Lua graph plan：字符串冒充枚举 = Lua 类型错误（Scalar 强类型）") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile script{"bad_enum", R"lua(
local function plan()
  local g = graph_new()
  local p = g:new_pass("bad", "compute")  -- 第二参要 RgPassKind，不是字符串
  p:input("scene_hdr", rg.usage.sampleRead)
  g:insert_before(p, "tonemap")
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(base, RgPlanInput{}, error);
	CHECK(plan.refusal.code == RgRefusalCode::invalidEdit);
	CHECK_FALSE(error.empty());
}

TEST_CASE("S1 Lua graph plan：未知锚点由 applyFeaturePlan 以 missingAnchor 拒绝") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile script{"bad_anchor", R"lua(
local function plan()
  local g = graph_new()
  local p = g:new_pass("orphan", rg.pass.compute)
  p:input("scene_hdr", rg.usage.sampleRead)
  g:insert_before(p, "no_such_anchor")
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(base, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK_FALSE(plan.refusal.refused());
	auto graph = base;
	CHECK(applyFeaturePlan(graph, plan).code == RgRefusalCode::missingAnchor);
}

TEST_CASE("S1 Lua graph plan：语法错误 / error() 的消息带文件与行号") {
	{
		TempLuaFile script{"syntax", "local function plan( end\nreturn { plan = plan }\n"};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), kLuaRolePlanRender, error));
		CHECK(error.find(script.pathStr()) != std::string::npos);
	}
	{
		TempLuaFile script{"runtime_error", R"lua(
local function plan()
  error("boom")
end
return { plan = plan }
)lua"};
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
		CHECK(error.find("boom") != std::string::npos);
		CHECK(error.find(script.pathStr()) != std::string::npos);
		CHECK(error.find(":3:") != std::string::npos);  // 0-based 行号：角色头占 0 行，error 在第 4 行 = 3
		CHECK(plan.refusal.code == RgRefusalCode::invalidEdit);
	}
}

TEST_CASE("S1 Lua graph plan：角色头必须匹配 plan render（experimental 放行，错配/缺头拒绝）") {
	constexpr std::string_view kBody = "local function plan() end\nreturn { plan = plan }\n";
	{
		TempLuaFile script{"role_exp", kBody, "experimental plan render"};
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	}
	{
		TempLuaFile script{"role_wrong", kBody, "script play"};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), kLuaRolePlanRender, error));
		CHECK(error.find("script play") != std::string::npos);
		CHECK(error.find("plan render") != std::string::npos);
	}
	{
		TempLuaFile script{"role_missing", kBody, ""};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), kLuaRolePlanRender, error));
		CHECK(error.find("missing --!role") != std::string::npos);
	}
}

TEST_CASE("P0 Lua graph plan：plan base / plan stylized 角色按期望匹配，错配保留旧脚本") {
	constexpr std::string_view kBody = "local function plan() end\nreturn { plan = plan }\n";
	// 期望 base 装 base 脚本：成功；再装错角色必须被拒且旧脚本仍可求值。
	{
		TempLuaFile script{"role_base_ok", kBody, "plan base"};
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanBase, error), error);
		const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK_FALSE(plan.refusal.refused());
	}
	// 期望 base 装 render 脚本：拒绝并点名实际/期望角色。
	{
		TempLuaFile script{"role_base_wrong_render", kBody, "plan render"};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), kLuaRolePlanBase, error));
		CHECK(error.find("plan render") != std::string::npos);
		CHECK(error.find("plan base") != std::string::npos);
	}
	// 期望 base 装 stylized 脚本：同样拒绝。
	{
		TempLuaFile script{"role_base_wrong_stylized", kBody, "plan stylized"};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), kLuaRolePlanBase, error));
		CHECK(error.find("plan stylized") != std::string::npos);
		CHECK(error.find("plan base") != std::string::npos);
	}
	// 期望 stylized 装 stylized 脚本：成功；期望 stylized 装 base 脚本：拒绝。
	{
		TempLuaFile stylized{"role_stylized_ok", kBody, "plan stylized"};
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(stylized.pathStr(), kLuaRolePlanStylized, error), error);
		TempLuaFile base{"role_stylized_wants_base", kBody, "plan base"};
		CHECK_FALSE(host.load(base.pathStr(), kLuaRolePlanStylized, error));
		CHECK(error.find("plan base") != std::string::npos);
		CHECK(error.find("plan stylized") != std::string::npos);
	}
	// 两阶段语义：先装成功的 base 脚本，再装错角色失败 ⟹ 旧脚本仍在（evaluate 可跑）。
	{
		TempLuaFile good{"role_keep_old_good", R"lua(
local function plan()
  local g = graph_new()
  local att = g:new_attachment("base_keep_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
  g:append(att)
  local p = g:new_pass("base_keep", rg.pass.compute)
  p:state("rtgi_denoise_pack"):workgroup(8, 8, 1):size_from("base_keep_out")
  p:input("scene_hdr", rg.usage.sampleRead)
  p:output("base_keep_out", rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
  g:insert_before(p, "tonemap")
end
return { plan = plan }
)lua", "plan base"};
		TempLuaFile wrong{"role_keep_old_wrong", kBody, "plan render"};
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(good.pathStr(), kLuaRolePlanBase, error), error);
		CHECK_FALSE(host.load(wrong.pathStr(), kLuaRolePlanBase, error));
		error.clear();
		const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK_FALSE(plan.refusal.refused());
		REQUIRE(plan.ops.size() == 2);
		CHECK(plan.ops[0].attachment.name == "base_keep_out");
		CHECK(plan.ops[1].pass.name == "base_keep");
	}
}

TEST_CASE("S1 Lua graph plan：Lib::External 下 dofile / loadfile / load 不可用") {
	for (std::string_view name : {"dofile", "loadfile", "load"}) {
		const std::string body = "local function plan()\n  local f = " + std::string(name)
			+ "\nend\nreturn { plan = plan }\n";
		const std::string tag = "sandbox_" + std::string(name);
		TempLuaFile script{tag, body};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), kLuaRolePlanRender, error));
		CHECK(error.find(name) != std::string::npos);
		CHECK(error.find("not declared") != std::string::npos);
	}
}

TEST_CASE("Q7 Lua graph plan：rg.entry 覆盖内建条目变体名") {
	// 独立见证 = builtinRuntimeResourcePlan() 的 entryVariants（C++ 侧规划表）。
	// 脚本由它生成，逐名核对 rg.entry.<name> == "<name>"；不存在的名字必须为 nil。
	// 变异红线：prelude 少列一条变体 / 键值抄错 ⟹ 对应名字那行把 ok 置假 ⟹ 拒绝非空。
	std::string body = "local function plan()\n  local g = graph_new()\n  local ok = true\n";
	for (const RgEntryVariant& variant : builtinRuntimeResourcePlan().entryVariants) {
		body += "  if rg.entry." + variant.stateName + " ~= \"" + variant.stateName
			+ "\" then ok = false end\n";
	}
	body += "  if rg.entry.not_a_real_entry ~= nil then ok = false end\n";
	body += "  if not ok then g:refuse(rg.refusal.invalidEdit, "
		"\"rg.entry 与 builtinRuntimeResourcePlan 不一致\") end\n";
	body += "end\nreturn { plan = plan }\n";
	TempLuaFile script{"entry_vocabulary", body};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK_FALSE(plan.refusal.refused());
}

TEST_CASE("W3 Lua graph plan：param_number/bool/text 读 RgPlanInput::params") {
	// 通道 = GraphPlan 读 RgPlanInput::params（不补 schema 默认值）：命中的值按字段返回，
	// 缺的名字 = (nil, notFound)。类型由调用方按 schema 决定。
	// 变异红线：getter 读错字段 / 找不到时不返回 notFound ⟹ 脚本拒绝非空。
	TempLuaFile script{"params", R"lua(
local function plan()
  local g = graph_new()
  local n = g:param_number("level")
  local b = g:param_bool("enabled")
  local t = g:param_text("mode")
  local missing, code = g:param_number("nope")
  if n ~= 1.25 or b ~= true or t ~= "soft" or missing ~= nil
      or code ~= rg.lookup.notFound then
    g:refuse(rg.refusal.invalidEdit, "参数读取与 RgPlanInput::params 不一致")
  end
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	std::vector<RgParamValue> params{
		{.name = "level", .number = 1.25},
		{.name = "enabled", .boolean = true},
		{.name = "mode", .text = "soft"}};
	const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(),
		RgPlanInput{.params = params}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK_FALSE(plan.refusal.refused());
}

TEST_CASE("S5 Lua graph plan：rtgi.di 链与 C++ planRtgiDi 落图逐位等价") {
	// 最大的一条真实链：4 条 DI pass + 16 张图属附件 + AS/灯 buffer + 消费者边 + 5 条提交。
	// 判据 = 落图摘要/diff 逐位相同（op 顺序不是判据：builder 的 finish 有固定分组）。
	// 变异红线：附件规格/输入序/门读错 ⟹ 摘要或 diff 必红。
	TempLuaFile script{"rtgi_di", R"lua(
local function plan()
  local g = graph_new()

  local light = g:deferred_light()
  if light == nil then
    g:refuse(rg.refusal.missingAnchor, "图里没有 deferred light pass（RTGI DI 锚在它之前）")
    return
  end
  if not g:has_gbuffer_contract() then
    g:refuse(rg.refusal.missingRole, "G-buffer 契约不齐 = 这张图不是 deferred 图")
    return
  end

  local previousTlas = g:active_feature(rg.feature.rtgi_dynamic_tlas)

  -- depth 借用：先取名字（纯查询），再发 patch（与 C++ appendDiDepthPatch 同形）。
  local depth = g:depth_source(light)
  g:patch_depth_store(light)

  local function att(name, format, history, storage)
    local a = g:new_attachment(name, rg.kind.offscreen):image_format(format)
    if history then a:history(true) end
    if storage then a:storage_image(true) end
    g:append(a)
  end
  local function residentAtt(name, kind)
    local a = g:new_attachment(name, kind)
    a:resident(true)
    g:append(a)
  end

  if not g:has_attachment(rg.name.scene_tlas) then
    residentAtt(rg.name.scene_tlas, rg.kind.accelerationStructure)
  end
  if previousTlas and not g:has_attachment(rg.name.scene_tlas_prev) then
    residentAtt(rg.name.scene_tlas_prev, rg.kind.accelerationStructure)
  end
  -- 8 张 reservoir（本帧，storage）
  att(rg.name.rtgi_di_res0, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_res1, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_tmp_res0, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_tmp_res1, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_spatial_res0, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_spatial_res1, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_shade_res0, rg.image_format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_shade_res1, rg.image_format.rgba32_uint, false, true)
  -- 2 张本帧表面（storage）
  att(rg.name.rtgi_di_surf0, rg.image_format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_surf1, rg.image_format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_surf2, rg.image_format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_surf3, rg.image_format.rgba16_sfloat, false, true)
  -- 4 张历史（history，不 storage）
  att(rg.name.rtgi_di_hist_res0, rg.image_format.rgba32_uint, true, false)
  att(rg.name.rtgi_di_hist_res1, rg.image_format.rgba32_uint, true, false)
  att(rg.name.rtgi_di_surf_hist0, rg.image_format.rgba16_sfloat, true, false)
  att(rg.name.rtgi_di_surf_hist1, rg.image_format.rgba16_sfloat, true, false)
  att(rg.name.rtgi_di_surf_hist2, rg.image_format.rgba16_sfloat, true, false)
  att(rg.name.rtgi_di_surf_hist3, rg.image_format.rgba16_sfloat, true, false)
  -- 直出（时域累积后）+ 直出历史 + 灯 buffer（buffer resident）
  att(rg.name.rtgi_di_out, rg.image_format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_out_hist, rg.image_format.rgba16_sfloat, true, false)
  if not g:has_attachment(rg.name.di_light_buffer) then
    residentAtt(rg.name.di_light_buffer, rg.kind.buffer)
  end

  local function computePass(name, sizeFrom)
    local p = g:new_pass(name, rg.pass.compute)
    p:state(name):workgroup(8, 8, 1):size_from(sizeFrom)
    return p
  end
  local function gbufferInputs(p)
    p:input(depth, rg.usage.sampleRead)  -- 深度读边显式 load/store（与 C++ 同形）
    p:input_ops(rg.name.gbuffer_normal, rg.usage.sampleRead, rg.load.clear, rg.store.store)
    p:input_ops(rg.name.gbuffer_position, rg.usage.sampleRead, rg.load.clear, rg.store.store)
    p:input_ops(rg.name.gbuffer_albedo, rg.usage.sampleRead, rg.load.clear, rg.store.store)
    p:input_ops(rg.name.gbuffer_metalrough, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  end
  local function lightBuffer(p)
    p:input_ops(rg.name.di_light_buffer, rg.usage.storageRead, rg.load.clear, rg.store.store)
  end
  local function tlas(p, name)
    p:input_ops(name, rg.usage.asRead, rg.load.clear, rg.store.store)
  end
  local function storageWrite(p, name)
    p:output(name, rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
  end

  local p = computePass(rg.name.rtgi_di_initial, rg.name.rtgi_di_res0)
  storageWrite(p, rg.name.rtgi_di_res0)
  storageWrite(p, rg.name.rtgi_di_res1)
  storageWrite(p, rg.name.rtgi_di_surf0)
  storageWrite(p, rg.name.rtgi_di_surf1)
  storageWrite(p, rg.name.rtgi_di_surf2)
  storageWrite(p, rg.name.rtgi_di_surf3)
  gbufferInputs(p)
  lightBuffer(p)
  tlas(p, rg.name.scene_tlas)
  g:insert_before(p, light)

  p = computePass(rg.name.rtgi_di_temporal, rg.name.rtgi_di_tmp_res0)
  storageWrite(p, rg.name.rtgi_di_tmp_res0)
  storageWrite(p, rg.name.rtgi_di_tmp_res1)
  p:input_ops(rg.name.rtgi_di_res0, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_res1, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_hist_res0, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_hist_res1, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  gbufferInputs(p)
  p:input_ops(rg.name.rtgi_di_surf_hist0, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist1, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist2, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist3, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  lightBuffer(p)
  if previousTlas then tlas(p, rg.name.scene_tlas_prev) end
  g:insert_before(p, light)

  p = computePass(rg.name.rtgi_di_spatial, rg.name.rtgi_di_spatial_res0)
  storageWrite(p, rg.name.rtgi_di_spatial_res0)
  storageWrite(p, rg.name.rtgi_di_spatial_res1)
  p:input_ops(rg.name.rtgi_di_tmp_res0, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_tmp_res1, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  gbufferInputs(p)
  lightBuffer(p)
  tlas(p, rg.name.scene_tlas)
  g:insert_before(p, light)

  p = computePass(rg.name.rtgi_di_final, rg.name.rtgi_di_out)
  storageWrite(p, rg.name.rtgi_di_out)
  storageWrite(p, rg.name.rtgi_di_shade_res0)
  storageWrite(p, rg.name.rtgi_di_shade_res1)
  p:input_ops(rg.name.rtgi_di_spatial_res0, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_spatial_res1, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  gbufferInputs(p)
  p:input_ops(rg.name.rtgi_di_out_hist, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist0, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist1, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist2, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  p:input_ops(rg.name.rtgi_di_surf_hist3, rg.usage.sampleRead, rg.load.clear, rg.store.store)
  lightBuffer(p)
  tlas(p, rg.name.scene_tlas)
  g:insert_before(p, light)

  if not g:has_input(light, rg.name.rtgi_di_out, rg.usage.sampleRead) then
    g:append_input(light, rg.name.rtgi_di_out, rg.usage.sampleRead)
  end

  local function commit(passName, source, destination)
    local blit = g:new_pass(passName, rg.pass.blit)
    blit:input_ops(source, rg.usage.transferRead, rg.load.clear, rg.store.store)
    blit:output(destination, rg.usage.transferWrite, rg.load.clear, rg.store.store)
    g:append_pass(blit)
  end
  commit("rtgi_di_commit_res0", rg.name.rtgi_di_shade_res0, rg.name.rtgi_di_hist_res0)
  commit("rtgi_di_commit_res1", rg.name.rtgi_di_shade_res1, rg.name.rtgi_di_hist_res1)
  commit("rtgi_di_commit_surf0", rg.name.rtgi_di_surf0, rg.name.rtgi_di_surf_hist0)
  commit("rtgi_di_commit_surf1", rg.name.rtgi_di_surf1, rg.name.rtgi_di_surf_hist1)
  commit("rtgi_di_commit_surf2", rg.name.rtgi_di_surf2, rg.name.rtgi_di_surf_hist2)
  commit("rtgi_di_commit_surf3", rg.name.rtgi_di_surf3, rg.name.rtgi_di_surf_hist3)
  commit("rtgi_di_commit_out", rg.name.rtgi_di_out, rg.name.rtgi_di_out_hist)
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);

	RgGraphDesc base = deferredRenderGraphDesc();
	buildShadowBasePasses(base, 4096u);
	for (const bool previousTlas : {false, true}) {
		std::vector<std::string> features{"di.restir"};
		if (previousTlas)
			features.push_back("rtgi.dynamic_tlas");
		const RgPlanInput input{.params = {}, .activeFeatures = features};
		const RgFeaturePlan cppPlan = planRtgiDi(base, input);
		const RgFeaturePlan luaPlan = host.evaluate(base, input, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK_MESSAGE(!cppPlan.refusal.refused(), cppPlan.refusal.message);
		CHECK_MESSAGE(!luaPlan.refusal.refused(), luaPlan.refusal.message);
		RgGraphDesc cppGraph = base;
		RgGraphDesc luaGraph = base;
		const RgRefusal cppApply = applyFeaturePlan(cppGraph, cppPlan);
		const RgRefusal luaApply = applyFeaturePlan(luaGraph, luaPlan);
		CHECK_MESSAGE(!cppApply.refused(), cppApply.message);
		CHECK_MESSAGE(!luaApply.refused(), luaApply.message);
		CHECK(rgActiveGraphHash(luaGraph) == rgActiveGraphHash(cppGraph));
		CHECK(rgAttachmentTableHash(luaGraph) == rgAttachmentTableHash(cppGraph));
		checkNoDiff(rgDiffGraphs(luaGraph, cppGraph, "lua", "cpp"));
	}

	// 拒绝面同一轴：无 light = missingAnchor；G-buffer 契约不齐 = missingRole。
	RgGraphDesc noLight = base;
	const RgGraphDesc withLight = noLight;
	noLight.passes.clear();
	for (const RgPassDesc& pass : withLight.passes)
		if (pass.name != "light")
			noLight.passes.push_back(pass);
	const RgFeaturePlan cppNoLight = planRtgiDi(noLight, RgPlanInput{});
	const RgFeaturePlan luaNoLight = host.evaluate(noLight, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK(cppNoLight.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(luaNoLight.refusal.code == RgRefusalCode::missingAnchor);

	RgGraphDesc noGBuffer = base;
	const std::string removed{std::string{kGBufferAttachments.front().name}};
	const RgGraphDesc withGBuffer = noGBuffer;
	noGBuffer.attachments.clear();
	for (const RgAttachmentDesc& attachment : withGBuffer.attachments)
		if (attachment.name != removed)
			noGBuffer.attachments.push_back(attachment);
	const RgFeaturePlan cppNoGBuffer = planRtgiDi(noGBuffer, RgPlanInput{});
	const RgFeaturePlan luaNoGBuffer = host.evaluate(noGBuffer, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK(cppNoGBuffer.refusal.code == RgRefusalCode::missingRole);
	CHECK(luaNoGBuffer.refusal.code == RgRefusalCode::missingRole);
}

TEST_CASE("S1 Lua graph plan：死循环 plan 被指令预算拦下，进程不挂") {
	TempLuaFile script{"budget", R"lua(
local function plan()
  while true do end
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
	CHECK_FALSE(error.empty());
	CHECK(error.find("budget") != std::string::npos);
	CHECK(plan.refusal.code == RgRefusalCode::invalidEdit);
}

// ═══════════════════════════════════════════════════════════════════════════
// 多 feature LuaPlanProvider（P2 前置：water + vfx 同开）
// ═══════════════════════════════════════════════════════════════════════════

/** feature_b 的测试脚本：产物唯一命名，用来分辨是哪台 host 求值的。 */
constexpr std::string_view kFeatureBScript = R"lua(
local function plan()
  local g = graph_new()
  local att = g:new_attachment("feature_b_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
  g:append(att)
  local p = g:new_pass("feature_b", rg.pass.compute)
  p:state("rtgi_denoise_pack"):workgroup(8, 8, 1):size_from("feature_b_out")
  p:input("scene_hdr", rg.usage.sampleRead)
  p:output("feature_b_out", rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
  g:insert_before(p, "tonemap")
end
return { plan = plan }
)lua";

/** water 的同 id 重载脚本：产物改名，用来区分「旧 host 快照」与「新 host」。 */
constexpr std::string_view kWaterReloadedScript = R"lua(
local function plan()
  local g = graph_new()
  local att = g:new_attachment("water_reloaded_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
  g:append(att)
  local p = g:new_pass("water_reloaded", rg.pass.compute)
  p:state("rtgi_denoise_pack"):workgroup(8, 8, 1):size_from("water_reloaded_out")
  p:input("scene_hdr", rg.usage.sampleRead)
  p:output("water_reloaded_out", rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
  g:insert_before(p, "tonemap")
end
return { plan = plan }
)lua";

namespace {

/** 把 plan 函数求值并落到 base 的副本上；返回落图后的图（拒绝时由 REQUIRE 中止并点名）。 */
RgGraphDesc applyResolvedPlan(const RgFeaturePlanFn& fn, const RgGraphDesc& base,
	const char* what) {
	RgGraphDesc graph = base;
	const RgFeaturePlan plan = fn(base, RgPlanInput{});
	REQUIRE_MESSAGE(!plan.refusal.refused(), (std::string{what} + "：" + plan.refusal.message));
	const RgRefusal applied = applyFeaturePlan(graph, plan);
	REQUIRE_MESSAGE(!applied.refused(), (std::string{what} + " apply：" + applied.message));
	return graph;
}

/** 图里有没有某附件 / 某 pass（自建查找，不吃被测查找函数）。 */
bool hasAttachmentNamed(const RgGraphDesc& d, std::string_view name) {
	return std::ranges::any_of(d.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; });
}

bool hasPassNamed(const RgGraphDesc& d, std::string_view name) {
	return std::ranges::any_of(d.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
}

}  // namespace

TEST_CASE("W2b LuaPlanProvider 多 feature：water + feature_b 同 provider 各自可解析，未知 id 为空") {
	// 变异红线：resolve 只认首个/单个 feature（旧单 host 语义）→ feature_b 的非空断言红；
	// load 覆盖掉别的 feature → 两张图各自的产物断言红。
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile featureB{"feature_b", kFeatureBScript};
	LuaPlanProvider provider;
	std::string error;
	REQUIRE_MESSAGE(provider.load("water", waterPlanPath(), error), error);
	REQUIRE_MESSAGE(provider.load("feature_b", featureB.pathStr(), error), error);

	const auto waterFn = provider.resolve("water");
	const auto featureBFn = provider.resolve("feature_b");
	REQUIRE(waterFn);
	REQUIRE(featureBFn);
	CHECK_FALSE(provider.resolve("unknown_feature"));

	// 两台 host 各自落图：water 产水面 pass，feature_b 产自己的名字，互不串台。
	const RgGraphDesc waterGraph = applyResolvedPlan(waterFn, base, "water");
	CHECK(hasPassNamed(waterGraph, "water"));
	CHECK_FALSE(hasAttachmentNamed(waterGraph, "feature_b_out"));
	const RgGraphDesc featureBGraph = applyResolvedPlan(featureBFn, base, "feature_b");
	CHECK(hasPassNamed(featureBGraph, "feature_b"));
	CHECK(hasAttachmentNamed(featureBGraph, "feature_b_out"));
	CHECK_FALSE(hasAttachmentNamed(featureBGraph, "water_out"));
}

TEST_CASE("W2b LuaPlanProvider：坏脚本不破坏已装载 feature；同 id 失败保旧、成功换新，移动后快照仍可用") {
	// 变异红线：失败 load 清空全部 host → 两条「仍可解析」断言红；同 id 重载失败却替换 →
	// 旧 host 产物断言红；resolve 捕获裸指针而非 shared_ptr → 成功重载/移动后旧快照悬空
	// （用例在重载与移动之后调用旧函数，UAF 或产物错）。
	const RgGraphDesc base = deferredRenderGraphDesc();
	TempLuaFile featureB{"feature_b", kFeatureBScript};
	TempLuaFile bad{"bad_plan", "local function plan( end\nreturn { plan = plan }\n"};
	TempLuaFile waterReloaded{"water_reloaded", kWaterReloadedScript};

	LuaPlanProvider provider;
	std::string error;
	REQUIRE(provider.load("water", waterPlanPath(), error));
	REQUIRE(provider.load("feature_b", featureB.pathStr(), error));
	const auto waterFnBefore = provider.resolve("water");
	REQUIRE(waterFnBefore);

	// 新 id 装载失败：provider 仍可用，旧 feature 不受影响。
	CHECK_FALSE(provider.load("broken", bad.pathStr(), error));
	CHECK_FALSE(error.empty());
	CHECK_FALSE(provider.resolve("broken"));
	CHECK(provider.resolve("water"));
	CHECK(provider.resolve("feature_b"));

	// 同 id 失败重载：旧 host 原样保留（求值仍出水面产物）。
	error.clear();
	CHECK_FALSE(provider.load("water", bad.pathStr(), error));
	CHECK_FALSE(error.empty());
	const auto waterFnAfterFailedReload = provider.resolve("water");
	REQUIRE(waterFnAfterFailedReload);
	CHECK(hasPassNamed(applyResolvedPlan(waterFnAfterFailedReload, base, "water/失败重载后"),
		"water"));

	// 同 id 成功重载：新 resolve 拿到新脚本；重载前取出的旧快照仍可调用且仍是旧脚本。
	REQUIRE_MESSAGE(provider.load("water", waterReloaded.pathStr(), error), error);
	const auto waterFnNew = provider.resolve("water");
	REQUIRE(waterFnNew);
	const RgGraphDesc reloadedGraph = applyResolvedPlan(waterFnNew, base, "water/新脚本");
	CHECK(hasAttachmentNamed(reloadedGraph, "water_reloaded_out"));
	CHECK_FALSE(hasAttachmentNamed(reloadedGraph, "water_out"));
	const RgGraphDesc snapshotGraph = applyResolvedPlan(waterFnBefore, base, "water/旧快照");
	CHECK(hasAttachmentNamed(snapshotGraph, "water_out"));

	// 移动 provider：移动前取出的函数（waterFnNew）与移动后的 resolve 都可继续调用。
	LuaPlanProvider moved = std::move(provider);
	const auto featureBFnAfterMove = moved.resolve("feature_b");
	REQUIRE(featureBFnAfterMove);
	CHECK(hasPassNamed(applyResolvedPlan(featureBFnAfterMove, base, "feature_b/移动后"),
		"feature_b"));
	CHECK(hasAttachmentNamed(applyResolvedPlan(waterFnNew, base, "water/移动后旧函数"),
		"water_reloaded_out"));
}

TEST_CASE("P2 Lua builder：格式枚举 / ExtentSpec 工厂 / 词表（rg.format 退役）") {
	TempLuaFile script{"p2_formats", R"lua(
local function plan()
  local g = graph_new()
  if rg.format ~= nil then
    g:refuse(rg.refusal.invalidEdit, "rg.format 字符串表仍存在")
    return
  end
  if rg.image_format.rgba16_sfloat == nil or rg.depth_format.d32_sfloat == nil then
    g:refuse(rg.refusal.invalidEdit, "rg.image_format/rg.depth_format 缺键")
    return
  end
  if rg.view.upscale_out == nil or rg.view.upscale_param_buffer == nil then
    g:refuse(rg.refusal.invalidEdit, "rg.view 缺键")
    return
  end
  local e = rg.extent.render()
  if type(e) ~= "ExtentSpec" then
    g:refuse(rg.refusal.invalidEdit, "ExtentSpec type=" .. tostring(type(e)))
    return
  end
  g:add_image("p2_full", rg.image_format.rgba16_sfloat, rg.extent.render(), true, false)
  g:add_image("p2_half", rg.image_format.rgba8_unorm,
      rg.extent.scaled(rg.extent.render(), 0.5), false, true)
  g:add_image("p2_fixed", rg.image_format.r16_sfloat, rg.extent.fixed(64, 32), false, false)
  g:add_image("p2_swap", rg.image_format.r16_sfloat, rg.extent.swapchain(), false, false)
  g:add_depth("p2_shadow", rg.depth_format.d32_sfloat, rg.extent.fixed(256, 256))
  g:add_buffer("p2_buf", true)
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	REQUIRE_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
	REQUIRE(plan.ops.size() == 6);
	for (const RgEditOp& op : plan.ops)
		CHECK(op.kind == RgEditOpKind::appendAttachment);
	const auto& full = plan.ops[0].attachment;
	CHECK(full.name == "p2_full");
	CHECK(full.kind == RgAttachmentKind::offscreen);
	CHECK(full.format == "rgba16_sfloat");
	CHECK(full.extent == std::array<uint32_t, 2>{0u, 0u});
	CHECK(full.extentScale == 0.0f);
	CHECK(full.extentBase == RgAttachmentExtentBase::render);
	CHECK(full.storageImage);
	CHECK_FALSE(full.history);
	const auto& half = plan.ops[1].attachment;
	CHECK(half.format == "rgba8_unorm");
	CHECK(half.extentScale == 0.5f);
	CHECK(half.extentBase == RgAttachmentExtentBase::render);
	CHECK(half.history);
	const auto& fixed = plan.ops[2].attachment;
	CHECK(fixed.format == "r16_sfloat");
	CHECK(fixed.extent == std::array<uint32_t, 2>{64u, 32u});
	const auto& swap = plan.ops[3].attachment;
	CHECK(swap.extentBase == RgAttachmentExtentBase::swapchain);
	CHECK(swap.extentScale == 0.0f);
	const auto& shadow = plan.ops[4].attachment;
	CHECK(shadow.kind == RgAttachmentKind::depthOffscreen);
	CHECK(shadow.format == "d32_sfloat");
	CHECK(shadow.extent == std::array<uint32_t, 2>{256u, 256u});
	const auto& buffer = plan.ops[5].attachment;
	CHECK(buffer.kind == RgAttachmentKind::buffer);
	CHECK(buffer.format == "inherit");
	CHECK(buffer.resident);

	// 反向锚：extent 非法（fixed 0×0）→ builder 拒绝，不落附件。
	TempLuaFile badExtent{"p2_bad_extent", R"lua(
local function plan()
  local g = graph_new()
  g:add_image("bad", rg.image_format.rgba16_sfloat, rg.extent.fixed(0, 0), false, false)
end
return { plan = plan }
)lua"};
	REQUIRE_MESSAGE(host.load(badExtent.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan badPlan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	CHECK(badPlan.refusal.code == RgRefusalCode::invalidEdit);
	CHECK(badPlan.ops.empty());

	// 反向锚：格式枚举类型错（把 DepthFormat 传给 ImageFormat 参数）→ FFI 类型错拒绝。
	TempLuaFile wrongEnum{"p2_wrong_enum", R"lua(
local function plan()
  local g = graph_new()
  g:add_image("bad", rg.depth_format.d32_sfloat, rg.extent.render(), false, false)
end
return { plan = plan }
)lua"};
	REQUIRE_MESSAGE(host.load(wrongEnum.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan wrongPlan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
	CHECK(wrongPlan.refusal.code == RgRefusalCode::invalidEdit);
	CHECK_FALSE(error.empty());

	// 反向锚：AttachmentBuilder 的 image_format 只收 ImageFormat（传 DepthFormat 被 FFI 拒）。
	TempLuaFile wrongSetter{"p2_wrong_setter", R"lua(
local function plan()
  local g = graph_new()
  local a = g:new_attachment("bad", rg.kind.offscreen):image_format(rg.depth_format.d16_unorm)
  g:append(a)
end
return { plan = plan }
)lua"};
	REQUIRE_MESSAGE(host.load(wrongSetter.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan wrongSetterPlan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
	CHECK(wrongSetterPlan.refusal.code == RgRefusalCode::invalidEdit);
	CHECK_FALSE(error.empty());
}

TEST_CASE("P2 Lua builder：materialize_image/adjoint_image/buffer 从 math_view_catalog 单源落图") {
	TempLuaFile script{"p2_materialize", R"lua(
local function plan()
  local g = graph_new()
  local out = g:materialize_image(rg.view.upscale_out)
  local outAgain = g:materialize_image(rg.view.upscale_out)
  if out ~= outAgain then
    g:refuse(rg.refusal.invalidEdit, "materialize_image 不幂等")
    return
  end
  g:materialize_image(rg.view.gbuffer_normal)
  local adj = g:materialize_adjoint_image(rg.view.upscale_out)
  local buf = g:materialize_buffer(rg.view.upscale_param_buffer)
  local bufAgain = g:materialize_buffer(rg.view.upscale_param_buffer)
  if buf ~= bufAgain then
    g:refuse(rg.refusal.invalidEdit, "materialize_buffer 不幂等")
  end
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	REQUIRE_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
	REQUIRE(plan.ops.size() == 4);
	const auto& out = plan.ops[0].attachment;
	CHECK(out.name == "upscale_out");
	CHECK(out.kind == RgAttachmentKind::offscreen);
	CHECK(out.format == "rgba16_sfloat");
	CHECK(out.extentBase == RgAttachmentExtentBase::swapchain);
	CHECK(out.extentScale == 0.0f);
	CHECK_FALSE(out.storageImage);
	const auto& normal = plan.ops[1].attachment;
	CHECK(normal.name == "gbuffer_normal");
	CHECK(normal.format == "rg16_snorm");
	CHECK(normal.extentBase == RgAttachmentExtentBase::render);
	CHECK(normal.extentScale == 0.0f);
	const auto& adjoint = plan.ops[2].attachment;
	CHECK(adjoint.name == "upscale_out_adjoint");
	CHECK(adjoint.kind == RgAttachmentKind::offscreen);
	CHECK(adjoint.format == "rgba32_sfloat");
	CHECK(adjoint.storageImage);
	CHECK_FALSE(adjoint.history);
	CHECK(adjoint.mipLevels == 1u);
	const auto& buffer = plan.ops[3].attachment;
	CHECK(buffer.name == "upscale_param_buffer");
	CHECK(buffer.kind == RgAttachmentKind::buffer);
	CHECK(buffer.format == "inherit");
	CHECK(buffer.resident);

	// 反向锚：nonDiff 视图没有伴随图 → 拒绝；错 kind 门牌传给错 materializer → 拒绝。
	{
		TempLuaFile bad{"p2_adj_nonDiff", R"lua(
local function plan()
  local g = graph_new()
  g:materialize_adjoint_image(rg.view.upscale_new_locks)
end
return { plan = plan }
)lua"};
		REQUIRE_MESSAGE(host.load(bad.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan p = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK(p.refusal.code == RgRefusalCode::invalidEdit);
		CHECK(p.ops.empty());
	}
	{
		TempLuaFile bad{"p2_wrong_kind", R"lua(
local function plan()
  local g = graph_new()
  g:materialize_image(rg.view.upscale_param_buffer)
end
return { plan = plan }
)lua"};
		REQUIRE_MESSAGE(host.load(bad.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan p = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK(p.refusal.code == RgRefusalCode::invalidEdit);
		CHECK(p.ops.empty());
	}
	{
		TempLuaFile bad{"p2_wrong_kind2", R"lua(
local function plan()
  local g = graph_new()
  g:materialize_buffer(rg.view.upscale_out)
end
return { plan = plan }
)lua"};
		REQUIRE_MESSAGE(host.load(bad.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan p = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK(p.refusal.code == RgRefusalCode::invalidEdit);
		CHECK(p.ops.empty());
	}
}

TEST_CASE("P2 Lua builder：会话句柄 ImageId/BufferId/PassId + 查找 Result + 句柄版连边") {
	TempLuaFile script{"p2_handles", R"lua(
local function plan()
  local g = graph_new()
  local scene, sceneErr = g:find_image(rg.name.scene_hdr)
  if scene == nil or sceneErr ~= nil then
    g:refuse(rg.refusal.missingRole, "find_image(scene_hdr) 失败")
    return
  end
  local asBuffer, bufErr = g:find_buffer(rg.name.scene_hdr)
  if asBuffer ~= nil or bufErr ~= rg.lookup.notFound then
    g:refuse(rg.refusal.invalidEdit, "find_buffer(scene_hdr) 应 notFound")
    return
  end
  local pass, passErr = g:find_pass(rg.name.tonemap)
  if pass == nil or passErr ~= nil then
    g:refuse(rg.refusal.missingRole, "find_pass(tonemap) 失败")
    return
  end
  local consumer, consumerErr = g:swapchain_color_consumer_id()
  if consumer ~= pass or consumerErr ~= nil then
    g:refuse(rg.refusal.invalidEdit, "swapchain_color_consumer_id 与 find_pass 不一致")
    return
  end
  local color, colorErr = g:color_input_id(pass)
  if color ~= scene or colorErr ~= nil then
    g:refuse(rg.refusal.invalidEdit, "color_input_id(tonemap) != scene_hdr")
    return
  end
  local missing, missingErr = g:find_pass("no_such_pass")
  if missing ~= nil or missingErr ~= rg.lookup.notFound then
    g:refuse(rg.refusal.invalidEdit, "find_pass 未知名应 notFound")
    return
  end
  local out = g:add_image("p2_handle_out", rg.image_format.rgba16_sfloat,
      rg.extent.render(), true, false)
  local buf = g:add_buffer("p2_handle_buf", true)
  local p = g:new_pass("p2_handle_pass", rg.pass.compute)
  p:state(rg.state.rtgi_denoise_pack):workgroup(8, 8, 1):size_from_image(out)
  p:sample_read(scene):storage_image_write(out, rg.load.load, rg.store.store)
  p:storage_read(buf)
  g:insert_before(p, rg.name.tonemap)
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan plan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	REQUIRE_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
	REQUIRE(plan.ops.size() == 3);
	CHECK(plan.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[0].attachment.name == "p2_handle_out");
	CHECK(plan.ops[1].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[1].attachment.name == "p2_handle_buf");
	CHECK(plan.ops[1].attachment.kind == RgAttachmentKind::buffer);
	REQUIRE(plan.ops[2].kind == RgEditOpKind::insertPassBefore);
	const RgPassDesc& pass = plan.ops[2].pass;
	CHECK(pass.name == "p2_handle_pass");
	REQUIRE(pass.inputs.size() == 2);
	CHECK(pass.inputs[0].attachment == "scene_hdr");
	CHECK(pass.inputs[0].usage == RgUsage::sampleRead);
	CHECK(pass.inputs[1].attachment == "p2_handle_buf");
	CHECK(pass.inputs[1].usage == RgUsage::storageRead);
	REQUIRE(pass.outputs.size() == 1);
	CHECK(pass.outputs[0].attachment == "p2_handle_out");
	CHECK(pass.outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(pass.compute.sizeFrom == "p2_handle_out");

	// 反向锚：BufferId 传给 ImageId 参数 → FFI 类型错拒绝（句柄类型隔离）。
	TempLuaFile bad{"p2_handle_mismatch", R"lua(
local function plan()
  local g = graph_new()
  local buf = g:find_buffer(rg.name.scene_hdr)
  if buf == nil then
    local b = g:add_buffer("p2_b", true)
    local p = g:new_pass("p2_bad_pass", rg.pass.compute)
    p:sample_read(b)
    g:insert_before(p, rg.name.tonemap)
  end
end
return { plan = plan }
)lua"};
	REQUIRE_MESSAGE(host.load(bad.pathStr(), kLuaRolePlanRender, error), error);
	const RgFeaturePlan badPlan = host.evaluate(deferredRenderGraphDesc(), RgPlanInput{}, error);
	CHECK(badPlan.refusal.code == RgRefusalCode::invalidEdit);
	CHECK_FALSE(error.empty());
}

#if KDX_TRAINING_ENABLED
/** 测试隔离：注册训练扩展（其 onRegister 登记 recipe/view 目录）；析构清空。 */
class TrainingExtensionGuard {
  public:
	TrainingExtensionGuard() {
		clearGraphExtensionsForTests();
		auto config = std::make_shared<TrainingConfig>();
		config->enabled = true;
		SubsystemConfigs configs;
		configs.entries.push_back(SubsystemConfigEntry{.id = "training",
			.blob = SubsystemConfigBlob{.value = config}});
		registerTrainingGraphExtensions(configs);
	}
	TrainingExtensionGuard(const TrainingExtensionGuard&) = delete;
	TrainingExtensionGuard& operator=(const TrainingExtensionGuard&) = delete;
	~TrainingExtensionGuard() { clearGraphExtensionsForTests(); }
};

/** P4-B2 recipe materializer 夹具：rcas 单 recipe 的最小图骨架。 */
RgGraphDesc makeRcasRecipeBase() {
	RgGraphDesc desc;
	auto addImage = [&](std::string_view name) {
		desc.attachments.push_back(RgAttachmentDesc{.name = std::string{name},
			.kind = RgAttachmentKind::offscreen, .format = "rgba32_sfloat",
			.storageImage = true});
	};
	addImage(kTrainingDlossName);
	addImage(kTrainingRcasDinputName);
	addImage(kTrainingDparamsPartialName);
	addImage(kUpscaleInternalUpscaled1Name);
	addImage(kUpscaleInternalUpscaled2Name);
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kUpscaleParamBufferName}, .kind = RgAttachmentKind::buffer,
		.format = "inherit"});
	desc.passes.push_back(RgPassDesc{.name = std::string{kUpscaleRcasState},
		.kind = RgPassKind::compute, .state = std::string{kUpscaleRcasState}});
	desc.passes.push_back(RgPassDesc{.name = std::string{kTonemapState},
		.kind = RgPassKind::drawLight, .state = std::string{kTonemapState}});
	return desc;
}

/** P4-A recipe materializer 夹具：训练图手写臂要消费的附件 + 前向/锚点 pass 的骨架。 */
RgGraphDesc makeTrainingRecipeBase(std::string_view colorInputName) {
	RgGraphDesc desc;
	auto addImage = [&](std::string_view name) {
		desc.attachments.push_back(RgAttachmentDesc{.name = std::string{name},
			.kind = RgAttachmentKind::offscreen, .format = "rgba32_sfloat",
			.storageImage = true});
	};
	for (std::string_view name : {colorInputName, kTrainingRcasDinputName,
			 kUpscaleDilatedReactiveMasksName, kUpscaleDilatedMotionVectorsName,
			 kUpscaleFarthestDepthMip1Name, kUpscaleIntermediateFp16x1Name,
			 kUpscaleInternalUpscaled1Name, kUpscaleInternalUpscaled2Name,
			 kTrainingAccumPartialName, kTrainingAccumDmaskLocalName,
			 kTrainingAccumDlumaLocalName, kTrainingAccumDmaskName, kTrainingAccumDlumaName,
			 kUpscaleLumaHistory1Name, kUpscaleLumaHistory2Name, kUpscaleLuma1Name,
			 kUpscaleLuma2Name, kTrainingInstabilityDmaskName,
			 kUpscaleReconstructedPrevNearestDepthName, kUpscaleDilatedDepthName,
			 kUpscaleShadingChangeName, kUpscaleAccumulation1Name, kUpscaleAccumulation2Name,
			 kTrainingReactivityPartialName})
		addImage(name);
	desc.attachments.push_back(RgAttachmentDesc{.name = std::string{kUpscaleParamBufferName},
		.kind = RgAttachmentKind::buffer, .format = "inherit"});
	// 前向 prepare_inputs 的色输入 = 唯一 sampleRead offscreen 输入（图事实）。
	desc.passes.push_back(RgPassDesc{.name = std::string{kUpscalePrepareInputsState},
		.kind = RgPassKind::compute, .state = std::string{kUpscalePrepareInputsState},
		.inputs = {{.attachment = std::string{colorInputName}, .usage = RgUsage::sampleRead}}});
	for (std::string_view state : {kUpscaleAccumulateSharpenState, kUpscaleLumaInstabilityState,
			 kUpscalePrepareReactivityState})
		desc.passes.push_back(RgPassDesc{.name = std::string{state},
			.kind = RgPassKind::compute, .state = std::string{state}});
	// 派生前置：accum 消费 rcas adjoint 产出（training_rcas_dinput）→ rcas adjoint pass 在。
	desc.passes.push_back(RgPassDesc{.name = std::string{kTrainingRcasAdjointState},
		.kind = RgPassKind::compute, .state = std::string{kTrainingRcasAdjointState}});
	desc.passes.push_back(RgPassDesc{.name = std::string{kTonemapState},
		.kind = RgPassKind::drawLight, .state = std::string{kTonemapState}});
	return desc;
}

/** 给夹具补一条已落图 pass（用于满足 recipe 的前置 pass）。 */
void addRecipePass(RgGraphDesc& desc, std::string_view state) {
	desc.passes.push_back(RgPassDesc{.name = std::string{state},
		.kind = RgPassKind::compute, .state = std::string{state}});
}

TEST_CASE("P4-B2 GraphPlan materializer：高层展开唯一路径（rcas 正锚/幂等/backprop/缺前置/无旧 API）") {
	const TrainingExtensionGuard extension;
	const RgGraphDesc base = makeRcasRecipeBase();
	RgPlanInput backpropInput;
	backpropInput.backprop = true;

	// 反锚：backprop=false → missingRole 且不落 op。
	{
		GraphPlan plan(base, RgPlanInput{});
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK(out.refusal.code == RgRefusalCode::missingRole);
		CHECK(out.ops.empty());
	}
	// 反锚：缺前置视图（training_dloss 不在图）→ 结构化拒绝且不落 op。
	{
		RgGraphDesc missing = base;
		const auto it = std::ranges::find_if(missing.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == kTrainingDlossName; });
		REQUIRE(it != missing.attachments.end());
		missing.attachments.erase(it);
		GraphPlan plan(missing, backpropInput);
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK(out.refusal.code == RgRefusalCode::missingRole);
		CHECK(out.refusal.message.find(kTrainingDlossName) != std::string::npos);
		CHECK(out.ops.empty());
	}
	// 反锚：缺锚点 pass（tonemap 不在图）→ 编译拒绝 missingRole 且不落 op。
	{
		RgGraphDesc noAnchor = base;
		const auto it = std::ranges::find_if(noAnchor.passes, [](const RgPassDesc& p) {
			return p.state == kTonemapState;
		});
		REQUIRE(it != noAnchor.passes.end());
		noAnchor.passes.erase(it);
		GraphPlan plan(noAnchor, backpropInput);
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK(out.refusal.code == RgRefusalCode::missingRole);
		CHECK(out.refusal.message.find(kTonemapState) != std::string::npos);
		CHECK(out.ops.empty());
	}
	// 正锚：同一 plan 双调幂等 = 只落 1 条 insertPassBefore；边/顺序/附件与手写一致。
	{
		GraphPlan plan(base, backpropInput);
		plan.materialize_recipe_adjoints();
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK_FALSE(out.refusal.refused());
		REQUIRE(out.ops.size() == 1u);
		const RgEditOp& op = out.ops[0];
		CHECK(op.kind == RgEditOpKind::insertPassBefore);
		CHECK(op.anchor == std::string{kTonemapState});
		const RgPassDesc& pass = op.pass;
		CHECK(pass.name == std::string{kTrainingRcasAdjointState});
		CHECK(pass.kind == RgPassKind::compute);
		CHECK(pass.state == std::string{kTrainingRcasAdjointState});
		CHECK(pass.compute.workgroup == std::array<uint32_t, 3>{{16u, 16u, 1u}});
		CHECK(pass.compute.dispatch == RgComputeDispatch::imageExtent);
		CHECK(pass.compute.sizeFrom == std::string{kTrainingRcasDinputName});
		REQUIRE(pass.inputs.size() == 4u);
		CHECK(pass.inputs[0].attachment == std::string{kTrainingDlossName});
		CHECK(pass.inputs[0].usage == RgUsage::sampleRead);
		CHECK(pass.inputs[1].attachment == std::string{kUpscaleInternalUpscaled1Name});
		CHECK(pass.inputs[2].attachment == std::string{kUpscaleInternalUpscaled2Name});
		CHECK(pass.inputs[3].attachment == std::string{kUpscaleParamBufferName});
		CHECK(pass.inputs[3].usage == RgUsage::storageRead);
		REQUIRE(pass.outputs.size() == 2u);
		CHECK(pass.outputs[0].attachment == std::string{kTrainingRcasDinputName});
		CHECK(pass.outputs[0].usage == RgUsage::storageImageWrite);
		CHECK(pass.outputs[1].attachment == std::string{kTrainingDparamsPartialName});
		CHECK(pass.outputs[1].usage == RgUsage::storageImageWrite);
		RgGraphDesc applied = base;
		RgFeaturePlan featurePlan;
		featurePlan.ops = out.ops;
		REQUIRE(applyFeaturePlan(applied, featurePlan).code == RgRefusalCode::none);
		int count = 0;
		for (const RgPassDesc& p : applied.passes)
			if (p.name == kTrainingRcasAdjointState)
				++count;
		CHECK(count == 1);
	}
	// 正锚：无活跃 recipe（无任何前向 recipe pass）→ 空操作不拒绝。
	{
		RgGraphDesc none;
		none.attachments.push_back(RgAttachmentDesc{.name = std::string{kTrainingDlossName},
			.kind = RgAttachmentKind::offscreen, .format = "rgba32_sfloat",
			.storageImage = true});
		none.passes.push_back(RgPassDesc{.name = std::string{kTonemapState},
			.kind = RgPassKind::drawLight, .state = std::string{kTonemapState}});
		GraphPlan plan(none, RgPlanInput{});
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK_FALSE(out.refusal.refused());
		CHECK(out.ops.empty());
	}
	// Lua 面：无 rg.recipe 旧词表、无逐条旧 API；双调高层展开仍只落 1 条 op。
	{
		TempLuaFile script{"p4b2_recipe_adjoints", R"lua(
local function plan()
  local g = graph_new()
  if rg.recipe ~= nil then
    g:refuse(rg.refusal.invalidEdit, "rg.recipe 旧词表应已退役")
    return
  end
  g:materialize_recipe_adjoints()
  g:materialize_recipe_adjoints()
end
return { plan = plan }
)lua"};
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan out = host.evaluate(base, backpropInput, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK_FALSE(out.refusal.refused());
		REQUIRE(out.ops.size() == 1u);
		CHECK(out.ops[0].kind == RgEditOpKind::insertPassBefore);
		CHECK(out.ops[0].pass.name == std::string{kTrainingRcasAdjointState});
	}
}

TEST_CASE("P4-B2 GraphPlan 高层展开：多 recipe 动态色链头/前置依赖/多伴随/幂等/部分已落图") {
	const TrainingExtensionGuard extension;
	RgPlanInput backpropInput;
	backpropInput.backprop = true;

	// 正锚：accum 在默认链头名与改名链头下都按图事实解析色输入（不硬编码）。
	for (std::string_view colorName :
		std::array<std::string_view, 2>{{"probe_chain_color", kAoAppliedName}}) {
		const RgGraphDesc base = makeTrainingRecipeBase(colorName);
		GraphPlan plan(base, backpropInput);
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK_FALSE(out.refusal.refused());
		REQUIRE(out.ops.size() == 4u);
		const RgPassDesc& pass = out.ops[0].pass;
		CHECK(out.ops[0].kind == RgEditOpKind::insertPassBefore);
		CHECK(out.ops[0].anchor == std::string{kTonemapState});
		CHECK(pass.name == std::string{kTrainingAccumAdjointState});
		CHECK(pass.compute.workgroup == std::array<uint32_t, 3>{{16u, 16u, 1u}});
		CHECK(pass.compute.sizeFrom == std::string{kTrainingAccumPartialName});
		REQUIRE(pass.inputs.size() == 9u);
		CHECK(pass.inputs[0].attachment == std::string{kTrainingRcasDinputName});
		CHECK(pass.inputs[5].attachment == std::string{colorName});  // 动态色链头
		CHECK(pass.inputs[5].usage == RgUsage::sampleRead);
		CHECK(pass.inputs[6].attachment == std::string{kUpscaleInternalUpscaled1Name});
		CHECK(pass.inputs[7].attachment == std::string{kUpscaleInternalUpscaled2Name});
		CHECK(pass.inputs[8].attachment == std::string{kUpscaleParamBufferName});
		CHECK(pass.inputs[8].usage == RgUsage::storageRead);
		REQUIRE(pass.outputs.size() == 3u);
		CHECK(pass.outputs[0].attachment == std::string{kTrainingAccumPartialName});
		CHECK(pass.outputs[1].attachment == std::string{kTrainingAccumDmaskLocalName});
		CHECK(pass.outputs[2].attachment == std::string{kTrainingAccumDlumaLocalName});
	}
	// 反锚：前向 prepare_inputs 无 sampleRead 色输入 → 缺前置结构化拒绝且不落 op。
	{
		RgGraphDesc noColor = makeTrainingRecipeBase(kAoAppliedName);
		noColor.passes.front().inputs.clear();
		GraphPlan plan(noColor, backpropInput);
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK(out.refusal.code == RgRefusalCode::missingRole);
		CHECK(out.refusal.message.find("chain color input") != std::string::npos);
		CHECK(out.ops.empty());
	}
	// 反锚：缺前置 pass（training_rcas_adjoint 不在图且 rcas 前向不活跃）→ 整份拒绝不落 op。
	{
		RgGraphDesc base = makeTrainingRecipeBase(kAoAppliedName);
		const auto it = std::ranges::find_if(base.passes, [](const RgPassDesc& p) {
			return p.state == kTrainingRcasAdjointState;
		});
		REQUIRE(it != base.passes.end());
		base.passes.erase(it);
		GraphPlan plan(base, backpropInput);
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK(out.refusal.code == RgRefusalCode::missingRole);
		CHECK(out.refusal.message.find(kTrainingRcasAdjointState) != std::string::npos);
		CHECK(out.ops.empty());
	}
	// 正锚：同一次 plan 按手写臂顺序材料化 4 条 recipe；双调幂等；半态只补缺。
	{
		const RgGraphDesc base = makeTrainingRecipeBase(kAoAppliedName);
		GraphPlan plan(base, backpropInput);
		plan.materialize_recipe_adjoints();
		plan.materialize_recipe_adjoints();  // 幂等：已落图 = no-op
		const RgFeaturePlan out = plan.finish();
		CHECK_FALSE(out.refusal.refused());
		REQUIRE(out.ops.size() == 4u);
		CHECK(out.ops[0].pass.name == std::string{kTrainingAccumAdjointState});
		CHECK(out.ops[1].pass.name == std::string{kTrainingAccumLrAdjointState});
		CHECK(out.ops[2].pass.name == std::string{kTrainingInstabilityAdjointState});
		CHECK(out.ops[3].pass.name == std::string{kTrainingReactivityAdjointState});
		for (const RgEditOp& op : out.ops)
			CHECK(op.anchor == std::string{kTonemapState});
		// accum_lr：8×8、sizeFrom=dmask、2 读 2 写。
		const RgPassDesc& lr = out.ops[1].pass;
		CHECK(lr.compute.workgroup == std::array<uint32_t, 3>{{8u, 8u, 1u}});
		CHECK(lr.compute.sizeFrom == std::string{kTrainingAccumDmaskName});
		REQUIRE(lr.inputs.size() == 2u);
		CHECK(lr.inputs[0].attachment == std::string{kTrainingAccumDmaskLocalName});
		CHECK(lr.inputs[1].attachment == std::string{kTrainingAccumDlumaLocalName});
		REQUIRE(lr.outputs.size() == 2u);
		CHECK(lr.outputs[0].attachment == std::string{kTrainingAccumDmaskName});
		CHECK(lr.outputs[1].attachment == std::string{kTrainingAccumDlumaName});
		// instability：8×8、两对相位输入、1 输出、无参数缓冲边。
		const RgPassDesc& inst = out.ops[2].pass;
		CHECK(inst.compute.workgroup == std::array<uint32_t, 3>{{8u, 8u, 1u}});
		CHECK(inst.compute.sizeFrom == std::string{kTrainingInstabilityDmaskName});
		REQUIRE(inst.inputs.size() == 7u);
		CHECK(inst.inputs[0].attachment == std::string{kTrainingAccumDlumaName});
		CHECK(inst.inputs[3].attachment == std::string{kUpscaleLumaHistory1Name});
		CHECK(inst.inputs[4].attachment == std::string{kUpscaleLumaHistory2Name});
		CHECK(inst.inputs[5].attachment == std::string{kUpscaleLuma1Name});
		CHECK(inst.inputs[6].attachment == std::string{kUpscaleLuma2Name});
		REQUIRE(inst.outputs.size() == 1u);
		CHECK(inst.outputs[0].attachment == std::string{kTrainingInstabilityDmaskName});
		for (const RgPassAttachment& in : inst.inputs)
			CHECK(in.attachment != std::string{kUpscaleParamBufferName});
		// reactivity：16×16、sizeFrom=partial、accumulation 相位对 + 输出。
		const RgPassDesc& react = out.ops[3].pass;
		CHECK(react.compute.workgroup == std::array<uint32_t, 3>{{16u, 16u, 1u}});
		CHECK(react.compute.sizeFrom == std::string{kTrainingReactivityPartialName});
		REQUIRE(react.inputs.size() == 9u);
		CHECK(react.inputs[0].attachment == std::string{kTrainingAccumDmaskName});
		CHECK(react.inputs[1].attachment == std::string{kTrainingInstabilityDmaskName});
		CHECK(react.inputs[6].attachment == std::string{kUpscaleAccumulation1Name});
		CHECK(react.inputs[7].attachment == std::string{kUpscaleAccumulation2Name});
		CHECK(react.inputs[8].attachment == std::string{kUpscaleParamBufferName});
		REQUIRE(react.outputs.size() == 1u);
		CHECK(react.outputs[0].attachment == std::string{kTrainingReactivityPartialName});
	}
	// 正锚：半态（accum adjoint 已落图）→ 只补其余 3 条（幂等语义）。
	{
		RgGraphDesc partial = makeTrainingRecipeBase(kAoAppliedName);
		addRecipePass(partial, kTrainingAccumAdjointState);
		GraphPlan plan(partial, backpropInput);
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK_FALSE(out.refusal.refused());
		REQUIRE(out.ops.size() == 3u);
		CHECK(out.ops[0].pass.name == std::string{kTrainingAccumLrAdjointState});
		CHECK(out.ops[1].pass.name == std::string{kTrainingInstabilityAdjointState});
		CHECK(out.ops[2].pass.name == std::string{kTrainingReactivityAdjointState});
	}
	// 反锚：backprop=false 时有活跃 recipe → missingRole 且不落 op。
	{
		const RgGraphDesc base = makeTrainingRecipeBase(kAoAppliedName);
		GraphPlan plan(base, RgPlanInput{});
		plan.materialize_recipe_adjoints();
		const RgFeaturePlan out = plan.finish();
		CHECK(out.refusal.code == RgRefusalCode::missingRole);
		CHECK(out.ops.empty());
	}
}
#endif  // KDX_TRAINING_ENABLED

}  // namespace Knodax
