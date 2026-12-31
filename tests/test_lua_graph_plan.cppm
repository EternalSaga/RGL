module;
#include <doctest/doctest.h>
/**
 * test_lua_graph_plan —— S1 spike：Lua 显式 typed builder 产出的 `RgFeaturePlan`
 * 与手写 C++ plan 逐位等价（`git:docs/Lua渲染图_提议 §7 S1`）。
 *
 * ## 被测
 *
 * `kdx/scene/lua_graph_plan.cppm`（接口）+ `lua_graph_plan_impl.cppm`（FFI 面 / builder）。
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
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_runtime_plan;  // builtinRuntimeResourcePlan（rg.entry 的独立见证）
import render_graph_editor_service;  // rgActiveGraphHash / rgAttachmentTableHash / rgDiffGraphs
import lua_graph_plan;
import lua_plan_provider;  // W2b：生产 water_plan.lua 的 provider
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
  local att = g:new_attachment("water_out", rg.kind.offscreen, rg.format.rgba16_sfloat)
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

TEST_CASE("S3 Lua graph plan：从空图复现内建 deferred 图") {
	// 内建 deferred 图（deferredRenderGraphDesc）逐 pass 用 Lua builder 重搭：
	// 9 附件 + 5 pass（geometry / ao / light / transparent / tonemap），全部走 append。
	// 判据 = 两张图的活动图摘要 / 附件表摘要逐位相同、diff 为空、两边都能编译。
	// 这一步的用途是压 builder 的表达力上限；缺哪个 setter 就在这里红。
	TempLuaFile script{"builtin_deferred", R"lua(
local function plan()
  local g = graph_new()
  local function att(name, kind, format)
    local a = g:new_attachment(name, kind, format)
    g:append(a)
  end
  att("swapchain", rg.kind.swapchain, rg.format.inherit)
  att(rg.name.depth, rg.kind.depth, rg.format.inherit)
  att(rg.name.scene_hdr, rg.kind.offscreen, rg.format.rgba16_sfloat)
  att(rg.name.ao, rg.kind.offscreen, rg.format.r8_unorm)
  att("gbuffer_albedo", rg.kind.offscreen, rg.format.rgba8_srgb)
  att("gbuffer_normal", rg.kind.offscreen, rg.format.rg16_snorm)
  att("gbuffer_position", rg.kind.offscreen, rg.format.rgba32_sfloat)
  att("gbuffer_metalrough", rg.kind.offscreen, rg.format.rgba8_unorm)
  att("gbuffer_emissive", rg.kind.offscreen, rg.format.rgba16_sfloat)

  local geometry = g:new_pass("geometry", rg.pass.drawMesh)
  geometry:state(rg.state.opaque):draw_source(rg.draw.opaque)
  geometry:output("gbuffer_albedo", rg.usage.colorWrite, rg.load.clear, rg.store.store)
  geometry:output("gbuffer_normal", rg.usage.colorWrite, rg.load.clear, rg.store.store)
  geometry:output("gbuffer_position", rg.usage.colorWrite, rg.load.clear, rg.store.store)
  geometry:output("gbuffer_metalrough", rg.usage.colorWrite, rg.load.clear, rg.store.store)
  geometry:output("gbuffer_emissive", rg.usage.colorWrite, rg.load.clear, rg.store.store)
  geometry:output(rg.name.depth, rg.usage.depthWrite, rg.load.clear, rg.store.store)
  g:append_pass(geometry)

  local ao = g:new_pass(rg.name.ao, rg.pass.drawLight)
  ao:state(rg.state.ao)
  ao:output(rg.name.ao, rg.usage.colorWrite, rg.load.clear, rg.store.store)
  ao:input(rg.name.depth, rg.usage.sampleRead)
  g:append_pass(ao)

  local light = g:new_pass(rg.name.light, rg.pass.drawLight)
  light:state(rg.state.light)
  light:input("gbuffer_albedo", rg.usage.sampleRead)
  light:input("gbuffer_normal", rg.usage.sampleRead)
  light:input("gbuffer_position", rg.usage.sampleRead)
  light:input("gbuffer_metalrough", rg.usage.sampleRead)
  light:input("gbuffer_emissive", rg.usage.sampleRead)
  light:input(rg.name.ao, rg.usage.sampleRead)
  light:output(rg.name.scene_hdr, rg.usage.colorWrite, rg.load.clear, rg.store.store)
  g:append_pass(light)

  local transparent = g:new_pass(rg.name.transparent, rg.pass.drawMesh)
  transparent:state(rg.state.transparent):draw_source(rg.draw.transparent)
  transparent:output(rg.name.scene_hdr, rg.usage.colorWrite, rg.load.load, rg.store.store)
  transparent:output(rg.name.depth, rg.usage.depthWrite, rg.load.load, rg.store.store)
  transparent:input(rg.name.ao, rg.usage.sampleRead)
  g:append_pass(transparent)

  local tonemap = g:new_pass(rg.name.tonemap, rg.pass.drawLight)
  tonemap:state(rg.state.tonemap)
  tonemap:output("swapchain", rg.usage.colorWrite, rg.load.clear, rg.store.store)
  tonemap:input(rg.name.scene_hdr, rg.usage.sampleRead)
  tonemap:input(rg.name.ao, rg.usage.sampleRead)
  g:append_pass(tonemap)
end
return { plan = plan }
)lua"};
	LuaGraphPlanHost host;
	std::string error;
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);

	const RgGraphDesc expected = deferredRenderGraphDesc();
	const RgGraphDesc empty;
	const RgFeaturePlan plan = host.evaluate(empty, RgPlanInput{}, error);
	REQUIRE_MESSAGE(error.empty(), error);
	REQUIRE_MESSAGE(!plan.refusal.refused(), plan.refusal.message);

	RgGraphDesc actual;
	const RgRefusal applied = applyFeaturePlan(actual, plan);
	REQUIRE_MESSAGE(!applied.refused(), applied.message);

	CHECK(rgActiveGraphHash(actual) == rgActiveGraphHash(expected));
	CHECK(rgAttachmentTableHash(actual) == rgAttachmentTableHash(expected));
	checkNoDiff(rgDiffGraphs(actual, expected, "lua", "builtin"));

	const auto compiled = compileRenderGraph(actual);
	const std::string compileError = compiled ? std::string{} : compiled.error().message;
	CHECK_MESSAGE(compiled.has_value(), compileError);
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
  local att = g:new_attachment(rg.name.ao_applied, rg.kind.offscreen, rg.format.rgba16_sfloat)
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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);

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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);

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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);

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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
		CHECK_FALSE(host.load(script.pathStr(), error));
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
		REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
		REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
	}
	{
		TempLuaFile script{"role_wrong", kBody, "script play"};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), error));
		CHECK(error.find("script play") != std::string::npos);
		CHECK(error.find("plan render") != std::string::npos);
	}
	{
		TempLuaFile script{"role_missing", kBody, ""};
		LuaGraphPlanHost host;
		std::string error;
		CHECK_FALSE(host.load(script.pathStr(), error));
		CHECK(error.find("missing --!role") != std::string::npos);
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
		CHECK_FALSE(host.load(script.pathStr(), error));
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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
    local a = g:new_attachment(name, rg.kind.offscreen, format)
    if history then a:history(true) end
    if storage then a:storage_image(true) end
    g:append(a)
  end
  local function residentAtt(name, kind)
    local a = g:new_attachment(name, kind, rg.format.inherit)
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
  att(rg.name.rtgi_di_res0, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_res1, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_tmp_res0, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_tmp_res1, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_spatial_res0, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_spatial_res1, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_shade_res0, rg.format.rgba32_uint, false, true)
  att(rg.name.rtgi_di_shade_res1, rg.format.rgba32_uint, false, true)
  -- 2 张本帧表面（storage）
  att(rg.name.rtgi_di_surf0, rg.format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_surf1, rg.format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_surf2, rg.format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_surf3, rg.format.rgba16_sfloat, false, true)
  -- 4 张历史（history，不 storage）
  att(rg.name.rtgi_di_hist_res0, rg.format.rgba32_uint, true, false)
  att(rg.name.rtgi_di_hist_res1, rg.format.rgba32_uint, true, false)
  att(rg.name.rtgi_di_surf_hist0, rg.format.rgba16_sfloat, true, false)
  att(rg.name.rtgi_di_surf_hist1, rg.format.rgba16_sfloat, true, false)
  att(rg.name.rtgi_di_surf_hist2, rg.format.rgba16_sfloat, true, false)
  att(rg.name.rtgi_di_surf_hist3, rg.format.rgba16_sfloat, true, false)
  -- 直出（时域累积后）+ 直出历史 + 灯 buffer（buffer resident）
  att(rg.name.rtgi_di_out, rg.format.rgba16_sfloat, false, true)
  att(rg.name.rtgi_di_out_hist, rg.format.rgba16_sfloat, true, false)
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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);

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
	REQUIRE_MESSAGE(host.load(script.pathStr(), error), error);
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
  local att = g:new_attachment("feature_b_out", rg.kind.offscreen, rg.format.rgba16_sfloat)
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
  local att = g:new_attachment("water_reloaded_out", rg.kind.offscreen, rg.format.rgba16_sfloat)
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

}  // namespace Knodax
